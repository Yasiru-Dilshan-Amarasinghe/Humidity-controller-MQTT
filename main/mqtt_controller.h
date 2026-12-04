#pragma once

#include <stdbool.h>

typedef struct {
    bool has_sensor;
    bool select_sensor;
    bool sensor_is_dht22;
    bool has_humidity;
    bool has_temperature;
    float target_rh;
    float target_temp_c;
} mqtt_setpoint_command_t;

typedef struct {
    const char *active_sensor;
    float temp_c;
    float rh;
    float target_temp_c;
    float target_rh;
    bool sensor_error;
} mqtt_state_t;

void mqtt_controller_start(void);
bool mqtt_controller_receive_setpoint(mqtt_setpoint_command_t *command);
bool mqtt_controller_take_publish_request(void);
void mqtt_controller_publish_state(const mqtt_state_t *state);
