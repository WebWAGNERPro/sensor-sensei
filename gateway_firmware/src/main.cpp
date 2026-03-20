/**
 * ============================================================
 *  FIRMWARE GATEWAY - PASSERELLE LoRa → WiFi
 *  Epitech IoT Project — sensor.community LoRa Bridge
 * ============================================================
 *  Matériel : ESP32-S3 V4 (LoRa 868MHz + OLED intégré)
 *
 *  Fonctionnalités :
 *    • Écoute LoRa en permanence
 *    • Transmission vers sensor.community via WiFi
 *    • Point d'Accès WiFi (AP) de configuration
 *    • Serveur web local (dashboard + API JSON)
 *    • Affichage OLED de l'état
 * ============================================================
 */

#include <Arduino.h>
#include <SPI.h>
#include <RadioLib.h>
#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <SSD1306Wire.h>
#include <ArduinoJson.h>
#include <time.h>

// ─────────────────────────────────────────────
//  CONFIGURATION RÉSEAU
// ─────────────────────────────────────────────

// WiFi Station (réseau internet pour sensor.community)
const char* STA_SSID     = "JUNG";
const char* STA_PASSWORD = "4554455445544554";
// const char* STA_SSID     = "Livebox-C110";
// const char* STA_PASSWORD = "z4n4uUUTHtFRKDje2Z";

// WiFi Access Point (configuration locale)
const char* AP_SSID      = "Gateway-SensorNode";
const char* AP_PASSWORD  = "sensor2026";
const char* AP_IP        = "192.168.4.1";

// ─────────────────────────────────────────────
//  CONFIGURATION SENSOR.COMMUNITY
// ─────────────────────────────────────────────

// ID du chip sensor (se trouve sur sensor.community après inscription)
// Format : esp32-XXXXXXXXXX (remplacez par votre ID)
const char* SENSOR_CHIP_ID = "esp32-25101112";

// URL de l'API sensor.community
const char* API_URL = "http://api.sensor.community/v1/push-sensor-data/";

// Coordonnées GPS du capteur (hard-codées)
const float GPS_LAT = 48.8566f;   // Exemple : Paris
const float GPS_LON = 2.3522f;
const float GPS_ALT = 35.0f;

// ─────────────────────────────────────────────
//  CONFIGURATION SERVEUR MAISON
// ─────────────────────────────────────────────

// URL de l'API maison (remplacer par votre domaine ou IP publique)
const char* HOME_API_URL = "https://sensor-sensei.ericwagner.fr/api/measurement";
// Clé d'API (doit correspondre à API_KEY dans le .env du serveur)
const char* HOME_API_KEY = "changeme";

// ─────────────────────────────────────────────
//  CONFIGURATION LORA
// ─────────────────────────────────────────────

#define LORA_FREQUENCY        868E6
#define LORA_SPREADING_FACTOR 10
#define LORA_BANDWIDTH        125E3
#define LORA_CODING_RATE      5

// ─────────────────────────────────────────────
//  BROCHES ESP32-S3 V4
// ─────────────────────────────────────────────

#define LORA_SCK   9
#define LORA_MISO  11
#define LORA_MOSI  10
#define LORA_CS    8
#define LORA_RST   12
#define LORA_BUSY  13
#define LORA_DIO1  14

#define OLED_SDA   17
#define OLED_SCL   18
#define OLED_RST   21

#define Vext        36

#define STATUS_LED 35

// ─────────────────────────────────────────────
//  STRUCTURES DE DONNÉES
// ─────────────────────────────────────────────

// Doit être identique au Node !
struct __attribute__((packed)) LoRaPayload {
    uint8_t  node_id;
    uint16_t pm25;
    uint16_t pm10;
    uint8_t  battery_pct;
    uint16_t sequence;
};

// Entrée dans l'historique des mesures
struct Measurement {
    uint8_t  node_id;
    float    pm25;
    float    pm10;
    uint8_t  battery_pct;
    uint16_t sequence;
    int      rssi;
    float    snr;
    time_t   timestamp;
    bool     sent_to_api;
};

// ─────────────────────────────────────────────
//  CONSTANTES
// ─────────────────────────────────────────────

#define HISTORY_SIZE     20   // Nombre de mesures conservées en mémoire
#define OLED_REFRESH_MS  2000 // Rafraîchissement de l'OLED

