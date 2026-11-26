#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <ESP32Servo.h>
#include <esp_arduino_version.h>
#include "secrets.h"

// --- Broches ---
constexpr uint8_t PIN_SERVO  = 18;
constexpr uint8_t PIN_LED    = 26;
constexpr uint8_t PIN_BUZZER = 25;

// --- Topics MQTT ---
constexpr const char* TOPIC_CMD      = "lockguard/porte/cmd";
constexpr const char* TOPIC_ETAT     = "lockguard/porte/etat";
constexpr const char* TOPIC_STATUS   = "lockguard/porte/status";
constexpr const char* MQTT_CLIENT_ID = "lockguard-esp32";

// --- Servo à rotation continue ---
int servoStopUs = 1497;                              // point d'arrêt calibré
constexpr int SERVO_VITESSE_US = 300;

// --- Durées (ms) ---
constexpr unsigned long DUREE_ROTATION_MS  = 500;    // temps de rotation pour ouvrir / fermer
constexpr unsigned long DUREE_OUVERTE_MS   = 5000;   // la porte reste ouverte 5 s
constexpr unsigned long PERIODE_ALARME_MS  = 250;    // rythme du clignotement et de la sirène
constexpr unsigned long INTERVALLE_RECO_MS = 5000;   // nouvel essai MQTT toutes les 5 s

// --- Objets globaux ---
Servo serrure;
WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);

// --- Machine à états ---
enum class Etat { VERROUILLEE, OUVERTURE, OUVERTE, FERMETURE, ALARME };
Etat etat = Etat::VERROUILLEE;
unsigned long debutEtat = 0;              // moment où on est entré dans l'état actuel
unsigned long dernierBasculement = 0;     // pour faire clignoter l'alarme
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
void servoArret()     { serrure.writeMicroseconds(servoStopUs); }
void servoOuvrir()    { serrure.writeMicroseconds(servoStopUs + SERVO_VITESSE_US); }
void servoFermer()    { serrure.writeMicroseconds(servoStopUs - SERVO_VITESSE_US); }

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

// Change d'état, exécute l'action d'entrée et publie le nouvel état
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
      dernierBasculement = 0;            // démarre le clignotement tout de suite
      break;
  }

  Serial.printf("[ETAT] -> %s\n", nomEtat(etat));
  if (mqtt.connected()) {
    mqtt.publish(TOPIC_ETAT, nomEtat(etat), true);
  }
}

// Appelée à chaque tour de loop() : fait avancer l'état sans jamais bloquer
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
        buzzerSon(phaseAlarme ? 2000 : 1000);   // sirène deux tons
      }
      break;
    case Etat::VERROUILLEE:
      break;                                    // rien à faire, on attend une commande
  }
}

// Point d'entrée UNIQUE des commandes, qu'elles viennent de MQTT ou du clavier
void traiterCommande(const char* cmd) {
  Serial.printf("[CMD] \"%s\" recue (etat actuel : %s)\n", cmd, nomEtat(etat));

  if (strcmp(cmd, "ouvrir") == 0) {
    if (etat == Etat::VERROUILLEE) changerEtat(Etat::OUVERTURE);
    else Serial.println("[CMD] ignoree : la porte n'est pas verrouillee ou l'alarme est active");
  }
  else if (strcmp(cmd, "alarme") == 0) {
    if (etat == Etat::VERROUILLEE) changerEtat(Etat::ALARME);
    else Serial.println("[CMD] ignoree : alarme possible seulement porte verrouillee");
  }
  else if (strcmp(cmd, "reset") == 0) {
    if (etat == Etat::ALARME) changerEtat(Etat::VERROUILLEE);
    else Serial.println("[CMD] ignoree : aucune alarme en cours");
  }
  else {
    Serial.println("[CMD] commande inconnue");
  }
}

// ================= Wi-Fi =================
void wifiConnecter() {
  Serial.printf("\n[WIFI] Connexion a \"%s\"", WIFI_SSID);
  WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);         // pas de veille Wi-Fi : commandes MQTT reçues immédiatement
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
    Serial.printf("[MQTT] JSON invalide sur %s : %s\n", topic, erreur.c_str());
    return;
  }
  const char* cmd = doc["cmd"] | "";         // "" si le champ "cmd" est absent
  traiterCommande(cmd);
}

void mqttConnecter() {
  Serial.printf("[MQTT] Connexion au broker %s:%d ... ", MQTT_HOTE, MQTT_PORT);
  bool ok = mqtt.connect(MQTT_CLIENT_ID, nullptr, nullptr,
                         TOPIC_STATUS, 1, true, "offline");
  if (ok) {
    Serial.println("OK");
    mqtt.publish(TOPIC_STATUS, "online", true);
    mqtt.publish(TOPIC_ETAT, nomEtat(etat), true);   // état réel au moment de la (re)connexion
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

// ================= Clavier (tests sans dashboard) =================
void afficherAide() {
  Serial.println("\n===== LOCKGUARD : commandes clavier =====");
  Serial.println("  o : ouvrir    a : alarme    r : reset");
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
    case '+': servoStopUs += 10; servoArret(); Serial.printf("[CALIBRATION] arret = %d us\n", servoStopUs); break;
    case '-': servoStopUs -= 10; servoArret(); Serial.printf("[CALIBRATION] arret = %d us\n", servoStopUs); break;
    case 'h': afficherAide(); break;
    default: break;                            // ignore Entrée et les autres touches
  }
}

// ================= Programme principal =================
void setup() {
  Serial.begin(115200);
  pinMode(PIN_LED, OUTPUT);

  serrure.setPeriodHertz(50);
  serrure.attach(PIN_SERVO, 500, 2400);
  buzzerInit();
  changerEtat(Etat::VERROUILLEE);              // état sûr au démarrage

  delay(500);
  Serial.printf("\nCoeur Arduino-ESP32 : %d.%d.%d\n",
                ESP_ARDUINO_VERSION_MAJOR, ESP_ARDUINO_VERSION_MINOR, ESP_ARDUINO_VERSION_PATCH);

  wifiConnecter();
  mqtt.setServer(MQTT_HOTE, MQTT_PORT);
  mqtt.setCallback(mqttMessageRecu);
  afficherAide();
}

void loop() {
  mqttBoucle();        // 1. connexion MQTT et réception des commandes
  lireClavier();       // 2. raccourcis clavier de test
  mettreAJourEtat();   // 3. faire avancer la serrure (servo, alarme)
}