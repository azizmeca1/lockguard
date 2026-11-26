"""Dashboard LockGuard : saisie du code de la porte."""

import os
import sqlite3
from pathlib import Path

from flask import Flask, flash, redirect, render_template, request, url_for
from werkzeug.security import check_password_hash

DB_PATH = Path(__file__).parent / "lockguard.db"

app = Flask(__name__)
# Clé qui signe les messages flash ; aléatoire à chaque démarrage si non définie
app.secret_key = os.environ.get("LOCKGUARD_SECRET_KEY", os.urandom(32))


def lire_config(cle: str) -> str | None:
    with sqlite3.connect(DB_PATH) as conn:
        ligne = conn.execute("SELECT valeur FROM config WHERE cle = ?", (cle,)).fetchone()
    return ligne[0] if ligne else None


@app.route("/")
def index():
    return render_template("index.html")


@app.route("/code", methods=["POST"])
def verifier_code():
    code_saisi = request.form.get("code", "")
    code_hash = lire_config("code_hash")

    if code_hash and check_password_hash(code_hash, code_saisi):
        flash("Code correct : ouverture de la porte", "succes")
    else:
        flash("Code incorrect", "erreur")

    # Post/Redirect/Get : on redirige pour éviter un renvoi du formulaire avec F5
    return redirect(url_for("index"))


if __name__ == "__main__":
    app.run(host="127.0.0.1", port=5000, debug=True)