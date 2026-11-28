# ds18b20_mqtt

Lit les sondes de température DS18B20 (bus 1-Wire) d'un Raspberry Pi et publie
les mesures en MQTT sur TLS vers un broker distant.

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
{"capteur": "28-0123456789ab", "temp": 21.56, "ts": 1764316800}
```

Avec `disponibilite = true`, le statut `online` / `offline` est publié sur
`<prefixe>/status` (retenu, avec LWT en cas de coupure).

## Lancement

```sh
python3 ds18b20_mqtt.py
```

Le script s'arrête proprement sur Ctrl+C ou `systemctl stop` (SIGTERM).
