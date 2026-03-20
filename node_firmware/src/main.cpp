/**
 * ============================================================
 *  FIRMWARE NODE - CAPTEUR DISTANT
 *  Epitech IoT Project — sensor.community LoRa Bridge
 * ============================================================
 *  Matériel : ESP32-S3 V4 (LoRa 868MHz + OLED intégré)
 *  Capteur  : SDS011 (PM2.5 / PM10)
 *  Énergie  : LiPo 3.7V 2000mAh
 *
 *  Cycle de fonctionnement :
 *    1. Réveil du Deep Sleep
 *    2. Allumage SDS011 (warm-up 30s)
 *    3. Lecture PM2.5 / PM10
 *    4. Envoi payload LoRa
 *    5. Affichage OLED
 *    6. Deep Sleep (SLEEP_DURATION)
 * ============================================================
 */

#include <Arduino.h>
#include <SPI.h>
#include <RadioLib.h>
#include <U8g2lib.h>
#include <Wire.h>
#include <HardwareSerial.h>
#include "driver/rtc_io.h"

// ─────────────────────────────────────────────
//  CONFIGURATION UTILISATEUR
// ─────────────────────────────────────────────

// Durée de sommeil entre deux mesures (en secondes)
#define SLEEP_DURATION_SEC   300     // 5 minutes

// Durée de warm-up du SDS011 (en millisecondes)
#define SDS011_WARMUP_MS     30000   // 30 secondes

// Identifiant unique de ce nœud (modifiez pour chaque nœud)
#define NODE_ID              0x01

// Puissance LoRa (2 à 20 dBm)
#define LORA_TX_POWER        17

// Spreading Factor LoRa (7 = rapide, 12 = longue portée)
#define LORA_SPREADING_FACTOR 10

// Coding Rate (5 à 8)
#define LORA_CODING_RATE     5

// Retries en cas d'échec d'envoi LoRa
#define LORA_SEND_RETRIES    3

// ─────────────────────────────────────────────
//  BROCHES ESP32-S3 V4 (ajustez selon votre carte)
// ─────────────────────────────────────────────

// LoRa SX1262 — Heltec WiFi LoRa 32 V4
#define LORA_CS     8
#define LORA_DIO1   14
#define LORA_RST    12
#define LORA_BUSY   13

// SDS011 (UART2)
#define SDS011_RX   16   // TXD du SDS011 → GPIO 16 de l'ESP
#define SDS011_TX   7    // RXD du SDS011 → GPIO 7 de l'ESP (17 réservé OLED SDA)
#define SDS011_PWR  4    // Contrôle MOSFET pour l'alimentation 5V du SDS011

// OLED (I2C) — Heltec WiFi LoRa 32 V4
#define OLED_SDA    17
#define OLED_SCL    18
#define OLED_RST    21

// Vext : alimente les périphériques externes (OLED, etc.) — actif LOW
#define VEXT_PIN    36

// LED de statut
#define STATUS_LED  35

// ─────────────────────────────────────────────
//  STRUCTURES DE DONNÉES
// ─────────────────────────────────────────────

/**
 * Payload LoRa — structure binaire légère (8 octets)
 * Permet de minimiser l'airtime et la consommation radio.
 *
 * PM2.5 et PM10 sont multipliés par 10 pour conserver
 * 1 décimale tout en utilisant des entiers 16 bits non signés.
 * Exemple : PM2.5 = 12.4 µg/m³ → stocké comme 124 (uint16_t)
 */
struct __attribute__((packed)) LoRaPayload {
    uint8_t  node_id;       // Identifiant du nœud
    uint16_t pm25;          // PM2.5 × 10  (µg/m³)
    uint16_t pm10;          // PM10  × 10  (µg/m³)
    uint8_t  battery_pct;   // Niveau batterie (0-100 %)
    uint16_t sequence;      // Compteur de séquence (anti-doublons)
};

// Compteur de séquence persistant en RTC Memory (survit au Deep Sleep)
RTC_DATA_ATTR uint16_t sequence_counter = 0;
RTC_DATA_ATTR uint16_t last_pm25_x10    = 0;
RTC_DATA_ATTR uint16_t last_pm10_x10    = 0;

