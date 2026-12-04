#pragma once

#include <stdbool.h>

/* Initializes relay GPIOs. Call once from app_main(). */
void relay_control_init(void);

/* GPIO6 directly controls the humidifier: HIGH = ON, LOW = OFF.
 * Pass NaN to request OFF. */
void relay_set_mist_humidity(float humidity, float setpoint);

/* Relays on GPIO7 and GPIO10: temperature PID with time-proportioned
 * switching in a 60-second relay window. Pass NaN to force the bulbs OFF
 * and reset the controller. */
void relay_set_bulbs(float temperature, float setpoint);
