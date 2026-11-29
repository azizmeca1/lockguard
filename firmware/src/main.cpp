#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <ESP32Servo.h>
#include <Preferences.h>
#include <esp_arduino_version.h>
#include "mbedtls/md.h"
#include "secrets.h"

// --- Broches ---
constexpr uint8_t PIN_SERVO  = 18;
constexpr uint8_t PIN_LED    = 26;
constexpr uint8_t PIN_BUZZER = 25;

// --- Topics MQTT ---
constexpr const char* TOPIC_CMD      = "lockguard/porte/cmd";
constexpr const char* TOPIC_ETAT     = "lockguard/porte/etat";
constexpr const char* TOPIC_STATUS   = "lockguard/porte/status";
constexpr const char* TOPIC_ALERTE   = "lockguard/porte/alerte";
constexpr const char* TOPIC_MODE     = "lockguard/porte/mode";
constexpr const char* MQTT_CLIENT_ID = "lockguard-esp32";

// --- Servo à rotation continue ---
int servoStopUs = 1500;                              // ← TA valeur calibrée
constexpr int SERVO_VITESSE_US = 300;

// --- Durées (ms) ---
constexpr unsigned long DUREE_ROTATION_MS  = 500;
constexpr unsigned long DUREE_OUVERTE_MS   = 5000;
constexpr unsigned long PERIODE_ALARME_MS  = 250;
constexpr unsigned long INTERVALLE_RECO_MS = 5000;

// --- Objets globaux ---
Servo serrure;
WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);
Preferences prefs;                        // mémoire flash qui survit aux redémarrages

// --- Sécurité ---
bool modeSecurise = true;                 // au démarrage : TOUJOURS sécurisé
uint32_t dernierCompteur = 0;             // dernier numéro de commande accepté

// --- Machine à états ---
enum class Etat { VERROUILLEE, OUVERTURE, OUVERTE, FERMETURE, ALARME };
Etat etat = Etat::VERROUILLEE;
unsigned long debutEtat = 0;
unsigned long dernierBasculement = 0;
bool phaseAlarme = false;
unsigned long derniereTentativeMqtt = 0;

// ================= Buzzer (canal PWM dédié) =================
constexpr uint8_t BUZZER_CANAL = 6;

void buzzerInit() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttachChannel(PIN_BUZZER, 2000, 8, BUZZER_CANAL);
#else
  ledcSetup(BUZZER_CANAL, 2000, 8);
  ledcAttachPin(PIN_BUZZER, BUZZER_CANAL);
#endif
}

void buzzerSon(uint32_t frequence) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWriteTone(PIN_BUZZER, frequence);
#else
  ledcWriteTone(BUZZER_CANAL, frequence);
#endif
}

// ================= Servo =================
void servoArret()  { serrure.writeMicroseconds(servoStopUs); }
void servoOuvrir() { serrure.writeMicroseconds(servoStopUs + SERVO_VITESSE_US); }
void servoFermer() { serrure.writeMicroseconds(servoStopUs - SERVO_VITESSE_US); }

// ================= Machine à états =================
const char* nomEtat(Etat e) {
  switch (e) {
    case Etat::VERROUILLEE: return "verrouillee";
    case Etat::OUVERTURE:   return "ouverture";
    case Etat::OUVERTE:     return "ouverte";
    case Etat::FERMETURE:   return "fermeture";
    case Etat::ALARME:      return "alarme";
  }
  return "inconnu";
}

void changerEtat(Etat nouvelEtat) {
  etat = nouvelEtat;
  debutEtat = millis();

  switch (etat) {
    case Etat::VERROUILLEE:
      servoArret();
      digitalWrite(PIN_LED, LOW);
      buzzerSon(0);
      break;
    case Etat::OUVERTURE: servoOuvrir(); break;
    case Etat::OUVERTE:   servoArret();  break;
    case Etat::FERMETURE: servoFermer(); break;
    case Etat::ALARME:
      servoArret();
      dernierBasculement = 0;
      break;
  }

  Serial.printf("[ETAT] -> %s\n", nomEtat(etat));
  if (mqtt.connected()) mqtt.publish(TOPIC_ETAT, nomEtat(etat), true);
}

