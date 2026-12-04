#pragma once

/* Copy to mqtt_config.h and fill in the values for your installation.
 * mqtt_config.h is ignored by git so credentials stay local. */
#ifndef HUMIDIFIER_WIFI_SSID
#define HUMIDIFIER_WIFI_SSID "Dialog 4G 569"
#endif
#ifndef HUMIDIFIER_WIFI_PASSWORD
#define HUMIDIFIER_WIFI_PASSWORD "9a5d60e3"
#endif
#ifndef HUMIDIFIER_MQTT_BROKER_URI
#define HUMIDIFIER_MQTT_BROKER_URI "mqtts://ba0fa26c.ala.asia-southeast1.emqxsl.com:8883"
#endif
#ifndef HUMIDIFIER_MQTT_DEVICE_ID
#define HUMIDIFIER_MQTT_DEVICE_ID "01"
#endif
#ifndef HUMIDIFIER_MQTT_USERNAME
#define HUMIDIFIER_MQTT_USERNAME "esp32-controller"
#endif
#ifndef HUMIDIFIER_MQTT_PASSWORD
#define HUMIDIFIER_MQTT_PASSWORD "92824904"
#endif
