package ro.utcluj.ssatr.tracker;

import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.ObjectMapper;
import com.rabbitmq.client.Channel;
import com.rabbitmq.client.Connection;
import com.rabbitmq.client.ConnectionFactory;

import java.nio.charset.StandardCharsets;
import java.time.Instant;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.function.Consumer;

public class RabbitVehicleConsumer implements AutoCloseable {
    private static final String EXCHANGE = "cluj.vehicles";

    private final Connection connection;
    private final Channel channel;
    private final ObjectMapper mapper = new ObjectMapper();
    private final Map<Integer, VehicleObservation> latestByVehicleId = new ConcurrentHashMap<>();

    public record VehicleObservation(
            int id,
            String label,
            int routeId,
            String tripId,
            String line,
            double lat,
            double lon,
            double speed,
            String timestamp,
            Instant receivedAt
    ) {}

    public RabbitVehicleConsumer(Config config, Consumer<VehicleObservation> onUpdate) throws Exception {
        ConnectionFactory factory = new ConnectionFactory();
        factory.setHost(config.rabbitHost());
        factory.setPort(config.rabbitPort());
        factory.setUsername(config.rabbitUser());
        factory.setPassword(config.rabbitPass());
        factory.setAutomaticRecoveryEnabled(true);

        this.connection = factory.newConnection("java-bus-tracker");
        this.channel = connection.createChannel();

        // Exchange fanout nedurabil + coada proprie temporara
        channel.exchangeDeclare(EXCHANGE, "fanout");
        String queueName = channel.queueDeclare().getQueue();
        channel.queueBind(queueName, EXCHANGE, "");

        channel.basicConsume(queueName, true, (consumerTag, delivery) -> {
            try {
                String json = new String(delivery.getBody(), StandardCharsets.UTF_8);
                JsonNode node = mapper.readTree(json);

                if (!node.has("id") || !node.has("lat") || !node.has("lon") ||
                        node.path("lat").isNull() || node.path("lon").isNull()) {
                    return;
                }

                int id = node.path("id").asInt(-1);
                int routeId = node.path("route_id").isMissingNode() || node.path("route_id").isNull()
                        ? -1 : node.path("route_id").asInt(-1);
                if (id < 0 || routeId < 0) return;

                VehicleObservation obs = new VehicleObservation(
                        id,
                        node.path("label").asText(String.valueOf(id)),
                        routeId,
                        node.path("trip_id").isNull() ? "" : node.path("trip_id").asText(""),
                        node.path("line").asText("?"),
                        node.path("lat").asDouble(),
                        node.path("lon").asDouble(),
                        node.path("speed").isMissingNode() || node.path("speed").isNull()
                                ? 0.0 : node.path("speed").asDouble(0.0),
                        node.path("timestamp").asText(""),
                        Instant.now()
                );

                latestByVehicleId.put(id, obs);
                onUpdate.accept(obs);
            } catch (Exception ex) {
                System.err.println("Eroare la parsarea mesajului RabbitMQ: " + ex.getMessage());
            }
        }, consumerTag -> {});
    }

    public Map<Integer, VehicleObservation> getLatestByVehicleId() {
        return latestByVehicleId;
    }

    @Override
    public void close() throws Exception {
        if (channel != null && channel.isOpen()) channel.close();
        if (connection != null && connection.isOpen()) connection.close();
    }
}