// ─────────────────────────────────────────────
//  VARIABLES GLOBALES
// ─────────────────────────────────────────────

SX1262 radio = new Module(LORA_CS, LORA_DIO1, LORA_RST, LORA_BUSY);
volatile bool loraFlag = false;
void IRAM_ATTR setLoRaFlag() { loraFlag = true; }

SSD1306Wire display(0x3c, OLED_SDA, OLED_SCL);
WebServer webServer(80);

// Historique circulaire
Measurement history[HISTORY_SIZE];
uint8_t  historyHead = 0;
uint8_t  historyCount = 0;

// Dernière mesure reçue
Measurement lastMeasurement = {0};
bool hasMeasurement = false;

// Compteurs de statistiques
uint32_t packetsReceived = 0;
uint32_t packetsSentOK   = 0;
uint32_t packetsSentFail = 0;

// État de la connexion
bool wifiConnected   = false;
bool loraReady       = false;
unsigned long lastOledUpdate = 0;
uint8_t oledPage = 0;  // Page OLED courante

// ─────────────────────────────────────────────
//  PROTOTYPES
// ─────────────────────────────────────────────

bool   initLoRa();
void   initWiFi();
void   initWebServer();
void   processLoRaPacket();
bool   sendToSensorCommunity(const Measurement &m);
bool   sendToHomeServer(const Measurement &m);
void   addToHistory(const Measurement &m);
void   updateOLED();
String buildDashboardHTML();
String buildApiJSON();
void   handleWebRoot();
void   handleWebApi();
void   handleWebMetrics();

// ─────────────────────────────────────────────
//  SETUP
// ─────────────────────────────────────────────

void setup() {
    Serial.begin(115200);
    delay(200);
    Serial.println(F("\n=== GATEWAY FIRMWARE BOOT ==="));

    pinMode(STATUS_LED, OUTPUT);

    // Power on OLED
    pinMode(Vext, OUTPUT);
    digitalWrite(Vext, LOW);
    delay(100);

    // Reset OLED
    pinMode(OLED_RST, OUTPUT);
    digitalWrite(OLED_RST, LOW);
    delay(50);
    digitalWrite(OLED_RST, HIGH);
    delay(50);

    // Init OLED
    Wire.begin(OLED_SDA, OLED_SCL);
    display.init();
    display.clear();
    display.drawString(0, 10, "LORA GATEWAY");
    display.drawString(0, 26, "Initialisation...");
    display.display();

    // Init LoRa
    SPI.begin(LORA_SCK, LORA_MISO, LORA_MOSI, LORA_CS);
    loraReady = initLoRa();
    if (!loraReady) {
        Serial.println(F("[ERREUR] LoRa init échoué !"));
    }

    // Init WiFi
    initWiFi();

    // Synchronisation NTP
    if (wifiConnected) {
        configTime(3600, 3600, "pool.ntp.org", "time.nist.gov");
        Serial.println(F("[NTP] Sync en cours..."));
        delay(2000);
    }

    // Init serveur web
    initWebServer();

    // LoRa en mode réception continue
    if (loraReady) {
        radio.setDio1Action(setLoRaFlag);
        radio.startReceive();
        Serial.println(F("[LoRa] En attente de paquets..."));
    }

    // Affichage initial OLED
    updateOLED();
    Serial.println(F("[BOOT] Gateway prête."));
}

// ─────────────────────────────────────────────
//  LOOP
// ─────────────────────────────────────────────

void loop() {
    webServer.handleClient();

    // Traitement paquet LoRa reçu
    if (loraFlag) {
        loraFlag = false;
        processLoRaPacket();
    }

    // Rafraîchissement OLED périodique
    if (millis() - lastOledUpdate > OLED_REFRESH_MS) {
        updateOLED();
        lastOledUpdate = millis();
        oledPage = (oledPage + 1) % 3;  // Rotation entre 3 pages
    }

    // Blink LED si actif
    static unsigned long lastBlink = 0;
    if (millis() - lastBlink > 1000) {
        digitalWrite(STATUS_LED, !digitalRead(STATUS_LED));
        lastBlink = millis();
    }
}

// ─────────────────────────────────────────────
//  IMPLÉMENTATIONS
// ─────────────────────────────────────────────