void mettreAJourEtat() {
  unsigned long ecoule = millis() - debutEtat;
  switch (etat) {
    case Etat::OUVERTURE:
      if (ecoule >= DUREE_ROTATION_MS) changerEtat(Etat::OUVERTE);
      break;
    case Etat::OUVERTE:
      if (ecoule >= DUREE_OUVERTE_MS) changerEtat(Etat::FERMETURE);
      break;
    case Etat::FERMETURE:
      if (ecoule >= DUREE_ROTATION_MS) changerEtat(Etat::VERROUILLEE);
      break;
    case Etat::ALARME:
      if (millis() - dernierBasculement >= PERIODE_ALARME_MS) {
        dernierBasculement = millis();
        phaseAlarme = !phaseAlarme;
        digitalWrite(PIN_LED, phaseAlarme ? HIGH : LOW);
        buzzerSon(phaseAlarme ? 2000 : 1000);
      }
      break;
    case Etat::VERROUILLEE:
      break;
  }
}

void traiterCommande(const char* cmd) {
  Serial.printf("[CMD] \"%s\" (etat actuel : %s)\n", cmd, nomEtat(etat));
  if (strcmp(cmd, "ouvrir") == 0) {
    if (etat == Etat::VERROUILLEE) changerEtat(Etat::OUVERTURE);
    else Serial.println("[CMD] ignoree : porte non verrouillee ou alarme active");
  } else if (strcmp(cmd, "alarme") == 0) {
    if (etat == Etat::VERROUILLEE) changerEtat(Etat::ALARME);
    else Serial.println("[CMD] ignoree : alarme possible seulement porte verrouillee");
  } else if (strcmp(cmd, "reset") == 0) {
    if (etat == Etat::ALARME) changerEtat(Etat::VERROUILLEE);
    else Serial.println("[CMD] ignoree : aucune alarme en cours");
  } else {
    Serial.println("[CMD] commande inconnue");
  }
}

// ================= Sécurité : HMAC + compteur =================
// Calcule HMAC-SHA256(clé, message) et l'écrit en hexadécimal (64 caractères)
void hmacHex(const char* message, char sortieHex[65]) {
  uint8_t mac[32];
  mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
                  (const uint8_t*)HMAC_CLE, strlen(HMAC_CLE),
                  (const uint8_t*)message, strlen(message), mac);
  for (int i = 0; i < 32; i++) {
    sprintf(sortieHex + 2 * i, "%02x", mac[i]);
  }
  sortieHex[64] = '\0';
}

// Comparaison en temps constant : ne s'arrête pas au premier caractère différent
bool egaliteConstante(const char* a, const char* b) {
  size_t la = strlen(a);
  if (la != strlen(b)) return false;
  uint8_t diff = 0;
  for (size_t i = 0; i < la; i++) diff |= a[i] ^ b[i];
  return diff == 0;
}

void memoriserCompteur(uint32_t n) {
  dernierCompteur = n;
  prefs.putUInt("compteur", n);           // sauvegardé en flash
}

void rejeter(const char* raison, uint32_t n) {
  char alerte[96];
  snprintf(alerte, sizeof(alerte), "REJET : %s (n=%lu, dernier=%lu)",
           raison, (unsigned long)n, (unsigned long)dernierCompteur);
  Serial.printf("[SECU] %s\n", alerte);
  if (mqtt.connected()) mqtt.publish(TOPIC_ALERTE, alerte);
}

void publierMode() {
  const char* mode = modeSecurise ? "securise" : "non_securise";
  Serial.printf("[SECU] Mode : %s\n", mode);
  if (mqtt.connected()) mqtt.publish(TOPIC_MODE, mode, true);
}

// ================= Wi-Fi =================
void wifiConnecter() {
  Serial.printf("\n[WIFI] Connexion a \"%s\"", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_MDP);

  unsigned long debut = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - debut < 15000) {
    delay(500);
    Serial.print(".");
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("\n[WIFI] Connecte, IP de l'ESP32 : %s\n", WiFi.localIP().toString().c_str());
  } else {
    Serial.println("\n[WIFI] ECHEC (verifier SSID, mot de passe, reseau 2,4 GHz)");
  }
}

