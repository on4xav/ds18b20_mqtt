/*
  ds18b20_mqtt pour ESP32

  Lecture des DS18B20 (1-Wire) et publication MQTT/TLS vers le broker du VPS,
  avec les mêmes messages que la version Raspberry Pi.

  - Configuration (Wi-Fi + MQTT) par portail captif WiFiManager, gardée en flash.
  - Maintenir le bouton BOOT 3 s pour rouvrir le portail.
  - Mise à jour OTA depuis GitHub (esp32/VERSION + esp32/firmware/ds18b20_mqtt.bin),
    avec retour à l'ancienne version si la nouvelle ne se connecte pas au broker.

  Core Arduino-ESP32 3.x. Bibliothèques : WiFiManager (tzapu), OneWire,
  DallasTemperature. Schéma de partition : "Minimal SPIFFS (1.9MB APP with OTA)".
  certificats.h est généré par generer_certificats.sh (voir esp32/README.md).
*/

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include <Preferences.h>
#include <WiFiManager.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <time.h>
#include "esp_idf_version.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "mqtt_client.h"
#include "certificats.h"

#if ESP_IDF_VERSION_MAJOR < 5
#error "Ce croquis demande le core Arduino-ESP32 3.x (gestionnaire de cartes : esp32 by Espressif >= 3.0)"
#endif

// --- À modifier à chaque nouvelle version (même valeur que esp32/VERSION) ---
#define VERSION_FW "1.0"

// --- Matériel -----------------------------------------------------------------
const int BROCHE_1WIRE = 4;    // DATA des DS18B20, résistance 4,7 kΩ vers 3,3 V
const int BROCHE_BOUTON = 0;   // bouton BOOT de la plupart des cartes

// Mot de passe du point d'accès du portail (8 caractères minimum)
const char* MDP_PORTAIL = "ds18b20cfg";

// --- Mise à jour OTA ----------------------------------------------------------
const char* URL_VERSION = "https://raw.githubusercontent.com/on4xav/ds18b20_mqtt/main/esp32/VERSION";
const char* URL_FIRMWARE = "https://raw.githubusercontent.com/on4xav/ds18b20_mqtt/main/esp32/firmware/ds18b20_mqtt.bin";
const uint32_t PREMIERE_VERIF_MAJ_MS = 5UL * 60 * 1000;     // 5 min après le démarrage
const uint32_t INTERVALLE_MAJ_MS = 6UL * 3600 * 1000;       // puis toutes les 6 h
const uint32_t DELAI_VALIDATION_MS = 10UL * 60 * 1000;      // pour joindre le broker
const int DEMARRAGES_MAX = 3;                               // avant retour arrière

// --- Mesures ------------------------------------------------------------------
const int ESSAIS_MAX = 3;
const int PAUSE_ESSAI_MS = 200;
const int MAX_CAPTEURS = 16;
const int TAILLE_FILE = 100;   // mesures gardées pendant une coupure du broker

// ------------------------------------------------------------------------------

struct Config {
  String hote, utilisateur, motDePasse, clientId, prefixe;
  uint16_t port;
  uint32_t intervalle;
  bool retain, disponibilite;
} C;

String topicStatut;
String versionRefusee;
bool enEssai = false;          // première exécution après une mise à jour OTA
int versionNum = -1;           // 15 pour "1.5", -1 si illisible

OneWire bus(BROCHE_1WIRE);
DallasTemperature sondes(&bus);

esp_mqtt_client_handle_t mqtt = nullptr;
String uriMqtt;
volatile bool mqttConnecte = false;
volatile bool arretEnCours = false;
volatile int dernierIdAcquitte = -1;

struct Message {
  char topic[96];
  char contenu[128];
};
Message file_[TAILLE_FILE];
int debutFile = 0, nbFile = 0;

// Paramètres du portail (créés dans lancerWiFi)
WiFiManagerParameter *pHote, *pPort, *pUser, *pMdp, *pClient, *pPrefixe,
                     *pIntervalle, *pRetain, *pDispo;

// ==============================================================================
// Utilitaires
// ==============================================================================

String suffixeMac() {
  uint8_t m[6];
  esp_read_mac(m, ESP_MAC_WIFI_STA);
  char s[7];
  snprintf(s, sizeof s, "%02x%02x%02x", m[3], m[4], m[5]);
  return s;
}