bool initLoRa() {
    // SX1262 : begin(freq MHz, BW kHz, SF, CR, syncWord, power, preamble, tcxoVoltage)
    int state = radio.begin(868.0, 125.0, LORA_SPREADING_FACTOR, LORA_CODING_RATE,
                            0x12, 22, 8, 3.3);
    if (state != RADIOLIB_ERR_NONE) {
        Serial.printf("[LoRa] Init ERREUR: %d\n", state);
        return false;
    }

    radio.setDio2AsRfSwitch(true);   // requis sur Heltec V3 (RF switch via DIO2)
    radio.setCRC(true);                 // CRC 2 octets

    Serial.printf("[LoRa] Init OK — 868 MHz, SF%d, BW125\n", LORA_SPREADING_FACTOR);
    return true;
}

void initWiFi() {
    // Démarrage AP (toujours actif pour la configuration)
    WiFi.mode(WIFI_AP_STA);
    WiFi.softAP(AP_SSID, AP_PASSWORD);
    Serial.printf("[WiFi AP] SSID: %s — IP: %s\n", AP_SSID, AP_IP);

    // Tentative de connexion au réseau WiFi
    WiFi.begin(STA_SSID, STA_PASSWORD);
    Serial.print(F("[WiFi STA] Connexion"));

    unsigned long t = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t < 15000) {
        delay(500);
        Serial.print('.');
    }

    if (WiFi.status() == WL_CONNECTED) {
        wifiConnected = true;
        Serial.printf("\n[WiFi STA] Connecté — IP: %s\n",
                      WiFi.localIP().toString().c_str());
    } else {
        Serial.println(F("\n[WiFi STA] Échec — mode AP seul"));
    }
}

/**
 * Traitement d'un paquet LoRa reçu (appelé depuis loop() via flag).
 */
void processLoRaPacket() {
    size_t len = radio.getPacketLength();
    if (len != sizeof(LoRaPayload)) {
        Serial.printf("[LoRa] Paquet ignoré (taille %d != %d)\n",
                      (int)len, (int)sizeof(LoRaPayload));
        radio.startReceive();
        return;
    }

    LoRaPayload payload;
    int state = radio.readData((uint8_t*)&payload, sizeof(LoRaPayload));
    if (state != RADIOLIB_ERR_NONE) {
        Serial.printf("[LoRa] Erreur lecture: %d\n", state);
        radio.startReceive();
        return;
    }

    // Lecture RSSI et SNR
    int   rssi = (int)radio.getRSSI();
    float snr  = radio.getSNR();

    packetsReceived++;

    // Conversion des valeurs
    Measurement m;
    m.node_id     = payload.node_id;
    m.pm25        = payload.pm25 / 10.0f;
    m.pm10        = payload.pm10 / 10.0f;
    m.battery_pct = payload.battery_pct;
    m.sequence    = payload.sequence;
    m.rssi        = rssi;
    m.snr         = snr;
    m.timestamp   = time(nullptr);
    m.sent_to_api = false;

    Serial.printf("[LoRa RX] Node=0x%02X PM2.5=%.1f PM10=%.1f Batt=%u%% RSSI=%d SNR=%.1f\n",
                  m.node_id, m.pm25, m.pm10, m.battery_pct, rssi, snr);

    lastMeasurement = m;
    hasMeasurement  = true;

    // Ajout à l'historique
    addToHistory(m);

    // Transmission vers sensor.community
    if (wifiConnected) {
        bool ok = sendToSensorCommunity(m);
        history[(historyHead - 1 + HISTORY_SIZE) % HISTORY_SIZE].sent_to_api = ok;
        if (ok) packetsSentOK++; else packetsSentFail++;
    }

    // Transmission vers le serveur maison (stockage persistant)
    if (wifiConnected) {
        sendToHomeServer(history[(historyHead - 1 + HISTORY_SIZE) % HISTORY_SIZE]);
    }

    // Rafraîchir l'OLED immédiatement
    updateOLED();

    // Relancer la réception
    radio.startReceive();
}

/**
 * Transmission vers l'API sensor.community.
 * Format JSON conforme à la documentation officielle.
 */
