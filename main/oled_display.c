
/* ─── SSD1306 OLED driver (I2C) + page-based menu rendering ─────────────
 * OLED: 128x64, I2C, 0.96"
 * SDA -> GPIO8
 * SCL -> GPIO9
 * I2C address: 0x3C (change to 0x3D if required)
 *
 * Compatible with ESP32-C3 and ESP-IDF v6.1.1
 * Uses the new I2C master driver API.
 * ───────────────────────────────────────────────────────────────────── */

#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include <stdint.h>
#include <stdbool.h>

#include "esp_log.h"
#include "esp_err.h"
#include "oled_display.h"
#include "driver/i2c_master.h"

#define I2C_PORT         I2C_NUM_0
#define I2C_SDA_PIN      8
#define I2C_SCL_PIN      9
#define I2C_CLK_HZ       400000
#define I2C_TIMEOUT_MS   1000

#define SSD1306_I2C_ADDR 0x3C
#define OLED_WIDTH       128
#define OLED_HEIGHT      64
#define OLED_PAGES       (OLED_HEIGHT / 8)

static const char *TAG = "oled_display";

static uint8_t s_framebuf[OLED_WIDTH * OLED_PAGES];

static i2c_master_bus_handle_t s_i2c_bus = NULL;
static i2c_master_dev_handle_t s_oled_dev = NULL;

/* ── Minimal 5x7 font ─────────────────────────────────────────────── */

typedef struct {
    char c;
    uint8_t col[5];
} font_glyph_t;

static const font_glyph_t FONT5x7[] = {
    {' ',  {0x00,0x00,0x00,0x00,0x00}},
    {'!',  {0x00,0x00,0x5F,0x00,0x00}},
    {'%',  {0x23,0x13,0x08,0x64,0x62}},
    {'*',  {0x14,0x08,0x3E,0x08,0x14}},
    {'.',  {0x00,0x60,0x60,0x00,0x00}},
    {':',  {0x00,0x36,0x36,0x00,0x00}},
    {'-',  {0x08,0x08,0x08,0x08,0x08}},
    {'>',  {0x00,0x41,0x22,0x14,0x08}},

    {'0',  {0x3E,0x51,0x49,0x45,0x3E}},
    {'1',  {0x00,0x42,0x7F,0x40,0x00}},
    {'2',  {0x42,0x61,0x51,0x49,0x46}},
    {'3',  {0x21,0x41,0x45,0x4B,0x31}},
    {'4',  {0x18,0x14,0x12,0x7F,0x10}},
    {'5',  {0x27,0x45,0x45,0x45,0x39}},
    {'6',  {0x3C,0x4A,0x49,0x49,0x30}},
    {'7',  {0x01,0x71,0x09,0x05,0x03}},
    {'8',  {0x36,0x49,0x49,0x49,0x36}},
    {'9',  {0x06,0x49,0x49,0x29,0x1E}},

    {'A',  {0x7E,0x11,0x11,0x11,0x7E}},
    {'C',  {0x3E,0x41,0x41,0x41,0x22}},
    {'D',  {0x7F,0x41,0x41,0x22,0x1C}},
    {'E',  {0x7F,0x49,0x49,0x49,0x41}},
    {'F',  {0x7F,0x09,0x09,0x09,0x01}},
    {'H',  {0x7F,0x08,0x08,0x08,0x7F}},
    {'I',  {0x00,0x41,0x7F,0x41,0x00}},
    {'L',  {0x7F,0x40,0x40,0x40,0x40}},
    {'M',  {0x7F,0x02,0x0C,0x02,0x7F}},
    {'N',  {0x7F,0x04,0x08,0x10,0x7F}},
    {'O',  {0x3E,0x41,0x41,0x41,0x3E}},
    {'P',  {0x7F,0x09,0x09,0x09,0x06}},
    {'R',  {0x7F,0x09,0x19,0x29,0x46}},
    {'S',  {0x46,0x49,0x49,0x49,0x31}},
    {'T',  {0x01,0x01,0x7F,0x01,0x01}},
    {'U',  {0x3F,0x40,0x40,0x40,0x3F}},
    {'W',  {0x3F,0x40,0x38,0x40,0x3F}},

    {'a',  {0x20,0x54,0x54,0x54,0x78}},
    {'c',  {0x38,0x44,0x44,0x44,0x20}},
    {'d',  {0x38,0x44,0x44,0x48,0x7F}},
    {'e',  {0x38,0x54,0x54,0x54,0x18}},
    {'g',  {0x0C,0x52,0x52,0x52,0x3E}},
    {'h',  {0x7F,0x08,0x04,0x04,0x78}},
    {'i',  {0x00,0x44,0x7D,0x40,0x00}},
    {'l',  {0x00,0x41,0x7F,0x40,0x00}},
    {'m',  {0x7C,0x04,0x18,0x04,0x78}},
    {'n',  {0x7C,0x08,0x04,0x04,0x78}},
    {'o',  {0x38,0x44,0x44,0x44,0x38}},
    {'p',  {0x7C,0x14,0x14,0x14,0x08}},
    {'r',  {0x7C,0x08,0x04,0x04,0x08}},
    {'s',  {0x48,0x54,0x54,0x54,0x20}},
    {'t',  {0x04,0x3F,0x44,0x40,0x20}},
    {'u',  {0x3C,0x40,0x40,0x20,0x7C}},
    {'y',  {0x0C,0x50,0x50,0x50,0x3C}},
};

