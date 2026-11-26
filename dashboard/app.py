"""Dashboard LockGuard : saisie du code, règle des 3 essais et commandes MQTT."""

import json
import os
import sqlite3
from pathlib import Path

import paho.mqtt.client as mqtt
from flask import Flask, flash, redirect, render_template, request, url_for
from werkzeug.security import check_password_hash

DB_PATH = Path(__file__).parent / "lockguard.db"
MAX_ECHECS = 3

# --- MQTT ---
MQTT_HOTE = "localhost"
MQTT_PORT = 1883
TOPIC_CMD = "lockguard/porte/cmd"

app = Flask(__name__)
app.secret_key = os.environ.get("LOCKGUARD_SECRET_KEY", os.urandom(32))

mqtt_client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="lockguard-dashboard")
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


def nb_echecs() -> int:
    return int(lire_config("echecs") or 0)


def alarme_active() -> bool:
    return lire_config("alarme") == "1"


# ---------------- MQTT ----------------
def envoyer_commande(cmd: str) -> bool:
    """Publie {"cmd": cmd} vers l'ESP32. Renvoie False si le broker est injoignable."""
    if not mqtt_client.is_connected():
        return False
    info = mqtt_client.publish(TOPIC_CMD, json.dumps({"cmd": cmd}), qos=1)
    return info.rc == mqtt.MQTT_ERR_SUCCESS


# ---------------- Pages ----------------
@app.route("/")
def index():
    return render_template(
        "index.html",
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
    app.run(host="127.0.0.1", port=5000, debug=True, use_reloader=False)