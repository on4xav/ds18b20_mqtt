# ds18b20_mqtt

Lit les sondes de température DS18B20 (bus 1-Wire) d'un Raspberry Pi et publie
les mesures en MQTT sur TLS vers un broker distant.

Une version ESP32 (croquis Arduino, mêmes messages) est dans le dépôt
[on4xav/Esp32](https://github.com/on4xav/Esp32).

## Prérequis

- Raspberry Pi avec le 1-Wire activé (`dtoverlay=w1-gpio` dans `/boot/config.txt`)
- Python 3 et paho-mqtt 1.x ou 2.x : `pip install paho-mqtt`

## Configuration

```sh
cp mqtt_vps.ini.example ~/.mqtt_vps.ini
chmod 600 ~/.mqtt_vps.ini
```

Puis renseigner `host`, `user` et `password`. Les options `retain` et
`disponibilite` sont désactivées par défaut.

## Messages publiés

Topic `<prefixe>/<id-capteur>`, QoS 1 :

```json
{"capteur": "28-0123456789ab", "temp": 21.56, "ts": 1764316800, "version": 1.4}
```

`version` est la version installée (lue dans `ds18b20_mqtt_version.txt` au
démarrage), envoyée comme nombre. Le champ est omis si la version est
inconnue ou mal formée.

Avec `disponibilite = true`, le statut `online` / `offline` est publié sur
`<prefixe>/status` (retenu, avec LWT en cas de coupure).

## Lancement

```sh
python3 ds18b20_mqtt.py
```

Le script s'arrête proprement sur Ctrl+C ou `systemctl stop` (SIGTERM).

## Installation et mise à jour automatique

Le dépôt est cloné dans `/home/pi/ds18b20_mqtt` ; le script exécuté est la
copie `/home/pi/ds18b20_mqtt.py`, tenue à jour par `maj.sh`.

```sh
cd /home/pi
git clone https://github.com/on4xav/ds18b20_mqtt.git
sudo bash ds18b20_mqtt/installer.sh
```

L'installateur crée le timer systemd `ds18b20-maj.timer`, qui vérifie GitHub
5 minutes après le démarrage puis toutes les 6 heures. S'il y a un nouveau
commit, `maj.sh` :

1. récupère le dépôt (avance rapide uniquement) ;
2. vérifie la syntaxe du script ;
3. copie `ds18b20_mqtt.py` dans `/home/pi` (l'ancien est gardé en `.bak`) ;
4. redémarre le service systemd qui lance le script (détecté automatiquement,
   ou passé en argument : `sudo bash installer.sh nom_du_service`) ;
5. remet l'ancienne version en place si le service ne redémarre pas ;
6. écrit `/home/pi/ds18b20_mqtt_version.txt`.

Le service doit lancer `/home/pi/ds18b20_mqtt.py` (pas la copie du dépôt).

Commandes utiles :

```sh
cat ~/ds18b20_mqtt_version.txt          # version installée
sudo systemctl start ds18b20-maj        # vérifier tout de suite
journalctl -u ds18b20-maj -n 20         # journal des mises à jour
systemctl list-timers ds18b20-maj.timer # prochaine vérification
```

## Publier une nouvelle version

Modifier `VERSION` au format `X.Y` avec un seul chiffre après le point
(1.4, 1.5 … 1.9, puis 2.0), committer et pousser sur `main` : les Pi
l'installent à la vérification suivante.