#define FONT_GLYPH_COUNT (sizeof(FONT5x7) / sizeof(FONT5x7[0]))

static const uint8_t *font_lookup(char c)
{
    for (size_t i = 0; i < FONT_GLYPH_COUNT; i++) {
        if (FONT5x7[i].c == c) {
            return FONT5x7[i].col;
        }
    }

    return FONT5x7[0].col;
}

/* ── Low-level I2C / SSD1306 commands ─────────────────────────────── */

static esp_err_t ssd1306_send_cmd(uint8_t cmd)
{
    if (s_oled_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t buf[2] = {
        0x00,
        cmd
    };

    return i2c_master_transmit(
        s_oled_dev,
        buf,
        sizeof(buf),
        I2C_TIMEOUT_MS
    );
}

static esp_err_t ssd1306_send_data(const uint8_t *data, size_t len)
{
    if (s_oled_dev == NULL || data == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t *buf = malloc(len + 1);

    if (buf == NULL) {
        return ESP_ERR_NO_MEM;
    }

    buf[0] = 0x40;

    memcpy(buf + 1, data, len);

    esp_err_t err = i2c_master_transmit(
        s_oled_dev,
        buf,
        len + 1,
        I2C_TIMEOUT_MS
    );

    free(buf);

    return err;
}

/* ── SSD1306 hardware initialization ──────────────────────────────── */

static void ssd1306_hw_init(void)
{
    const uint8_t init_cmds[] = {
        0xAE,       // Display OFF
        0xD5, 0x80, // Clock divide ratio
        0xA8, 0x3F, // Multiplex ratio
        0xD3, 0x00, // Display offset
        0x40,       // Start line
        0x8D, 0x14, // Charge pump ON
        0x20, 0x00, // Horizontal addressing mode
        0xA1,       // Segment remap
        0xC8,       // COM scan direction
        0xDA, 0x12, // COM pins
        0x81, 0xCF, // Contrast
        0xD9, 0xF1, // Pre-charge period
        0xDB, 0x40, // VCOMH deselect level
        0xA4,       // Resume RAM display
        0xA6,       // Normal display
        0xAF        // Display ON
    };

    for (size_t i = 0; i < sizeof(init_cmds); i++) {
        esp_err_t err = ssd1306_send_cmd(init_cmds[i]);

        if (err != ESP_OK) {
            ESP_LOGE(TAG,
                     "SSD1306 init failed at command 0x%02X (err=%s)",
                     init_cmds[i],
                     esp_err_to_name(err));
            return;
        }
    }
}

/* ── Framebuffer primitives ───────────────────────────────────────── */

static void fb_clear(void)
{
    memset(s_framebuf, 0x00, sizeof(s_framebuf));
}

static void fb_set_pixel(int x, int y)
{
    if (x < 0 || x >= OLED_WIDTH ||
        y < 0 || y >= OLED_HEIGHT) {
        return;
    }

    int page = y / 8;
    int bit = y % 8;

    s_framebuf[page * OLED_WIDTH + x] |= (1U << bit);
}

static void fb_draw_line(int x0, int y0, int x1, int y1)
{
    int dx = abs(x1 - x0);
    int sx = (x0 < x1) ? 1 : -1;

    int dy = -abs(y1 - y0);
    int sy = (y0 < y1) ? 1 : -1;

    int err = dx + dy;

    while (1) {
        fb_set_pixel(x0, y0);

        if (x0 == x1 && y0 == y1) {
            break;
        }

        int e2 = 2 * err;

        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }

        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

static void fb_draw_rect(int x, int y, int w, int h)
{
    fb_draw_line(x, y, x + w - 1, y);
    fb_draw_line(x, y + h - 1, x + w - 1, y + h - 1);
    fb_draw_line(x, y, x, y + h - 1);
    fb_draw_line(x + w - 1, y, x + w - 1, y + h - 1);
}

static void fb_draw_circle(int cx, int cy, int r)
{
    int x = r;
    int y = 0;
    int err = 0;

    while (x >= y) {
        fb_set_pixel(cx + x, cy + y);
        fb_set_pixel(cx + y, cy + x);
        fb_set_pixel(cx - y, cy + x);
        fb_set_pixel(cx - x, cy + y);
        fb_set_pixel(cx - x, cy - y);
        fb_set_pixel(cx - y, cy - x);
        fb_set_pixel(cx + y, cy - x);
        fb_set_pixel(cx + x, cy - y);

        y++;

        if (err <= 0) {
            err += 2 * y + 1;
        }

        if (err > 0) {
            x--;
            err -= 2 * x + 1;
        }
    }
}

static void fb_draw_gear_icon(int cx, int cy, int r)
{
    fb_draw_circle(cx, cy, r);
    fb_draw_circle(cx, cy, (r / 2 > 0) ? (r / 2) : 1);

    for (int i = 0; i < 6; i++) {
        float angle = (float)i * (3.14159265f / 3.0f);

        int x0 = cx + (int)(r * cosf(angle));
        int y0 = cy + (int)(r * sinf(angle));

        int x1 = cx + (int)((r + 3) * cosf(angle));
        int y1 = cy + (int)((r + 3) * sinf(angle));

        fb_draw_line(x0, y0, x1, y1);
    }
}

static void fb_draw_char(int x, int page, char c)
{
    if (x < 0 || x > OLED_WIDTH - 6 ||
        page < 0 || page >= OLED_PAGES) {
        return;
    }

    const uint8_t *glyph = font_lookup(c);

    for (int col = 0; col < 5; col++) {
        s_framebuf[page * OLED_WIDTH + x + col] = glyph[col];
    }

    s_framebuf[page * OLED_WIDTH + x + 5] = 0x00;
}

static void fb_draw_string(int x, int page, const char *str)
{
    if (str == NULL) {
        return;
    }

    int cursor = x;

    while (*str && cursor <= OLED_WIDTH - 6) {
        fb_draw_char(cursor, page, *str);

        cursor += 6;
        str++;
    }
}

static int text_width_px(const char *str)
{
    return (int)strlen(str) * 6;
}

static void fb_draw_string_centered(int page, const char *str)
{
    if (str == NULL) {
        return;
    }

    int w = text_width_px(str);
    int x = (OLED_WIDTH - w) / 2;

    if (x < 0) {
        x = 0;
    }

    fb_draw_string(x, page, str);
}

/* ── Send framebuffer to OLED ─────────────────────────────────────── */

static void ssd1306_flush(void)
{
    esp_err_t err;

    err = ssd1306_send_cmd(0x21);
    if (err != ESP_OK) goto flush_error;

    err = ssd1306_send_cmd(0);
    if (err != ESP_OK) goto flush_error;

    err = ssd1306_send_cmd(OLED_WIDTH - 1);
    if (err != ESP_OK) goto flush_error;

    err = ssd1306_send_cmd(0x22);
    if (err != ESP_OK) goto flush_error;

    err = ssd1306_send_cmd(0);
    if (err != ESP_OK) goto flush_error;

    err = ssd1306_send_cmd(OLED_PAGES - 1);
    if (err != ESP_OK) goto flush_error;

    err = ssd1306_send_data(s_framebuf, sizeof(s_framebuf));

    if (err != ESP_OK) {
        goto flush_error;
    }

    return;

flush_error:
    ESP_LOGE(TAG, "OLED framebuffer update failed: %s",
             esp_err_to_name(err));
}

/* ── Public API: initialization ───────────────────────────────────── */

void oled_display_init(void)
{
    if (s_oled_dev != NULL) {
        ESP_LOGW(TAG, "OLED already initialized");
        return;
    }

    i2c_master_bus_config_t bus_config = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = I2C_PORT,
        .sda_io_num = I2C_SDA_PIN,
        .scl_io_num = I2C_SCL_PIN,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true
    };

    esp_err_t err = i2c_new_master_bus(
        &bus_config,
        &s_i2c_bus
    );

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2C bus initialization failed: %s",
                 esp_err_to_name(err));
        s_i2c_bus = NULL;
        return;
    }

    i2c_device_config_t oled_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = SSD1306_I2C_ADDR,
        .scl_speed_hz = I2C_CLK_HZ
    };

    err = i2c_master_bus_add_device(
        s_i2c_bus,
        &oled_config,
        &s_oled_dev
    );

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OLED I2C device registration failed: %s",
                 esp_err_to_name(err));

        i2c_del_master_bus(s_i2c_bus);
        s_i2c_bus = NULL;
        s_oled_dev = NULL;
        return;
    }

    ESP_LOGI(TAG, "I2C master bus initialized");

    ssd1306_hw_init();

    fb_clear();
    ssd1306_flush();

    ESP_LOGI(TAG,
             "OLED initialization completed (SDA=GPIO%d, SCL=GPIO%d, Address=0x%02X)",
             I2C_SDA_PIN,
             I2C_SCL_PIN,
             SSD1306_I2C_ADDR);
}

