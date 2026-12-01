package ro.utcluj.ssatr.tracker;

public record Config(
        String apiBaseUrl,
        String apiKey,
        String rabbitHost,
        int rabbitPort,
        String rabbitUser,
        String rabbitPass,
        String mqttBrokerUrl,
        String studentTopicPrefix
) {
    public static Config fromEnv() {
        String baseUrl = envOrDefault("CTP_API_URL", "https://control.aut.utcluj.ro/publictransport");
        String apiKey = requireEnv("CTP_API_KEY");
        String rabbitHost = envOrDefault("RABBIT_HOST", "control.aut.utcluj.ro");
        int rabbitPort = Integer.parseInt(envOrDefault("RABBIT_PORT", "11156"));
        String rabbitUser = requireEnv("RABBIT_USER");
        String rabbitPass = requireEnv("RABBIT_PASS");
        String mqttUrl = envOrDefault("MQTT_BROKER_URL", "tcp://control.aut.utcluj.ro:11188");
        String student = requireEnv("STUDENT_ID");

        return new Config(
                baseUrl,
                apiKey,
                rabbitHost,
                rabbitPort,
                rabbitUser,
                rabbitPass,
                mqttUrl,
                "ssatr/" + student
        );
    }

    private static String requireEnv(String key) {
        String val = System.getenv(key);
        if (val == null || val.isBlank()) {
            throw new IllegalStateException("Lipseste variabila de mediu: " + key);
        }
        return val.trim();
    }

    private static String envOrDefault(String key, String def) {
        String val = System.getenv(key);
        return (val == null || val.isBlank()) ? def : val.trim();
    }
}