// "1.5" -> 15, -1 si illisible. Le mineur va de 0 à 9 (après 1.9 vient 2.0).
int codeVersion(String v) {
  v.trim();
  int p = v.indexOf('.');
  if (p <= 0 || p != v.lastIndexOf('.') || p == (int)v.length() - 1) return -1;
  for (int i = 0; i < (int)v.length(); i++) {
    if (i != p && !isDigit(v[i])) return -1;
  }
  int majeur = v.substring(0, p).toInt();
  int mineur = v.substring(p + 1).toInt();
  if (mineur > 9) return -1;
  return majeur * 10 + mineur;
}

bool heureValide() {
  return time(nullptr) > 1700000000;
}

// ==============================================================================
// Configuration (flash)
// ==============================================================================

void chargerConfig() {
  Preferences p;
  p.begin("ds18b20", false);
  C.hote = p.getString("hote", "");
  C.port = p.getUShort("port", 8883);
  C.utilisateur = p.getString("user", "");
  C.motDePasse = p.getString("mdp", "");
  C.clientId = p.getString("client_id", "");
  C.prefixe = p.getString("prefixe", "esp32/ds18b20");
  C.intervalle = p.getULong("intervalle", 600);
  C.retain = p.getBool("retain", false);
  C.disponibilite = p.getBool("disponibilite", false);
  p.end();
  if (C.clientId.isEmpty()) C.clientId = "esp32-" + suffixeMac();
}

void sauverConfig() {
  Preferences p;
  p.begin("ds18b20", false);
  p.putString("hote", C.hote);
  p.putUShort("port", C.port);
  p.putString("user", C.utilisateur);
  p.putString("mdp", C.motDePasse);
  p.putString("client_id", C.clientId);
  p.putString("prefixe", C.prefixe);
  p.putULong("intervalle", C.intervalle);
  p.putBool("retain", C.retain);
  p.putBool("disponibilite", C.disponibilite);
  p.end();
}

bool configComplete() {
  return !C.hote.isEmpty() && !C.utilisateur.isEmpty() && !C.motDePasse.isEmpty();
}

void demanderPortail() {
  Preferences p;
  p.begin("ds18b20", false);
  p.putBool("portail", true);
  p.end();
}

bool lireEtEffacerDemandePortail() {
  Preferences p;
  p.begin("ds18b20", false);
  bool demande = p.getBool("portail", false);
  if (demande) p.remove("portail");
  p.end();
  return demande;
}

// ==============================================================================
// Wi-Fi et portail captif
// ==============================================================================

void sauverParametresPortail() {
  String s;
  s = pHote->getValue(); s.trim(); C.hote = s;
  s = pUser->getValue(); s.trim(); C.utilisateur = s;
  s = pPrefixe->getValue(); s.trim(); if (!s.isEmpty()) C.prefixe = s;
  s = pClient->getValue(); s.trim(); C.clientId = s.isEmpty() ? "esp32-" + suffixeMac() : s;
  if (strlen(pMdp->getValue()) > 0) C.motDePasse = pMdp->getValue();  // vide = inchangé
  long port = atol(pPort->getValue());
  if (port > 0 && port < 65536) C.port = port;
  long intervalle = atol(pIntervalle->getValue());
  if (intervalle > 0) C.intervalle = constrain(intervalle, 10L, 86400L);
  C.retain = strcmp(pRetain->getValue(), "1") == 0;
  C.disponibilite = strcmp(pDispo->getValue(), "1") == 0;
  sauverConfig();
  Serial.printf("Paramètres enregistrés (client_id %s)\n", C.clientId.c_str());
}

