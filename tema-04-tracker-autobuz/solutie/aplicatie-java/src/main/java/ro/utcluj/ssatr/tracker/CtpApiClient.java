package ro.utcluj.ssatr.tracker;

import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.ObjectMapper;

import java.net.URI;
import java.net.http.HttpClient;
import java.net.http.HttpRequest;
import java.net.http.HttpResponse;
import java.time.Duration;
import java.util.ArrayList;
import java.util.List;

public class CtpApiClient {
    private final Config config;
    private final HttpClient http;
    private final ObjectMapper mapper = new ObjectMapper();

    public record DirectionInfo(String tripId, int directionId, String headsign) {}
    public record LineInfo(int routeId, String line, String name, String type, List<DirectionInfo> directions) {}
    public record StopInfo(int id, String name, double lat, double lon, String tripId, String headsign) {}

    public CtpApiClient(Config config) {
        this.config = config;
        this.http = HttpClient.newBuilder()
                .connectTimeout(Duration.ofSeconds(10))
                .build();
    }

    public List<LineInfo> fetchLines() throws Exception {
        String body = get("/api/lines");
        JsonNode root = mapper.readTree(body);
        List<LineInfo> result = new ArrayList<>();
        JsonNode linesNode = root.path("lines");
        if (linesNode.isArray()) {
            for (JsonNode ln : linesNode) {
                int routeId = ln.path("route_id").asInt(-1);
                if (routeId < 0) continue;
                String line = ln.path("line").asText("?");
                String name = ln.path("name").asText("");
                String type = ln.path("type").asText("");
                List<DirectionInfo> dirs = new ArrayList<>();
                JsonNode dirsNode = ln.path("directions");
                if (dirsNode.isArray()) {
                    for (JsonNode d : dirsNode) {
                        dirs.add(new DirectionInfo(
                                d.path("trip_id").asText(""),
                                d.path("direction_id").asInt(-1),
                                d.path("headsign").asText("")
                        ));
                    }
                }
                result.add(new LineInfo(routeId, line, name, type, dirs));
            }
        }
        return result;
    }

    public List<StopInfo> fetchStopsForLine(int routeId) throws Exception {
        String body = get("/api/line?route_id=" + routeId);
        JsonNode root = mapper.readTree(body);
        List<StopInfo> stops = new ArrayList<>();
        JsonNode dirsNode = root.path("directions");
        if (dirsNode.isArray()) {
            for (JsonNode d : dirsNode) {
                String tripId = d.path("trip_id").asText("");
                String headsign = d.path("headsign").asText("");
                JsonNode stopsNode = d.path("stops");
                if (stopsNode.isArray()) {
                    for (JsonNode s : stopsNode) {
                        if (s.path("lat").isMissingNode() || s.path("lon").isMissingNode()) continue;
                        stops.add(new StopInfo(
                                s.path("id").asInt(-1),
                                s.path("name").asText("Statie"),
                                s.path("lat").asDouble(),
                                s.path("lon").asDouble(),
                                tripId,
                                headsign
                        ));
                    }
                }
            }
        }
        return stops;
    }

    private String get(String path) throws Exception {
        HttpRequest req = HttpRequest.newBuilder(URI.create(config.apiBaseUrl() + path))
                .header("X-API-Key", config.apiKey())
                .timeout(Duration.ofSeconds(15))
                .GET()
                .build();
        HttpResponse<String> resp = http.send(req, HttpResponse.BodyHandlers.ofString());
        if (resp.statusCode() != 200) {
            throw new RuntimeException("HTTP " + resp.statusCode() + " la " + path + ": " + resp.body());
        }
        return resp.body();
    }
}