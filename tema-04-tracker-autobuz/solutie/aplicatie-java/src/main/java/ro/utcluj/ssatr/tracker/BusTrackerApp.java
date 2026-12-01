package ro.utcluj.ssatr.tracker;

import com.fasterxml.jackson.databind.ObjectMapper;
import com.fasterxml.jackson.databind.node.ObjectNode;
import ro.utcluj.ssatr.tracker.CtpApiClient.LineInfo;
import ro.utcluj.ssatr.tracker.CtpApiClient.StopInfo;
import ro.utcluj.ssatr.tracker.RabbitVehicleConsumer.VehicleObservation;

import java.time.Duration;
import java.time.Instant;
import java.util.Comparator;
import java.util.List;
import java.util.Scanner;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;

public class BusTrackerApp {
    private static final ObjectMapper MAPPER = new ObjectMapper();
    private static final Duration STALE_AFTER = Duration.ofSeconds(150);

    public static void main(String[] args) throws Exception {
        Config config = Config.fromEnv();
        CtpApiClient api = new CtpApiClient(config);

        System.out.println("Se incarca liniile CTP Cluj...");
        List<LineInfo> lines = api.fetchLines().stream()
                .sorted(Comparator.comparing(LineInfo::line))
                .toList();

        for (int i = 0; i < lines.size(); i++) {
            LineInfo l = lines.get(i);
            System.out.printf("%3d) %-5s | %s (%s)%n", i, l.line(), l.name(), l.type());
        }

        Scanner scanner = new Scanner(System.in);
        System.out.print("Alege indexul liniei: ");
        int lineIdx = Integer.parseInt(scanner.nextLine().trim());
        LineInfo selectedLine = lines.get(lineIdx);

        System.out.println("Se incarca statiile pentru linia " + selectedLine.line() + " (route_id=" + selectedLine.routeId() + ")...");
        List<StopInfo> stops = api.fetchStopsForLine(selectedLine.routeId());
        if (stops.isEmpty()) {
            System.out.println("Nu s-au gasit statii pentru aceasta linie.");
            return;
        }

        for (int i = 0; i < stops.size(); i++) {
            StopInfo s = stops.get(i);
            System.out.printf("%3d) %-35s [sens: %s]%n", i, s.name(), s.headsign());
        }

        System.out.print("Alege indexul statiei: ");
        int stopIdx = Integer.parseInt(scanner.nextLine().trim());
        StopInfo selectedStop = stops.get(stopIdx);

        AtomicReference<Boolean> boardedAck = new AtomicReference<>(false);

        try (MqttBridge mqtt = new MqttBridge(config, payload -> {
            boardedAck.set(true);
            System.out.println("\n>>> [ESP32 BOOT] Confirmare urcare primita: " + payload);
        });
             RabbitVehicleConsumer rabbit = new RabbitVehicleConsumer(config, obs -> {})) {

            ObjectNode cfgJson = MAPPER.createObjectNode();
            cfgJson.put("routeId", selectedLine.routeId());
            cfgJson.put("line", selectedLine.line());
            cfgJson.put("stopName", selectedStop.name());
            cfgJson.put("headsign", selectedStop.headsign());
            mqtt.publishConfig(MAPPER.writeValueAsString(cfgJson));

            System.out.printf("%nUrmarim linia %s spre statia '%s' (%s). Topic: %s%n",
                    selectedLine.line(), selectedStop.name(), selectedStop.headsign(), config.studentTopicPrefix());
            System.out.println("Apasa ENTER oricand pentru a iesi...\n");

            ScheduledExecutorService scheduler = Executors.newSingleThreadScheduledExecutor();
            scheduler.scheduleAtFixedRate(() -> {
                try {
                    Instant now = Instant.now();
                    VehicleObservation nearest = null;
                    double bestDist = Double.MAX_VALUE;

                    for (VehicleObservation obs : rabbit.getLatestByVehicleId().values()) {
                        if (obs.routeId() != selectedLine.routeId()) continue;
                        if (Duration.between(obs.receivedAt(), now).compareTo(STALE_AFTER) > 0) continue;

                        double d = GeoUtils.distanceMeters(obs.lat(), obs.lon(), selectedStop.lat(), selectedStop.lon());
                        if (d < bestDist) {
                            bestDist = d;
                            nearest = obs;
                        }
                    }

                    ObjectNode status = MAPPER.createObjectNode();
                    status.put("line", selectedLine.line());
                    status.put("stop", selectedStop.name());
                    status.put("boardedAck", boardedAck.get());

                    if (nearest != null) {
                        // Viteza minima de estimare 5 m/s (~18 km/h) pentru a evita divizarea prin 0 cand vehiculul stationeaza
                        double speedMs = Math.max(nearest.speed() / 3.6, 5.0);
                        int etaSec = (int) Math.round(bestDist / speedMs);

                        status.put("hasVehicle", true);
                        status.put("vehicleLabel", nearest.label());
                        status.put("distanceM", Math.round(bestDist));
                        status.put("etaSec", etaSec);
                        status.put("stale", false);

                        System.out.printf("\r[Linia %s -> %s] Vehicul #%s la ~%.0f m (~%d s) | Confirmat BOOT: %s     ",
                                selectedLine.line(), selectedStop.name(), nearest.label(),
                                bestDist, etaSec, boardedAck.get());
                    } else {
                        status.put("hasVehicle", false);
                        status.put("distanceM", -1);
                        status.put("etaSec", -1);
                        status.put("stale", true);

                        System.out.printf("\r[Linia %s -> %s] Niciun vehicul activ detectat inca... | Confirmat BOOT: %s     ",
                                selectedLine.line(), selectedStop.name(), boardedAck.get());
                    }

                    mqtt.publishStatus(MAPPER.writeValueAsString(status));
                } catch (Exception e) {
                    System.err.println("\nEroare in bucla de status: " + e.getMessage());
                }
            }, 0, 2, TimeUnit.SECONDS);

            scanner.nextLine();
            scheduler.shutdownNow();
        }
    }
}