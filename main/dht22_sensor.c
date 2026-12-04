/* ─── DHT22 Temperature/Humidity Sensor Driver (bit-banged, GPIO1) ──────
 *
 * NOTE ON PIN CHOICE: the original spec for this addition called for
 * GPIO2, but GPIO2 is already used as the rotary encoder's CLK pin in
 * this project (see rotary_encoder.c). Wiring DHT22 there would break
 * the encoder, so this driver uses GPIO1 instead, per your instruction.
 * GPIO1 is free on the ESP32-C3 Supermini and not a flash/USB strapping
 * pin. Wire DHT22 DATA to GPIO1.
 *
 * The DHT22 uses a proprietary single-wire protocol with ~50-70us
 * pulse widths — too fast for FreeRTOS tick-based delays, so this is
 * a manual bit-bang using busy-wait microsecond timing
 * (esp_rom_delay_us / esp_timer_get_time), similar in spirit to how
 * many Arduino DHT libraries work under the hood.
 * ───────────────────────────────────────────────────────────────────── */

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"   // esp_rom_delay_us
#include "esp_log.h"
#include "dht22_sensor.h"

#define DHT22_GPIO_PIN         1

#define DHT22_POLL_PERIOD_MS   2500    // datasheet: don't read faster than ~2s
#define DHT22_PULSE_TIMEOUT_US 100     // any expected pulse longer than this = comms failure
#define DHT22_TIMEOUT_US       (6000 * 1000LL) // 6s of failed reads -> report sensor_error

static const char *TAG = "dht22_sensor";

static SemaphoreHandle_t s_mutex;
static float s_humidity    = 0.0f;
static float s_temperature = 0.0f;
static bool  s_sensor_error = true;
static int64_t s_last_good_read_us = 0;

// Busy-wait until the pin reaches `level`, or return false after timeout_us.
static bool wait_for_level(int level, int timeout_us)
{
    int64_t start = esp_timer_get_time();
    while (gpio_get_level(DHT22_GPIO_PIN) != level) {
        if (esp_timer_get_time() - start > timeout_us) return false;
    }
    return true;
}

// Performs one full read cycle. Returns true and fills `out[5]` on success
// (out[0]=RH high byte, out[1]=RH low byte, out[2]=Temp high byte,
//  out[3]=Temp low byte, out[4]=checksum).
static bool dht22_read_raw(uint8_t out[5])
{
    memset(out, 0, 5);

    // ── Host start signal: pull low >=1ms, then release ─────────────
    gpio_set_direction(DHT22_GPIO_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level(DHT22_GPIO_PIN, 0);
    esp_rom_delay_us(1200);
    gpio_set_level(DHT22_GPIO_PIN, 1);
    esp_rom_delay_us(30);
    gpio_set_direction(DHT22_GPIO_PIN, GPIO_MODE_INPUT);

    // Timing-critical section: keep this as short and uninterrupted as
    // possible so other tasks/ISRs don't distort the pulse measurements.
    portDISABLE_INTERRUPTS();

    // ── Sensor response: low ~80us, then high ~80us ──────────────────
    if (!wait_for_level(0, DHT22_PULSE_TIMEOUT_US)) { portENABLE_INTERRUPTS(); return false; }
    if (!wait_for_level(1, DHT22_PULSE_TIMEOUT_US)) { portENABLE_INTERRUPTS(); return false; }
    if (!wait_for_level(0, DHT22_PULSE_TIMEOUT_US)) { portENABLE_INTERRUPTS(); return false; }

    // ── 40 data bits: each bit = ~50us LOW, then HIGH whose duration
    //    encodes the bit (~26-28us = 0, ~70us = 1) ─────────────────────
    for (int i = 0; i < 40; i++) {
        if (!wait_for_level(1, DHT22_PULSE_TIMEOUT_US)) { portENABLE_INTERRUPTS(); return false; }
        int64_t high_start = esp_timer_get_time();
        if (!wait_for_level(0, DHT22_PULSE_TIMEOUT_US)) { portENABLE_INTERRUPTS(); return false; }
        int64_t high_us = esp_timer_get_time() - high_start;

        int byte_idx = i / 8;
        int bit_idx  = 7 - (i % 8);
        if (high_us > 50) {
            out[byte_idx] |= (1 << bit_idx);
        }
    }

    portENABLE_INTERRUPTS();

    uint8_t checksum = (uint8_t)(out[0] + out[1] + out[2] + out[3]);
    return checksum == out[4];
}

static void dht22_task(void *arg)
{
    uint8_t raw[5];

    while (1) {
        if (dht22_read_raw(raw)) {
            uint16_t rh_raw   = ((uint16_t)raw[0] << 8) | raw[1];
            uint16_t temp_raw = (((uint16_t)raw[2] & 0x7F) << 8) | raw[3];
            bool temp_negative = (raw[2] & 0x80) != 0;

            float humidity    = rh_raw / 10.0f;
            float temperature = temp_raw / 10.0f;
            if (temp_negative) temperature = -temperature;

            xSemaphoreTake(s_mutex, portMAX_DELAY);
            s_humidity    = humidity;
            s_temperature = temperature;
            s_sensor_error = false;
            s_last_good_read_us = esp_timer_get_time();
            xSemaphoreGive(s_mutex);
        } else {
            ESP_LOGW(TAG, "DHT22 read failed (timeout or checksum mismatch)");
        }

        xSemaphoreTake(s_mutex, portMAX_DELAY);
        if ((esp_timer_get_time() - s_last_good_read_us) > DHT22_TIMEOUT_US) {
            s_sensor_error = true;
        }
        xSemaphoreGive(s_mutex);

        vTaskDelay(pdMS_TO_TICKS(DHT22_POLL_PERIOD_MS));
    }
}

void dht22_sensor_init(void)
{
    s_mutex = xSemaphoreCreateMutex();
    s_last_good_read_us = esp_timer_get_time();

    gpio_config_t conf = {
        .pin_bit_mask = (1ULL << DHT22_GPIO_PIN),
        .mode = GPIO_MODE_INPUT,       // idle state; dht22_read_raw() flips direction as needed
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&conf);
    gpio_set_level(DHT22_GPIO_PIN, 1);

    xTaskCreate(dht22_task, "dht22_task", 3072, NULL, 6, NULL);
    ESP_LOGI(TAG, "DHT22 sensor reader started (DATA=GPIO%d)", DHT22_GPIO_PIN);
}

void dht22_sensor_get(float *humidity, float *temperature, bool *sensor_error)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (humidity)     *humidity     = s_humidity;
    if (temperature)  *temperature  = s_temperature;
    if (sensor_error) *sensor_error = s_sensor_error;
    xSemaphoreGive(s_mutex);
}
