"""Dashboard LockGuard : saisie du code, règle des 3 essais, état en direct,
journal, et commandes MQTT signées (HMAC + compteur anti-rejeu)."""

import hashlib
import hmac
import json
import os
import sqlite3
from pathlib import Path

import paho.mqtt.client as mqtt
from dotenv import load_dotenv
from flask import Flask, flash, jsonify, redirect, render_template, request, url_for
from werkzeug.security import check_password_hash

DB_PATH = Path(__file__).parent / "lockguard.db"
load_dotenv(Path(__file__).parent / ".env")

MAX_ECHECS = 3
HMAC_CLE = os.environ["LOCKGUARD_HMAC_CLE"].encode()

# --- MQTT ---
MQTT_HOTE = "localhost"
MQTT_PORT = 1883
TOPIC_CMD    = "lockguard/porte/cmd"
TOPIC_ETAT   = "lockguard/porte/etat"
TOPIC_STATUS = "lockguard/porte/status"

app = Flask(__name__)
app.secret_key = os.environ.get("LOCKGUARD_SECRET_KEY", os.urandom(32))

# Dernier état connu de la porte, mis à jour à chaque message MQTT reçu
etat_porte = {"etat": "inconnu", "status": "offline"}


# ---------------- MQTT ----------------
def on_connect(client, userdata, flags, reason_code, properties):
    print(f"[MQTT] Connexion du dashboard au broker : {reason_code}")
    if reason_code.is_failure:
        return
    # S'abonner ici : après une reconnexion, l'abonnement est refait automatiquement
    client.subscribe([(TOPIC_ETAT, 1), (TOPIC_STATUS, 1)])


def on_message(client, userdata, msg):
    valeur = msg.payload.decode(errors="replace")
    if msg.topic == TOPIC_ETAT:
        etat_porte["etat"] = valeur
    elif msg.topic == TOPIC_STATUS:
        etat_porte["status"] = valeur


mqtt_client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="lockguard-dashboard")
mqtt_client.on_connect = on_connect
mqtt_client.on_message = on_message
mqtt_client.username_pw_set(os.environ["LOCKGUARD_MQTT_USER"], os.environ["LOCKGUARD_MQTT_MDP"])
mqtt_client.connect_async(MQTT_HOTE, MQTT_PORT)
mqtt_client.loop_start()


# ---------------- Base de données ----------------
def lire_config(cle: str) -> str | None:
    with sqlite3.connect(DB_PATH) as conn:
        ligne = conn.execute("SELECT valeur FROM config WHERE cle = ?", (cle,)).fetchone()
    return ligne[0] if ligne else None


def ecrire_config(cle: str, valeur: str) -> None:
    with sqlite3.connect(DB_PATH) as conn:
        conn.execute("INSERT OR REPLACE INTO config (cle, valeur) VALUES (?, ?)", (cle, valeur))


def journaliser(resultat: str) -> None:
    with sqlite3.connect(DB_PATH) as conn:
        conn.execute(
            "INSERT INTO journal (resultat, ip) VALUES (?, ?)",
            (resultat, request.remote_addr),
        )


def lire_journal(limite: int = 10) -> list[tuple]:
    with sqlite3.connect(DB_PATH) as conn:
        return conn.execute(
            "SELECT horodatage, resultat, ip FROM journal ORDER BY id DESC LIMIT ?",
            (limite,),
        ).fetchall()


def nb_echecs() -> int:
    return int(lire_config("echecs") or 0)


def alarme_active() -> bool:
    return lire_config("alarme") == "1"


def prochain_compteur() -> int:
    """Renvoie le numéro de la prochaine commande, et l'enregistre en base."""
    with sqlite3.connect(DB_PATH) as conn:
        ligne = conn.execute("SELECT valeur FROM config WHERE cle = 'compteur_cmd'").fetchone()
        n = (int(ligne[0]) if ligne else 0) + 1
        conn.execute("INSERT OR REPLACE INTO config (cle, valeur) VALUES ('compteur_cmd', ?)", (str(n),))
    return n


# ---------------- Commandes signées ----------------
def envoyer_commande(cmd: str) -> bool:
    """Publie une commande SIGNÉE vers l'ESP32. Renvoie False si le broker est injoignable."""
    if not mqtt_client.is_connected():
        return False
    n = prochain_compteur()
    message_signe = f"{cmd}|{n}".encode()
    sig = hmac.new(HMAC_CLE, message_signe, hashlib.sha256).hexdigest()
    payload = json.dumps({"cmd": cmd, "n": n, "sig": sig})
    info = mqtt_client.publish(TOPIC_CMD, payload, qos=1)
    return info.rc == mqtt.MQTT_ERR_SUCCESS


# ---------------- Pages ----------------
@app.route("/")
def index():
    return render_template(
        "index.html",
        alarme=alarme_active(),
        essais_restants=MAX_ECHECS - nb_echecs(),
        journal=lire_journal(),
    )


@app.route("/api/etat")
def api_etat():
    return jsonify(
        etat=etat_porte["etat"],
        status=etat_porte["status"],
        alarme=alarme_active(),
        essais_restants=MAX_ECHECS - nb_echecs(),
    )


@app.route("/code", methods=["POST"])
def verifier_code():
    # 1. Alarme active : on refuse tout, sans même vérifier le code
    if alarme_active():
        journaliser("refuse_alarme")
        flash("Alarme active : saisie bloquee", "erreur")
        return redirect(url_for("index"))

    code_saisi = request.form.get("code", "")
    code_hash = lire_config("code_hash")

    # 2. Code correct
    if code_hash and check_password_hash(code_hash, code_saisi):
        ecrire_config("echecs", "0")
        journaliser("succes")
        if envoyer_commande("ouvrir"):
            flash("Code correct : ouverture de la porte", "succes")
        else:
            flash("Code correct, mais le broker MQTT est injoignable", "erreur")
        return redirect(url_for("index"))

    # 3. Code faux
    echecs = nb_echecs() + 1
    ecrire_config("echecs", str(echecs))
    journaliser("echec")

    if echecs >= MAX_ECHECS:
        ecrire_config("alarme", "1")
        journaliser("alarme")
        envoyer_commande("alarme")
        flash(f"{MAX_ECHECS} codes faux : ALARME declenchee", "erreur")
    else:
        flash(f"Code incorrect ({MAX_ECHECS - echecs} essai(s) restant(s))", "erreur")

    return redirect(url_for("index"))


@app.route("/reset", methods=["POST"])
def reinitialiser():
    ecrire_config("alarme", "0")
    ecrire_config("echecs", "0")
    journaliser("reset")
    envoyer_commande("reset")
    flash("Alarme reinitialisee", "succes")
    return redirect(url_for("index"))


if __name__ == "__main__":
    # use_reloader=False : sinon Flask lance le fichier deux fois -> deux clients MQTT
    # avec le même identifiant, qui se déconnectent l'un l'autre en boucle
    app.run(host="127.0.0.1", port=5000, debug=True, use_reloader=False)