// ─────────────────────────────────────────────
//  OBJET OLED (U8g2 — I2C 128×64)
// ─────────────────────────────────────────────
U8G2_SSD1306_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0, OLED_RST);

// ─────────────────────────────────────────────
//  RADIO LoRa SX1262
// ─────────────────────────────────────────────
SX1262 radio = new Module(LORA_CS, LORA_DIO1, LORA_RST, LORA_BUSY);

// ─────────────────────────────────────────────
//  UART vers SDS011
// ─────────────────────────────────────────────
HardwareSerial sdsSerial(2);

// ─────────────────────────────────────────────
//  PROTOTYPES
// ─────────────────────────────────────────────
bool     initLoRa();
bool     readSDS011(float &pm25, float &pm10);
bool     sendLoRa(const LoRaPayload &payload);
uint8_t  readBatteryPercent();
void     sds011Power(bool on);
void     sds011WakeUp();
void     sds011Sleep();
void     displayStatus(float pm25, float pm10, bool sent, uint8_t retry);
void     displayBooting();
void     goDeepSleep();

// ─────────────────────────────────────────────
//  SETUP — s'exécute à chaque réveil
// ─────────────────────────────────────────────
void setup() {
    Serial.begin(115200);
    Serial.setTxTimeoutMs(0);  // évite le blocage si USB CDC non connecté
    delay(3000);               // laisse le temps d'ouvrir le Serial Monitor

    Serial.println(F("\n=== NODE FIRMWARE BOOT ==="));
    Serial.printf("Séquence #%u\n", sequence_counter);

    // Vext : alimente l'OLED et les périphériques externes
    pinMode(VEXT_PIN, OUTPUT);
    digitalWrite(VEXT_PIN, LOW);  // LOW = activé sur Heltec
    delay(100);

    // LED de statut
    pinMode(STATUS_LED, OUTPUT);
    digitalWrite(STATUS_LED, HIGH);

    // Contrôle alimentation SDS011 via MOSFET (GPIO 4)
    pinMode(SDS011_PWR, OUTPUT);
    digitalWrite(SDS011_PWR, LOW);  // éteint par défaut

    // Init I2C pour OLED
    Wire.begin(OLED_SDA, OLED_SCL);
    u8g2.begin();
    displayBooting();

    // ── ÉTAPE 1 : Init LoRa ──────────────────
    if (!initLoRa()) {
        Serial.println(F("[ERREUR] LoRa init échoué !"));
        // On dort quand même pour économiser l'énergie
        goDeepSleep();
    }

    // ── ÉTAPE 2 : Allumage SDS011 + warm-up ──
    Serial.println(F("[SDS011] Allumage et warm-up 30s..."));
    sds011Power(true);
    sdsSerial.begin(9600, SERIAL_8N1, SDS011_RX, SDS011_TX);
    delay(500);
    sds011WakeUp();

    // Afficher le compte à rebours sur l'OLED
    for (int i = SDS011_WARMUP_MS / 1000; i > 0; i--) {
        u8g2.clearBuffer();
        u8g2.setFont(u8g2_font_6x10_tf);
        u8g2.drawStr(0, 10, "NODE ACTIF");
        u8g2.drawStr(0, 25, "Warm-up SDS011...");
        char buf[20];
        snprintf(buf, sizeof(buf), "Attente : %ds", i);
        u8g2.drawStr(0, 40, buf);
        u8g2.sendBuffer();
        delay(1000);
    }

    // ── ÉTAPE 3 : Lecture PM2.5 / PM10 ───────
    float pm25 = 0.0f, pm10 = 0.0f;
    bool  read_ok = readSDS011(pm25, pm10);

    if (read_ok) {
        last_pm25_x10 = (uint16_t)(pm25 * 10.0f);
        last_pm10_x10 = (uint16_t)(pm10 * 10.0f);
        Serial.printf("[SDS011] PM2.5=%.1f  PM10=%.1f µg/m³\n", pm25, pm10);
    } else {
        Serial.println(F("[SDS011] Échec lecture, utilisation des dernières valeurs"));
        pm25 = last_pm25_x10 / 10.0f;
        pm10 = last_pm10_x10 / 10.0f;
    }

    // Mise en veille du SDS011 immédiatement après la lecture
    sds011Sleep();
    sds011Power(false);

    // ── ÉTAPE 4 : Construction et envoi LoRa ──
    LoRaPayload payload;
    payload.node_id    = NODE_ID;
    payload.pm25       = last_pm25_x10;
    payload.pm10       = last_pm10_x10;
    payload.battery_pct = readBatteryPercent();
    payload.sequence   = sequence_counter++;

    bool sent = false;
    uint8_t retry = 0;
    for (; retry < LORA_SEND_RETRIES && !sent; retry++) {
        sent = sendLoRa(payload);
        if (!sent) delay(500);
    }

    Serial.printf("[LoRa] Envoi %s (essais: %u)\n", sent ? "OK" : "ÉCHEC", retry);

    // ── ÉTAPE 5 : Affichage OLED ──────────────
    displayStatus(pm25, pm10, sent, retry);

    // ── ÉTAPE 6 : Deep Sleep ──────────────────
    delay(3000);  // Laisser le temps de lire l'écran
    digitalWrite(STATUS_LED, LOW);
    goDeepSleep();
}

