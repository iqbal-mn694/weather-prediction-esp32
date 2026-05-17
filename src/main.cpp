#include <Arduino.h>
#include <WiFi.h>
#include <Wire.h>
#include <DHT.h>
#include <LiquidCrystal_I2C.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>

// ═══════════════
//  Configuration
// ═══════════════

// WiFi & MQTT
#define WIFI_SSID       "Wokwi-GUEST"
#define WIFI_PASSWORD   ""
#define MQTT_BROKER     "mqtt-dashboard.com"
#define MQTT_PORT       1883
#define TOPIC_REQUEST   "tasik/weather/request"
#define TOPIC_RESPONSE  "tasik/weather/prediction"

// Pin
#define DHTPIN   19
#define DHTTYPE  DHT22
#define WIND_PIN 15

// Model
#define WINDOW_SIZE  7
#define NUM_FEATURES 4

// Interval (ms)
#define INTERVAL_SENSOR    2000
#define INTERVAL_SEND      5000
#define INTERVAL_LCD        500
#define INTERVAL_RECONNECT 3000

// ═════════════════════════
//  OBJECT & GLOBAL VARIABLES
// ═════════════════════════

DHT              dht(DHTPIN, DHTTYPE);
LiquidCrystal_I2C lcd(0x27, 16, 2);
WiFiClient       espClient;
PubSubClient     mqttClient(espClient);

// Buffer sliding window untuk data sekuens LSTM
float inputBuffer[WINDOW_SIZE][NUM_FEATURES];

// State sensor terkini
struct SensorData {
  float temp  = 0, hum = 0, wind = 0;
  bool  valid = false;
} sensor;

float lastRainPred = 0.0f;

// Timestamp non-blocking
unsigned long tSensor    = 0;
unsigned long tSend      = 0;
unsigned long tLcd       = 0;
unsigned long tReconnect = 0;

// ═════════════════
//  MQTT FUNCTIONS
// ═════════════════

// Dipanggil saat pesan masuk dari broker
void onMessage(char* topic, byte* payload, unsigned int length) {
  StaticJsonDocument<200> doc;
  if (deserializeJson(doc, payload, length)) {
    Serial.println("[MQTT] Gagal parse JSON!");
    return;
  }

  lastRainPred = doc["prediction_mm"].as<float>();
  Serial.printf("[MQTT] Prediksi: %.2f mm\n", lastRainPred);

  // Update LCD baris 2 langsung saat prediksi tiba
  lcd.setCursor(0, 1);
  lcd.printf("Pred:%-4.2f mm", lastRainPred);
}

// Reconnect non-blocking: hanya dicoba setelah interval berlalu
void reconnectMQTT() {
  if (millis() - tReconnect < INTERVAL_RECONNECT) return;
  tReconnect = millis();

  String id = "ESP32_" + String(random(0xFFFF), HEX);
  Serial.printf("[MQTT] Reconnect sebagai %s... ", id.c_str());

  if (mqttClient.connect(id.c_str())) {
    Serial.println("OK");
    mqttClient.subscribe(TOPIC_RESPONSE);
  } else {
    Serial.printf("Gagal (rc=%d)\n", mqttClient.state());
  }
}

// ═══════════════════════════
//  SENSOR & BUFFER FUNCTIONS
// ═══════════════════════════

// Geser buffer ke kiri dan tambahkan data terbaru di akhir
void pushBuffer(float t, float h, float w, float r) {
  memmove(inputBuffer, inputBuffer[1],
          sizeof(float) * (WINDOW_SIZE - 1) * NUM_FEATURES);
  inputBuffer[WINDOW_SIZE - 1][0] = t;
  inputBuffer[WINDOW_SIZE - 1][1] = h;
  inputBuffer[WINDOW_SIZE - 1][2] = w;
  inputBuffer[WINDOW_SIZE - 1][3] = r;
}

