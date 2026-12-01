# Tracker personal de autobuz pe ESP32-C3

## Arhitectura sistemului

Sistemul leagă fluxul de date reale CTP Cluj (API REST și RabbitMQ) cu o aplicație Java și un dispozitiv ESP32-C3 Super Mini prin MQTT.

```mermaid
flowchart LR
    L["CTP Cluj live<br/>(serverul cursului)"]
    R(("RabbitMQ<br/>control.aut.utcluj.ro:11156"))
    J["Aplicația Java<br/>(BusTrackerApp)"]
    B(("Broker MQTT<br/>control.aut.utcluj.ro:11188"))
    E["ESP32-C3 Super Mini<br/>(esp32_tracker.ino)"]

    L -- "exchange cluj.vehicles (fanout)" --> R
    R -- "coadă proprie -> poziții vehicule" --> J
    L -- "API REST: /api/lines, /api/line" --> J
    J -- "ssatr/<student>/config, status" --> B
    B -- "ssatr/<student>/config, status" --> E
    E -- "ssatr/<student>/boarded" --> B
    B -- "ssatr/<student>/boarded" --> J
```

## Ce calculează fiecare componentă

- **Aplicația Java (`aplicatie-java`):**
    - Preia lista de linii (`/api/lines`) și stațiile liniei alese (`/api/line?route_id=N`) folosind header-ul `X-API-Key`.
    - Consumă mesajele JSON din exchange-ul `cluj.vehicles` printr-o coadă temporară proprie (nu prin coada comună `ctp.cluj.vehicles`), păstrând ultima poziție cunoscută per `id` de vehicul și ignorând mesajele incomplete sau expirate.
    - Calculează distanța Haversine (în metri) dintre cel mai apropiat vehicul activ al liniei și stația aleasă, precum și un timp estimat de sosire (ETA, în secunde), apoi publică starea prin MQTT.
- **ESP32-C3 Super Mini (`esp32_tracker`):**
    - Primește configurația și statusul prin MQTT, pilotează LED-ul în funcție de proximitate și trimite confirmarea de urcare când este apăsat butonul `BOOT`.

## Mesajele MQTT (`ssatr/<student>/...`)

- **`ssatr/<student>/config`** (Java -> ESP32, retained):

```json
{
  "routeId": 29,
  "line": "35",
  "stopName": "Observatorului Sud",
  "headsign": "P-ta Garii Sos"
}
```

- **`ssatr/<student>/status`** (Java -> ESP32):

```json
{
  "line": "35",
  "stop": "Observatorului Sud",
  "boardedAck": false,
  "hasVehicle": true,
  "vehicleLabel": "906",
  "distanceM": 730,
  "etaSec": 125,
  "stale": false
}
```

- **`ssatr/<student>/boarded`** (ESP32 -> Java, la apăsarea butonului `BOOT`):

```json
{
  "event": "boarded",
  "line": "35",
  "stop": "Observatorului Sud",
  "distanceM": 730,
  "etaSec": 125,
  "uptimeMs": 1046233
}
```

## Taskuri FreeRTOS și întreruperi pe ESP32-C3

- **`onBootButtonISR` + coada `g_bootQueue`:** rutină de întrerupere pe front descendent (`FALLING`) atașată butonului `BOOT` (`GPIO 9`), cu debounce (`250 ms`), care trimite un eveniment prin `xQueueSendFromISR` fără apeluri blocante sau `Serial` în ISR.
- **`taskNetworkMqtt`:** menține conexiunea Wi-Fi și MQTT, procesează mesajele primite (`config`, `status`), actualizează structura partajată sub protecția unui `portMUX_TYPE` și publică pe `ssatr/<student>/boarded` la primirea evenimentului din coadă.
- **`taskLedIndicator`:** task periodic (`xTaskDelayUntil` la `50 ms`) care citește starea curentă și ajustează ritmul LED-ului fără a bloca rețeaua sau comunicația MQTT.

## Semnificația LED-ului și a butonului `BOOT`

- **LED (`GPIO 8`, active-low):**
    - Stins: nu există date valide sau recente despre un vehicul activ pe linia și stația urmărită.
    - Clipire lentă (`> 1000 m`): autobuzul este departe.
    - Clipire medie (`301 m – 1000 m`): autobuzul se apropie (moment de pregătire pentru plecare spre stație).
    - Clipire rapidă (`<= 300 m`): autobuzul este foarte aproape de stație.
    - Dublu-clipire ciclică: urcarea a fost confirmată de pe butonul `BOOT`.
- **Butonul `BOOT` (`GPIO 9`):** confirmă că utilizatorul a urcat în autobuz și publică mesajul `boarded` pe MQTT către aplicația Java.

## Cum se rulează

1. **ESP32-C3 (Arduino IDE):** deschide `solutie/esp32_tracker/esp32_tracker.ino` (cu librăriile `PubSubClient` și `ArduinoJson` instalate), completează local `WIFI_SSID`, `WIFI_PASSWORD` și `STUDENT_ID`, apoi încarcă schița pe placă.
2. **Aplicația Java (Maven / IntelliJ IDEA):** setează variabilele de mediu `CTP_API_KEY`, `RABBIT_USER`, `RABBIT_PASS` și `STUDENT_ID` (identic cu cel din schița ESP32), apoi rulează clasa `ro.utcluj.ssatr.tracker.BusTrackerApp` din `solutie/aplicatie-java`.