// ================= MQTT =================
void mqttMessageRecu(char* topic, byte* payload, unsigned int longueur) {
  JsonDocument doc;
  DeserializationError erreur = deserializeJson(doc, payload, longueur);
  if (erreur) {
    Serial.printf("[MQTT] JSON invalide : %s\n", erreur.c_str());
    return;
  }

  const char* cmd = doc["cmd"] | "";
  bool aSignature = doc["n"].is<uint32_t>() && doc["sig"].is<const char*>();
  uint32_t n      = doc["n"] | 0;
  const char* sig = doc["sig"] | "";

  // 1. Recalculer la signature attendue pour "cmd|n"
  bool signatureOk = false;
  if (aSignature) {
    char message[64];
    snprintf(message, sizeof(message), "%s|%lu", cmd, (unsigned long)n);
    char attendue[65];
    hmacHex(message, attendue);
    signatureOk = egaliteConstante(sig, attendue);
  }
  bool neuf = n > dernierCompteur;

  // Un message authentique et neuf fait toujours avancer le compteur
  if (signatureOk && neuf) memoriserCompteur(n);

  // 2. Mode NON sécurisé : on obéit à tout (démo de la faille)
  if (!modeSecurise) {
    Serial.println("[SECU] Mode NON securise : commande executee SANS verification");
    traiterCommande(cmd);
    return;
  }

  // 3. Mode sécurisé : trois contrôles
  if (!aSignature)  { rejeter("signature absente", n);  return; }
  if (!signatureOk) { rejeter("signature invalide", n); return; }
  if (!neuf)        { rejeter("rejeu detecte", n);      return; }

  Serial.printf("[SECU] Commande authentique et neuve (n=%lu)\n", (unsigned long)n);
  traiterCommande(cmd);
}

void mqttConnecter() {
  Serial.printf("[MQTT] Connexion au broker %s:%d ... ", MQTT_HOTE, MQTT_PORT);
  bool ok = mqtt.connect(MQTT_CLIENT_ID, MQTT_USER, MQTT_MDP,
                         TOPIC_STATUS, 1, true, "offline");
  if (ok) {
    Serial.println("OK");
    mqtt.publish(TOPIC_STATUS, "online", true);
    mqtt.publish(TOPIC_ETAT, nomEtat(etat), true);
    publierMode();
    mqtt.subscribe(TOPIC_CMD);
    Serial.printf("[MQTT] Abonne a %s\n", TOPIC_CMD);
  } else {
    Serial.printf("ECHEC (code %d), nouvel essai dans 5 s\n", mqtt.state());
  }
}

void mqttBoucle() {
  if (WiFi.status() != WL_CONNECTED) return;
  if (!mqtt.connected()) {
    if (millis() - derniereTentativeMqtt >= INTERVALLE_RECO_MS) {
      derniereTentativeMqtt = millis();
      mqttConnecter();
    }
    return;
  }
  mqtt.loop();
}

// ================= Clavier (accès physique USB) =================
void afficherAide() {
  Serial.println("\n===== LOCKGUARD : commandes clavier =====");
  Serial.println("  o : ouvrir    a : alarme    r : reset");
  Serial.println("  m : basculer mode SECURISE / NON securise");
  Serial.println("  z : remettre le compteur anti-rejeu a 0");
  Serial.println("  + / - : calibrer le point d'arret du servo");
  Serial.println("  h : afficher cette aide");
  Serial.println("=========================================");
}

void lireClavier() {
  if (Serial.available() == 0) return;
  char c = Serial.read();
  switch (c) {
    case 'o': traiterCommande("ouvrir"); break;
    case 'a': traiterCommande("alarme"); break;
    case 'r': traiterCommande("reset");  break;
    case 'm': modeSecurise = !modeSecurise; publierMode(); break;
    case 'z': memoriserCompteur(0); Serial.println("[SECU] Compteur remis a 0"); break;
    case '+': servoStopUs += 10; servoArret(); Serial.printf("[CALIBRATION] arret = %d us\n", servoStopUs); break;
    case '-': servoStopUs -= 10; servoArret(); Serial.printf("[CALIBRATION] arret = %d us\n", servoStopUs); break;
    case 'h': afficherAide(); break;
    default: break;
  }
}

// ================= Programme principal =================
void setup() {
  Serial.begin(115200);
  pinMode(PIN_LED, OUTPUT);

  serrure.setPeriodHertz(50);
  serrure.attach(PIN_SERVO, 500, 2400);
  buzzerInit();
  changerEtat(Etat::VERROUILLEE);

  prefs.begin("lockguard", false);
  dernierCompteur = prefs.getUInt("compteur", 0);

  delay(500);
  Serial.printf("\n[SECU] Dernier compteur accepte : %lu\n", (unsigned long)dernierCompteur);

  wifiConnecter();
  mqtt.setServer(MQTT_HOTE, MQTT_PORT);
  mqtt.setCallback(mqttMessageRecu);
  afficherAide();
}

void loop() {
  mqttBoucle();
  lireClavier();
  mettreAJourEtat();
}