#pragma once

// Copy this file to config.h and replace the Wi-Fi placeholders.
#define WIFI_SSID "YOUR_WIFI_SSID"
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"

// NodeMCU D2 is GPIO4.
#define DHT_PIN D2

// Select exactly one sensor type after checking the sensor marking.
// #define DHT_SENSOR_TYPE DHT11
#define DHT_SENSOR_TYPE DHT22

// Generate a long random token and use the same value in linux/hdd-bridge.env.
#define HDD_CONTROL_TOKEN "CHANGE_ME_TO_A_RANDOM_SECRET"

// D5 drives an NPN/N-MOSFET open-collector PWM interface; D6 reads tachometer.
#define FAN_PWM_PIN D5
#define FAN_TACH_PIN D6
#define FAN_TACH_PULSES_PER_REV 2
