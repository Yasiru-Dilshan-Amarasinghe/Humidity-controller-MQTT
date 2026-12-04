/* ─── Rotary Encoder Driver (CLK/DT/SW) ─────────────────────────────────
 * CLK -> GPIO2   (interrupt, quadrature clock)
 * DT  -> GPIO3   (read inside CLK's ISR to determine direction)
 * SW  -> GPIO4   (push button, interrupt + software debounce)
 *
 * Single-interrupt quadrature decoding: on every CLK falling edge, we
 * sample DT. If DT is high, the encoder turned one way; if low, the
 * other. This is a common, low-cost approach for cheap mechanical
 * encoders and is combined with a short minimum-interval debounce
 * inside the ISR to reject contact bounce.
 * ───────────────────────────────────────────────────────────────────── */

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "rotary_encoder.h"

#define ENCODER_CLK_PIN  2
#define ENCODER_DT_PIN   3
#define ENCODER_SW_PIN   4

// Minimum time between accepted encoder steps / button presses (debounce)
#define ENCODER_DEBOUNCE_US   2000     // 2 ms
#define BUTTON_DEBOUNCE_US    150000   // 150 ms

static const char *TAG = "rotary_encoder";

static volatile int s_encoder_delta = 0;
static volatile int64_t s_last_encoder_isr_us = 0;

static volatile bool s_button_event = false;
static volatile int64_t s_last_button_isr_us = 0;

static void IRAM_ATTR encoder_clk_isr_handler(void *arg)
{
    int64_t now = esp_timer_get_time();
    if (now - s_last_encoder_isr_us < ENCODER_DEBOUNCE_US) {
        return; // bounce — ignore
    }
    s_last_encoder_isr_us = now;

    int dt_level = gpio_get_level(ENCODER_DT_PIN);
    if (dt_level != 0) {
        s_encoder_delta++;   // clockwise
    } else {
        s_encoder_delta--;   // counter-clockwise
    }
}

static void IRAM_ATTR button_sw_isr_handler(void *arg)
{
    int64_t now = esp_timer_get_time();
    if (now - s_last_button_isr_us < BUTTON_DEBOUNCE_US) {
        return; // bounce — ignore
    }
    s_last_button_isr_us = now;
    s_button_event = true;
}

void rotary_encoder_init(void)
{
    gpio_config_t clk_dt_conf = {
        .pin_bit_mask = (1ULL << ENCODER_CLK_PIN) | (1ULL << ENCODER_DT_PIN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&clk_dt_conf);

    gpio_config_t sw_conf = {
        .pin_bit_mask = (1ULL << ENCODER_SW_PIN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&sw_conf);

    // Shared ISR service for both pins
    ESP_ERROR_CHECK(gpio_install_isr_service(0));

    gpio_set_intr_type(ENCODER_CLK_PIN, GPIO_INTR_NEGEDGE);
    ESP_ERROR_CHECK(gpio_isr_handler_add(ENCODER_CLK_PIN, encoder_clk_isr_handler, NULL));

    gpio_set_intr_type(ENCODER_SW_PIN, GPIO_INTR_NEGEDGE); // button pulls low when pressed
    ESP_ERROR_CHECK(gpio_isr_handler_add(ENCODER_SW_PIN, button_sw_isr_handler, NULL));

    ESP_LOGI(TAG, "Rotary encoder initialized (CLK=GPIO%d, DT=GPIO%d, SW=GPIO%d)",
             ENCODER_CLK_PIN, ENCODER_DT_PIN, ENCODER_SW_PIN);
}

int rotary_encoder_get_delta(void)
{
    // Atomically read-and-clear the accumulated delta
    int delta;
    portDISABLE_INTERRUPTS();
    delta = s_encoder_delta;
    s_encoder_delta = 0;
    portENABLE_INTERRUPTS();
    return delta;
}

bool rotary_encoder_button_pressed(void)
{
    bool pressed;
    portDISABLE_INTERRUPTS();
    pressed = s_button_event;
    s_button_event = false;
    portENABLE_INTERRUPTS();
    return pressed;
}
