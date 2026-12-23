// CLASSCAST cloud display - open this sketch in Arduino IDE.
// Keep the supplied header files in this same SmartClassroom folder.
#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <MD_Parola.h>
#include <MD_MAX72xx.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <time.h>
#include "firebase_roots.h"
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

#if __has_include("classcast_config.h")
#include "classcast_config.h"
#else
#include "config.example.h"
#define CLASSCAST_CONFIG_MISSING
#endif

// FC16_HW fits most four-in-one MAX7219 modules. Change to GENERIC_HW if needed.
// Software SPI honors the pin definitions above and keeps display access on one task.
MD_Parola matrix(MD_MAX72XX::FC16_HW, MATRIX_DATA_PIN, MATRIX_CLK_PIN, MATRIX_CS_PIN, MATRIX_MODULES);
Preferences preferences;
constexpr size_t TEXT_CAPACITY = 513;
constexpr uint32_t POLL_INTERVAL_MS = 3000;
struct DisplayUpdate {
  uint32_t revision;
  uint16_t speed;
  uint8_t brightness;
  char text[TEXT_CAPACITY];
};
// Explicit prototypes for Arduino sketch preprocessing.
String urlEncode(const String &value);
bool ensureToken();
bool beginRequest(HTTPClient &http, WiFiClientSecure &client, const String &path);
bool fetchUpdate(DisplayUpdate &update);
void acknowledge(uint32_t revision);
const char *wifiFailureHint(uint8_t reason);
void onClasscastWiFiEvent(WiFiEvent_t event, WiFiEventInfo_t info);
void reportConfiguredHotspot();
void networkTask(void *parameter);
void setup();
void loop();

QueueHandle_t displayQueue = nullptr;
QueueHandle_t acknowledgementQueue = nullptr;
char currentText[TEXT_CAPACITY] = "CLASSCAST - Connecting to Wi-Fi";
uint16_t currentSpeed = 65;
uint8_t currentBrightness = 3;
bool cacheAvailable = false;

String idToken, refreshToken;
unsigned long tokenStarted = 0;
Preferences authPreferences;

String urlEncode(const String &value) {
  const char *hex="0123456789ABCDEF"; String encoded;
  for (size_t i=0; i<value.length(); i++) {
    const unsigned char c=value[i];
    if (isalnum(c) || c=='-' || c=='_' || c=='.' || c=='~') encoded += char(c);
    else { encoded += '%'; encoded += hex[c>>4]; encoded += hex[c&15]; }
  }
  return encoded;
}

bool ensureToken() {
  if (!idToken.isEmpty() && millis()-tokenStarted < 3000000UL) return true;
  WiFiClientSecure client; client.setCACert(FIREBASE_ROOT_CERTIFICATES);
  HTTPClient http; http.setTimeout(8000); http.setConnectTimeout(8000);
  if (!http.begin(client,String("https://securetoken.googleapis.com/v1/token?key=")+FIREBASE_API_KEY)) return false;
  http.addHeader("Content-Type","application/x-www-form-urlencoded");
  int status=http.POST(String("grant_type=refresh_token&refresh_token=")+urlEncode(refreshToken));
  if (status!=200) { Serial.printf("Firebase token refresh failed: HTTP %d. Check pairing and Auth setup.\n",status); http.end(); return false; }
  JsonDocument doc; auto error=deserializeJson(doc,http.getString()); http.end();
  if (error || !doc["id_token"].is<const char*>() || !doc["refresh_token"].is<const char*>() || String(doc["user_id"].as<const char*>())!=FIREBASE_DEVICE_UID) return false;
  idToken=doc["id_token"].as<String>();
  String nextRefresh=doc["refresh_token"].as<String>();
  if (nextRefresh!=refreshToken) { refreshToken=nextRefresh; authPreferences.putString("refresh",refreshToken); }
  tokenStarted=millis(); return true;
}

bool beginRequest(HTTPClient &http, WiFiClientSecure &client, const String &path) {
  if (!ensureToken()) return false;
  client.setCACert(FIREBASE_ROOT_CERTIFICATES);
  http.setConnectTimeout(8000); http.setTimeout(8000); http.setReuse(false);
  return http.begin(client,String(FIREBASE_DATABASE_URL)+path+".json?auth="+urlEncode(idToken));
}