void loop() {
    // Jamais atteint (Deep Sleep)
}

// ─────────────────────────────────────────────
//  IMPLÉMENTATIONS
// ─────────────────────────────────────────────

bool initLoRa() {
    // Fréquence en MHz pour RadioLib
    int state = radio.begin(868.0,
                            125.0,                  // bandwidth kHz
                            LORA_SPREADING_FACTOR,
                            LORA_CODING_RATE,
                            0x12,                   // sync word LoRa privé
                            LORA_TX_POWER,
                            8,                      // preamble length
                            3.3f);                  // TCXO voltage (Heltec V3/V4)
    if (state != RADIOLIB_ERR_NONE) {
        Serial.printf("[LoRa] Init ERREUR : %d\n", state);
        return false;
    }

    radio.setDio2AsRfSwitch(true);  // requis sur SX1262 Heltec
    radio.setCRC(true);

    Serial.printf("[LoRa] Init OK — 868 MHz, SF%d\n", LORA_SPREADING_FACTOR);
    return true;
}

/**
 * Lecture du SDS011 via protocole UART propriétaire.
 * Trame de données : AA C0 PM25L PM25H PM10L PM10H 00 00 AB
 */
bool readSDS011(float &pm25, float &pm10) {
    uint8_t buf[10];
    unsigned long timeout = millis() + 5000;
    uint8_t idx = 0;
    bool found = false;

    // Vider le buffer UART
    while (sdsSerial.available()) sdsSerial.read();

    while (millis() < timeout && !found) {
        if (sdsSerial.available()) {
            uint8_t b = sdsSerial.read();
            if (idx == 0 && b != 0xAA) continue;
            buf[idx++] = b;
            if (idx == 10) {
                if (buf[1] == 0xC0 && buf[9] == 0xAB) {
                    // Vérification checksum
                    uint8_t csum = 0;
                    for (int i = 2; i <= 7; i++) csum += buf[i];
                    if (csum == buf[8]) {
                        pm25 = ((buf[3] << 8) | buf[2]) / 10.0f;
                        pm10 = ((buf[5] << 8) | buf[4]) / 10.0f;
                        found = true;
                    }
                }
                idx = 0;
            }
        }
    }
    return found;
}

/**
 * Envoi du payload LoRa en mode binaire.
 */
bool sendLoRa(const LoRaPayload &payload) {
    int state = radio.transmit((uint8_t*)&payload, sizeof(LoRaPayload));
    return state == RADIOLIB_ERR_NONE;
}

/**
 * Lecture du niveau de batterie via ADC (pin 35 par défaut).
 * Adaptez selon votre circuit diviseur de tension.
 */