bool sendToSensorCommunity(const Measurement &m) {
    if (WiFi.status() != WL_CONNECTED) return false;

    HTTPClient http;
    http.begin(API_URL);
    http.addHeader("Content-Type",  "application/json");
    http.addHeader("X-Pin",         "1");           // SDS011 = pin 1
    http.addHeader("X-Sensor",      SENSOR_CHIP_ID);

    // Construction du JSON
    StaticJsonDocument<512> doc;
    doc["software_version"] = "LoRa-GW-1.0";

    JsonArray sensordatavalues = doc.createNestedArray("sensordatavalues");

    JsonObject v1 = sensordatavalues.createNestedObject();
    v1["value_type"] = "P1";
    v1["value"]      = String(m.pm10, 1);

    JsonObject v2 = sensordatavalues.createNestedObject();
    v2["value_type"] = "P2";
    v2["value"]      = String(m.pm25, 1);

    // Optionnel : coordonnées GPS
    // doc["lat"] = GPS_LAT;
    // doc["lon"] = GPS_LON;

    String body;
    serializeJson(doc, body);

    Serial.printf("[API] POST → %s\n", body.c_str());

    int code = http.POST(body);
    bool ok  = (code == 200 || code == 201);

    Serial.printf("[API] Réponse HTTP: %d %s\n", code, ok ? "OK" : "ERREUR");
    http.end();
    return ok;
}

/**
 * Transmission vers le serveur maison pour stockage persistant.
 * Les données s'accumulent côté serveur sans limite (SQLite).
 */
bool sendToHomeServer(const Measurement &m) {
    if (WiFi.status() != WL_CONNECTED) return false;
    if (String(HOME_API_URL).startsWith("http://your-server")) return false;

    HTTPClient http;
    http.begin(HOME_API_URL);
    http.setTimeout(5000);
    http.addHeader("Content-Type", "application/json");
    http.addHeader("X-Api-Key",    HOME_API_KEY);

    StaticJsonDocument<256> doc;
    doc["gateway_id"]   = SENSOR_CHIP_ID;
    doc["node_id"]      = m.node_id;
    doc["pm25"]         = m.pm25;
    doc["pm10"]         = m.pm10;
    doc["battery_pct"]  = m.battery_pct;
    doc["rssi"]         = m.rssi;
    doc["snr"]          = m.snr;
    doc["sequence"]     = m.sequence;
    doc["timestamp"]    = (long)m.timestamp;
    doc["sent_to_api"]  = m.sent_to_api;

    String body;
    serializeJson(doc, body);

    int code = http.POST(body);
    bool ok  = (code == 201);
    Serial.printf("[HOME] POST → %d %s\n", code, ok ? "OK" : "ERREUR");
    http.end();
    return ok;
}

void addToHistory(const Measurement &m) {
    history[historyHead] = m;
    historyHead = (historyHead + 1) % HISTORY_SIZE;
    if (historyCount < HISTORY_SIZE) historyCount++;
}

// ─────────────────────────────────────────────
//  SERVEUR WEB
// ─────────────────────────────────────────────

void initWebServer() {
    webServer.on("/",        HTTP_GET, handleWebRoot);
    webServer.on("/api",     HTTP_GET, handleWebApi);
    webServer.on("/metrics", HTTP_GET, handleWebMetrics);
    webServer.begin();
    Serial.printf("[HTTP] Serveur démarré sur http://%s\n", AP_IP);
}

void handleWebRoot() {
    webServer.send(200, "text/html; charset=utf-8", buildDashboardHTML());
}

void handleWebApi() {
    webServer.send(200, "application/json", buildApiJSON());
}

void handleWebMetrics() {
    String out = "";
    out += "# HELP packets_received Total LoRa packets received\n";
    out += "# TYPE packets_received counter\n";
    out += "packets_received " + String(packetsReceived) + "\n";
    out += "packets_sent_ok " + String(packetsSentOK) + "\n";
    out += "packets_sent_fail " + String(packetsSentFail) + "\n";
    if (hasMeasurement) {
        out += "pm25 " + String(lastMeasurement.pm25) + "\n";
        out += "pm10 " + String(lastMeasurement.pm10) + "\n";
        out += "battery_pct " + String(lastMeasurement.battery_pct) + "\n";
        out += "rssi " + String(lastMeasurement.rssi) + "\n";
    }
    webServer.send(200, "text/plain", out);
}

/**
 * Construction du JSON de l'historique pour l'API.
 */
