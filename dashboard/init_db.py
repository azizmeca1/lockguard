"""Crée la base SQLite de LockGuard et enregistre le code de la porte (haché)."""

import sqlite3
from getpass import getpass
from pathlib import Path

from werkzeug.security import generate_password_hash

DB_PATH = Path(__file__).parent / "lockguard.db"


def creer_tables(conn: sqlite3.Connection) -> None:
    conn.execute(
        """CREATE TABLE IF NOT EXISTS config (
               cle    TEXT PRIMARY KEY,
               valeur TEXT NOT NULL
           )"""
    )
    conn.execute(
        """CREATE TABLE IF NOT EXISTS journal (
               id        INTEGER PRIMARY KEY AUTOINCREMENT,
               horodatage TEXT NOT NULL DEFAULT (datetime('now', 'localtime')),
               resultat  TEXT NOT NULL,
               ip        TEXT
           )"""
    )


def demander_code() -> str:
    while True:
        code = getpass("Nouveau code de la porte (4 caracteres minimum) : ")
        if len(code) < 4:
            print("Trop court, recommence.")
            continue
        if getpass("Confirme le code : ") != code:
            print("Les deux saisies sont differentes, recommence.")
            continue
        return code


def main() -> None:
    code = demander_code()
    with sqlite3.connect(DB_PATH) as conn:
        creer_tables(conn)
        # INSERT OR REPLACE : relancer le script change le code sans dupliquer la ligne
        conn.execute(
            "INSERT OR REPLACE INTO config (cle, valeur) VALUES (?, ?)",
            ("code_hash", generate_password_hash(code)),
        )
        conn.execute("INSERT OR REPLACE INTO config (cle, valeur) VALUES ('echecs', '0')")
        conn.execute("INSERT OR REPLACE INTO config (cle, valeur) VALUES ('alarme', '0')")
    print(f"Base prete : {DB_PATH}")


if __name__ == "__main__":
    main()