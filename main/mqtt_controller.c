#include "mqtt_controller.h"

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mqtt_client.h"
#include "nvs_flash.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#if defined(__has_include)
#if __has_include("mqtt_config.h")
#include "mqtt_config.h"
#endif
#endif
#include "mqtt_config.example.h"

#define MQTT_COMMAND_QUEUE_LENGTH 4
#define MQTT_TOPIC_LENGTH 96
#define MQTT_COMMAND_PAYLOAD_LENGTH 128
#define MQTT_STATE_PUBLISH_BIT BIT0

static const char *TAG = "mqtt_controller";

static QueueHandle_t s_command_queue;
static EventGroupHandle_t s_events;
static esp_mqtt_client_handle_t s_client;
static char s_state_topic[MQTT_TOPIC_LENGTH];
static char s_set_topic[MQTT_TOPIC_LENGTH];
static char s_status_topic[MQTT_TOPIC_LENGTH];
static char s_rx_payload[MQTT_COMMAND_PAYLOAD_LENGTH + 1];
static char s_client_id[48];
static size_t s_rx_length;
static size_t s_rx_total_length;
static volatile bool s_mqtt_connected;
static volatile bool s_mqtt_started;
static bool s_sntp_initialized;
static volatile bool s_time_sync_task_started;

static bool has_placeholder(const char *value)
{
    return value == NULL || value[0] == '\0' || strstr(value, "YOUR_") != NULL;
}

static bool valid_device_id(const char *device_id)
{
    size_t length = device_id == NULL ? 0 : strlen(device_id);
    if (length == 0 || length > 24) {
        return false;
    }

    for (size_t i = 0; i < length; ++i) {
        unsigned char ch = (unsigned char)device_id[i];
        if (!isalnum(ch) && ch != '-' && ch != '_') {
            return false;
        }
    }
    return true;
}

static bool parse_setpoint_command(const char *payload, size_t length,
                                   mqtt_setpoint_command_t *command)
{
    const char *parse_end = NULL;
    cJSON *root = cJSON_ParseWithLengthOpts(payload, length + 1, &parse_end, true);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }

    mqtt_setpoint_command_t parsed = {0};
    bool valid = true;
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, root) {
        if (item->string && (strcmp(item->string, "active_sensor") == 0 ||
                             strcmp(item->string, "target_sensor") == 0)) {
            if (parsed.has_sensor || !cJSON_IsString(item) ||
                (strcmp(item->valuestring, "weather_monitor") != 0 &&
                 strcmp(item->valuestring, "dht22") != 0)) {
                valid = false;
                break;
            }
            parsed.has_sensor = true;
            parsed.select_sensor = strcmp(item->string, "active_sensor") == 0;
            parsed.sensor_is_dht22 = strcmp(item->valuestring, "dht22") == 0;
            continue;
        }
        if (item->string == NULL || !cJSON_IsNumber(item) ||
            !isfinite(item->valuedouble)) {
            valid = false;
            break;
        }

        if (strcmp(item->string, "target_rh") == 0) {
            if (parsed.has_humidity || item->valuedouble < 0.0 ||
                item->valuedouble > 100.0) {
                valid = false;
                break;
            }
            parsed.target_rh = (float)item->valuedouble;
            parsed.has_humidity = true;
        } else if (strcmp(item->string, "target_temp_c") == 0) {
            if (parsed.has_temperature || item->valuedouble < 0.0 ||
                item->valuedouble > 50.0) {
                valid = false;
                break;
            }
            parsed.target_temp_c = (float)item->valuedouble;
            parsed.has_temperature = true;
        } else {
            valid = false;
            break;
        }
    }

    if (parse_end != NULL) {
        while (parse_end < payload + length &&
               isspace((unsigned char)*parse_end)) {
            ++parse_end;
        }
    }
    bool has_targets = parsed.has_humidity || parsed.has_temperature;
    valid = valid && (parsed.select_sensor ? !has_targets : has_targets) &&
            parse_end == payload + length;
    if (valid) {
        *command = parsed;
    }
    cJSON_Delete(root);
    return valid;
}