void lancerWiFi(bool forcerPortail) {
  WiFi.mode(WIFI_STA);
  WiFiManager wm;

  char port[6], intervalle[8];
  snprintf(port, sizeof port, "%u", C.port);
  snprintf(intervalle, sizeof intervalle, "%lu", (unsigned long)C.intervalle);

  // Libellés en entités HTML : la page du portail n'annonce pas toujours l'UTF-8
  pHote = new WiFiManagerParameter("hote", "H&ocirc;te du broker MQTT", C.hote.c_str(), 64);
  pPort = new WiFiManagerParameter("port", "Port", port, 5, "type='number' min='1' max='65535'");
  pUser = new WiFiManagerParameter("user", "Utilisateur", C.utilisateur.c_str(), 64);
  pMdp = new WiFiManagerParameter("mdp",
      C.motDePasse.isEmpty() ? "Mot de passe" : "Mot de passe (vide = inchang&eacute;)",
      "", 64, "type='password'");
  pClient = new WiFiManagerParameter("client_id", "Client ID (unique par appareil)", C.clientId.c_str(), 40);
  pPrefixe = new WiFiManagerParameter("prefixe", "Pr&eacute;fixe des topics", C.prefixe.c_str(), 64);
  pIntervalle = new WiFiManagerParameter("intervalle", "Intervalle entre deux mesures (s)",
      intervalle, 7, "type='number' min='10' max='86400'");
  pRetain = new WiFiManagerParameter("retain", "Retain (le broker garde la derni&egrave;re mesure)",
      "1", 2, C.retain ? "type='checkbox' checked" : "type='checkbox'", WFM_LABEL_AFTER);
  pDispo = new WiFiManagerParameter("disponibilite", "Disponibilit&eacute; (online/offline sur &lt;pr&eacute;fixe&gt;/status)",
      "1", 2, C.disponibilite ? "type='checkbox' checked" : "type='checkbox'", WFM_LABEL_AFTER);

  for (WiFiManagerParameter* prm : {pHote, pPort, pUser, pMdp, pClient, pPrefixe, pIntervalle, pRetain, pDispo}) {
    wm.addParameter(prm);
  }
  wm.setSaveParamsCallback(sauverParametresPortail);
  wm.setTitle("DS18B20 MQTT");
  wm.setConnectTimeout(30);
  wm.setConfigPortalTimeout(300);  // puis redémarrage et nouvel essai

  // Première configuration : Wi-Fi et MQTT dans un seul formulaire.
  // Ensuite : page « Setup » séparée, pour changer le MQTT sans retaper le Wi-Fi.
  if (configComplete()) {
    wm.setParamsPage(true);
    std::vector<const char*> menu = {"wifi", "param", "info", "exit"};
    wm.setMenu(menu);
  }

  String ap = "DS18B20-" + suffixeMac();
  bool ok;
  if (forcerPortail) {
    Serial.printf("Portail de configuration ouvert : réseau Wi-Fi %s\n", ap.c_str());
    ok = wm.startConfigPortal(ap.c_str(), MDP_PORTAIL);
  } else {
    ok = wm.autoConnect(ap.c_str(), MDP_PORTAIL);
  }

  if (!ok) {  // portail quitté ou expiré : on retente le réseau enregistré
    WiFi.mode(WIFI_STA);
    WiFi.begin();
    for (int i = 0; i < 60 && WiFi.status() != WL_CONNECTED; i++) delay(500);
  }
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Wi-Fi injoignable, redémarrage");
    delay(1000);
    ESP.restart();
  }
}

void surveillerBouton() {
  static uint32_t appuiDepuis = 0;
  if (digitalRead(BROCHE_BOUTON) != LOW) {
    appuiDepuis = 0;
    return;
  }
  if (!appuiDepuis) {
    appuiDepuis = millis() | 1;
  } else if (millis() - appuiDepuis > 3000) {
    Serial.println("Bouton BOOT : redémarrage sur le portail de configuration");
    demanderPortail();
    arreterMqtt();
    ESP.restart();
  }
}

// ==============================================================================
// MQTT
// ==============================================================================

void mqttEvenement(void*, esp_event_base_t, int32_t id, void* donnees) {
  esp_mqtt_event_handle_t ev = static_cast<esp_mqtt_event_handle_t>(donnees);
  switch (id) {
    case MQTT_EVENT_CONNECTED:
      mqttConnecte = true;
      Serial.println("MQTT connecté");
      if (C.disponibilite) {
        esp_mqtt_client_publish(ev->client, topicStatut.c_str(), "online", 0, 1, 1);
      }
      break;
    case MQTT_EVENT_DISCONNECTED:
      mqttConnecte = false;
      if (!arretEnCours) Serial.println("MQTT déconnecté, reconnexion automatique…");
      break;
    case MQTT_EVENT_PUBLISHED:
      dernierIdAcquitte = ev->msg_id;
      break;
    case MQTT_EVENT_ERROR:
      if (ev->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
        Serial.printf("MQTT refusé (code %d)\n", ev->error_handle->connect_return_code);
      } else if (ev->error_handle->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT) {
        Serial.printf("MQTT : erreur réseau ou TLS (0x%x)\n", ev->error_handle->esp_tls_last_esp_err);
      }
      break;
    default:
      break;
  }
}

