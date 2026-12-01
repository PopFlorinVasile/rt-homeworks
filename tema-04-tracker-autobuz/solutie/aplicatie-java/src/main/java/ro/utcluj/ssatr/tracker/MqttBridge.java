package ro.utcluj.ssatr.tracker;

import org.eclipse.paho.client.mqttv3.IMqttDeliveryToken;
import org.eclipse.paho.client.mqttv3.MqttCallback;
import org.eclipse.paho.client.mqttv3.MqttClient;
import org.eclipse.paho.client.mqttv3.MqttConnectOptions;
import org.eclipse.paho.client.mqttv3.MqttMessage;
import org.eclipse.paho.client.mqttv3.persist.MemoryPersistence;

import java.nio.charset.StandardCharsets;
import java.util.UUID;
import java.util.function.Consumer;

public class MqttBridge implements AutoCloseable {
    private final MqttClient client;
    private final String prefix;

    public MqttBridge(Config config, Consumer<String> onBoardedPayload) throws Exception {
        this.prefix = config.studentTopicPrefix();
        String clientId = "bus-tracker-java-" + UUID.randomUUID().toString().substring(0, 8);
        this.client = new MqttClient(config.mqttBrokerUrl(), clientId, new MemoryPersistence());

        MqttConnectOptions opts = new MqttConnectOptions();
        opts.setAutomaticReconnect(true);
        opts.setCleanSession(true);

        client.setCallback(new MqttCallback() {
            @Override
            public void connectionLost(Throwable cause) {
                System.err.println("Conexiunea MQTT s-a intrerupt: " + (cause != null ? cause.getMessage() : ""));
            }

            @Override
            public void messageArrived(String topic, MqttMessage message) {
                String payload = new String(message.getPayload(), StandardCharsets.UTF_8);
                if (topic.endsWith("/boarded")) {
                    onBoardedPayload.accept(payload);
                }
            }

            @Override
            public void deliveryComplete(IMqttDeliveryToken token) {}
        });

        client.connect(opts);
        client.subscribe(prefix + "/boarded", 1);
    }

    public void publishConfig(String jsonPayload) throws Exception {
        publish(prefix + "/config", jsonPayload, true);
    }

    public void publishStatus(String jsonPayload) throws Exception {
        publish(prefix + "/status", jsonPayload, false);
    }

    private void publish(String topic, String payload, boolean retained) throws Exception {
        if (!client.isConnected()) return;
        MqttMessage msg = new MqttMessage(payload.getBytes(StandardCharsets.UTF_8));
        msg.setQos(1);
        msg.setRetained(retained);
        client.publish(topic, msg);
    }

    @Override
    public void close() throws Exception {
        if (client != null && client.isConnected()) {
            client.disconnect();
        }
        if (client != null) {
            client.close();
        }
    }
}