uint8_t readBatteryPercent() {
    // Diviseur 100k/100k → Vout = Vbat/2
    // ADC 12 bits → 4095 = 3.3V
    // Vbat_max = 4.2V → Vout_max = 2.1V → ADC ~2607
    // Vbat_min = 3.3V → Vout_min = 1.65V → ADC ~2048
    int raw = analogRead(1);  // GPIO 1 = ADC batterie sur Heltec V3/V4
    int pct = map(raw, 2048, 2607, 0, 100);
    return (uint8_t)constrain(pct, 0, 100);
}

void sds011Power(bool on) {
    digitalWrite(SDS011_PWR, on ? HIGH : LOW);
}

/**
 * Commande de réveil SDS011 (Wake Up)
 * Trame : AA B4 06 01 01 00 ... FF FF AB
 */
void sds011WakeUp() {
    uint8_t cmd[] = {0xAA, 0xB4, 0x06, 0x01, 0x01,
                     0x00, 0x00, 0x00, 0x00, 0x00,
                     0x00, 0x00, 0x00, 0x00, 0x00,
                     0xFF, 0xFF, 0x06, 0xAB};
    sdsSerial.write(cmd, sizeof(cmd));
}

/**
 * Commande de mise en veille SDS011 (Sleep)
 * Trame : AA B4 06 01 00 00 ... FF FF AB
 */
void sds011Sleep() {
    uint8_t cmd[] = {0xAA, 0xB4, 0x06, 0x01, 0x00,
                     0x00, 0x00, 0x00, 0x00, 0x00,
                     0x00, 0x00, 0x00, 0x00, 0x00,
                     0xFF, 0xFF, 0x05, 0xAB};
    sdsSerial.write(cmd, sizeof(cmd));
    delay(200);
}

void displayBooting() {
    u8g2.clearBuffer();
    u8g2.setFont(u8g2_font_7x13B_tf);
    u8g2.drawStr(10, 20, "AIR QUALITY");
    u8g2.drawStr(22, 35, "SENSOR NODE");
    u8g2.setFont(u8g2_font_6x10_tf);
    char buf[20];
    snprintf(buf, sizeof(buf), "ID: 0x%02X | SEQ: %u", NODE_ID, sequence_counter);
    u8g2.drawStr(0, 55, buf);
    u8g2.sendBuffer();
}

void displayStatus(float pm25, float pm10, bool sent, uint8_t retry) {
    uint8_t batt = readBatteryPercent();
    u8g2.clearBuffer();

    // Titre
    u8g2.setFont(u8g2_font_6x10_tf);
    u8g2.drawStr(0, 10, "=== MESURE ===");

    // Valeurs
    char buf[30];
    snprintf(buf, sizeof(buf), "PM2.5: %.1f ug/m3", pm25);
    u8g2.drawStr(0, 26, buf);
    snprintf(buf, sizeof(buf), "PM10 : %.1f ug/m3", pm10);
    u8g2.drawStr(0, 38, buf);

    // Batterie
    snprintf(buf, sizeof(buf), "Batt: %u%%", batt);
    u8g2.drawStr(0, 50, buf);

    // Statut envoi LoRa
    if (sent) {
        u8g2.drawStr(70, 50, "LORA OK");
    } else {
        u8g2.drawStr(70, 50, "LORA ERR");
    }

    // Prochaine mesure
    snprintf(buf, sizeof(buf), "Sleep %ds...", SLEEP_DURATION_SEC);
    u8g2.drawStr(0, 62, buf);

    u8g2.sendBuffer();
}

void goDeepSleep() {
    Serial.printf("[SLEEP] Entrée Deep Sleep pour %ds\n", SLEEP_DURATION_SEC);
    Serial.flush();

    // S'assurer que le SDS011 est éteint
    sds011Power(false);
    radio.sleep();

    // Éteindre l'OLED et couper Vext
    u8g2.setPowerSave(1);
    digitalWrite(VEXT_PIN, HIGH);  // HIGH = désactivé sur Heltec

    esp_sleep_enable_timer_wakeup((uint64_t)SLEEP_DURATION_SEC * 1000000ULL);
    esp_deep_sleep_start();
}