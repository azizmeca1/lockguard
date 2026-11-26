#include <Arduino.h>
#include <ESP32Servo.h>
#include <esp_arduino_version.h>

// --- Broches ---
constexpr uint8_t PIN_SERVO  = 18;
constexpr uint8_t PIN_LED    = 26;
constexpr uint8_t PIN_BUZZER = 25;

// --- Servo à rotation continue : le signal règle la VITESSE, pas l'angle ---
int servoStopUs = 1500;                  // impulsion qui ARRÊTE le servo (à calibrer avec + / -)
constexpr int SERVO_VITESSE_US   = 200;  // écart par rapport à l'arrêt = vitesse de rotation
constexpr int DUREE_ROTATION_MS  = 500;  // durée de rotation pour "ouvrir" ou "fermer"

Servo serrure;

// Canal PWM réservé au buzzer. Le servo utilise le canal 0 (timer 0) ;
// le canal 6 est sur le timer 3, donc les deux ne se gênent plus.
constexpr uint8_t BUZZER_CANAL = 6;

void buzzerInit() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttachChannel(PIN_BUZZER, 2000, 8, BUZZER_CANAL);
#else
  ledcSetup(BUZZER_CANAL, 2000, 8);
  ledcAttachPin(PIN_BUZZER, BUZZER_CANAL);
#endif
}

// Joue une fréquence (en Hz) sur le buzzer ; 0 = silence
void buzzerSon(uint32_t frequence) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWriteTone(PIN_BUZZER, frequence);
#else
  ledcWriteTone(BUZZER_CANAL, frequence);
#endif
}

void servoArret() {
  serrure.writeMicroseconds(servoStopUs);
}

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

void setup() {
  Serial.begin(115200);
  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, LOW);

  serrure.setPeriodHertz(50);
  serrure.attach(PIN_SERVO, 500, 2400);
  servoArret();                     // au démarrage, le servo est ARRÊTÉ

  buzzerInit();

  delay(500);
  Serial.printf("\nCoeur Arduino-ESP32 : %d.%d.%d\n",
                ESP_ARDUINO_VERSION_MAJOR, ESP_ARDUINO_VERSION_MINOR, ESP_ARDUINO_VERSION_PATCH);
  afficherMenu();
}

void loop() {
  if (Serial.available() == 0) {
    return;                         // aucune touche reçue : on ne fait rien
  }

  char choix = Serial.read();
  if (choix == '\n' || choix == '\r') {
    return;                         // on ignore la touche Entrée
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