String buildApiJSON() {
    DynamicJsonDocument doc(4096);

    doc["gateway_id"]   = SENSOR_CHIP_ID;
    doc["wifi_ip"]      = WiFi.localIP().toString();
    doc["packets_rx"]   = packetsReceived;
    doc["packets_sent_ok"]   = packetsSentOK;
    doc["packets_sent_fail"] = packetsSentFail;

    if (hasMeasurement) {
        JsonObject last = doc.createNestedObject("last_measurement");
        last["node_id"]     = lastMeasurement.node_id;
        last["pm25"]        = lastMeasurement.pm25;
        last["pm10"]        = lastMeasurement.pm10;
        last["battery_pct"] = lastMeasurement.battery_pct;
        last["rssi"]        = lastMeasurement.rssi;
        last["snr"]         = lastMeasurement.snr;
        last["sequence"]    = lastMeasurement.sequence;
        last["timestamp"]   = (long)lastMeasurement.timestamp;
        last["sent_to_api"] = lastMeasurement.sent_to_api;
    }

    JsonArray arr = doc.createNestedArray("history");
    uint8_t start = (historyHead - historyCount + HISTORY_SIZE) % HISTORY_SIZE;
    for (uint8_t i = 0; i < historyCount; i++) {
        uint8_t idx = (start + i) % HISTORY_SIZE;
        JsonObject entry = arr.createNestedObject();
        entry["node_id"]     = history[idx].node_id;
        entry["pm25"]        = history[idx].pm25;
        entry["pm10"]        = history[idx].pm10;
        entry["battery_pct"] = history[idx].battery_pct;
        entry["rssi"]        = history[idx].rssi;
        entry["snr"]         = history[idx].snr;
        entry["sequence"]    = history[idx].sequence;
        entry["timestamp"]   = (long)history[idx].timestamp;
        entry["sent_to_api"] = history[idx].sent_to_api;
    }

    String out;
    serializeJson(doc, out);
    return out;
}

/**
 * Page web dashboard — HTML/CSS/JS embarqué.
 * Se rafraîchit toutes les 10 secondes via fetch() sur /api.
 */