void demarrerMqtt() {
  uriMqtt = "mqtts://" + C.hote + ":" + String(C.port);
  esp_mqtt_client_config_t cfg = {};
  cfg.broker.address.uri = uriMqtt.c_str();
  cfg.broker.verification.certificate = CERTIFICATS_CA;
  cfg.credentials.username = C.utilisateur.c_str();
  cfg.credentials.client_id = C.clientId.c_str();
  cfg.credentials.authentication.password = C.motDePasse.c_str();
  cfg.session.keepalive = 60;
  cfg.network.reconnect_timeout_ms = 10000;
  if (C.disponibilite) {
    cfg.session.last_will.topic = topicStatut.c_str();
    cfg.session.last_will.msg = "offline";
    cfg.session.last_will.qos = 1;
    cfg.session.last_will.retain = 1;
  }
  mqtt = esp_mqtt_client_init(&cfg);
  esp_mqtt_client_register_event(mqtt, (esp_mqtt_event_id_t)ESP_EVENT_ANY_ID, mqttEvenement, nullptr);
  esp_mqtt_client_start(mqtt);
}

void arreterMqtt() {
  if (!mqtt) return;
  arretEnCours = true;
  if (C.disponibilite && mqttConnecte) {
    // Un arrêt propre ne déclenche pas le LWT : on publie "offline" nous-mêmes.
    int id = esp_mqtt_client_publish(mqtt, topicStatut.c_str(), "offline", 0, 1, 1);
    for (int i = 0; i < 50 && id >= 0 && dernierIdAcquitte != id; i++) delay(100);
  }
  esp_mqtt_client_disconnect(mqtt);
  esp_mqtt_client_stop(mqtt);
}

void mettreEnFile(const char* topic, const char* contenu) {
  if (nbFile == TAILLE_FILE) {
    debutFile = (debutFile + 1) % TAILLE_FILE;
    nbFile--;
    Serial.println("File pleine : mesure la plus ancienne abandonnée");
  }
  Message& m = file_[(debutFile + nbFile) % TAILLE_FILE];
  strlcpy(m.topic, topic, sizeof m.topic);
  strlcpy(m.contenu, contenu, sizeof m.contenu);
  nbFile++;
}

void viderFile() {
  while (nbFile > 0 && mqttConnecte) {
    Message& m = file_[debutFile];
    if (esp_mqtt_client_publish(mqtt, m.topic, m.contenu, 0, 1, C.retain) < 0) break;
    debutFile = (debutFile + 1) % TAILLE_FILE;
    nbFile--;
  }
}

// ==============================================================================
// DS18B20
// ==============================================================================

// Même identifiant que sous Linux (/sys/bus/w1/devices/28-xxxxxxxxxxxx) :
// une sonde déplacée du Pi vers l'ESP32 garde son nom.
void identCapteur(const DeviceAddress a, char* ident, size_t taille) {
  snprintf(ident, taille, "%02x-%02x%02x%02x%02x%02x%02x",
           a[0], a[6], a[5], a[4], a[3], a[2], a[1]);
}

// Température en °C, ou NAN après ESSAIS_MAX échecs
float lireTemperature(const DeviceAddress a) {
  for (int essai = 0; essai < ESSAIS_MAX; essai++) {
    if (essai) delay(PAUSE_ESSAI_MS);
    sondes.requestTemperaturesByAddress(a);
    float t = sondes.getTempC(a);
    if (t == DEVICE_DISCONNECTED_C) continue;  // absente ou CRC invalide
    if (t == 85.0f) continue;                  // valeur de mise sous tension
    return t;
  }
  return NAN;
}