bool fetchUpdate(DisplayUpdate &update) {
  WiFiClientSecure client;
  HTTPClient http;
  if (!beginRequest(http, client, "/classcast/state/current")) return false;
  const int status = http.GET();
  if (status != HTTP_CODE_OK) {
    Serial.printf("Message fetch failed (HTTP %d). Keeping the previous message.\n", status);
    if (status==401) idToken="";
    http.end();
    return false;
  }
  if (http.getSize() > 2048) { http.end(); return false; }
  const String payload = http.getString();
  http.end();
  if (payload.length() > 2048) return false;
  JsonDocument document;
  const auto error = deserializeJson(document, payload);
  if (error || !document["revision"].is<uint32_t>() || !document["text"].is<const char *>() || !document["speed"].is<uint16_t>() || !document["brightness"].is<uint8_t>()) {
    Serial.println("Invalid server response. Keeping the previous message.");
    return false;
  }
  const char *text = document["text"];
  const size_t length = strlen(text);
  const uint16_t speed = document["speed"];
  const uint8_t brightness = document["brightness"];
  if (!length || length >= TEXT_CAPACITY || speed < 30 || speed > 150 || brightness > 15) return false;
  for (size_t i = 0; i < length; ++i) if (text[i] < 32 || text[i] > 126) return false;
  update.revision = document["revision"];
  update.speed = speed;
  update.brightness = brightness;
  strlcpy(update.text, text, TEXT_CAPACITY);
  return true;
}

void acknowledge(uint32_t revision) {
  WiFiClientSecure client;
  HTTPClient http;
  if (!beginRequest(http, client, String("/classcast/deviceStatus/")+FIREBASE_DEVICE_UID)) return;
  http.addHeader("Content-Type", "application/json");
  JsonDocument document;
  document["ackRevision"] = revision;
  document["lastSeen"][".sv"] = "timestamp";
  document["rssi"] = WiFi.RSSI();
  String payload;
  serializeJson(document, payload);
  const int status = http.PUT(payload);
  if (status != HTTP_CODE_OK) Serial.printf("Acknowledgement failed (HTTP %d); will retry.\n", status);
  http.end();
}

// Wi-Fi event logs distinguish radio/authentication/DHCP failures from Firebase.
const char *wifiFailureHint(uint8_t reason) {
  switch (reason) {
    case WIFI_REASON_NO_AP_FOUND: return "Hotspot not found: check exact SSID, range and 2.4 GHz.";
    case WIFI_REASON_AUTH_FAIL: return "Authentication rejected: check password and hotspot security mode.";
    case WIFI_REASON_AUTH_EXPIRE: return "Authentication timed out: check signal and hotspot security mode.";
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT: return "Security handshake timed out: check password; test WPA2-Personal mode.";
    case WIFI_REASON_BEACON_TIMEOUT: return "Hotspot signal lost or hotspot switched off.";
    default: return "Record this disconnect reason for diagnosis.";
  }
}

void onClasscastWiFiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
  if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED) {
    Serial.println("[WiFi] Associated with hotspot. Waiting for DHCP address...");
  } else if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
    Serial.printf("[WiFi] CONNECTED. IP=%s, RSSI=%d dBm\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
  } else if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    const uint8_t reason = info.wifi_sta_disconnected.reason;
    Serial.printf("[WiFi] DISCONNECTED. reason=%u: %s\n", reason, wifiFailureHint(reason));
  } else if (event == ARDUINO_EVENT_WIFI_STA_LOST_IP) {
    Serial.println("[WiFi] DHCP address lost. Waiting for the hotspot to assign one.");
  }
}

void reportConfiguredHotspot() {
  Serial.printf("[WiFi] Looking for configured hotspot: %s\n", WIFI_SSID);
#if (defined(CONFIG_ESP_WIFI_ENABLE_WPA3_SAE) && CONFIG_ESP_WIFI_ENABLE_WPA3_SAE) || (defined(CONFIG_ESP32_WIFI_ENABLE_WPA3_SAE) && CONFIG_ESP32_WIFI_ENABLE_WPA3_SAE)
  Serial.println("[WiFi] This SDK includes WPA3-SAE support.");
#else
  Serial.println("[WiFi] WPA3-SAE is not enabled in this SDK. Use WPA2-Personal on the hotspot.");
#endif
  const int count = WiFi.scanNetworks(false, true);
  bool found = false;
  for (int index = 0; index < count; ++index) {
    if (WiFi.SSID(index) == WIFI_SSID) {
      found = true;
      Serial.printf("[WiFi] Target found. channel=%d, RSSI=%d dBm, authMode=%d\n", WiFi.channel(index), WiFi.RSSI(index), static_cast<int>(WiFi.encryptionType(index)));
    }
  }
  if (!found) Serial.println("[WiFi] Configured SSID was not seen in the scan. Check the exact name and hotspot visibility. Connection will still be attempted.");
  WiFi.scanDelete();
}