static void handle_command_payload(void)
{
    mqtt_setpoint_command_t command;
    if (!parse_setpoint_command(s_rx_payload, s_rx_total_length, &command)) {
        ESP_LOGW(TAG, "Ignoring malformed or out-of-range setpoint command");
        return;
    }

    if (xQueueSend(s_command_queue, &command, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Setpoint command queue is full; command was not applied");
    }
}

static void publish_online_status(void)
{
    int message_id = esp_mqtt_client_publish(
        s_client, s_status_topic, "online", 0, 1, 1);
    if (message_id < 0) {
        ESP_LOGE(TAG, "Failed to publish online status");
    }
}

static void mqtt_event_handler(void *handler_args, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    (void)handler_args;
    (void)base;
    esp_mqtt_event_handle_t event = event_data;

    switch ((esp_mqtt_event_id_t)event_id) {
        case MQTT_EVENT_CONNECTED: {
            s_mqtt_connected = true;
            int message_id = esp_mqtt_client_subscribe(s_client, s_set_topic, 1);
            if (message_id < 0) {
                ESP_LOGE(TAG, "Failed to subscribe to setpoint topic");
            }
            publish_online_status();
            xEventGroupSetBits(s_events, MQTT_STATE_PUBLISH_BIT);
            ESP_LOGI(TAG, "Connected to MQTT broker");
            break;
        }
        case MQTT_EVENT_DISCONNECTED:
            s_mqtt_connected = false;
            ESP_LOGW(TAG, "Disconnected from MQTT broker");
            break;
        case MQTT_EVENT_DATA:
            if (event->current_data_offset == 0) {
                s_rx_length = 0;
                s_rx_total_length = (size_t)event->total_data_len;
                if (event->topic_len != (int)strlen(s_set_topic) ||
                    memcmp(event->topic, s_set_topic, (size_t)event->topic_len) != 0 ||
                    event->retain ||
                    s_rx_total_length == 0 ||
                    s_rx_total_length > MQTT_COMMAND_PAYLOAD_LENGTH) {
                    s_rx_total_length = 0;
                    break;
                }
            }

            if (s_rx_total_length == 0 ||
                (size_t)event->current_data_offset != s_rx_length ||
                s_rx_total_length != (size_t)event->total_data_len ||
                s_rx_length + (size_t)event->data_len > s_rx_total_length) {
                s_rx_total_length = 0;
                s_rx_length = 0;
                break;
            }
            memcpy(s_rx_payload + s_rx_length, event->data, (size_t)event->data_len);
            s_rx_length += (size_t)event->data_len;
            if (s_rx_length == s_rx_total_length) {
                s_rx_payload[s_rx_length] = '\0';
                handle_command_payload();
                s_rx_total_length = 0;
                s_rx_length = 0;
            }
            break;
        case MQTT_EVENT_ERROR:
            if (event->error_handle != NULL) {
                ESP_LOGE(TAG,
                         "MQTT error type=%d broker_code=%d tls=%s stack=%d socket=%d",
                         event->error_handle->error_type,
                         event->error_handle->connect_return_code,
                         esp_err_to_name(event->error_handle->esp_tls_last_esp_err),
                         event->error_handle->esp_tls_stack_err,
                         event->error_handle->esp_transport_sock_errno);
            } else {
                ESP_LOGE(TAG, "MQTT transport or broker error");
            }
            break;
        default:
            break;
    }
}

static void start_mqtt_client(void)
{
    snprintf(s_client_id, sizeof(s_client_id), "humidifier-device-%s",
             HUMIDIFIER_MQTT_DEVICE_ID);

    esp_mqtt_client_config_t config = {
        .broker.address.uri = HUMIDIFIER_MQTT_BROKER_URI,
        .broker.verification.crt_bundle_attach = esp_crt_bundle_attach,
        .credentials.client_id = s_client_id,
        .credentials.username = HUMIDIFIER_MQTT_USERNAME,
        .credentials.authentication.password = HUMIDIFIER_MQTT_PASSWORD,
        .session.last_will.topic = s_status_topic,
        .session.last_will.msg = "offline",
        .session.last_will.msg_len = 7,
        .session.last_will.qos = 1,
        .session.last_will.retain = true,
        .network.reconnect_timeout_ms = 5000,
    };

    s_client = esp_mqtt_client_init(&config);
    if (s_client == NULL) {
        ESP_LOGE(TAG, "Could not initialize MQTT client");
        return;
    }

    esp_err_t err = esp_mqtt_client_register_event(
        s_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    if (err == ESP_OK) {
        err = esp_mqtt_client_start(s_client);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not start MQTT client: %s", esp_err_to_name(err));
        esp_mqtt_client_destroy(s_client);
        s_client = NULL;
        return;
    }
    s_mqtt_started = true;
}

static void start_after_time_sync(void *arg)
{
    (void)arg;
    while (esp_netif_sntp_sync_wait(pdMS_TO_TICKS(1000)) != ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    start_mqtt_client();
    s_time_sync_task_started = false;
    vTaskDelete(NULL);
}

static void wifi_event_handler(void *handler_args, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    (void)handler_args;
    (void)event_data;

    if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_err_t err = esp_wifi_connect();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Wi-Fi connection attempt failed: %s", esp_err_to_name(err));
        }
    } else if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *disconnected = event_data;
        ESP_LOGW(TAG, "Wi-Fi disconnected (reason=%d); reconnecting",
                 disconnected == NULL ? -1 : disconnected->reason);
        esp_err_t err = esp_wifi_connect();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Wi-Fi reconnect failed: %s", esp_err_to_name(err));
        }
    } else if (base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP &&
               !s_mqtt_started && !s_time_sync_task_started) {
        if (!s_sntp_initialized) {
            esp_sntp_config_t sntp_config =
                ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            esp_err_t err = esp_netif_sntp_init(&sntp_config);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Could not initialize SNTP: %s", esp_err_to_name(err));
                return;
            }
            s_sntp_initialized = true;
        }
        s_time_sync_task_started = true;
        if (xTaskCreate(start_after_time_sync, "mqtt_time_sync", 3072,
                        NULL, 4, NULL) != pdPASS) {
            s_time_sync_task_started = false;
            ESP_LOGE(TAG, "Could not create MQTT time synchronization task");
        }
    }
}

