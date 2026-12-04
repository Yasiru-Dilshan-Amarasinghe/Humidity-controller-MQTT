/* ─── Relay Control Driver ───────────────────────────────────────────────
 * GPIO5  -> Humidifier power enable (held HIGH)
 * GPIO6  -> Humidifier on/off control (HIGH = ON, LOW = OFF)
 * GPIO7  -> Bulb 1 (230V)
 * GPIO10 -> Bulb 2 (230V)
 *
 * IMPORTANT: Most cheap 4-channel relay modules are ACTIVE-LOW (a LOW
 * signal energizes the relay). Some are active-high. Check your specific
 * module and flip RELAY_ACTIVE_LEVEL below if the relays behave inverted
 * (e.g. they click ON when you tell them to turn OFF).
 * ───────────────────────────────────────────────────────────────────── */

#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "relay_control.h"

#include <math.h>

#define HUMIDIFIER_POWER_PIN   5
#define HUMIDIFIER_CONTROL_PIN 6
#define RELAY_BULB1_PIN        7
#define RELAY_BULB2_PIN        10

#define HUMIDIFIER_STARTUP_HOLD_MS 3000

// 1 = active-high (GPIO high energizes relay), 0 = active-low (0 means when GPIO is low relay active )
#define RELAY_ACTIVE_LEVEL     0

#define BULB_PID_INTERVAL_US   2000000LL 
#define BULB_RELAY_WINDOW_US   60000000LL
#define BULB_PID_KP            10.0f
#define BULB_PID_KI            0.01f
#define BULB_PID_KD            10.0f
#define BULB_PID_FILTER_S      20.0f

static const char *TAG = "relay_control";

static bool s_bulb_controller_initialized;
static int64_t s_bulb_pid_update_us;
static int64_t s_bulb_window_start_us;
static float s_bulb_previous_measurement;
static float s_bulb_integral;
static float s_bulb_filtered_derivative;
static float s_bulb_duty;
static float s_bulb_latched_duty;

static inline int relay_on_level(void)  { return RELAY_ACTIVE_LEVEL ? 1 : 0; }
static inline int relay_off_level(void) { return RELAY_ACTIVE_LEVEL ? 0 : 1; }

static void mist_request_state(bool turn_on)
{
    gpio_set_level(HUMIDIFIER_CONTROL_PIN, turn_on ? 1 : 0);
}

static float clamp_duty(float duty)
{
    if (duty < 0.0f) return 0.0f;
    if (duty > 100.0f) return 100.0f;
    return duty;
}

void relay_control_init(void)
{       //setup GPIOs for humidifier and bulbs as outputs removing intermnal pull up and pull down
    gpio_config_t conf = {
        .pin_bit_mask = (1ULL << HUMIDIFIER_POWER_PIN) |
                         (1ULL << HUMIDIFIER_CONTROL_PIN) |
                         (1ULL << RELAY_BULB1_PIN) |
                         (1ULL << RELAY_BULB2_PIN),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&conf);

    gpio_set_level(HUMIDIFIER_POWER_PIN, 1);

    gpio_set_level(HUMIDIFIER_CONTROL_PIN, 1);
    gpio_set_level(RELAY_BULB1_PIN, relay_off_level());
    gpio_set_level(RELAY_BULB2_PIN, relay_off_level());
    vTaskDelay(pdMS_TO_TICKS(HUMIDIFIER_STARTUP_HOLD_MS));     //to off humidifier after startup and reset

    ESP_LOGI(TAG, "Humidifier power enabled (GPIO%d HIGH); on/off control on GPIO%d; "
                  "bulb relays initialized (GPIO%d, GPIO%d)",
             HUMIDIFIER_POWER_PIN, HUMIDIFIER_CONTROL_PIN,
             RELAY_BULB1_PIN, RELAY_BULB2_PIN);
}

void relay_set_mist_humidity(float humidity, float setpoint)
{
    if (!isfinite(humidity) || !isfinite(setpoint) ||
        humidity < 0.0f || humidity > 100.0f ||
        setpoint < 0.0f || setpoint > 100.0f) {
        mist_request_state(false);
        return;
    }

    mist_request_state(humidity+2 < setpoint);
}

void relay_set_bulbs(float temperature, float setpoint)
{
    int64_t now_us = esp_timer_get_time();
    //find temperature reading is finite value
    if (!isfinite(temperature) || !isfinite(setpoint)) {      
        gpio_set_level(RELAY_BULB1_PIN, relay_off_level());
        gpio_set_level(RELAY_BULB2_PIN, relay_off_level());
        s_bulb_controller_initialized = false;
        s_bulb_integral = 0.0f;
        s_bulb_filtered_derivative = 0.0f;
        return;
    }
    //initial PID setup(initial intrigal part, derivative part, duty cycle) and update the PID controller every 2 seconds
    if (!s_bulb_controller_initialized) {
        s_bulb_controller_initialized = true;
        s_bulb_pid_update_us = now_us;
        s_bulb_window_start_us = now_us;
        s_bulb_previous_measurement = temperature;
        s_bulb_integral = 0.0f;
        s_bulb_filtered_derivative = 0.0f;
        s_bulb_duty = clamp_duty(BULB_PID_KP * (setpoint - temperature));
        s_bulb_latched_duty = s_bulb_duty;
    } else {
        int64_t pid_elapsed_us = now_us - s_bulb_pid_update_us;

        if (pid_elapsed_us >= BULB_PID_INTERVAL_US) {
            float elapsed_s = (float)pid_elapsed_us / 1000000.0f;  //PID wants time in seconds, so convert from microseconds to seconds
            float error = setpoint - temperature;
            float measurement_rate =
                (temperature - s_bulb_previous_measurement) / elapsed_s;
            float alpha = BULB_PID_FILTER_S / (BULB_PID_FILTER_S + elapsed_s);
            float p_term = BULB_PID_KP * error;
            float d_term;
            float raw;

            s_bulb_previous_measurement = temperature;
            s_bulb_pid_update_us = now_us;
            s_bulb_filtered_derivative =
                alpha * s_bulb_filtered_derivative +
                (1.0f - alpha) * measurement_rate;
            d_term = -BULB_PID_KD * s_bulb_filtered_derivative;
            raw = p_term + BULB_PID_KI * s_bulb_integral + d_term;

            if ((raw >= 0.0f && raw <= 100.0f) ||
                (raw > 100.0f && error < 0.0f) ||
                (raw < 0.0f && error > 0.0f)) {
                s_bulb_integral += error * elapsed_s;
            }

            s_bulb_duty = clamp_duty(
                p_term + BULB_PID_KI * s_bulb_integral + d_term);
        }

        if (now_us - s_bulb_window_start_us >= BULB_RELAY_WINDOW_US) {
            int64_t windows_elapsed =
                (now_us - s_bulb_window_start_us) / BULB_RELAY_WINDOW_US;
            s_bulb_window_start_us += windows_elapsed * BULB_RELAY_WINDOW_US;
            s_bulb_latched_duty = s_bulb_duty;
        }
    }

    int64_t window_position_us = now_us - s_bulb_window_start_us;
    int64_t on_time_us =
        (int64_t)(BULB_RELAY_WINDOW_US * s_bulb_latched_duty / 100.0f);
    int level = window_position_us < on_time_us
        ? relay_on_level()
        : relay_off_level();

    gpio_set_level(RELAY_BULB1_PIN, level);
    gpio_set_level(RELAY_BULB2_PIN, level);
}
