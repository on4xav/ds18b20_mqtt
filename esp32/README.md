# ds18b20_mqtt pour ESP32

Même fonction que le script du Raspberry Pi : lit les DS18B20 et publie les
mesures en MQTT sur TLS, avec les mêmes messages. Le Wi-Fi et le MQTT se
configurent par un portail captif, et la carte se met à jour seule depuis GitHub.

## Câblage

| DS18B20 | ESP32 |
|---|---|
| GND | GND |
| VDD | 3V3 |
| DATA | GPIO4 (`BROCHE_1WIRE`) + résistance de 4,7 kΩ entre DATA et 3V3 |

Plusieurs sondes peuvent se partager le même fil DATA.

## Préparer l'IDE Arduino

1. Gestionnaire de cartes : **esp32 by Espressif**, version **3.x**.
2. Gestionnaire de bibliothèques : **WiFiManager** (tzapu), **OneWire**,
   **DallasTemperature**.
3. Outils → Partition Scheme : **Minimal SPIFFS (1.9MB APP with OTA)**.
   Le schéma par défaut laisse trop peu de place au programme pour la mise à jour OTA.

## Certificats

Comme l'ESP32 n'a pas de magasin de certificats, `certificats.h` contient les
certificats racines nécessaires (pour le broker et pour GitHub). Pour le
générer sur le Pi, ou sur toute machine Linux qui joint le broker :

```sh
cd ~/ds18b20_mqtt/esp32
bash generer_certificats.sh broker.example.com 8883
```

Le script écrit `ds18b20_mqtt/certificats.h`. Ce fichier ne contient que des
certificats publics et n'est pas suivi par git. Copiez-le à côté de
`ds18b20_mqtt.ino` sur la machine où vous compilez.

## Premier démarrage

1. Téléversez le croquis par USB.
2. L'ESP32 crée le réseau Wi-Fi **DS18B20-xxxxxx**, dont le mot de passe est
   `MDP_PORTAIL` dans le croquis (`ds18b20cfg` par défaut, à changer).
3. Connectez un téléphone à ce réseau : la page de configuration s'ouvre. Si
   ce n'est pas le cas, allez sur http://192.168.4.1.
4. « Configure WiFi » : choisissez votre réseau, puis remplissez les champs
   MQTT (hôte, port, utilisateur, mot de passe, client_id, préfixe, intervalle,
   retain, disponibilité) et enregistrez.

Le client_id est pré-rempli avec `esp32-` suivi de la fin de l'adresse MAC. Il
est donc unique sans rien changer. Les réglages sont gardés en flash et
résistent aux coupures de courant comme aux mises à jour.

**Pour changer un réglage plus tard**, maintenez le bouton **BOOT** 3 secondes
pendant que la carte tourne. Elle redémarre sur le portail, où « Setup »
modifie le MQTT sans retaper le Wi-Fi. « Exit » quitte le portail. Le portail
s'ouvre aussi tout seul si le Wi-Fi enregistré ne répond pas, puis la carte
redémarre et réessaie après 5 minutes.

## Messages publiés

Identiques au Pi :

```json
{"capteur":"28-0123456789ab","temp":21.56,"ts":1764316800,"version":1.0}
```

- Les sondes portent le même nom que sous Linux : une sonde déplacée du Pi
  vers l'ESP32 garde son identifiant.
- Envoi en QoS 1. Pendant une coupure du broker, les 100 dernières mesures
  sont gardées en mémoire et envoyées à la reconnexion. Une coupure de courant
  les perd.
- Avec `disponibilite`, `online` / `offline` est publié sur `<prefixe>/status`,
  retenu, avec LWT.
- La première mesure attend que l'heure soit réglée par NTP, nécessaire pour `ts`.

## Mise à jour automatique (OTA)

L'ESP32 lit `esp32/VERSION` sur GitHub 5 minutes après le démarrage, puis
toutes les 6 heures. Si le numéro est plus grand que le sien, il télécharge
`esp32/firmware/ds18b20_mqtt.bin` et redémarre dessus.

La nouvelle version doit se connecter au broker dans les 10 minutes. Sinon la
carte redémarre, et après 3 échecs elle revient à l'ancienne version, gardée
dans l'autre partition. La version refusée n'est plus retéléchargée : il faut
publier un numéro plus grand.

### Publier une nouvelle version

1. Dans `ds18b20_mqtt.ino`, changez `#define VERSION_FW "1.1"`.
2. Croquis → **Exporter les binaires compilés**.
3. Dans `ds18b20_mqtt/build/…/`, prenez **`ds18b20_mqtt.ino.bin`**, pas le
   `.merged.bin`, et copiez-le en `esp32/firmware/ds18b20_mqtt.bin`.
4. Mettez le même numéro dans `esp32/VERSION`.
5. Faites un commit et poussez sur `main`.

Si `VERSION` et le `.bin` ne correspondent pas, l'ESP32 le signale dans ses
logs et ne retélécharge pas le fichier en boucle.

Remarque : chaque push sur `main` fait aussi redémarrer le service des Pi
(leur `maj.sh` détecte un nouveau commit), sans conséquence.

## Logs

Moniteur série à 115200 bauds.
