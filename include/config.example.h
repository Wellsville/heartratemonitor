// Copy to config.h and fill in. config.h is gitignored.
#ifndef CONFIG_H
#define CONFIG_H

// WiFi Configuration
#define WIFI_SSID "your-ssid"
#define WIFI_PASSWORD "your-wifi-password"

// MQTT Configuration
#define MQTT_BROKER "192.168.1.10"
#define MQTT_PORT 1883
#define MQTT_USERNAME "mqtt-user"
#define MQTT_PASSWORD "mqtt-password"

// Device Configuration - Change this for each device (1-8)
#define DEVICE_ID "heartratemonitor-1"
// Network hostname defaults to hrmonitor<N> (from DEVICE_ID), e.g.
// http://hrmonitor1.local/. Uncomment to override.
// #define HOSTNAME "hrmonitor1"
// Home Assistant device name defaults to "Heart Rate Monitor <N>" (from
// DEVICE_ID). Uncomment to override.
// #define DEVICE_NAME "Heart Rate Monitor 1"

// OTA (over-the-air) update password. Upload with:
//   HRM_OTA_PASSWORD=<this value> pio run -e d1_mini_ota -t upload
#define OTA_PASSWORD "change-me"

// MQTT Topics (auto-generated from DEVICE_ID)
#define MQTT_TOPIC_HEARTRATE "heartrate/" DEVICE_ID "/bpm"
#define MQTT_TOPIC_SPO2 "heartrate/" DEVICE_ID "/spo2"
#define MQTT_TOPIC_STRESS "heartrate/" DEVICE_ID "/stress"
#define MQTT_TOPIC_HRV "heartrate/" DEVICE_ID "/hrv"
#define MQTT_TOPIC_REACTION "heartrate/" DEVICE_ID "/reaction"
#define MQTT_TOPIC_MOTION "heartrate/" DEVICE_ID "/motion"
#define MQTT_TOPIC_MOVING "heartrate/" DEVICE_ID "/moving"
#define MQTT_TOPIC_STATUS "heartrate/" DEVICE_ID "/status"
#define MQTT_TOPIC_CONTACT "heartrate/" DEVICE_ID "/contact"
#define MQTT_TOPIC_RSSI "heartrate/" DEVICE_ID "/rssi"
#define MQTT_TOPIC_BASELINE "heartrate/" DEVICE_ID "/baseline"
#define MQTT_TOPIC_CALIBRATION "heartrate/" DEVICE_ID "/calibration"
#define MQTT_TOPIC_BASELINE_RESET "heartrate/" DEVICE_ID "/baseline/reset"
#define MQTT_TOPIC_VIEWER         "heartrate/" DEVICE_ID "/viewer"
#define MQTT_TOPIC_IDENTIFY       "heartrate/" DEVICE_ID "/identify"
// Shared by all devices: game events (score changes, "mark moment" taps).
#define MQTT_TOPIC_EVENTS         "heartrate/events"

// Tuning lives in settings.h (no secrets, safe to commit).
#include "settings.h"

#endif
