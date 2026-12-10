#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <SPI.h>
#include <MFRC522.h>
#include <HX711.h>
#include <time.h>

// ====== EDIT THESE ======
const char* WIFI_SSID     = "Dumbass's Hotspot";
const char* WIFI_PASSWORD = "password";

const char* DB_URL         = "https://projetiot-afa9d-default-rtdb.europe-west1.firebasedatabase.app";
const char* DB_NODE        = "BadgesDetectes";  // badges only
const char* DB_NODE_WEIGHT = "Pesees";          // weights only
const char* DB_SECRET      = "";
const char* DEVICE_ID      = "ESP32_RFID_01";

const long GMT_OFFSET_SEC = 3600;
const int  DST_OFFSET_SEC = 0;

const bool KEEP_HISTORY = true;  // badges: true = new record per scan, false = one record per card (overwritten)

// ---- Weight sensors (2 x HX711) ----
#define HX1_DT_PIN  32
#define HX1_SCK_PIN 33
#define HX2_DT_PIN  25
#define HX2_SCK_PIN 26

// Calibrate each one separately
float CALIBRATION_FACTOR_1 = 420.0;
float CALIBRATION_FACTOR_2 = 420.0;

const unsigned long WEIGHT_INTERVAL_MS = 10000;  // send weights every 10 s
const unsigned long SEND_GAP_MS        = 2000;   // minimum pause between a badge send and a weight send (either order)
// ========================

#define SS_PIN  5
#define RST_PIN 22

MFRC522 rfid(SS_PIN, RST_PIN);
HX711 scale1;
HX711 scale2;

String lastUid = "";
unsigned long lastScanMs = 0;
const unsigned long SAME_CARD_DELAY_MS = 3000;

unsigned long lastWeightMs = 0;
SemaphoreHandle_t netMutex;  // only one Firebase request at a time
unsigned long lastSendEndMs = 0;  // when the last Firebase request finished

void connectWiFi() {
  Serial.print("Connecting to WiFi");
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println();
  Serial.print("Connected, IP: ");
  Serial.println(WiFi.localIP());
}

void syncTime() {
  configTime(GMT_OFFSET_SEC, DST_OFFSET_SEC, "pool.ntp.org", "time.google.com");
  Serial.print("Syncing time");
  struct tm t;
  while (!getLocalTime(&t, 1000)) {
    Serial.print(".");
  }
  Serial.println();
  Serial.println(&t, "Time: %Y-%m-%d %H:%M:%S");
}

String getTimestamp() {
  struct tm t;
  if (!getLocalTime(&t, 2000)) return "";
  char buf[20];
  strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &t);
  return String(buf);
}

String uidToString(const MFRC522::Uid& uid, bool withColons) {
  String s = "";
  for (byte i = 0; i < uid.size; i++) {
    if (uid.uidByte[i] < 0x10) s += "0";
    s += String(uid.uidByte[i], HEX);
    if (withColons && i < uid.size - 1) s += ":";
  }
  s.toUpperCase();
  return s;
}

// Weight in grams, or NAN if the HX711 isn't responding
float readWeight(HX711& sc) {
  if (!sc.wait_ready_timeout(1000)) return NAN;
  float w = sc.get_units(5);
  if (w < 0 && w > -2) w = 0;
  return w;
}

bool firebaseSend(const String& path, const String& body, bool usePut) {
  xSemaphoreTake(netMutex, portMAX_DELAY);

  // Enforce a pause after the previous send (badge or weight)
  unsigned long since = millis() - lastSendEndMs;
  if (lastSendEndMs != 0 && since < SEND_GAP_MS) {
    vTaskDelay((SEND_GAP_MS - since) / portTICK_PERIOD_MS);
  }
  if (WiFi.status() != WL_CONNECTED) connectWiFi();

  String url = String(DB_URL) + "/" + path + ".json";
  if (strlen(DB_SECRET) > 0) url += String("?auth=") + DB_SECRET;

  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient http;
  http.begin(client, url);
  http.addHeader("Content-Type", "application/json");

  int code = usePut ? http.PUT(body) : http.POST(body);

  Serial.print("Firebase response: ");
  Serial.println(code);
  if (code != 200) Serial.println(http.getString());

  http.end();
  lastSendEndMs = millis();
  xSemaphoreGive(netMutex);
  return code == 200;
}

