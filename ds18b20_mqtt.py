#!/usr/bin/env python3
"""
Lecture des DS18B20 (1-Wire) et publication MQTT/TLS vers le broker du VPS.
Configuration : ~/.mqtt_vps.ini
"""

import configparser
import glob
import json
import os
import signal
import ssl
import sys
import threading
import time

import paho.mqtt.client as mqtt

BASE_DIR = "/sys/bus/w1/devices/"
ESSAIS_MAX = 3
PAUSE_ESSAI_S = 0.2
FICHIER_CONF = os.path.expanduser("~/.mqtt_vps.ini")
# Écrit par maj.sh à côté du script installé
FICHIER_VERSION = os.path.join(os.path.dirname(os.path.abspath(__file__)), "ds18b20_mqtt_version.txt")


def version_installee():
    try:
        with open(FICHIER_VERSION, "r") as f:
            for ligne in f:
                cle, _, valeur = ligne.partition(":")
                if cle.strip() == "version":
                    return valeur.strip()
    except OSError:
        pass
    return "inconnue"


def version_numerique(version):
    """'1.4' -> 1.4, None si illisible.

    Le mineur va de 0 à 9 (après 1.9 vient 2.0) : sinon 1.10 donnerait
    le même nombre que 1.1.
    """
    try:
        majeur, mineur = (int(p) for p in version.split("."))
    except ValueError:
        return None
    if majeur < 0 or not 0 <= mineur <= 9:
        return None
    return round(majeur + mineur / 10, 1)


def charger_config():
    conf = configparser.ConfigParser()
    if not conf.read(FICHIER_CONF):
        sys.exit(f"Fichier de configuration introuvable : {FICHIER_CONF}")
    if "mqtt" not in conf:
        sys.exit(f"Section [mqtt] absente de {FICHIER_CONF}")
    section = conf["mqtt"]
    manquants = [k for k in ("host", "user", "password") if not section.get(k)]
    if manquants:
        sys.exit(f"Clé(s) manquante(s) dans [mqtt] : {', '.join(manquants)}")
    return section


C = charger_config()
HOTE = C.get("host")
PORT = C.getint("port", 8883)
INTERVALLE_S = C.getint("intervalle", 600)
PREFIXE = C.get("prefixe", "pizero/ds18b20")
CLIENT_ID = C.get("client_id", "pi-zero")
# Options désactivées par défaut : le comportement vis-à-vis du broker reste
# identique tant qu'elles ne sont pas activées dans le fichier .ini.
RETAIN = C.getboolean("retain", False)
DISPONIBILITE = C.getboolean("disponibilite", False)
TOPIC_STATUT = f"{PREFIXE}/status"
VERSION = version_installee()
# Envoyée en nombre car la colonne `valeur` de la base MariaDB est un double
VERSION_NUM = version_numerique(VERSION)

arret = threading.Event()


def lister_capteurs():
    return sorted(glob.glob(BASE_DIR + "28-*"))


def lire_temperature(chemin_capteur):
    """Renvoie la température en °C, ou None après ESSAIS_MAX échecs."""
    fichier = chemin_capteur + "/w1_slave"
    for essai in range(ESSAIS_MAX):
        if essai:
            time.sleep(PAUSE_ESSAI_S)
        try:
            with open(fichier, "r") as f:
                lignes = f.readlines()
        except OSError:
            continue  # capteur momentanément absent du bus
        if len(lignes) < 2 or not lignes[0].strip().endswith("YES"):
            continue  # CRC invalide
        pos = lignes[1].find("t=")
        if pos == -1:
            continue
        try:
            milli_degres = int(lignes[1][pos + 2:])
        except ValueError:
            continue  # ligne corrompue
        if milli_degres == 85000:
            continue  # valeur de mise sous tension, pas une mesure
        return milli_degres / 1000.0
    return None


def sur_connexion(client, userdata, flags, rc, properties=None):
    if rc == 0:
        print("MQTT connecté", flush=True)
        if DISPONIBILITE:
            client.publish(TOPIC_STATUT, "online", qos=1, retain=True)
    else:
        print(f"MQTT refusé (code {rc})", flush=True)


def sur_deconnexion(client, userdata, *args):
    if not arret.is_set():
        print("MQTT déconnecté, reconnexion automatique…", flush=True)


def creer_client():
    try:  # paho-mqtt 2.x
        client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=CLIENT_ID)
    except AttributeError:  # paho-mqtt 1.x
        client = mqtt.Client(client_id=CLIENT_ID)
    client.username_pw_set(C["user"], C["password"])
    client.tls_set(cert_reqs=ssl.CERT_REQUIRED)
    client.reconnect_delay_set(min_delay=5, max_delay=120)
    if DISPONIBILITE:
        client.will_set(TOPIC_STATUT, "offline", qos=1, retain=True)
    client.on_connect = sur_connexion
    client.on_disconnect = sur_deconnexion
    client.connect_async(HOTE, PORT, keepalive=60)
    client.loop_start()
    return client


def publier(client, ident, temp):
    message = {"capteur": ident, "temp": round(temp, 2), "ts": int(time.time())}
    if VERSION_NUM is not None:
        message["version"] = VERSION_NUM
    info = client.publish(f"{PREFIXE}/{ident}", json.dumps(message), qos=1, retain=RETAIN)
    if info.rc == mqtt.MQTT_ERR_SUCCESS:
        print(f"{ident} : {temp:.2f} °C publié", flush=True)
    elif info.rc == mqtt.MQTT_ERR_NO_CONN:
        print(f"{ident} : {temp:.2f} °C mis en file (broker injoignable)", flush=True)
    else:
        print(f"{ident} : échec de publication ({mqtt.error_string(info.rc)})", flush=True)


def demander_arret(signum, frame):
    arret.set()


def arreter_client(client):
    if DISPONIBILITE and client.is_connected():
        # Un arrêt propre ne déclenche pas le LWT : on publie "offline" nous-mêmes.
        client.publish(TOPIC_STATUT, "offline", qos=1, retain=True).wait_for_publish(5)
    client.disconnect()
    client.loop_stop()


def main():
    signal.signal(signal.SIGTERM, demander_arret)  # systemctl stop
    signal.signal(signal.SIGINT, demander_arret)   # Ctrl+C
    print(f"ds18b20_mqtt version {VERSION}", flush=True)
    client = creer_client()
    try:
        while not arret.is_set():
            capteurs = lister_capteurs()
            if not capteurs:
                print("Aucun DS18B20 trouvé", flush=True)
            for c in capteurs:
                if arret.is_set():
                    break
                ident = os.path.basename(c)
                temp = lire_temperature(c)
                if temp is None:
                    print(f"{ident} : erreur de lecture", flush=True)
                    continue
                publier(client, ident, temp)
            arret.wait(INTERVALLE_S)
    finally:
        print("Arrêt.", flush=True)
        arreter_client(client)


if __name__ == "__main__":
    main()
