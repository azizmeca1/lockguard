#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ESP32Servo.h>
#include <esp_arduino_version.h>
#include "secrets.h"

// --- Broches ---
constexpr uint8_t PIN_SERVO  = 18;
constexpr uint8_t PIN_LED    = 26;
constexpr uint8_t PIN_BUZZER = 25;

// --- Topics MQTT ---
constexpr const char* TOPIC_CMD    = "lockguard/porte/cmd";     // PC -> ESP32
constexpr const char* TOPIC_ETAT   = "lockguard/porte/etat";    // ESP32 -> PC
constexpr const char* TOPIC_STATUS = "lockguard/porte/status";  // online / offline
constexpr const char* MQTT_CLIENT_ID = "lockguard-esp32";

// --- Servo à rotation continue : le signal règle la VITESSE, pas l'angle ---
int servoStopUs = 1500;                  // impulsion qui ARRÊTE le servo (à calibrer avec + / -)
constexpr int SERVO_VITESSE_US   = 200;
constexpr int DUREE_ROTATION_MS  = 500;

Servo serrure;
WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);

unsigned long derniereTentativeMqtt = 0;
constexpr unsigned long INTERVALLE_RECO_MS = 5000;

// ---------- Buzzer : canal PWM dédié ----------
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

// ---------- Servo ----------
void servoArret() {
  serrure.writeMicroseconds(servoStopUs);
}

// ---------- Wi-Fi ----------
void wifiConnecter() {
  Serial.printf("\n[WIFI] Connexion a \"%s\"", WIFI_SSID);
  WiFi.mode(WIFI_STA);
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

// ---------- MQTT ----------
void mqttMessageRecu(char* topic, byte* payload, unsigned int longueur) {
  String message;
  for (unsigned int i = 0; i < longueur; i++) {
    message += (char)payload[i];
  }
  Serial.printf("\n[MQTT] Recu sur %s : %s\n", topic, message.c_str());
}

void mqttConnecter() {
  Serial.printf("[MQTT] Connexion au broker %s:%d ... ", MQTT_HOTE, MQTT_PORT);

  // Dernière volonté (LWT) : si l'ESP32 disparaît, le broker publie "offline" à sa place
  bool ok = mqtt.connect(MQTT_CLIENT_ID, nullptr, nullptr,
                         TOPIC_STATUS, 1, true, "offline");
  if (ok) {
    Serial.println("OK");
    mqtt.publish(TOPIC_STATUS, "online", true);
    mqtt.publish(TOPIC_ETAT, "verrouillee", true);
    mqtt.subscribe(TOPIC_CMD);
    Serial.printf("[MQTT] Abonne a %s\n", TOPIC_CMD);
  } else {
    Serial.printf("ECHEC (code %d), nouvel essai dans 5 s\n", mqtt.state());
  }
}

void mqttBoucle() {
  if (WiFi.status() != WL_CONNECTED) {
    return;                                   // le Wi-Fi se reconnecte tout seul
  }
  if (!mqtt.connected()) {
    if (millis() - derniereTentativeMqtt >= INTERVALLE_RECO_MS) {
      derniereTentativeMqtt = millis();
      mqttConnecter();
    }
    return;
  }
  mqtt.loop();                                // reçoit les messages et entretient la connexion
}

// ---------- Tests matériels (menu série) ----------
void afficherMenu() {
  Serial.println();
  Serial.println("===== TEST MATERIEL LOCKGUARD =====");
  Serial.println("  s : tester le SERVO (ouvrir puis fermer)");
  Serial.println("  l : tester la LED");
  Serial.println("  b : tester le BUZZER");
  Serial.println("  t : tester TOUT, l'un apres l'autre");
  Serial.println("  + / - : calibrer le point d'ARRET du servo");
  Serial.println("===================================");
  Serial.print("Ton choix > ");
}

void testServo() {
  Serial.printf("\n[EN COURS] SERVO : rotation sens OUVERTURE pendant %d ms\n", DUREE_ROTATION_MS);
  serrure.writeMicroseconds(servoStopUs + SERVO_VITESSE_US);
  delay(DUREE_ROTATION_MS);
  servoArret();
  Serial.println("[EN COURS] SERVO : arret (porte ouverte)");
  delay(1000);

  Serial.printf("[EN COURS] SERVO : rotation sens FERMETURE pendant %d ms\n", DUREE_ROTATION_MS);
  serrure.writeMicroseconds(servoStopUs - SERVO_VITESSE_US);
  delay(DUREE_ROTATION_MS);
  servoArret();
  Serial.println("[FIN] SERVO (porte fermee)");
}

void testLed() {
  Serial.println("\n[EN COURS] LED : 3 clignotements");
  for (int i = 1; i <= 3; i++) {
    Serial.printf("   clignotement %d/3\n", i);
    digitalWrite(PIN_LED, HIGH);
    delay(300);
    digitalWrite(PIN_LED, LOW);
    delay(300);
  }
  Serial.println("[FIN] LED");
}

void testBuzzer() {
  Serial.println("\n[EN COURS] BUZZER : note grave 1000 Hz");
  buzzerSon(1000);
  delay(500);
  Serial.println("[EN COURS] BUZZER : note aigue 2000 Hz");
  buzzerSon(2000);
  delay(500);
  buzzerSon(0);
  Serial.println("[FIN] BUZZER");
}

void calibrerArret(int pas) {
  servoStopUs += pas;
  servoArret();
  Serial.printf("\n[CALIBRATION] point d'arret = %d us\n", servoStopUs);
}

void lireClavier() {
  if (Serial.available() == 0) {
    return;
  }
  char choix = Serial.read();
  if (choix == '\n' || choix == '\r') {
    return;
  }
  switch (choix) {
    case 's': testServo();  break;
    case 'l': testLed();    break;
    case 'b': testBuzzer(); break;
    case 't': testServo(); testLed(); testBuzzer(); break;
    case '+': calibrerArret(+10); break;
    case '-': calibrerArret(-10); break;
    default:
      Serial.printf("\n[ERREUR] Touche '%c' inconnue\n", choix);
  }
  afficherMenu();
}

// ---------- Programme principal ----------
void setup() {
  Serial.begin(115200);
  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, LOW);

  serrure.setPeriodHertz(50);
  serrure.attach(PIN_SERVO, 500, 2400);
  servoArret();
  buzzerInit();

  delay(500);
  Serial.printf("\nCoeur Arduino-ESP32 : %d.%d.%d\n",
                ESP_ARDUINO_VERSION_MAJOR, ESP_ARDUINO_VERSION_MINOR, ESP_ARDUINO_VERSION_PATCH);

  wifiConnecter();
  mqtt.setServer(MQTT_HOTE, MQTT_PORT);
  mqtt.setCallback(mqttMessageRecu);

  afficherMenu();
}

void loop() {
  mqttBoucle();     // 1. garder la connexion MQTT et recevoir les commandes
  lireClavier();    // 2. menu de test série
}