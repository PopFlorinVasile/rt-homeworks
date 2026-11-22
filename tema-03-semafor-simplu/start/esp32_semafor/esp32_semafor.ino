// Semafor pentru pietoni, cu buton, pe ESP32-C3 Super Mini.
//
// Placa este controlerul semaforului; lămpile sunt desenate de dashboard, care
// le aprinde după mesajele "lights" publicate de placă. Patru activități:
//
//   ISR buton BOOT ----+
//                      +--(coada butonului)--> task sporadic
//   command_received --+   (BUTTON)                 |
//                                                   v
//                                         [ starea semaforului ] <-- mutex
//                                            ^          |
//                                            |          v
//                         task periodic de control   task periodic de ieșire
//                         (fazele, T = 100 ms)       (lămpile, T = 500 ms) --> lights
//
// Gata implementate (nu trebuie modificate):
//   config.h         setările: Wi-Fi, broker, STUDENT, pinii, perioadele, duratele fazelor
//   connection.h/cpp Wi-Fi, ora exactă (SNTP), clientul MQTT, mqtt_publish(), epoch_ms()
//
// Așa cum este, schița se conectează la Wi-Fi și la broker și afișează pe
// Serial comenzile primite. Restul îl scrieți voi: TODO 0 ... TODO 3.
//
// Placa: ESP32C3 Dev Module, USB CDC On Boot: Enabled. Serial Monitor: 115200 baud.

#include "config.h"
#include "connection.h"
#include <string.h>

// Fazele semaforului (vezi tabelul și diagrama din README.md). Numele din
// PHASE_NAMES sunt cele din mesajul "lights", în aceeași ordine ca în enum.
enum Phase { CAR_GREEN, CAR_YELLOW, ALL_RED, PED_GREEN };
const char* const PHASE_NAMES[] = {"CAR_GREEN", "CAR_YELLOW", "ALL_RED", "PED_GREEN"};

// Culorile unei lămpi, cu numele din mesajul "lights".
enum Light { RED, YELLOW, GREEN };
const char* const LIGHT_NAMES[] = {"RED", "YELLOW", "GREEN"};

// --- TODO 0: Tipuri, stare partajată, mutex, coadă, taskuri ---

struct TrafficState {
  Phase phase;
  uint32_t phase_entered_ms;
  bool ped_request;
};

struct ButtonPressEvent {
  uint32_t press_ms;
};

static SemaphoreHandle_t state_mutex = nullptr;
static QueueHandle_t button_queue = nullptr;

static TrafficState g_state = {
  CAR_GREEN,
  0,
  false
};

static void task_control(void *pvParameters);
static void task_output(void *pvParameters);
static void task_button(void *pvParameters);
static void IRAM_ATTR button_isr(void);

// --- TODO 1: Task periodic de control (100 ms) ---

static void task_control(void *pvParameters) {
  (void)pvParameters;

  TickType_t last_wake_time = xTaskGetTickCount();
  const TickType_t period_ticks = pdMS_TO_TICKS(CONTROL_PERIOD_MS);

  while (true) {
    vTaskDelayUntil(&last_wake_time, period_ticks);

    uint32_t now_ms = millis();
    bool phase_changed = false;
    Phase new_phase = CAR_GREEN;

    if (xSemaphoreTake(state_mutex, portMAX_DELAY) == pdTRUE) {
      uint32_t elapsed = now_ms - g_state.phase_entered_ms;

      switch (g_state.phase) {
        case CAR_GREEN:
          if (elapsed >= CAR_GREEN_MIN_MS && g_state.ped_request) {
            g_state.phase = CAR_YELLOW;
            g_state.phase_entered_ms = now_ms;
            phase_changed = true;
            new_phase = g_state.phase;
          }
          break;

        case CAR_YELLOW:
          if (elapsed >= CAR_YELLOW_MS) {
            g_state.phase = ALL_RED;
            g_state.phase_entered_ms = now_ms;
            phase_changed = true;
            new_phase = g_state.phase;
          }
          break;

        case ALL_RED:
          if (elapsed >= ALL_RED_MS) {
            g_state.phase = PED_GREEN;
            g_state.phase_entered_ms = now_ms;
            g_state.ped_request = false;  // cererea se șterge la intrarea în PED_GREEN
            phase_changed = true;
            new_phase = g_state.phase;
          }
          break;

        case PED_GREEN:
          if (elapsed >= PED_GREEN_MS) {
            g_state.phase = CAR_GREEN;
            g_state.phase_entered_ms = now_ms;
            phase_changed = true;
            new_phase = g_state.phase;
          }
          break;
      }

      xSemaphoreGive(state_mutex);
    }

    if (phase_changed) {
      Serial.printf("[control] fază nouă: %s\n", PHASE_NAMES[new_phase]);
    }
  }
}

// --- TODO 2: Task periodic de ieșire (500 ms) ---

static uint8_t compute_ped_countdown_sec(Phase phase, uint32_t elapsed_ms) {
  if (phase != PED_GREEN || elapsed_ms >= PED_GREEN_MS) {
    return 0;
  }
  uint32_t remaining_ms = PED_GREEN_MS - elapsed_ms;
  uint32_t sec = (remaining_ms + 999U) / 1000U;
  uint32_t max_sec = (PED_GREEN_MS + 999U) / 1000U;
  if (sec > max_sec) {
    sec = max_sec;
  }
  return (uint8_t)sec;
}

static void get_lights_for_phase(Phase phase, Light &car_light, Light &ped_light) {
  switch (phase) {
    case CAR_GREEN:
      car_light = GREEN;
      ped_light = RED;
      break;
    case CAR_YELLOW:
      car_light = YELLOW;
      ped_light = RED;
      break;
    case ALL_RED:
      car_light = RED;
      ped_light = RED;
      break;
    case PED_GREEN:
      car_light = RED;
      ped_light = GREEN;
      break;
  }
}

