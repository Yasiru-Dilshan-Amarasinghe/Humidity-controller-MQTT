#pragma once

#include <stdbool.h>

/* Initializes CLK/DT/SW GPIOs with interrupts. Call once from app_main(). */
void rotary_encoder_init(void);

/* Returns the accumulated encoder steps (positive = clockwise, negative =
 * counter-clockwise) since the last call, then resets the counter to 0. */
int rotary_encoder_get_delta(void);

/* Returns true exactly once per debounced button press, then clears the
 * event. Call this once per control-loop iteration. */
bool rotary_encoder_button_pressed(void);
