/* ─── ESP32-C3 Humidity & Temperature Controlled Humidifier System ──────
 * See rs485_sensor.h, dht22_sensor.h, oled_display.h, rotary_encoder.h,
 * relay_control.h for individual module responsibilities.
 *
 * This revision adds:
 *   - A second sensor (DHT22 on GPIO0 — see dht22_sensor.c for the pin
 *     note, since the original GPIO2 spec conflicts with the encoder).
 *   - A Sensor Selection page between Settings and the per-sensor pages.
 *   - Independent threshold storage per sensor.
 *
 * The mist maker uses direct humidity threshold switching; the bulb relays
 * use a temperature PID controller. Each active sensor's thresholds are
 * setpoints.
 * ───────────────────────────────────────────────────────────────────── */

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_log.h"

#include "rs485_sensor.h"
#include "dht22_sensor.h"
#include "oled_display.h"
#include "rotary_encoder.h"
#include "relay_control.h"
#include "mqtt_controller.h"

#include <math.h>

static const char *TAG = "main";

// ── Weather Monitor thresholds; used by relay control when this sensor
//    is active. ────────────────────────────────────────────────────────
static float s_wm_hum_threshold  = 60.0f; // %RH
static float s_wm_temp_threshold = 32.0f; // °C

// ── DHT22 thresholds — independent and used when the DHT22 is the
//    active sensor for relay control. ─────────────────────────────────
static float s_dht_hum_threshold  = 60.0f; // %RH
static float s_dht_temp_threshold = 32.0f; // °C

// Step size per encoder click, and valid ranges — UNCHANGED, shared by
// both sensors' threshold editing (same editing behavior, per spec).
#define HUM_STEP        0.5f
#define HUM_MIN         0.0f
#define HUM_MAX         100.0f

#define TEMP_STEP       0.5f
#define TEMP_MIN        0.0f
#define TEMP_MAX        50.0f

// ── Which sensor currently drives relay control. Set whenever the user
//    opens a sensor's detail page from Sensor Selection — see the
//    PAGE_SENSOR_SELECTION case below. Defaults to Weather Monitor so
//    behavior at first boot matches the previous version. ─────────────
typedef enum {
    ACTIVE_SENSOR_WEATHER_MONITOR = 0,
    ACTIVE_SENSOR_DHT22,
} active_sensor_t;

static active_sensor_t s_active_sensor = ACTIVE_SENSOR_WEATHER_MONITOR;

#define CONTROL_LOOP_PERIOD_MS   150
#define SPLASH_DURATION_US       (2500 * 1000LL) // 2.5 s
#define SETTINGS_ITEM_COUNT      2 // Sensors, Return
#define SENSOR_SELECT_ITEM_COUNT 3 // Weather Monitor, DHT22, Return