void mqtt_controller_start(void)
{
    if (has_placeholder(HUMIDIFIER_WIFI_SSID) ||
        has_placeholder(HUMIDIFIER_WIFI_PASSWORD) ||
        has_placeholder(HUMIDIFIER_MQTT_BROKER_URI) ||
        has_placeholder(HUMIDIFIER_MQTT_USERNAME) ||
        has_placeholder(HUMIDIFIER_MQTT_PASSWORD) ||
        !valid_device_id(HUMIDIFIER_MQTT_DEVICE_ID) ||
        strncmp(HUMIDIFIER_MQTT_BROKER_URI, "mqtts://", 8) != 0 ||
        HUMIDIFIER_MQTT_BROKER_URI[8] == '\0') {
        ESP_LOGW(TAG, "MQTT is not configured; local control remains active");
        return;
    }

    if (strlen(HUMIDIFIER_WIFI_SSID) > 32 ||
        strlen(HUMIDIFIER_WIFI_PASSWORD) > 63 ||
        snprintf(s_state_topic, sizeof(s_state_topic), "humidifier/%s/state",
                 HUMIDIFIER_MQTT_DEVICE_ID) >= (int)sizeof(s_state_topic) ||
        snprintf(s_set_topic, sizeof(s_set_topic), "humidifier/%s/set",
                 HUMIDIFIER_MQTT_DEVICE_ID) >= (int)sizeof(s_set_topic) ||
        snprintf(s_status_topic, sizeof(s_status_topic), "humidifier/%s/status",
                 HUMIDIFIER_MQTT_DEVICE_ID) >= (int)sizeof(s_status_topic)) {
        ESP_LOGE(TAG, "Wi-Fi credentials or MQTT topic configuration is invalid");
        return;
    }

    s_command_queue = xQueueCreate(MQTT_COMMAND_QUEUE_LENGTH,
                                  sizeof(mqtt_setpoint_command_t));
    s_events = xEventGroupCreate();
    if (s_command_queue == NULL || s_events == NULL) {
        ESP_LOGE(TAG, "Could not allocate MQTT communication queues");
        return;
    }

    esp_err_t err = nvs_flash_init();
    if (err == ESP_OK) {
        err = esp_netif_init();
    }
    if (err == ESP_OK) {
        err = esp_event_loop_create_default();
        if (err == ESP_ERR_INVALID_STATE) {
            err = ESP_OK;
        }
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not initialize Wi-Fi services: %s", esp_err_to_name(err));
        return;
    }

    if (esp_netif_create_default_wifi_sta() == NULL) {
        ESP_LOGE(TAG, "Could not create the Wi-Fi station interface");
        return;
    }

    wifi_init_config_t wifi_init_config = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&wifi_init_config);
    if (err == ESP_OK) {
        err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    }
    if (err == ESP_OK) {
        err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                         wifi_event_handler, NULL);
    }
    if (err == ESP_OK) {
        err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                         wifi_event_handler, NULL);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not configure Wi-Fi events: %s", esp_err_to_name(err));
        return;
    }

    wifi_config_t wifi_config = {0};
    memcpy(wifi_config.sta.ssid, HUMIDIFIER_WIFI_SSID,
           strlen(HUMIDIFIER_WIFI_SSID));
    memcpy(wifi_config.sta.password, HUMIDIFIER_WIFI_PASSWORD,
           strlen(HUMIDIFIER_WIFI_PASSWORD));
    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) {
        err = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    }
    if (err == ESP_OK) {
        err = esp_wifi_start();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not start Wi-Fi: %s", esp_err_to_name(err));
    }
}