void publier(const char* ident, float temp) {
  char topic[96], contenu[128];
  snprintf(topic, sizeof topic, "%s/%s", C.prefixe.c_str(), ident);
  int n = snprintf(contenu, sizeof contenu, "{\"capteur\":\"%s\",\"temp\":%.2f,\"ts\":%lld",
                   ident, temp, (long long)time(nullptr));
  if (versionNum >= 0) {
    n += snprintf(contenu + n, sizeof contenu - n, ",\"version\":%.1f", versionNum / 10.0);
  }
  snprintf(contenu + n, sizeof contenu - n, "}");

  mettreEnFile(topic, contenu);
  viderFile();
  if (nbFile == 0) {
    Serial.printf("%s : %.2f °C publié\n", ident, temp);
  } else {
    Serial.printf("%s : %.2f °C mis en file (broker injoignable)\n", ident, temp);
  }
}

void cycleMesures() {
  sondes.begin();  // nouveau balayage du bus : sondes ajoutées ou retirées
  DeviceAddress adresses[MAX_CAPTEURS];
  char idents[MAX_CAPTEURS][20];
  int nb = 0;
  for (int i = 0; i < sondes.getDeviceCount() && nb < MAX_CAPTEURS; i++) {
    if (sondes.getAddress(adresses[nb], i) && adresses[nb][0] == 0x28) {
      identCapteur(adresses[nb], idents[nb], sizeof idents[nb]);
      nb++;
    }
  }
  if (nb == 0) {
    Serial.println("Aucun DS18B20 trouvé");
    return;
  }
  // Tri par identifiant, comme sur le Pi
  int ordre[MAX_CAPTEURS];
  for (int i = 0; i < nb; i++) ordre[i] = i;
  for (int i = 1; i < nb; i++) {
    for (int j = i; j > 0 && strcmp(idents[ordre[j - 1]], idents[ordre[j]]) > 0; j--) {
      int x = ordre[j]; ordre[j] = ordre[j - 1]; ordre[j - 1] = x;
    }
  }
  for (int k = 0; k < nb; k++) {
    int i = ordre[k];
    float t = lireTemperature(adresses[i]);
    if (isnan(t)) {
      Serial.printf("%s : erreur de lecture\n", idents[i]);
      continue;
    }
    publier(idents[i], t);
  }
}

// ==============================================================================
// Mise à jour OTA avec retour arrière
// ==============================================================================

// Au démarrage : si on tourne une version tout juste installée, on compte les
// démarrages. Au-delà de DEMARRAGES_MAX sans connexion au broker, on repart
// sur l'ancienne version (gardée dans l'autre partition) et on la mémorise
// comme refusée pour ne pas la retélécharger.
void verifierEssaiMaj() {
  Preferences p;
  p.begin("maj", false);
  if (p.getBool("essai", false)) {
    int n = p.getInt("demarrages", 0) + 1;
    p.putInt("demarrages", n);
    if (n > DEMARRAGES_MAX) {
      Serial.printf("[maj] ERREUR : la version %s ne se connecte pas au broker\n", VERSION_FW);
      p.putString("refusee", p.getString("attendue", VERSION_FW));
      p.putBool("essai", false);
      const esp_partition_t* ancienne = esp_ota_get_next_update_partition(nullptr);
      if (ancienne && esp_ota_set_boot_partition(ancienne) == ESP_OK) {
        Serial.println("[maj] Ancienne version remise en place, redémarrage");
        p.end();
        delay(500);
        ESP.restart();
      }
      Serial.println("[maj] ERREUR : retour à l'ancienne version impossible");
    } else {
      enEssai = true;
      Serial.printf("[maj] Nouvelle version, essai %d/%d\n", n, DEMARRAGES_MAX);
    }
  }
  versionRefusee = p.getString("refusee", "");
  p.end();
}

void validerVersion() {
  Preferences p;
  p.begin("maj", false);
  String attendue = p.getString("attendue", "");
  p.putBool("essai", false);
  if (!attendue.isEmpty() && attendue != VERSION_FW) {
    // Le .bin publié n'est pas celui annoncé dans esp32/VERSION : on ne le
    // retélécharge pas en boucle.
    p.putString("refusee", attendue);
    Serial.printf("[maj] ATTENTION : esp32/VERSION annonce %s mais le firmware publié est en %s\n",
                  attendue.c_str(), VERSION_FW);
  } else {
    Serial.printf("[maj] Version %s validée\n", VERSION_FW);
  }
  p.end();
  enEssai = false;
}