static float clampf(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void apply_threshold_value(sensor_field_t field, float value,
                                  float *hum_threshold, float *temp_threshold)
{
    if (field == FIELD_HUM_THRESHOLD) {
        *hum_threshold = clampf(value, HUM_MIN, HUM_MAX);
    } else if (field == FIELD_TEMP_THRESHOLD) {
        *temp_threshold = clampf(value, TEMP_MIN, TEMP_MAX);
    }
}

// Applies one encoder step to whichever threshold `field` currently
// points at, for whichever sensor's thresholds are passed in. Shared by
// both PAGE_WEATHER_MONITOR and PAGE_DHT22 so the editing behavior is
// guaranteed identical between sensors, per spec.
static void apply_threshold_step(sensor_field_t field, int delta,
                                  float *hum_threshold, float *temp_threshold)
{
    if (delta == 0) return;
    if (field == FIELD_HUM_THRESHOLD) {
        apply_threshold_value(field, *hum_threshold + delta * HUM_STEP,
                              hum_threshold, temp_threshold);
    } else if (field == FIELD_TEMP_THRESHOLD) {
        apply_threshold_value(field, *temp_threshold + delta * TEMP_STEP,
                              hum_threshold, temp_threshold);
    }
    // FIELD_RETURN isn't a threshold — rotation does nothing while it's selected.
}

static void run_relay_control(float humidity, float temperature,
                               float hum_threshold, float temp_threshold,
                               bool sensor_error)
{
    if (sensor_error) {
        // A missing sensor reading must not leave either actuator running.
        relay_set_mist_humidity(NAN, hum_threshold);
        relay_set_bulbs(NAN, temp_threshold);
        return;
    }

    relay_set_mist_humidity(humidity, hum_threshold);
    relay_set_bulbs(temperature, temp_threshold);
}

static void control_task(void *arg)
{
    ui_page_t page = PAGE_SPLASH;
    int64_t splash_start_us = esp_timer_get_time();
    int64_t last_state_publish_us = 0;

    int settings_selection = 0;       // 0 = Sensors, 1 = Return
    int sensor_selection = 0;         // 0 = Weather Monitor, 1 = DHT22, 2 = Return
    sensor_field_t field_selection = FIELD_HUM_THRESHOLD;
    bool editing = false;

    while (1) {
        // ── Read latest sensor snapshots (Weather Monitor UNCHANGED,
        //    DHT22 is new and independent) ───────────────────────────
        float wm_humidity, wm_temperature, wm_sht35_temp;
        bool wm_sensor_error;
        rs485_sensor_get(&wm_humidity, &wm_temperature, &wm_sht35_temp, &wm_sensor_error);

        float dht_humidity, dht_temperature;
        bool dht_sensor_error;
        dht22_sensor_get(&dht_humidity, &dht_temperature, &dht_sensor_error);

        // ── Read encoder input once per loop iteration ──────────────
        bool button_pressed = rotary_encoder_button_pressed();
        int delta = rotary_encoder_get_delta();
        bool local_setpoints_changed = false;

        // ── Page navigation state machine ───────────────────────────
        active_sensor_t previous_sensor = s_active_sensor;
        switch (page) {

            case PAGE_SPLASH:
                if (esp_timer_get_time() - splash_start_us > SPLASH_DURATION_US) {
                    page = PAGE_HOME;
                }
                break;

            case PAGE_HOME:
                if (button_pressed) {
                    page = PAGE_SETTINGS;
                    settings_selection = 0;
                }
                break;

            case PAGE_SETTINGS:
                if (delta != 0) {
                    settings_selection = (settings_selection + (delta > 0 ? 1 : -1)
                                           + SETTINGS_ITEM_COUNT) % SETTINGS_ITEM_COUNT;
                }
                if (button_pressed) {
                    if (settings_selection == 0) {
                        page = PAGE_SENSOR_SELECTION;
                        sensor_selection = 0;
                    } else {
                        page = PAGE_HOME; // "Return"
                    }
                }
                break;

            case PAGE_SENSOR_SELECTION:
                if (delta != 0) {
                    sensor_selection = (sensor_selection + (delta > 0 ? 1 : -1)
                                         + SENSOR_SELECT_ITEM_COUNT) % SENSOR_SELECT_ITEM_COUNT;
                }
                if (button_pressed) {
                    if (sensor_selection == 0) {
                        page = PAGE_WEATHER_MONITOR;
                        field_selection = FIELD_HUM_THRESHOLD;
                        editing = false;
                        s_active_sensor = ACTIVE_SENSOR_WEATHER_MONITOR;
                        ESP_LOGI(TAG, "Active control sensor -> Weather Monitor");
                    } else if (sensor_selection == 1) {
                        page = PAGE_DHT22;
                        field_selection = FIELD_HUM_THRESHOLD;
                        editing = false;
                        s_active_sensor = ACTIVE_SENSOR_DHT22;
                        ESP_LOGI(TAG, "Active control sensor -> DHT22");
                    } else {
                        page = PAGE_SETTINGS; // "Return"
                    }
                }
                break;

            case PAGE_WEATHER_MONITOR:
            case PAGE_DHT22:
                if (!editing) {
                    if (delta != 0) {
                        field_selection = (field_selection + (delta > 0 ? 1 : -1)
                                            + SENSOR_FIELD_COUNT) % SENSOR_FIELD_COUNT;
                    }
                    if (button_pressed) {
                        if (field_selection == FIELD_RETURN) {
                            page = PAGE_SENSOR_SELECTION;
                        } else {
                            editing = true; // enter edit mode on either threshold field
                        }
                    }
                } else {
                    // Editing — SAME step/clamp logic as before, just
                    // pointed at whichever sensor's thresholds this page
                    // belongs to.
                    if (page == PAGE_WEATHER_MONITOR) {
                        float previous_humidity = s_wm_hum_threshold;
                        float previous_temperature = s_wm_temp_threshold;
                        apply_threshold_step(field_selection, delta,
                                              &s_wm_hum_threshold, &s_wm_temp_threshold);
                        local_setpoints_changed =
                            previous_humidity != s_wm_hum_threshold ||
                            previous_temperature != s_wm_temp_threshold;
                    } else {
                        float previous_humidity = s_dht_hum_threshold;
                        float previous_temperature = s_dht_temp_threshold;
                        apply_threshold_step(field_selection, delta,
                                              &s_dht_hum_threshold, &s_dht_temp_threshold);
                        local_setpoints_changed =
                            previous_humidity != s_dht_hum_threshold ||
                            previous_temperature != s_dht_temp_threshold;
                    }
                    if (button_pressed) {
                        editing = false; // save (already applied live) + exit edit mode
                    }
                }
                break;
        }

        mqtt_setpoint_command_t command;
        bool setpoints_changed = local_setpoints_changed || previous_sensor != s_active_sensor;
        while (mqtt_controller_receive_setpoint(&command)) {
            if (command.has_sensor) {
                active_sensor_t requested = command.sensor_is_dht22
                    ? ACTIVE_SENSOR_DHT22 : ACTIVE_SENSOR_WEATHER_MONITOR;
                if (command.select_sensor) {
                    if (s_active_sensor != requested) {
                        s_active_sensor = requested;
                        sensor_selection = command.sensor_is_dht22 ? 1 : 0;
                        if (page == PAGE_WEATHER_MONITOR || page == PAGE_DHT22) {
                            page = command.sensor_is_dht22 ? PAGE_DHT22 : PAGE_WEATHER_MONITOR;
                            field_selection = FIELD_HUM_THRESHOLD;
                            editing = false;
                        }
                    }
                    setpoints_changed = true;
                    continue;
                }
                if (requested != s_active_sensor) {
                    setpoints_changed = true;
                    continue;
                }
            }
            float *humidity_target = (s_active_sensor == ACTIVE_SENSOR_WEATHER_MONITOR)
                ? &s_wm_hum_threshold : &s_dht_hum_threshold;
            float *temperature_target = (s_active_sensor == ACTIVE_SENSOR_WEATHER_MONITOR)
                ? &s_wm_temp_threshold : &s_dht_temp_threshold;

            if (command.has_humidity && *humidity_target != command.target_rh) {
                apply_threshold_value(FIELD_HUM_THRESHOLD, command.target_rh,
                                      humidity_target, temperature_target);
                setpoints_changed = true;
            }
            if (command.has_temperature && *temperature_target != command.target_temp_c) {
                apply_threshold_value(FIELD_TEMP_THRESHOLD, command.target_temp_c,
                                      humidity_target, temperature_target);
                setpoints_changed = true;
            }
        }

        // ── Control logic — runs every loop regardless of which page is
        //    displayed, but now follows whichever sensor is currently
        //    "active" (last opened from Sensor Selection), per your
        //    request. ──────────────────────────────────────────────────
        if (s_active_sensor == ACTIVE_SENSOR_WEATHER_MONITOR) {
            run_relay_control(wm_humidity, wm_temperature,
                               s_wm_hum_threshold, s_wm_temp_threshold,
                               wm_sensor_error);
        } else {
            run_relay_control(dht_humidity, dht_temperature,
                               s_dht_hum_threshold, s_dht_temp_threshold,
                               dht_sensor_error);
        }

        int64_t now_us = esp_timer_get_time();
        bool publish_requested = mqtt_controller_take_publish_request();
        if (setpoints_changed || publish_requested ||
            now_us - last_state_publish_us >= 5 * 1000 * 1000LL) {
            bool using_weather_monitor = s_active_sensor == ACTIVE_SENSOR_WEATHER_MONITOR;
            mqtt_state_t state = {
                .active_sensor = using_weather_monitor ? "weather_monitor" : "dht22",
                .temp_c = using_weather_monitor ? wm_temperature : dht_temperature,
                .rh = using_weather_monitor ? wm_humidity : dht_humidity,
                .target_temp_c = using_weather_monitor ? s_wm_temp_threshold : s_dht_temp_threshold,
                .target_rh = using_weather_monitor ? s_wm_hum_threshold : s_dht_hum_threshold,
                .sensor_error = using_weather_monitor ? wm_sensor_error : dht_sensor_error,
            };
            mqtt_controller_publish_state(&state);
            last_state_publish_us = now_us;
        }

        // ── Render current page ──────────────────────────────────────
        switch (page) {
            case PAGE_SPLASH:
                oled_draw_splash_page();
                break;
            case PAGE_HOME:
                oled_draw_home_page();
                break;
            case PAGE_SETTINGS:
                oled_draw_settings_page(settings_selection);
                break;
            case PAGE_SENSOR_SELECTION:
                oled_draw_sensor_selection_page(sensor_selection, (int)s_active_sensor);
                break;
            case PAGE_WEATHER_MONITOR:
                if (wm_sensor_error) {
                    oled_draw_sensor_error();
                } else {
                    oled_draw_sensor_detail_page("Weather Monitor",
                                                  wm_humidity, s_wm_hum_threshold,
                                                  wm_temperature, s_wm_temp_threshold,
                                                  field_selection, editing,
                                                  s_active_sensor == ACTIVE_SENSOR_WEATHER_MONITOR);
                }
                break;
            case PAGE_DHT22:
                if (dht_sensor_error) {
                    oled_draw_sensor_error();
                } else {
                    oled_draw_sensor_detail_page("DHT22",
                                                  dht_humidity, s_dht_hum_threshold,
                                                  dht_temperature, s_dht_temp_threshold,
                                                  field_selection, editing,
                                                  s_active_sensor == ACTIVE_SENSOR_DHT22);
                }
                break;
        }

        vTaskDelay(pdMS_TO_TICKS(CONTROL_LOOP_PERIOD_MS));
    }
}

void app_main(void)
{
    rs485_sensor_init();
    dht22_sensor_init();
    oled_display_init();
    rotary_encoder_init();
    relay_control_init();

    xTaskCreate(control_task, "control_task", 4096, NULL, 5, NULL);
    mqtt_controller_start();

    ESP_LOGI(TAG, "Humidifier controller started. WM thresholds: hum=%.1f%% temp=%.1fC | "
                  "DHT22 thresholds: hum=%.1f%% temp=%.1fC",
             s_wm_hum_threshold, s_wm_temp_threshold,
             s_dht_hum_threshold, s_dht_temp_threshold);
}

/* ─── Notes ───────────────────────────────────────────────────────────
 * - DHT22 is wired to GPIO1 (see dht22_sensor.c) — GPIO2 is the
 *   encoder's CLK pin in this project, so it couldn't be used as the
 *   original spec suggested.
 * - Relay control now follows whichever sensor was most recently opened
 *   from the Sensor Selection page (s_active_sensor) — Weather Monitor
 *   by default at boot. The OLED marks the active sensor with a small
 *   "*" on both the Sensor Selection list and that sensor's own detail
 *   page, so it's always visible which one is currently driving relays.
 * - Humidity control switches the mist maker on below its setpoint and off
 *   at or above it; invalid sensor readings force both actuators off.
 * - Adding a THIRD sensor later:
 *     1. Add PAGE_<NAME> to ui_page_t in oled_display.h
 *     2. Add its own driver module (init + get functions) like
 *        dht22_sensor.c
 *     3. Add its own threshold variables in this file
 *     4. Add an ACTIVE_SENSOR_<NAME> entry to active_sensor_t
 *     5. Add one line to oled_draw_sensor_selection_page() in
 *        oled_display.c (bump SENSOR_SELECT_ITEM_COUNT)
 *     6. Add one case each to the navigation switch AND the render
 *        switch above, calling the SAME oled_draw_sensor_detail_page()
 *        and run_relay_control() — no new logic needed, since both are
 *        already generic.
 * - Thresholds for both sensors still live only in RAM and reset on
 *   reboot. Say the word if you want NVS persistence added.
 * - RELAY_ACTIVE_LEVEL in relay_control.c should already be set to 0,
 *   matching your active-low relay board from earlier debugging.
 * ───────────────────────────────────────────────────────────────────── */