String buildDashboardHTML() {
    // La page complète est dans gateway_dashboard.html
    // Ici on sert une version compacte depuis la flash
    String h = R"rawhtml(
<!DOCTYPE html><html lang="fr">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>LoRa Gateway — sensor.community</title>
<style>
  :root{--bg:#0d1117;--card:#161b22;--border:#30363d;--accent:#58a6ff;--green:#3fb950;--yellow:#d29922;--red:#f85149;--text:#e6edf3;--muted:#8b949e}
  *{box-sizing:border-box;margin:0;padding:0}
  body{background:var(--bg);color:var(--text);font-family:'Courier New',monospace;padding:20px}
  h1{color:var(--accent);font-size:1.4em;margin-bottom:4px}
  .subtitle{color:var(--muted);font-size:.85em;margin-bottom:20px}
  .grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(200px,1fr));gap:12px;margin-bottom:20px}
  .card{background:var(--card);border:1px solid var(--border);border-radius:8px;padding:16px}
  .card h3{color:var(--muted);font-size:.75em;text-transform:uppercase;letter-spacing:.08em;margin-bottom:8px}
  .big{font-size:2em;font-weight:bold}
  .pm25{color:var(--green)} .pm10{color:var(--accent)}
  .tag{display:inline-block;padding:2px 8px;border-radius:12px;font-size:.8em}
  .tag-ok{background:#1a3a2a;color:var(--green);border:1px solid var(--green)}
  .tag-err{background:#3a1a1a;color:var(--red);border:1px solid var(--red)}
  table{width:100%;border-collapse:collapse;font-size:.85em}
  th{color:var(--muted);text-align:left;padding:6px 8px;border-bottom:1px solid var(--border)}
  td{padding:6px 8px;border-bottom:1px solid var(--border)}
  tr:hover{background:rgba(255,255,255,.03)}
  .status-bar{display:flex;gap:12px;flex-wrap:wrap;margin-bottom:16px;font-size:.8em}
  .dot{width:8px;height:8px;border-radius:50%;display:inline-block;margin-right:4px}
  .dot-green{background:var(--green)} .dot-red{background:var(--red)} .dot-yellow{background:var(--yellow)}
  #last-update{color:var(--muted);font-size:.75em;margin-top:16px}
  #pm-chart{width:100%;height:220px;display:block}
  .chart-legend{display:flex;gap:16px;font-size:.75em;margin-top:8px}
  .legend-dot{width:10px;height:10px;border-radius:50%;display:inline-block;margin-right:4px;vertical-align:middle}
</style>
</head>
<body>
<h1>📡 LoRa Gateway</h1>
<p class="subtitle">sensor.community Bridge — Epitech IoT Project</p>

<div class="status-bar">
  <span><span class="dot" id="dot-wifi"></span><span id="status-wifi">WiFi...</span></span>
  <span><span class="dot dot-green"></span>AP: )rawhtml" + String(AP_SSID) + R"rawhtml( (192.168.4.1)</span>
  <span><span class="dot dot-green"></span>LoRa 868MHz SF10</span>
</div>

<div class="grid">
  <div class="card">
    <h3>PM2.5</h3>
    <div class="big pm25" id="val-pm25">--</div>
    <div style="color:var(--muted);font-size:.8em;margin-top:4px">µg/m³</div>
  </div>
  <div class="card">
    <h3>PM10</h3>
    <div class="big pm10" id="val-pm10">--</div>
    <div style="color:var(--muted);font-size:.8em;margin-top:4px">µg/m³</div>
  </div>
  <div class="card">
    <h3>Batterie Nœud</h3>
    <div class="big" id="val-batt">--</div>
    <div style="color:var(--muted);font-size:.8em;margin-top:4px">%</div>
  </div>
  <div class="card">
    <h3>Signal LoRa</h3>
    <div class="big" id="val-rssi">--</div>
    <div style="color:var(--muted);font-size:.8em;margin-top:4px">dBm RSSI</div>
  </div>
  <div class="card">
    <h3>Paquets reçus</h3>
    <div class="big" id="val-rx">0</div>
  </div>
  <div class="card">
    <h3>Envoyés API</h3>
    <div class="big" id="val-sent">0</div>
    <div style="color:var(--muted);font-size:.8em;margin-top:4px">/ <span id="val-fail">0</span> échecs</div>
  </div>
</div>

<div class="card" style="margin-bottom:20px">
  <h3 style="margin-bottom:4px">Particules fines — historique</h3>
  <div class="chart-legend">
    <span><span class="legend-dot" style="background:#3fb950"></span>PM2.5 µg/m³</span>
    <span><span class="legend-dot" style="background:#58a6ff"></span>PM10 µg/m³</span>
    <span><span class="legend-dot" style="background:#d29922"></span>Seuil OMS PM2.5 (15)</span>
  </div>
  <canvas id="pm-chart"></canvas>
</div>

<div class="card">
  <h3 style="margin-bottom:12px">Historique des 20 dernières mesures</h3>
  <div style="overflow-x:auto">
  <table>
    <thead><tr>
      <th>Heure</th><th>Nœud</th><th>PM2.5</th><th>PM10</th><th>Batt</th><th>RSSI</th><th>API</th>
    </tr></thead>
    <tbody id="history-body"><tr><td colspan="7" style="color:var(--muted);text-align:center">En attente de données...</td></tr></tbody>
  </table>
  </div>
</div>

<div id="last-update">Dernière mise à jour : --</div>

<script>
var chartHist={labels:[],pm25:[],pm10:[]};
function fmt(ts){
  if(!ts)return'--';
  const d=new Date(ts*1000);
  return d.toLocaleTimeString('fr-FR');
}
function qualColor(v,type){
  if(type==='pm25'){if(v<12)return'#3fb950';if(v<35)return'#d29922';return'#f85149';}
  if(v<54)return'#3fb950';if(v<154)return'#d29922';return'#f85149';
}
function drawChart(){
  const canvas=document.getElementById('pm-chart');
  const dpr=window.devicePixelRatio||1;
  const W=canvas.offsetWidth,H=220;
  canvas.width=W*dpr;canvas.height=H*dpr;
  const ctx=canvas.getContext('2d');
  ctx.scale(dpr,dpr);
  const pad={t:28,r:20,b:36,l:46};
  const cw=W-pad.l-pad.r,ch=H-pad.t-pad.b;
  ctx.clearRect(0,0,W,H);
  ctx.fillStyle='#161b22';ctx.fillRect(0,0,W,H);
  const d=chartHist;
  if(!d.labels.length){
    ctx.fillStyle='#8b949e';ctx.font='13px monospace';
    ctx.textAlign='center';ctx.fillText('En attente de données...',W/2,H/2);return;
  }
  const allV=[...d.pm25,...d.pm10];
  const maxV=Math.max(...allV,50)*1.1;
  const minV=0;
  const toY=v=>pad.t+ch*(1-(v-minV)/(maxV-minV));
  const toX=i=>pad.l+(d.labels.length<2?cw/2:i*cw/(d.labels.length-1));
  // Grid & Y labels
  const ticks=5;
  for(let i=0;i<=ticks;i++){
    const v=minV+(maxV-minV)*i/ticks;
    const y=toY(v);
    ctx.strokeStyle='#21262d';ctx.lineWidth=1;
    ctx.beginPath();ctx.moveTo(pad.l,y);ctx.lineTo(pad.l+cw,y);ctx.stroke();
    ctx.fillStyle='#8b949e';ctx.font='9px monospace';ctx.textAlign='right';
    ctx.fillText(v.toFixed(0),pad.l-5,y+3);
  }
  // OMS threshold PM2.5 = 15
  const yOMS=toY(15);
  ctx.strokeStyle='rgba(210,153,34,0.5)';ctx.lineWidth=1;ctx.setLineDash([4,4]);
  ctx.beginPath();ctx.moveTo(pad.l,yOMS);ctx.lineTo(pad.l+cw,yOMS);ctx.stroke();
  ctx.setLineDash([]);
  // PM10 area fill
  ctx.fillStyle='rgba(88,166,255,0.08)';
  ctx.beginPath();
  d.pm10.forEach((v,i)=>{const x=toX(i),y=toY(v);i===0?ctx.moveTo(x,y):ctx.lineTo(x,y);});
  ctx.lineTo(toX(d.pm10.length-1),toY(0));ctx.lineTo(toX(0),toY(0));ctx.fill();
  // PM10 line
  ctx.strokeStyle='#58a6ff';ctx.lineWidth=2;ctx.lineJoin='round';
  ctx.beginPath();
  d.pm10.forEach((v,i)=>{const x=toX(i),y=toY(v);i===0?ctx.moveTo(x,y):ctx.lineTo(x,y);});
  ctx.stroke();
  // PM2.5 area fill
  ctx.fillStyle='rgba(63,185,80,0.15)';
  ctx.beginPath();
  d.pm25.forEach((v,i)=>{const x=toX(i),y=toY(v);i===0?ctx.moveTo(x,y):ctx.lineTo(x,y);});
  ctx.lineTo(toX(d.pm25.length-1),toY(0));ctx.lineTo(toX(0),toY(0));ctx.fill();
  // PM2.5 line
  ctx.strokeStyle='#3fb950';ctx.lineWidth=2;ctx.lineJoin='round';
  ctx.beginPath();
  d.pm25.forEach((v,i)=>{const x=toX(i),y=toY(v);i===0?ctx.moveTo(x,y):ctx.lineTo(x,y);});
  ctx.stroke();
  // Dots PM2.5
  d.pm25.forEach((v,i)=>{
    ctx.beginPath();ctx.arc(toX(i),toY(v),3,0,Math.PI*2);
    ctx.fillStyle='#3fb950';ctx.fill();
  });
  // X labels
  ctx.fillStyle='#8b949e';ctx.font='9px monospace';ctx.textAlign='center';
  const step=Math.max(1,Math.ceil(d.labels.length/7));
  d.labels.forEach((lbl,i)=>{
    if(i%step===0||i===d.labels.length-1)ctx.fillText(lbl,toX(i),H-pad.b+14);
  });
  // Y axis label
  ctx.save();ctx.translate(12,pad.t+ch/2);ctx.rotate(-Math.PI/2);
  ctx.fillStyle='#8b949e';ctx.font='9px monospace';ctx.textAlign='center';
  ctx.fillText('µg/m³',0,0);ctx.restore();
}
async function refresh(){
  try{
    const r=await fetch('/api');
    const d=await r.json();
    document.getElementById('val-rx').textContent=d.packets_rx||0;
    document.getElementById('val-sent').textContent=d.packets_sent_ok||0;
    document.getElementById('val-fail').textContent=d.packets_sent_fail||0;
    const wdot=document.getElementById('dot-wifi');
    const wst=document.getElementById('status-wifi');
    if(d.wifi_ip&&d.wifi_ip!=='0.0.0.0'){
      wdot.className='dot dot-green';wst.textContent='WiFi: '+d.wifi_ip;
    }else{
      wdot.className='dot dot-red';wst.textContent='WiFi: déconnecté';
    }
    if(d.last_measurement){
      const m=d.last_measurement;
      document.getElementById('val-pm25').textContent=m.pm25.toFixed(1);
      document.getElementById('val-pm25').style.color=qualColor(m.pm25,'pm25');
      document.getElementById('val-pm10').textContent=m.pm10.toFixed(1);
      document.getElementById('val-pm10').style.color=qualColor(m.pm10,'pm10');
      document.getElementById('val-batt').textContent=m.battery_pct;
      document.getElementById('val-rssi').textContent=m.rssi;
    }
    if(d.history&&d.history.length){
      const hist=[...d.history].reverse();
      chartHist.labels=hist.map(m=>fmt(m.timestamp));
      chartHist.pm25=hist.map(m=>m.pm25);
      chartHist.pm10=hist.map(m=>m.pm10);
      drawChart();
      const rows=hist.map(m=>`
        <tr>
          <td>${fmt(m.timestamp)}</td>
          <td>0x${m.node_id.toString(16).padStart(2,'0').toUpperCase()}</td>
          <td style="color:${qualColor(m.pm25,'pm25')}">${m.pm25.toFixed(1)}</td>
          <td style="color:${qualColor(m.pm10,'pm10')}">${m.pm10.toFixed(1)}</td>
          <td>${m.battery_pct}%</td>
          <td>${m.rssi} dBm</td>
          <td><span class="tag ${m.sent_to_api?'tag-ok':'tag-err'}">${m.sent_to_api?'✓ OK':'✗ FAIL'}</span></td>
        </tr>`).join('');
      document.getElementById('history-body').innerHTML=rows;
    }
    document.getElementById('last-update').textContent='Dernière mise à jour : '+new Date().toLocaleTimeString('fr-FR');
  }catch(e){console.error(e);}
}
window.addEventListener('resize',drawChart);
refresh();
setInterval(refresh,10000);
</script>
</body></html>
)rawhtml";
    return h;
}