// ---------- BADGES (sent only when a card is scanned) ----------
// Record: { device_id, timeScanned, type, uid }
bool sendBadgeToFirebase(const String& uidColon, const String& uidKey,
                         const String& cardType, const String& timestamp) {
  String path = String(DB_NODE);
  if (!KEEP_HISTORY) path += "/" + uidKey;

  String body = "{";
  body += "\"device_id\":\"" + String(DEVICE_ID) + "\",";
  body += "\"timeScanned\":\"" + timestamp + "\",";
  body += "\"type\":\"" + cardType + "\",";
  body += "\"uid\":\"" + uidColon + "\"";
  body += "}";

  return firebaseSend(path, body, !KEEP_HISTORY);
}

// ---------- WEIGHTS (sent periodically, overwrites the previous record) ----------
// Record: { time, weight1, weight2 }
bool sendWeightToFirebase(float w1, float w2, const String& timestamp) {
  String body = "{";
  body += "\"time\":\"" + timestamp + "\",";
  body += "\"weight1\":" + (isnan(w1) ? String("null") : String(w1, 1)) + ",";
  body += "\"weight2\":" + (isnan(w2) ? String("null") : String(w2, 1));
  body += "}";

  return firebaseSend(String(DB_NODE_WEIGHT), body, true);  // PUT = overwrites previous record
}

void handleWeight() {

  float w1 = readWeight(scale1);
  float w2 = readWeight(scale2);

  if (isnan(w1)) Serial.println("HX711 #1 not found / not ready");
  if (isnan(w2)) Serial.println("HX711 #2 not found / not ready");
  if (isnan(w1) && isnan(w2)) return;

  Serial.print("Weight 1: "); Serial.print(w1, 1);
  Serial.print(" g | Weight 2: "); Serial.print(w2, 1);
  Serial.println(" g");

  String ts = getTimestamp();
  if (ts.length() == 0) return;

  if (sendWeightToFirebase(w1, w2, ts)) {
    Serial.println("Weights saved to Firebase");
  }
}

// Runs on core 0 so slow HX711 reads / HTTPS calls never block RFID scanning (core 1)
void weightTask(void* param) {
  for (;;) {
    vTaskDelay(WEIGHT_INTERVAL_MS / portTICK_PERIOD_MS);
    handleWeight();
  }
}

void setup() {
  Serial.begin(115200);
  delay(500);

  SPI.begin(18, 19, 23, SS_PIN);
  rfid.PCD_Init();
  netMutex = xSemaphoreCreateMutex();
  Serial.print("RFID reader ");
  rfid.PCD_DumpVersionToSerial();  // should print a version (0x91/0x92); 0x00 or 0xFF = wiring problem

  scale1.begin(HX1_DT_PIN, HX1_SCK_PIN);
  scale2.begin(HX2_DT_PIN, HX2_SCK_PIN);
  scale1.set_scale(CALIBRATION_FACTOR_1);
  scale2.set_scale(CALIBRATION_FACTOR_2);
  Serial.println("Taring scales (keep both empty)...");
  delay(1000);
  scale1.tare(10);
  scale2.tare(10);
  Serial.println("Scales ready");

  connectWiFi();
  syncTime();

  xTaskCreatePinnedToCore(weightTask, "weight", 8192, NULL, 1, NULL, 0);
  Serial.println("Scan a card...");
}

void loop() {
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) {
    delay(50);
    return;
  }

  String uidColon = uidToString(rfid.uid, true);
  String uidKey   = uidToString(rfid.uid, false);

  if (uidColon == lastUid && millis() - lastScanMs < SAME_CARD_DELAY_MS) {
    rfid.PICC_HaltA();
    rfid.PCD_StopCrypto1();
    return;
  }
  lastUid = uidColon;
  lastScanMs = millis();

  MFRC522::PICC_Type piccType = rfid.PICC_GetType(rfid.uid.sak);
  String cardType = String(rfid.PICC_GetTypeName(piccType));
  String timestamp = getTimestamp();

  Serial.println("----------------");
  Serial.println("UID:  " + uidColon);
  Serial.println("Type: " + cardType);
  Serial.println("Time: " + timestamp);

  if (timestamp.length() == 0) {
    Serial.println("No valid time, scan skipped");
  } else if (sendBadgeToFirebase(uidColon, uidKey, cardType, timestamp)) {
    Serial.println("Badge saved to Firebase");
  } else {
    Serial.println("Failed to save badge");
  }

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
}