bool mqtt_controller_receive_setpoint(mqtt_setpoint_command_t *command)
{
    return command != NULL && s_command_queue != NULL &&
           xQueueReceive(s_command_queue, command, 0) == pdTRUE;
}

bool mqtt_controller_take_publish_request(void)
{
    return s_events != NULL &&
           (xEventGroupWaitBits(s_events, MQTT_STATE_PUBLISH_BIT, pdTRUE,
                                pdFALSE, 0) & MQTT_STATE_PUBLISH_BIT) != 0;
}

void mqtt_controller_publish_state(const mqtt_state_t *state)
{
    if (state == NULL || !s_mqtt_connected || s_client == NULL) {
        return;
    }

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        ESP_LOGE(TAG, "Could not allocate MQTT state JSON");
        return;
    }

    bool json_ok = true;
    if (state->sensor_error || !isfinite(state->temp_c)) {
        json_ok = cJSON_AddNullToObject(root, "temp_c") != NULL;
    } else {
        json_ok = cJSON_AddNumberToObject(root, "temp_c", state->temp_c) != NULL;
    }
    if (state->sensor_error || !isfinite(state->rh)) {
        json_ok = json_ok && cJSON_AddNullToObject(root, "rh") != NULL;
    } else {
        json_ok = json_ok && cJSON_AddNumberToObject(root, "rh", state->rh) != NULL;
    }
    json_ok = json_ok &&
        cJSON_AddNumberToObject(root, "target_temp_c", state->target_temp_c) != NULL &&
        cJSON_AddNumberToObject(root, "target_rh", state->target_rh) != NULL &&
        cJSON_AddStringToObject(root, "active_sensor",
                                state->active_sensor == NULL ? "unknown" : state->active_sensor) != NULL &&
        cJSON_AddBoolToObject(root, "sensor_error", state->sensor_error) != NULL;
    if (!json_ok) {
        cJSON_Delete(root);
        ESP_LOGE(TAG, "Could not build MQTT state JSON");
        return;
    }
    char *payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (payload == NULL) {
        ESP_LOGE(TAG, "Could not serialize MQTT state");
        return;
    }

    int message_id = esp_mqtt_client_publish(
        s_client, s_state_topic, payload, 0, 1, 0);
    if (message_id < 0) {
        ESP_LOGE(TAG, "Failed to publish controller state");
    }
    cJSON_free(payload);
}