// HTTP and Wi-Fi run on the other core, so timeouts do not freeze scrolling.
// Queues transfer complete messages. Only loop() ever touches the matrix or NVS.
void networkTask(void *) {
  authPreferences.begin("classcast-auth",false);
  refreshToken=FIREBASE_REFRESH_TOKEN;
  if (authPreferences.getString("uid","")==FIREBASE_DEVICE_UID) refreshToken=authPreferences.getString("refresh",refreshToken);
  else { authPreferences.putString("uid",FIREBASE_DEVICE_UID); authPreferences.putString("refresh",refreshToken); }
  WiFi.mode(WIFI_STA);
  WiFi.onEvent(onClasscastWiFiEvent);
  WiFi.setAutoReconnect(true);
  WiFi.setSleep(false);
  reportConfiguredHotspot();
  Serial.println("[WiFi] Connecting to configured hotspot...");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  uint32_t lastQueuedRevision = UINT32_MAX;
  uint32_t appliedRevision = 0;
  bool hasAppliedRevision = false;
  unsigned long lastReconnect = millis();
  unsigned long lastClockLog = 0;
  bool clockSyncStarted = false;
  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      if (millis() - lastReconnect > 30000) {
        Serial.println("Reconnecting to Wi-Fi. Previous message remains on the display.");
        WiFi.reconnect();
        lastReconnect = millis();
      }
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }
    if (!clockSyncStarted) {
      configTime(0, 0, "time.google.com", "pool.ntp.org");
      clockSyncStarted = true;
      Serial.println("[Cloud] Wi-Fi is connected. Synchronizing time before HTTPS...");
    }
    if (time(nullptr) < 1700000000) {
      if (millis() - lastClockLog > 10000) {
        Serial.println("[Cloud] Waiting for internet/NTP time. Wi-Fi is connected; Firebase HTTPS has not started yet.");
        lastClockLog = millis();
      }
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }
    DisplayUpdate update;
    if (fetchUpdate(update) && update.revision != lastQueuedRevision) {
      xQueueOverwrite(displayQueue, &update);
      lastQueuedRevision = update.revision;
    }
    uint32_t receivedRevision;
    if (xQueueReceive(acknowledgementQueue, &receivedRevision, 0) == pdTRUE) {
      appliedRevision = receivedRevision;
      hasAppliedRevision = true;
    }
    // Repeat the last applied acknowledgement, including after a server restart.
    if (hasAppliedRevision) acknowledge(appliedRevision);
    vTaskDelay(pdMS_TO_TICKS(POLL_INTERVAL_MS));
  }
}

void setup() {
  Serial.begin(115200);
  matrix.begin();
  cacheAvailable = preferences.begin("classcast", false);
  if (cacheAvailable) {
    const String saved = preferences.getString("text", "");
    if (saved.length() > 0 && saved.length() < TEXT_CAPACITY) strlcpy(currentText, saved.c_str(), TEXT_CAPACITY);
    currentSpeed = constrain(preferences.getUShort("speed", 65), 30, 150);
    currentBrightness = constrain(preferences.getUChar("brightness", 3), 0, 15);
  } else Serial.println("NVS unavailable; messages will not survive a power cycle.");
  matrix.setIntensity(currentBrightness);
  matrix.displayClear();
  matrix.displayText(currentText, PA_LEFT, currentSpeed, 500, PA_SCROLL_LEFT, PA_SCROLL_LEFT);

#ifdef CLASSCAST_CONFIG_MISSING
  Serial.println("Configuration missing. Download classcast_config.h from CLASSCAST Device setup, add Wi-Fi details, then upload again.");
  strlcpy(currentText, "CLASSCAST - Add classcast_config.h and upload again", TEXT_CAPACITY);
  matrix.displayReset();
  return;
#endif

  displayQueue = xQueueCreate(1, sizeof(DisplayUpdate));
  acknowledgementQueue = xQueueCreate(1, sizeof(uint32_t));
  if (!displayQueue || !acknowledgementQueue || xTaskCreatePinnedToCore(networkTask, "classcast_net", 8192, nullptr, 1, nullptr, 0) != pdPASS) {
    Serial.println("Could not start network task. Restart the ESP32.");
    return;
  }
  Serial.println("CLASSCAST ready. Waiting for Wi-Fi and a classroom message.");
}

void loop() {
  DisplayUpdate update;
  if (displayQueue && xQueueReceive(displayQueue, &update, 0) == pdTRUE) {
    const bool changed = strcmp(currentText, update.text) != 0 || currentSpeed != update.speed || currentBrightness != update.brightness;
    strlcpy(currentText, update.text, TEXT_CAPACITY);
    currentSpeed = update.speed;
    currentBrightness = update.brightness;
    matrix.displayClear();
    matrix.setIntensity(currentBrightness);
    matrix.displayText(currentText, PA_LEFT, currentSpeed, 500, PA_SCROLL_LEFT, PA_SCROLL_LEFT);
    // Write only on content/settings changes, never on each heartbeat.
    if (changed && cacheAvailable) {
      preferences.putString("text", currentText);
      preferences.putUShort("speed", currentSpeed);
      preferences.putUChar("brightness", currentBrightness);
    }
    xQueueOverwrite(acknowledgementQueue, &update.revision);
    Serial.printf("Loaded classroom update %lu into the display.\n", static_cast<unsigned long>(update.revision));
  }
  if (matrix.displayAnimate()) matrix.displayReset();
  delay(1);
}