/* ── Public API: display pages ────────────────────────────────────── */

void oled_draw_splash_page(void)
{
    fb_clear();

    fb_draw_rect(4, 4, OLED_WIDTH - 8, OLED_HEIGHT - 8);
    fb_draw_string_centered(3, "Welcome");

    ssd1306_flush();
}

void oled_draw_home_page(void)
{
    fb_clear();

    fb_draw_string_centered(1, "HUMIDIFIER");
    fb_draw_string_centered(2, "CONTROLLER");

    fb_draw_gear_icon(112, 52, 7);
    fb_draw_string(40, 6, "Settings");

    ssd1306_flush();
}

void oled_draw_settings_page(int selected_index)
{
    fb_clear();

    fb_draw_string(0, 1,
                   (selected_index == 0) ? ">Sensors" : " Sensors");

    fb_draw_string(0, 3,
                   (selected_index == 1) ? ">Return" : " Return");

    ssd1306_flush();
}

void oled_draw_sensor_selection_page(int selected_index, int active_index)
{
    char line[24];

    fb_clear();

    snprintf(line, sizeof(line), "%sWeather Monitor%s",
             (selected_index == 0) ? ">" : " ",
             (active_index == 0) ? "*" : "");

    fb_draw_string(0, 1, line);

    snprintf(line, sizeof(line), "%sDHT22%s",
             (selected_index == 1) ? ">" : " ",
             (active_index == 1) ? "*" : "");

    fb_draw_string(0, 3, line);

    fb_draw_string(0, 5,
                   (selected_index == 2) ? ">Return" : " Return");

    fb_draw_string(0, 7, "* controls relays");

    ssd1306_flush();
}

