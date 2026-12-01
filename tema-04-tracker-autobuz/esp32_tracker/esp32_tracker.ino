#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>

// ================= CONFIGURATIE (NU URCATI PAROLELE PE GITHUB) =================
static const char* WIFI_SSID     = "DIGI-3MxU";
static const char* WIFI_PASSWORD = "parola-mea";

static const char* MQTT_SERVER   = "control.aut.utcluj.ro";
static const int   MQTT_PORT     = 11188;
static const char* STUDENT_ID    = "Florin-Pop"; // acelasi ca in STUDENT_ID din Java

static const int  LED_PIN        = 8;
static const bool LED_ACTIVE_LOW = true;
static const int  BOOT_BUTTON_PIN = 9;

static const TickType_t DEBOUNCE_TICKS = pdMS_TO_TICKS(250);
// ==============================================================================

struct TrackerState {
  bool hasVehicle = false;
  int distanceM = -1;
  int etaSec = -1;
  bool stale = true;
  bool boardedConfirmed = false;
  char line[16] = "-";
  char stop[48] = "-";
};

static TrackerState g_state;
static portMUX_TYPE g_stateMux = portMUX_INITIALIZER_UNLOCKED;

static QueueHandle_t g_bootQueue = nullptr;
static volatile TickType_t g_lastIsrTick = 0;

static WiFiClient g_wifiClient;
static PubSubClient g_mqttClient(g_wifiClient);

static char g_topicConfig[64];
static char g_topicStatus[64];
static char g_topicBoarded[64];

static void setLedPhysical(bool on) {
  if (LED_ACTIVE_LOW) {
    digitalWrite(LED_PIN, on ? LOW : HIGH);
  } else {
    digitalWrite(LED_PIN, on ? HIGH : LOW);
  }
}

void IRAM_ATTR onBootButtonISR() {
  TickType_t now = xTaskGetTickCountFromISR();
  if ((now - g_lastIsrTick) >= DEBOUNCE_TICKS) {
    g_lastIsrTick = now;
    uint8_t ev = 1;
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    xQueueSendFromISR(g_bootQueue, &ev, &xHigherPriorityTaskWoken);
    if (xHigherPriorityTaskWoken == pdTRUE) {
      portYIELD_FROM_ISR();
    }
  }
}

static void handleMqttMessage(char* topic, byte* payload, unsigned int length) {
  StaticJsonDocument<384> doc;
  DeserializationError err = deserializeJson(doc, payload, length);
  if (err) {
    Serial.printf("Eroare JSON MQTT pe %s: %s\n", topic, err.c_str());
    return;
  }

  portENTER_CRITICAL(&g_stateMux);
  if (strcmp(topic, g_topicConfig) == 0) {
    strlcpy(g_state.line, doc["line"] | "-", sizeof(g_state.line));
    strlcpy(g_state.stop, doc["stopName"] | "-", sizeof(g_state.stop));
    g_state.boardedConfirmed = false;
  } else if (strcmp(topic, g_topicStatus) == 0) {
    g_state.hasVehicle = doc["hasVehicle"] | false;
    g_state.distanceM  = doc["distanceM"] | -1;
    g_state.etaSec     = doc["etaSec"] | -1;
    g_state.stale      = doc["stale"] | true;
  }
  portEXIT_CRITICAL(&g_stateMux);
}

static void ensureWiFiConnected() {
  if (WiFi.status() == WL_CONNECTED) return;

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.printf("Conectare la Wi-Fi (%s)", WIFI_SSID);

  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 40) {
    vTaskDelay(pdMS_TO_TICKS(500));
    Serial.print(".");
    attempts++;
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("\nWi-Fi conectat! IP: %s\n", WiFi.localIP().toString().c_str());
  } else {
    Serial.println("\nWi-Fi indisponibil, reincerc...");
  }
}