// ─────────────────────────────────────────────
//  AFFICHAGE OLED (3 pages en rotation)
// ─────────────────────────────────────────────

void updateOLED() {
    display.clear();
    char buf[32];

    switch (oledPage) {
        case 0: // Page principale : mesures
            display.drawString(0, 10, "=== GATEWAY ===");
            if (hasMeasurement) {
                snprintf(buf, sizeof(buf), "PM2.5: %.1f ug/m3", lastMeasurement.pm25);
                display.drawString(0, 24, buf);
                snprintf(buf, sizeof(buf), "PM10 : %.1f ug/m3", lastMeasurement.pm10);
                display.drawString(0, 36, buf);
                snprintf(buf, sizeof(buf), "Batt: %u%%  RSSI:%d", lastMeasurement.battery_pct, lastMeasurement.rssi);
                display.drawString(0, 48, buf);
                display.drawString(0, 62, lastMeasurement.sent_to_api ? "API: OK" : "API: ECHEC");
            } else {
                display.drawString(10, 36, "En attente LoRa...");
            }
            break;

        case 1: // Page réseau
            display.drawString(0, 10, "=== RESEAU ===");
            snprintf(buf, sizeof(buf), "AP: %s", AP_SSID);
            display.drawString(0, 24, buf);
            snprintf(buf, sizeof(buf), "STA: %s", wifiConnected ? WiFi.localIP().toString().c_str() : "Déco");
            display.drawString(0, 36, buf);
            snprintf(buf, sizeof(buf), "LoRa: %s 868MHz", loraReady ? "OK" : "ERR");
            display.drawString(0, 50, buf);
            break;

        case 2: // Page statistiques
            display.drawString(0, 10, "=== STATS ===");
            snprintf(buf, sizeof(buf), "RX:   %lu paquets", (unsigned long)packetsReceived);
            display.drawString(0, 24, buf);
            snprintf(buf, sizeof(buf), "API OK:  %lu", (unsigned long)packetsSentOK);
            display.drawString(0, 36, buf);
            snprintf(buf, sizeof(buf), "API ERR: %lu", (unsigned long)packetsSentFail);
            display.drawString(0, 48, buf);
            snprintf(buf, sizeof(buf), "SEQ: %u", hasMeasurement ? lastMeasurement.sequence : 0);
            display.drawString(0, 62, buf);
            break;
    }

    display.display();
}