void oled_draw_sensor_detail_page(const char *title,
                                  float humidity,
                                  float hum_threshold,
                                  float temperature,
                                  float temp_threshold,
                                  sensor_field_t field,
                                  bool editing,
                                  bool is_active)
{
    char line[24];

    fb_clear();

    snprintf(line, sizeof(line), "%s%s",
             (title != NULL) ? title : "Sensor",
             is_active ? " *" : "");

    fb_draw_string(0, 0, line);

    snprintf(line, sizeof(line), "Humidity : %.1f%%", humidity);
    fb_draw_string(0, 1, line);

    snprintf(line, sizeof(line), "%sH Limit  : %.1f%%",
             (field == FIELD_HUM_THRESHOLD) ? ">" : " ",
             hum_threshold);

    fb_draw_string(0, 2, line);

    snprintf(line, sizeof(line), "Temp     : %.1fC", temperature);
    fb_draw_string(0, 4, line);

    snprintf(line, sizeof(line), "%sT Limit  : %.1fC",
             (field == FIELD_TEMP_THRESHOLD) ? ">" : " ",
             temp_threshold);

    fb_draw_string(0, 5, line);

    fb_draw_string(0, 7,
                   (field == FIELD_RETURN) ? ">Return" : " Return");

    if (editing) {
        fb_draw_string(90, 0, "EDIT");
    }

    ssd1306_flush();
}

void oled_draw_sensor_error(void)
{
    fb_clear();

    fb_draw_string_centered(3, "SENSOR ERROR!");
    fb_draw_string_centered(5, "check wiring");

    ssd1306_flush();
}
