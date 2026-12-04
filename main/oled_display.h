#pragma once

#include <stdbool.h>

// ── Top-level page state machine ─────────────────────────────────────────
typedef enum {
    PAGE_SPLASH = 0,
    PAGE_HOME,
    PAGE_SETTINGS,
    PAGE_SENSOR_SELECTION,
    PAGE_WEATHER_MONITOR,
    PAGE_DHT22,
} ui_page_t;

// Selectable field on a per-sensor detail page. FIELD_RETURN is a
// non-editable "go back" item rather than a threshold.
typedef enum {
    FIELD_HUM_THRESHOLD = 0,
    FIELD_TEMP_THRESHOLD,
    FIELD_RETURN,
} sensor_field_t;

#define SENSOR_FIELD_COUNT 3

/* Initializes I2C + SSD1306 OLED. Call once from app_main(). */
void oled_display_init(void);

/* Page 1 — splash/welcome screen. */
void oled_draw_splash_page(void);

/* Page 2 — home screen with system name + settings icon. */
void oled_draw_home_page(void);

/* Page 3 — settings menu. selected_index: 0 = Sensors, 1 = Return. */
void oled_draw_settings_page(int selected_index);

/* Page 4 — sensor selection. selected_index: 0 = Weather Monitor,
 * 1 = DHT22, 2 = Return. active_index (0 or 1, or -1 for none) marks
 * whichever sensor is currently driving relay control, independent of
 * which item the cursor is on. Add more sensors here later — see
 * main.c notes. */
void oled_draw_sensor_selection_page(int selected_index, int active_index);

/* Page 5/6 — shared renderer for ANY sensor's detail page: current
 * humidity/temperature readings plus their independently editable
 * thresholds. Pass a short title ("Weather Monitor", "DHT22", ...),
 * that sensor's own values, and whether THIS sensor is the one
 * currently driving relay control — this is what makes adding a third
 * sensor later just a matter of calling this again with new data, no
 * new drawing code required. */
void oled_draw_sensor_detail_page(const char *title,
                                   float humidity, float hum_threshold,
                                   float temperature, float temp_threshold,
                                   sensor_field_t field, bool editing,
                                   bool is_active);

/* Full-screen sensor error overlay, usable on any data-driven page. */
void oled_draw_sensor_error(void);
