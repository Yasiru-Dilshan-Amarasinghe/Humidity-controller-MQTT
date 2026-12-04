#pragma once

#include <stdbool.h>

/* Initializes GPIO1 for the DHT22 and starts its background polling task.
 * Call once from app_main(). Independent of, and does not affect, the
 * existing RS485 Weather Monitor sensor. */
void dht22_sensor_init(void);

/* Thread-safe snapshot of the latest DHT22 reading.
 * sensor_error is true if no valid reading has been obtained within the
 * timeout window (see DHT22_TIMEOUT_US in dht22_sensor.c) — this covers
 * both "sensor not connected" and "checksum kept failing". */
void dht22_sensor_get(float *humidity, float *temperature, bool *sensor_error);