// Baca sensor; perbarui state global jika valid
void readSensor() {
  float t = dht.readTemperature();
  float h = dht.readHumidity();

  if (isnan(t) || isnan(h)) {
    sensor.valid = false;
    Serial.println("[Sensor] Baca gagal!");
    return;
  }

  sensor.temp  = t;
  sensor.hum   = h;
  sensor.wind  = (analogRead(WIND_PIN) / 4095.0f) * 20.0f;
  sensor.valid = true;

  Serial.printf("[Sensor] T=%.1f°C  H=%.1f%%  W=%.1fm/s\n",
                sensor.temp, sensor.hum, sensor.wind);
}

// ══════════════
//  LCD FUNCTION
// ══════════════

// Tampilkan data sensor di baris 1
void updateLCD() {
  lcd.setCursor(0, 0);
  if (sensor.valid)
    lcd.printf("T:%2d H:%2d W:%2d  ",
               (int)sensor.temp, (int)sensor.hum, (int)sensor.wind);
  else
    lcd.print("Sensor Error... ");
}

// ═══════════════════════
//  MQTT PUBLISH FUNCTION
// ═══════════════════════

void publishSensorData() {
  pushBuffer(sensor.temp, sensor.hum, sensor.wind, 0);

  StaticJsonDocument<1024> doc;
  JsonArray seq = doc.createNestedArray("data_sequence");
  for (int i = 0; i < WINDOW_SIZE; i++) {
    JsonArray row = seq.createNestedArray();
    for (int j = 0; j < NUM_FEATURES; j++)
      row.add(inputBuffer[i][j]);
  }

  char buf[1024];
  serializeJson(doc, buf);
  mqttClient.publish(TOPIC_REQUEST, buf);
  Serial.println("[MQTT] Data terkirim, menunggu prediksi...");
}

// ═══════
//  SETUP
// ═══════

void setup() {
  Serial.begin(115200);
  delay(500);

  // LCD
  Wire.begin(1, 2);
  lcd.init();
  lcd.backlight();
  lcd.setCursor(0, 0); lcd.print("Init System...  ");
  lcd.setCursor(0, 1); lcd.print("                ");

  // DHT
  dht.begin();

  // MQTT client
  mqttClient.setServer(MQTT_BROKER, MQTT_PORT);
  mqttClient.setCallback(onMessage);
  mqttClient.setKeepAlive(30);

  // WiFi (blocking, maks 15 detik)
  Serial.print("[WiFi] Menghubungkan");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) {
    delay(300); Serial.print(".");
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\n[WiFi] OK: " + WiFi.localIP().toString());
    lcd.setCursor(0, 0); lcd.print("WiFi OK!        ");
  } else {
    Serial.println("\n[WiFi] Gagal, lanjut offline");
    lcd.setCursor(0, 0); lcd.print("WiFi Gagal!     ");
  }

  // Isi buffer awal dengan nilai default
  for (int i = 0; i < WINDOW_SIZE; i++) {
    inputBuffer[i][0] = 28.0f;  
    inputBuffer[i][1] = 70.0f;  
    inputBuffer[i][2] =  2.0f;  
    inputBuffer[i][3] =  0.0f; 
  }

  delay(1000);
  lcd.setCursor(0, 0); lcd.print("Menunggu Sensor ");
  lcd.setCursor(0, 1); lcd.print("Pred: -- mm");
}

// ══════
//  LOOP
// ══════

void loop() {
  // Jaga koneksi MQTT (non-blocking)
  if (!mqttClient.connected()) reconnectMQTT();
  mqttClient.loop();

  unsigned long now = millis();

  // Baca sensor
  if (now - tSensor >= INTERVAL_SENSOR) {
    tSensor = now;
    readSensor();
  }

  // Kirim ke MQTT
  if (now - tSend >= INTERVAL_SEND && sensor.valid && mqttClient.connected()) {
    tSend = now;
    publishSensorData();
  }

  // Refresh LCD baris 1
  if (now - tLcd >= INTERVAL_LCD) {
    tLcd = now;
    updateLCD();
  }
}