static void task_output(void *pvParameters) {
  (void)pvParameters;

  TickType_t last_wake_time = xTaskGetTickCount();
  const TickType_t period_ticks = pdMS_TO_TICKS(OUTPUT_PERIOD_MS);

  while (true) {
    vTaskDelayUntil(&last_wake_time, period_ticks);

    TrafficState local_state = {CAR_GREEN, 0, false};
    if (xSemaphoreTake(state_mutex, portMAX_DELAY) == pdTRUE) {
      local_state = g_state;
      xSemaphoreGive(state_mutex);
    }

    uint32_t now_ms = millis();
    uint32_t elapsed = now_ms - local_state.phase_entered_ms;

    Light car_light = RED;
    Light ped_light = RED;
    get_lights_for_phase(local_state.phase, car_light, ped_light);

    uint8_t countdown = compute_ped_countdown_sec(local_state.phase, elapsed);
    uint8_t wait_flag = local_state.ped_request ? 1 : 0;

    // LED-ul plăcii (activ pe LOW): aprins cât timp lampa AȘTEPTAȚI e aprinsă
    digitalWrite(LED_PIN, local_state.ped_request ? LOW : HIGH);

    char payload[160];
    snprintf(
      payload,
      sizeof(payload),
      "%s;%llu;%s;%s;%s;%u;%u",
      DEVICE_ID,
      (unsigned long long)epoch_ms(),
      PHASE_NAMES[local_state.phase],
      LIGHT_NAMES[car_light],
      LIGHT_NAMES[ped_light],
      (unsigned)wait_flag,
      (unsigned)countdown
    );

    mqtt_publish("lights", payload);
  }
}

// --- TODO 3: ISR buton BOOT, comandă MQTT și task sporadic ---

static void IRAM_ATTR button_isr(void) {
  ButtonPressEvent evt;
  TickType_t ticks = xTaskGetTickCountFromISR();
  evt.press_ms = (uint32_t)(ticks * portTICK_PERIOD_MS);

  BaseType_t woken = pdFALSE;
  xQueueSendFromISR(button_queue, &evt, &woken);
  portYIELD_FROM_ISR(woken);
}

static void task_button(void *pvParameters) {
  (void)pvParameters;

  bool has_accepted = false;
  uint32_t last_accepted_ms = 0;
  ButtonPressEvent evt;

  while (true) {
    if (xQueueReceive(button_queue, &evt, portMAX_DELAY) == pdTRUE) {
      if (has_accepted && (uint32_t)(evt.press_ms - last_accepted_ms) < MIN_INTERARRIVAL_MS) {
        Serial.println("[button] apăsare respinsă (interval prea mic)");
        continue;
      }

      has_accepted = true;
      last_accepted_ms = evt.press_ms;

      if (xSemaphoreTake(state_mutex, portMAX_DELAY) == pdTRUE) {
        g_state.ped_request = true;
        xSemaphoreGive(state_mutex);
      }

      Serial.println("[button] cerere pieton înregistrată");
    }
  }
}

// Apelată de clientul MQTT pentru fiecare comandă primită (vezi connection.h).
void command_received(const char* text) {
  Serial.printf("[mqtt] comandă primită: %s\n", text);
  if (text != nullptr && strcmp(text, "BUTTON") == 0 && button_queue != nullptr) {
    ButtonPressEvent evt;
    evt.press_ms = millis();
    xQueueSend(button_queue, &evt, 0);
  }
}

void setup() {
  Serial.begin(115200);
  // Fără așteptare la scriere: cu placa la USB, dar fără Serial Monitor deschis,
  // fiecare Serial.printf() ar aștepta până la 2 s să fie citit și ar întârzia
  // taskul care scrie. Așa, textul pe care nu-l citește nimeni se pierde.
  Serial.setTxTimeoutMs(0);
  uint32_t t = millis();
  while (!Serial && millis() - t < 3000) delay(10);  // așteptăm Serial Monitor, cel mult 3 s
  delay(200);
  Serial.println();
  Serial.printf("=== tema 03: STUDENT %s, DEVICE_ID %s ===\n", STUDENT, DEVICE_ID);

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH);  // LED stins
  pinMode(BUTTON_PIN, INPUT_PULLUP);

  wifi_connect();
  time_sync();

  // TODO 0 (a): mutex și coadă înainte de mqtt_start()
  state_mutex = xSemaphoreCreateMutex();
  button_queue = xQueueCreate(16, sizeof(ButtonPressEvent));

  if (state_mutex != nullptr) {
    if (xSemaphoreTake(state_mutex, portMAX_DELAY) == pdTRUE) {
      g_state.phase = CAR_GREEN;
      g_state.phase_entered_ms = millis();
      g_state.ped_request = false;
      xSemaphoreGive(state_mutex);
    }
  }

  mqtt_start();

  // TODO 0 (b): taskuri (Rate Monotonic: 100 ms > sporadic > 500 ms) și întreruperea
  xTaskCreate(task_control, "task_control", 4096, nullptr, 5, nullptr);
  xTaskCreate(task_button,  "task_button",  4096, nullptr, 4, nullptr);
  xTaskCreate(task_output,  "task_output",  4096, nullptr, 3, nullptr);

  attachInterrupt(digitalPinToInterrupt(BUTTON_PIN), button_isr, FALLING);
}

void loop() {
  // Totul se face în taskuri: loop() nu are nimic de făcut.
  delay(1000);
}