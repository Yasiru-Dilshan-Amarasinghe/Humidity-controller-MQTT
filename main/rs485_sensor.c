/* ─── RS485 Humidity/Temperature Sensor Reader ──────────────────────────
 * Sensor sends newline-terminated ASCII lines, e.g.:
 *   #sht35_T:31.37,sht35_R:42.94,Temp:25.81,\n
 *
 * NOTE: The project spec for this system did not list RS485 RX/TX pins.
 * Reusing GPIO20 (RX) / GPIO21 (TX) from the earlier setup for this same
 * ESP32-C3 Supermini board — these do not conflict with the OLED
 * (GPIO8/9), encoder (GPIO2/3/4), or control outputs
 * (GPIO6/7/10) used elsewhere in this project. Change RS485_RX_PIN/
 * RS485_TX_PIN below if your wiring differs.
 * ───────────────────────────────────────────────────────────────────── */

#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/uart.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "rs485_sensor.h"

#define RS485_UART_NUM   UART_NUM_1
#define RS485_RX_PIN     20
#define RS485_TX_PIN     21
#define RS485_BAUD_RATE  9600
#define RS485_BUF_SIZE   256
#define LINE_MAX_LEN     128

static const char *TAG = "rs485_sensor";

static SemaphoreHandle_t s_mutex;

static float s_temperature  = 0.0f; // "Temp:"       -> ambient temperature
static float s_humidity     = 0.0f; // "sht35_R:"     -> relative humidity
static float s_sht35_temp   = 0.0f; // "sht35_T:"     -> SHT35's own temp reading
static bool  s_sensor_error = true;

static int64_t s_last_read_time_us = 0;
static const int64_t SENSOR_TIMEOUT_US = 3000 * 1000; // 3 s silence -> error

static bool extract_field(const char *line, const char *key, float *out_value)
{
    const char *key_pos = strstr(line, key);
    if (key_pos == NULL) return false;

    const char *val_start = key_pos + strlen(key);
    const char *comma_pos = strchr(val_start, ',');
    if (comma_pos == NULL) return false;

    size_t len = comma_pos - val_start;
    if (len == 0 || len >= 32) return false;

    char val_buf[32];
    memcpy(val_buf, val_start, len);
    val_buf[len] = '\0';

    *out_value = strtof(val_buf, NULL);
    return true;
}

static void parse_line(const char *line)
{
    float temp = 0.0f, hum = 0.0f, sht_t = 0.0f;
    bool got_temp = extract_field(line, "Temp:", &temp);
    bool got_hum  = extract_field(line, "sht35_R:", &hum);
    bool got_shtt = extract_field(line, "sht35_T:", &sht_t);

    if (!got_temp && !got_hum && !got_shtt) return;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (got_temp) s_temperature = temp;
    if (got_hum)  s_humidity    = hum;
    if (got_shtt) s_sht35_temp  = sht_t;
    s_sensor_error = false;
    s_last_read_time_us = esp_timer_get_time();
    xSemaphoreGive(s_mutex);
}

static void rs485_rx_task(void *arg)
{
    static char line_buf[LINE_MAX_LEN];
    size_t line_len = 0;
    uint8_t byte;

    while (1) {
        int n = uart_read_bytes(RS485_UART_NUM, &byte, 1, pdMS_TO_TICKS(50));
        if (n > 0) {
            if (byte == '\n') {
                line_buf[line_len] = '\0';
                parse_line(line_buf);
                line_len = 0;
            } else if (byte != '\r') {
                if (line_len < LINE_MAX_LEN - 1) {
                    line_buf[line_len++] = (char)byte;
                } else {
                    line_len = 0; // overflow guard — drop malformed/oversized line
                }
            }
        }

        xSemaphoreTake(s_mutex, portMAX_DELAY);
        if ((esp_timer_get_time() - s_last_read_time_us) > SENSOR_TIMEOUT_US) {
            s_sensor_error = true;
        }
        xSemaphoreGive(s_mutex);
    }
}

void rs485_sensor_init(void)
{
    s_mutex = xSemaphoreCreateMutex();
    s_last_read_time_us = esp_timer_get_time();

    uart_config_t uart_config = {
        .baud_rate = RS485_BAUD_RATE,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(RS485_UART_NUM, RS485_BUF_SIZE * 2, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(RS485_UART_NUM, &uart_config));
    ESP_ERROR_CHECK(uart_set_pin(RS485_UART_NUM, RS485_TX_PIN, RS485_RX_PIN,
                                  UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));

    xTaskCreate(rs485_rx_task, "rs485_rx_task", 4096, NULL, 10, NULL);
    ESP_LOGI(TAG, "RS485 sensor reader started (RX=GPIO%d, TX=GPIO%d)", RS485_RX_PIN, RS485_TX_PIN);
}

void rs485_sensor_get(float *humidity, float *temperature, float *sht35_temp, bool *sensor_error)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (humidity)     *humidity     = s_humidity;
    if (temperature)  *temperature  = s_temperature;
    if (sht35_temp)   *sht35_temp   = s_sht35_temp;
    if (sensor_error) *sensor_error = s_sensor_error;
    xSemaphoreGive(s_mutex);
}
