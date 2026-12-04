#pragma once

#include <stdbool.h>

/* Initializes UART1 for the RS485 sensor and starts its background
 * reader task. Call once from app_main(). */
void rs485_sensor_init(void);

/* Thread-safe snapshot of the latest sensor readings.
 * sensor_error is true if no valid line has been received within the
 * timeout window (see SENSOR_TIMEOUT_US in rs485_sensor.c). */
void rs485_sensor_get(float *humidity, float *temperature,
                       float *sht35_temp, bool *sensor_error);