static void ensureMqttConnected() {
  if (g_mqttClient.connected() || WiFi.status() != WL_CONNECTED) return;

  String clientId = "esp32c3-tracker-" + String((uint32_t)ESP.getEfuseMac(), HEX);
  if (g_mqttClient.connect(clientId.c_str())) {
    g_mqttClient.subscribe(g_topicConfig, 1);
    g_mqttClient.subscribe(g_topicStatus, 1);
    Serial.printf("MQTT conectat. Subscris la %s si %s\n", g_topicConfig, g_topicStatus);
  } else {
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}

static void taskNetworkMqtt(void* pvParameters) {
  (void)pvParameters;
  g_mqttClient.setServer(MQTT_SERVER, MQTT_PORT);
  g_mqttClient.setCallback(handleMqttMessage);

  for (;;) {
    ensureWiFiConnected();
    ensureMqttConnected();

    if (g_mqttClient.connected()) {
      g_mqttClient.loop();
    }

    uint8_t bootEvent = 0;
    if (xQueueReceive(g_bootQueue, &bootEvent, 0) == pdTRUE) {
      TrackerState snapshot;
      portENTER_CRITICAL(&g_stateMux);
      g_state.boardedConfirmed = true;
      snapshot = g_state;
      portEXIT_CRITICAL(&g_stateMux);

      StaticJsonDocument<256> outDoc;
      outDoc["event"] = "boarded";
      outDoc["line"] = snapshot.line;
      outDoc["stop"] = snapshot.stop;
      outDoc["distanceM"] = snapshot.distanceM;
      outDoc["etaSec"] = snapshot.etaSec;
      outDoc["uptimeMs"] = millis();

      char buffer[256];
      size_t n = serializeJson(outDoc, buffer, sizeof(buffer));

      if (g_mqttClient.connected()) {
        g_mqttClient.publish(g_topicBoarded, (const uint8_t*)buffer, n, true);
        Serial.printf("Publicat confirmare BOOT pe %s: %s\n", g_topicBoarded, buffer);
      } else {
        Serial.println("Buton BOOT apasat, dar MQTT este deconectat.");
      }
    }

    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

static void taskLedIndicator(void* pvParameters) {
  (void)pvParameters;
  TickType_t lastWakeTime = xTaskGetTickCount();
  const TickType_t period = pdMS_TO_TICKS(50);
  uint32_t tickCounter = 0;

  for (;;) {
    vTaskDelayUntil(&lastWakeTime, period);
    tickCounter++;

    TrackerState s;
    portENTER_CRITICAL(&g_stateMux);
    s = g_state;
    portEXIT_CRITICAL(&g_stateMux);

    if (s.boardedConfirmed) {
      // Confirmare urcare: dublu-clipire ciclica la fiecare 1.5s
      int phase = tickCounter % 30;
      bool on = (phase == 0 || phase == 1 || phase == 4 || phase == 5);
      setLedPhysical(on);
      continue;
    }

    if (!s.hasVehicle || s.stale || s.distanceM < 0) {
      setLedPhysical(false);
      continue;
    }

    if (s.distanceM <= 300) {
      // Foarte aproape (<= 300m): clipire rapida (la fiecare 100ms -> 2 tick-uri)
      setLedPhysical(((tickCounter / 2) % 2) == 0);
    } else if (s.distanceM <= 1000) {
      // Se apropie (301m - 1000m): clipire medie (la fiecare 400ms -> 8 tick-uri)
      setLedPhysical(((tickCounter / 8) % 2) == 0);
    } else {
      // Depart (> 1000m): clipire lenta (la fiecare 1000ms -> 20 tick-uri)
      setLedPhysical(((tickCounter / 20) % 2) == 0);
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(300);

  snprintf(g_topicConfig, sizeof(g_topicConfig), "ssatr/%s/config", STUDENT_ID);
  snprintf(g_topicStatus, sizeof(g_topicStatus), "ssatr/%s/status", STUDENT_ID);
  snprintf(g_topicBoarded, sizeof(g_topicBoarded), "ssatr/%s/boarded", STUDENT_ID);

  pinMode(LED_PIN, OUTPUT);
  setLedPhysical(false);

  pinMode(BOOT_BUTTON_PIN, INPUT_PULLUP);
  g_bootQueue = xQueueCreate(8, sizeof(uint8_t));
  attachInterrupt(digitalPinToInterrupt(BOOT_BUTTON_PIN), onBootButtonISR, FALLING);

  xTaskCreate(taskNetworkMqtt, "taskNetworkMqtt", 4096, nullptr, 3, nullptr);
  xTaskCreate(taskLedIndicator, "taskLedIndicator", 2048, nullptr, 2, nullptr);
}

void loop() {
  // Totul ruleaza in taskuri FreeRTOS
  vTaskDelay(pdMS_TO_TICKS(1000));
}