bool lireVersionDistante(String& version) {
  WiFiClientSecure client;
  client.setCACert(CERTIFICATS_CA);
  HTTPClient http;
  http.setTimeout(15000);
  if (!http.begin(client, URL_VERSION)) return false;
  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    Serial.printf("[maj] Lecture de VERSION impossible (%s)\n",
                  code < 0 ? http.errorToString(code).c_str() : String(code).c_str());
    http.end();
    return false;
  }
  version = http.getString();
  version.trim();
  http.end();
  return true;
}

void verifierMiseAJour() {
  String distante;
  if (!lireVersionDistante(distante)) return;
  int code = codeVersion(distante);
  if (code < 0) {
    Serial.printf("[maj] Version distante illisible : '%s'\n", distante.c_str());
    return;
  }
  if (code <= versionNum) {
    Serial.printf("[maj] Déjà à jour (version %s)\n", VERSION_FW);
    return;
  }
  if (distante == versionRefusee) {
    Serial.printf("[maj] Version %s ignorée : elle a déjà échoué\n", distante.c_str());
    return;
  }

  Serial.printf("[maj] Mise à jour : %s -> %s\n", VERSION_FW, distante.c_str());
  WiFiClientSecure client;
  client.setCACert(CERTIFICATS_CA);
  httpUpdate.rebootOnUpdate(false);
  t_httpUpdate_return r = httpUpdate.update(client, URL_FIRMWARE);
  if (r != HTTP_UPDATE_OK) {
    Serial.printf("[maj] ERREUR : %s\n", httpUpdate.getLastErrorString().c_str());
    return;
  }

  Preferences p;
  p.begin("maj", false);
  p.putBool("essai", true);
  p.putInt("demarrages", 0);
  p.putString("attendue", distante);
  p.end();
  Serial.println("[maj] Nouvelle version écrite, redémarrage");
  arreterMqtt();
  delay(500);
  ESP.restart();
}

// ==============================================================================

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.printf("\nds18b20_mqtt ESP32 version %s\n", VERSION_FW);
  versionNum = codeVersion(VERSION_FW);
  pinMode(BROCHE_BOUTON, INPUT_PULLUP);

  verifierEssaiMaj();
  chargerConfig();
  bool portail = lireEtEffacerDemandePortail();
  lancerWiFi(portail || !configComplete());
  if (!configComplete()) {
    Serial.println("Configuration MQTT incomplète : retour au portail");
    demanderPortail();
    delay(1000);
    ESP.restart();
  }

  topicStatut = C.prefixe + "/status";
  Serial.printf("Wi-Fi connecté (%s), client_id %s\n",
                WiFi.localIP().toString().c_str(), C.clientId.c_str());
  configTime(0, 0, "pool.ntp.org", "time.google.com");
  demarrerMqtt();
}

void loop() {
  static bool premiereMesure = true;
  static uint32_t derniereMesure = 0;
  static uint32_t derniereVerifMaj = 0;
  static bool premiereVerifFaite = false;
  static uint32_t dernierMessageNtp = 0;
  uint32_t maintenant = millis();

  surveillerBouton();

  // Mesures (il faut l'heure pour le champ ts)
  if (premiereMesure || maintenant - derniereMesure >= C.intervalle * 1000UL) {
    if (heureValide()) {
      premiereMesure = false;
      derniereMesure = maintenant;
      cycleMesures();
    } else if (maintenant - dernierMessageNtp >= 30000) {
      dernierMessageNtp = maintenant;
      Serial.println("En attente de l'heure (NTP)…");
    }
  }

  viderFile();

  // Validation d'une version tout juste installée
  if (enEssai) {
    if (mqttConnecte) {
      validerVersion();
    } else if (maintenant > DELAI_VALIDATION_MS) {
      Serial.println("[maj] Pas de connexion au broker avec la nouvelle version, redémarrage");
      ESP.restart();
    }
  }

  // Recherche de mise à jour (pas pendant l'essai d'une nouvelle version)
  uint32_t delaiMaj = premiereVerifFaite ? INTERVALLE_MAJ_MS : PREMIERE_VERIF_MAJ_MS;
  if (!enEssai && maintenant - derniereVerifMaj >= delaiMaj) {
    derniereVerifMaj = maintenant;
    premiereVerifFaite = true;
    if (WiFi.status() == WL_CONNECTED) verifierMiseAJour();
  }

  delay(50);
}
