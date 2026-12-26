// Heart Rate Monitor - Wemos D1 Mini + MAX30102
//
// Reads the sensor FIFO at a steady 100 Hz, detects beats (pulse.cpp), and
// publishes heart rate, HRV (RMSSD), a stress score, sensor contact and
// optionally SpO2 over MQTT with Home Assistant discovery. A web page on the
// device (http://hrmonitor<N>.local/) shows live data, sets the viewer's name
// and starts calibration.
//
// Nothing in loop() blocks for long: the sensor's 32-sample FIFO (320 ms) is
// drained every iteration, and if it ever overflows the gap is detected and
// handled instead of silently corrupting beat timing.

#include <Arduino.h>
#include <ArduinoOTA.h>
#include <EEPROM.h>
#include <ESP8266WebServer.h>
#include <ESP8266WiFi.h>
#include <ESP8266mDNS.h>
#include <PubSubClient.h>
#include <Wire.h>

#include "MAX30105.h"
#include "config.h"
#include "motion.h"
#include "pulse.h"
#include "reaction.h"
#include "stress.h"
#include "webpage.h"

// Added after the first release: existing config.h files don't define it.
#ifndef MQTT_TOPIC_REACTION
#define MQTT_TOPIC_REACTION "heartrate/" DEVICE_ID "/reaction"
#endif
#ifndef MQTT_TOPIC_MOTION
#define MQTT_TOPIC_MOTION "heartrate/" DEVICE_ID "/motion"
#endif
#ifndef MQTT_TOPIC_MOVING
#define MQTT_TOPIC_MOVING "heartrate/" DEVICE_ID "/moving"
#endif

namespace {

// MAX30102 registers (the SparkFun library keeps only 4 samples in RAM, so
// the FIFO is read directly to never lose one).
constexpr uint8_t MAX_ADDR = 0x57;
constexpr uint8_t REG_FIFO_WR_PTR = 0x04;
constexpr uint8_t REG_OVF_COUNTER = 0x05;
constexpr uint8_t REG_FIFO_RD_PTR = 0x06;
constexpr uint8_t REG_FIFO_DATA = 0x07;
constexpr int BYTES_PER_SAMPLE = 6;   // red + IR, 3 bytes each
constexpr int SAMPLES_PER_READ = 5;   // 30 bytes per I2C transfer

constexpr int CONTACT_ON_SAMPLES = 50;    // 0.5 s above threshold
constexpr int CONTACT_OFF_SAMPLES = 30;   // 0.3 s below threshold
constexpr unsigned long SENSOR_STALL_MS = 1000;  // no samples this long: re-init

// MPU-6050 accelerometer (optional, same bus). AD0 low = 0x68, high = 0x69.
constexpr uint8_t MPU_ADDRS[] = {0x68, 0x69};
constexpr uint8_t MPU_WHO_AM_I = 0x75;
constexpr uint8_t MPU_PWR_MGMT_1 = 0x6B;
constexpr uint8_t MPU_PWR_MGMT_2 = 0x6C;
constexpr uint8_t MPU_CONFIG = 0x1A;
constexpr uint8_t MPU_ACCEL_CONFIG = 0x1C;
constexpr uint8_t MPU_ACCEL_XOUT_H = 0x3B;
constexpr float MPU_LSB_PER_G = 16384.0f;  // +-2 g range
constexpr int MOTION_MAX_FAILS = 20;       // consecutive read errors: give up until re-init

MAX30105 sensor;
PulseProcessor pulse;
StressBaseline baseline(BASELINE_SAMPLES, STRESS_FULL_DROP);
HrReaction reaction(REACTION_WINDOW, REACTION_MIN_SAMPLES, REACTION_FULL_RISE);
MotionDetector motion(MOTION_SAMPLE_RATE, MOTION_THRESHOLD_MG, MOTION_HOLD_MS,
                      MOTION_HARD_MG, MOTION_HARD_HOLD_MS);
WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);
ESP8266WebServer web(80);

// Settings kept in flash (EEPROM emulation) across restarts and reflashing.
// Layout: [0] name magic, [1..31] viewer name, [40] baseline magic,
// [41..44] baseline RMSSD (float). Written only when they change.
constexpr int NAME_MAX = 31;
constexpr uint8_t NAME_MAGIC = 0xA7;
constexpr int BASELINE_ADDR = 40;
constexpr uint8_t BASELINE_MAGIC = 0xB5;
constexpr int EEPROM_SIZE = 64;
char viewerName[NAME_MAX + 1] = "";

bool sensorOk = false;
bool otaStarted = false;
bool contact = false;
bool contactPublished = false;
int contactCounter = 0;
int hrGoodStreak = 0;  // consecutive 1 s checks passing the quality gate
uint32_t lastIr = 0;
uint32_t droppedSamples = 0;
unsigned long contactLostAt = 0;
bool calibrationPaused = false;  // last calibration reading rejected (noisy)
float hrSum = 0;                 // published heart rates since the last reaction reading
int hrReadings = 0;
int lastReaction = -1;           // last reaction score published (-1 = none)
bool motionOk = false;           // accelerometer found and answering
uint8_t mpuAddr = 0;
int motionFails = 0;
unsigned long lastMotionRead = 0;
int motionDiscovered = -1;       // motionOk as last announced to HA (-1 = not yet)
bool movingPublished = false;    // last "moving" state sent

unsigned long lastSensorRetry = 0;
unsigned long lastSampleAt = 0;  // millis() of the last FIFO sample
bool otaActive = false;          // sensor is shut down for an OTA update
unsigned long lastMqttAttempt = 0;
unsigned long lastHrPublish = 0;
unsigned long lastHrvPublish = 0;
unsigned long lastSpo2Publish = 0;
unsigned long lastRssiPublish = 0;

// ---------------------------------------------------------------------------
// Device number, hostname, identify blink
// ---------------------------------------------------------------------------

// N from DEVICE_ID "heartratemonitor-N" (0 if there is no number).
int deviceNumber() {
  const char *dash = strrchr(DEVICE_ID, '-');
  return dash ? atoi(dash + 1) : 0;
}

// Network name (mDNS, DHCP, OTA): HOSTNAME from config.h if set, otherwise
// "hrmonitor<N>". DEVICE_ID stays the MQTT/HA id, so topics, entities and
// Grafana are unaffected.
const char *hostName() {
#ifdef HOSTNAME
  return HOSTNAME;
#else
  static char name[24];
  if (!name[0]) snprintf(name, sizeof(name), "hrmonitor%d", deviceNumber());
  return name;
#endif
}

// Home Assistant device name: DEVICE_NAME from config.h if set, otherwise
// "Heart Rate Monitor <N>". HA builds entity ids from it
// (sensor.heart_rate_monitor_<N>_heart_rate), which Grafana matches on.
const char *deviceName() {
#ifdef DEVICE_NAME
  return DEVICE_NAME;
#else
  static char name[32];
  if (!name[0]) snprintf(name, sizeof(name), "Heart Rate Monitor %d", deviceNumber());
  return name;
#endif
}

// "Identify": the D1 Mini's blue LED (GPIO2, active low) flashes the device
// number (3 flashes, pause, 3 flashes, ...) so you can tell the boxes apart.
// Without a number it blinks fast. Runs from loop() without blocking.
constexpr unsigned long BLINK_ON = 200, BLINK_OFF = 300, BLINK_PAUSE = 1500;
unsigned long identifyUntil = 0;
unsigned long identifyStart = 0;

void startIdentify(unsigned long ms) {
  identifyStart = millis();
  identifyUntil = identifyStart + ms;
  Serial.printf("Identify: blinking %d for %lu s\n", deviceNumber(), ms / 1000);
}

void serviceIdentify() {
  const unsigned long now = millis();
  bool on = false;
  if (identifyUntil && (long)(identifyUntil - now) > 0) {
    const unsigned long t = now - identifyStart;
    const int n = deviceNumber();
    if (n <= 0) {
      on = (t / 100) % 2 == 0;
    } else {
      const unsigned long cycle = n * (BLINK_ON + BLINK_OFF) + BLINK_PAUSE;
      const unsigned long c = t % cycle;
      on = c < n * (BLINK_ON + BLINK_OFF) && c % (BLINK_ON + BLINK_OFF) < BLINK_ON;
    }
  } else {
    identifyUntil = 0;
  }
  digitalWrite(LED_BUILTIN, on ? LOW : HIGH);
}

// ---------------------------------------------------------------------------
// Sensor
// ---------------------------------------------------------------------------

// If the ESP resets (flash, OTA, crash) in the middle of an I2C read, the
// sensor keeps its power and can be left holding SDA low, waiting for clocks
// that never come. The bus then looks empty until the sensor is power-cycled.
// Clock SCL until the sensor lets go of SDA, then send a STOP.
void recoverI2C() {
  pinMode(SDA, INPUT_PULLUP);
  pinMode(SCL, INPUT_PULLUP);
  delayMicroseconds(10);
  const bool wasStuck = digitalRead(SDA) == LOW;
  for (int i = 0; i < 18 && digitalRead(SDA) == LOW; i++) {
    pinMode(SCL, OUTPUT);
    digitalWrite(SCL, LOW);
    delayMicroseconds(10);
    pinMode(SCL, INPUT_PULLUP);
    delayMicroseconds(10);
  }
  // STOP condition: SDA rises while SCL is high.
  pinMode(SDA, OUTPUT);
  digitalWrite(SDA, LOW);
  delayMicroseconds(10);
  pinMode(SDA, INPUT_PULLUP);
  delayMicroseconds(10);
  if (wasStuck) {
    Serial.printf("I2C bus was stuck (SDA held low): %s\n",
                  digitalRead(SDA) == HIGH ? "recovered" : "still stuck");
  }
}

// --- Optional accelerometer (MPU-6050 / GY-521) ---------------------------

bool mpuWrite(uint8_t reg, uint8_t v) {
  Wire.beginTransmission(mpuAddr);
  Wire.write(reg);
  Wire.write(v);
  return Wire.endTransmission() == 0;
}

int mpuRead8(uint8_t addr, uint8_t reg) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return -1;
  if (Wire.requestFrom(addr, (uint8_t)1) != 1) return -1;
  return Wire.read();
}

// Looks for an MPU-6050 (or a register-compatible MPU-6500/9250) and sets it
// up for accelerometer-only readings. Without one, motion features stay off
// and nothing about them is published.
void setupMotion() {
  motionOk = false;
  for (uint8_t a : MPU_ADDRS) {
    const int id = mpuRead8(a, MPU_WHO_AM_I);
    if (id == 0x68 || id == 0x70 || id == 0x71 || id == 0x73) {
      mpuAddr = a;
      // Wake up, ~21 Hz low-pass (less noise), +-2 g, gyros off.
      motionOk = mpuWrite(MPU_PWR_MGMT_1, 0x00) && mpuWrite(MPU_CONFIG, 0x04) &&
                 mpuWrite(MPU_ACCEL_CONFIG, 0x00) && mpuWrite(MPU_PWR_MGMT_2, 0x07);
      Serial.printf("Accelerometer at 0x%02X (id 0x%02X): %s\n", a, id, motionOk ? "ready" : "setup failed");
      break;
    }
  }
  if (!motionOk) Serial.println("No accelerometer (optional): motion detection off.");
  motion.reset();
  motionFails = 0;
}

// Reads one accelerometer sample every 1/MOTION_SAMPLE_RATE s (6 bytes,
// ~0.7 ms at 100 kHz).
void serviceMotion() {
  if (!motionOk || otaActive) return;
  const unsigned long now = millis();
  if (now - lastMotionRead < 1000UL / MOTION_SAMPLE_RATE) return;
  lastMotionRead = now;
  Wire.beginTransmission(mpuAddr);
  Wire.write(MPU_ACCEL_XOUT_H);
  bool ok = Wire.endTransmission(false) == 0 && Wire.requestFrom(mpuAddr, (uint8_t)6) == 6;
  if (!ok) {
    if (++motionFails >= MOTION_MAX_FAILS) {
      motionOk = false;
      Serial.println("Accelerometer stopped answering: motion detection off until the next sensor setup.");
    }
    return;
  }
  motionFails = 0;
  int16_t v[3];
  for (int16_t &a : v) {
    const uint8_t hi = Wire.read(), lo = Wire.read();
    a = (int16_t)((hi << 8) | lo);
  }
  motion.addSample(v[0] / MPU_LSB_PER_G, v[1] / MPU_LSB_PER_G, v[2] / MPU_LSB_PER_G, now);
}

bool setupSensor() {
  recoverI2C();
  // The first transaction after a bus recovery can fail even though the
  // sensor is fine, so try a few times before giving up.
  bool found = false;
  for (int attempt = 0; attempt < 3 && !found; attempt++) {
    if (attempt) delay(10);
    found = sensor.begin(Wire, I2C_CLOCK);
  }
  if (!found) {
    Serial.println("MAX30102 not found. Check wiring (SDA=D2, SCL=D1, VIN=3V3).");
    Serial.printf("Part ID: 0x%02X (expected 0x15)\n", sensor.readRegister8(MAX_ADDR, 0xFF));
    // Line levels with the bus idle: both should be high (pulled up).
    pinMode(SDA, INPUT);
    pinMode(SCL, INPUT);
    Serial.printf("Idle lines: SDA=%s SCL=%s\n", digitalRead(SDA) ? "high" : "LOW",
                  digitalRead(SCL) ? "high" : "LOW");
    Wire.begin();
    // Show what is on the bus: nothing = wiring/power/pull-ups, something
    // else = wrong device or address.
    Serial.print("I2C scan:");
    int found = 0;
    for (uint8_t a = 1; a < 127; a++) {
      Wire.beginTransmission(a);
      if (Wire.endTransmission() == 0) {
        Serial.printf(" 0x%02X", a);
        found++;
      }
    }
    Serial.println(found ? "" : " no devices");
    return false;
  }
  // 400 samples/s averaged 4x = 100 Hz output, 411 us pulses (18-bit).
  sensor.setup(LED_POWER, /*sampleAverage=*/4, /*ledMode=*/2,
               /*sampleRate=*/400, /*pulseWidth=*/411, ADC_RANGE);
  sensor.clearFIFO();
  lastSampleAt = millis();
  Serial.println("MAX30102 ready.");
  setupMotion();
  return true;
}

void setContact(bool on) {
  contact = on;
  contactCounter = 0;
  pulse.reset();
  hrGoodStreak = 0;
  if (!on) contactLostAt = millis();
  if (mqtt.connected()) {
    mqtt.publish(MQTT_TOPIC_CONTACT, on ? "ON" : "OFF", true);
    contactPublished = true;
  } else {
    contactPublished = false;
  }
  Serial.println(on ? "Sensor contact: ON" : "Sensor contact: OFF");
}

bool hardMotion() { return motionOk && motion.hard(millis()); }

void processSample(uint32_t red, uint32_t ir) {
  lastIr = ir;
  lastSampleAt = millis();

  // Debounced contact detection.
  const bool raw = ir > CONTACT_THRESHOLD;
  if (raw != contact) {
    if (++contactCounter >= (raw ? CONTACT_ON_SAMPLES : CONTACT_OFF_SAMPLES)) setContact(raw);
  } else {
    contactCounter = 0;
  }

  if (contact) {
    // Clapping or waving: movements would be counted as beats.
    if (hardMotion()) pulse.blankSample();
    else pulse.addSample(red, ir);
  }

#if DEBUG_PLOT
  Serial.print(ir);
  Serial.print(',');
  Serial.println(contact ? pulse.filtered() : 0.0f);
#endif
}

void serviceSensor() {
  if (!sensorOk) return;

  const uint8_t wr = sensor.readRegister8(MAX_ADDR, REG_FIFO_WR_PTR);
  const uint8_t ovf = sensor.readRegister8(MAX_ADDR, REG_OVF_COUNTER);
  const uint8_t rd = sensor.readRegister8(MAX_ADDR, REG_FIFO_RD_PTR);

  int available = (wr - rd) & 0x1F;
  if (ovf) {
    // FIFO filled up and old samples were overwritten: beat timing across
    // this point is unknown.
    available = 32;
    droppedSamples += ovf;
    pulse.markGap();
  }

  while (available > 0) {
    const int n = available < SAMPLES_PER_READ ? available : SAMPLES_PER_READ;
    Wire.beginTransmission(MAX_ADDR);
    Wire.write(REG_FIFO_DATA);
    if (Wire.endTransmission() != 0) {
      pulse.markGap();
      return;
    }
    const int bytes = n * BYTES_PER_SAMPLE;
    if (Wire.requestFrom(MAX_ADDR, (uint8_t)bytes) != bytes) {
      pulse.markGap();
      return;
    }
    for (int i = 0; i < n; i++) {
      uint32_t v[2];
      for (int c = 0; c < 2; c++) {
        uint32_t b0 = Wire.read(), b1 = Wire.read(), b2 = Wire.read();
        v[c] = ((b0 << 16) | (b1 << 8) | b2) & 0x3FFFF;
      }
      processSample(/*red=*/v[0], /*ir=*/v[1]);
    }
    available -= n;
  }
}

// ---------------------------------------------------------------------------
// Network
// ---------------------------------------------------------------------------

void setupOta() {
  ArduinoOTA.setHostname(hostName());
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([]() {
    Serial.println("OTA update starting");
    otaActive = true;
    if (sensorOk) sensor.shutDown();
  });
  ArduinoOTA.onError([](ota_error_t e) {
    Serial.printf("OTA error %u\n", e);
    otaActive = false;
    if (sensorOk) sensor.wakeUp();
  });
  ArduinoOTA.begin();  // also starts mDNS as <hostname>.local
  MDNS.addService("http", "tcp", 80);
  otaStarted = true;
  Serial.printf("OTA ready: %s.local\n", hostName());
}

// One Home Assistant discovery message.
void publishDiscovery(const char *component, const char *key, const char *name,
                      const char *stateTopic, const char *extra) {
  char topic[96];
  snprintf(topic, sizeof(topic), HA_DISCOVERY_PREFIX "/%s/" DEVICE_ID "/%s/config", component, key);

  char payload[640];
  snprintf(payload, sizeof(payload),
           "{\"name\":\"%s\",\"uniq_id\":\"" DEVICE_ID "_%s\",\"stat_t\":\"%s\","
           "\"avty_t\":\"" MQTT_TOPIC_STATUS "\",%s,"
           "\"dev\":{\"ids\":[\"" DEVICE_ID "\"],\"name\":\"%s\","
           "\"mf\":\"DIY\",\"mdl\":\"Wemos D1 Mini + MAX30102\"}}",
           name, key, stateTopic, extra, deviceName());
  if (!mqtt.publish(topic, payload, true)) {
    Serial.printf("Discovery publish failed for %s (payload %u bytes)\n", key, strlen(payload));
  }
}

// Motion entities exist only on boards with an accelerometer; an empty
// retained config removes them from HA if the accelerometer goes away.
void publishMotionDiscovery() {
  if (motionOk) {
    publishDiscovery("sensor", "motion", "Motion", MQTT_TOPIC_MOTION,
                     "\"unit_of_meas\":\"mg\",\"stat_cla\":\"measurement\","
                     "\"ic\":\"mdi:hand-wave\",\"exp_aft\":30,\"frc_upd\":true");
    publishDiscovery("binary_sensor", "moving", "Moving", MQTT_TOPIC_MOVING,
                     "\"pl_on\":\"ON\",\"pl_off\":\"OFF\",\"dev_cla\":\"moving\","
                     "\"exp_aft\":30,\"frc_upd\":true");
  } else {
    mqtt.publish(HA_DISCOVERY_PREFIX "/sensor/" DEVICE_ID "/motion/config", "", true);
    mqtt.publish(HA_DISCOVERY_PREFIX "/binary_sensor/" DEVICE_ID "/moving/config", "", true);
  }
  motionDiscovered = motionOk;
}

void publishAllDiscovery() {
  // expire_after makes HA show "unavailable" (a gap in history) when values
  // stop arriving, e.g. the sensor is off the finger. force_update makes HA
  // record every reading, not just changes, so InfluxDB has evenly spaced
  // points for Grafana.
  publishDiscovery("sensor", "bpm", "Heart Rate", MQTT_TOPIC_HEARTRATE,
                   "\"unit_of_meas\":\"bpm\",\"stat_cla\":\"measurement\","
                   "\"ic\":\"mdi:heart-pulse\",\"exp_aft\":10,\"frc_upd\":true");
  publishDiscovery("sensor", "hrv", "HRV (RMSSD)", MQTT_TOPIC_HRV,
                   "\"unit_of_meas\":\"ms\",\"stat_cla\":\"measurement\","
                   "\"ic\":\"mdi:heart-flash\",\"exp_aft\":30,\"frc_upd\":true");
  publishDiscovery("sensor", "stress", "Stress", MQTT_TOPIC_STRESS,
                   "\"unit_of_meas\":\"%\",\"stat_cla\":\"measurement\","
                   "\"ic\":\"mdi:emoticon-angry-outline\",\"exp_aft\":30,\"frc_upd\":true");
  publishDiscovery("sensor", "reaction", "Reaction", MQTT_TOPIC_REACTION,
                   "\"unit_of_meas\":\"%\",\"stat_cla\":\"measurement\","
                   "\"ic\":\"mdi:flash-alert\",\"exp_aft\":30,\"frc_upd\":true");
  publishMotionDiscovery();
  publishDiscovery("sensor", "baseline", "HRV Baseline", MQTT_TOPIC_BASELINE,
                   "\"unit_of_meas\":\"ms\",\"ic\":\"mdi:heart-cog\",\"ent_cat\":\"diagnostic\"");
  publishDiscovery("sensor", "calibration", "Baseline Calibration", MQTT_TOPIC_CALIBRATION,
                   "\"unit_of_meas\":\"%\",\"ic\":\"mdi:progress-clock\"");
  publishDiscovery("button", "baseline_reset", "Reset Baseline", MQTT_TOPIC_BASELINE_RESET,
                   "\"cmd_t\":\"" MQTT_TOPIC_BASELINE_RESET "\",\"pl_prs\":\"RESET\","
                   "\"ic\":\"mdi:restart\"");
  publishDiscovery("button", "identify", "Identify (blink LED)", MQTT_TOPIC_IDENTIFY,
                   "\"cmd_t\":\"" MQTT_TOPIC_IDENTIFY "\",\"pl_prs\":\"PRESS\","
                   "\"dev_cla\":\"identify\",\"ent_cat\":\"config\"");
  publishDiscovery("sensor", "viewer", "Viewer", MQTT_TOPIC_VIEWER,
                   "\"ic\":\"mdi:account\"");
  publishDiscovery("binary_sensor", "contact", "Sensor Contact", MQTT_TOPIC_CONTACT,
                   "\"pl_on\":\"ON\",\"pl_off\":\"OFF\",\"ic\":\"mdi:watch\",\"frc_upd\":true");
  publishDiscovery("sensor", "rssi", "WiFi Signal", MQTT_TOPIC_RSSI,
                   "\"unit_of_meas\":\"dBm\",\"dev_cla\":\"signal_strength\","
                   "\"stat_cla\":\"measurement\",\"ent_cat\":\"diagnostic\"");
  // Shared "Game events" sensor, not tied to this device: every device
  // publishes the same retained config, so it exists if any device is up.
  // Grafana draws its values as annotations.
  mqtt.publish(HA_DISCOVERY_PREFIX "/sensor/heartrate_events/config",
               "{\"name\":\"Game events\",\"uniq_id\":\"heartrate_events\","
               "\"obj_id\":\"heartrate_events\",\"stat_t\":\"" MQTT_TOPIC_EVENTS "\","
               "\"frc_upd\":true,\"ic\":\"mdi:flag-variant\"}", true);
#if ENABLE_SPO2
  publishDiscovery("sensor", "spo2", "SpO2", MQTT_TOPIC_SPO2,
                   "\"unit_of_meas\":\"%\",\"stat_cla\":\"measurement\","
                   "\"ic\":\"mdi:water-percent\",\"exp_aft\":30,\"frc_upd\":true");
#else
  // Remove a previously discovered SpO2 entity.
  mqtt.publish(HA_DISCOVERY_PREFIX "/sensor/" DEVICE_ID "/spo2/config", "", true);
#endif
}

void publishFloat(const char *topic, float v, int decimals) {
  char buf[16];
  dtostrf(v, 1, decimals, buf);
  mqtt.publish(topic, buf);
}

// Baseline and calibration progress are retained so HA shows them after a
// restart. Before calibration completes, the baseline is published empty.
void publishBaselineState() {
  if (!mqtt.connected()) return;
  char buf[16];
  snprintf(buf, sizeof(buf), "%d", baseline.progress());
  mqtt.publish(MQTT_TOPIC_CALIBRATION, buf, true);
  if (baseline.ready()) {
    dtostrf(baseline.baseline(), 1, 1, buf);
    mqtt.publish(MQTT_TOPIC_BASELINE, buf, true);
  } else {
    mqtt.publish(MQTT_TOPIC_BASELINE, "", true);
  }
}

// Save the baseline (or clear it when not calibrated). EEPROM.commit() only
// rewrites flash if a byte actually changed, and takes a few ms; the 320 ms
// sensor FIFO absorbs that.
void saveBaseline() {
  if (baseline.ready()) {
    EEPROM.write(BASELINE_ADDR, BASELINE_MAGIC);
    EEPROM.put(BASELINE_ADDR + 1, baseline.baseline());
  } else {
    EEPROM.write(BASELINE_ADDR, 0);
  }
  EEPROM.commit();
}

void loadBaseline() {
  if (EEPROM.read(BASELINE_ADDR) != BASELINE_MAGIC) return;
  float b;
  EEPROM.get(BASELINE_ADDR + 1, b);
  if (baseline.restore(b)) Serial.printf("Baseline restored from flash: %.1f ms\n", b);
}

void resetBaseline(const char *why) {
  baseline.reset();
  reaction.reset();
  lastReaction = -1;
  // Also drop the beat history, so calibration starts from fresh beats
  // (BASELINE_MIN_BEATS) instead of the last ~2 min from before the reset.
  // Heart rate pauses for ~10 s while it refills.
  pulse.reset();
  hrGoodStreak = 0;
  calibrationPaused = false;
  Serial.printf("Stress baseline reset (%s). Recalibrating.\n", why);
  saveBaseline();
  publishBaselineState();
}

void onMqttMessage(char *topic, byte *payload, unsigned int len) {
  if (strcmp(topic, MQTT_TOPIC_BASELINE_RESET) == 0 && len == 5 &&
      memcmp(payload, "RESET", 5) == 0) {
    resetBaseline("requested from Home Assistant");
  } else if (strcmp(topic, MQTT_TOPIC_IDENTIFY) == 0) {
    startIdentify(IDENTIFY_DURATION);
  }
}

// ---------------------------------------------------------------------------
// Viewer name + web interface
// ---------------------------------------------------------------------------

void loadViewerName() {
  if (EEPROM.read(0) == NAME_MAGIC) {
    for (int i = 0; i < NAME_MAX; i++) viewerName[i] = EEPROM.read(1 + i);
    viewerName[NAME_MAX] = 0;
  }
  Serial.printf("Viewer: %s\n", viewerName[0] ? viewerName : "(not set)");
}

// Keeps printable ASCII and UTF-8 (names with accents), drops control chars.
void setViewerName(const String &raw) {
  String n = raw;
  n.trim();
  int j = 0;
  for (unsigned i = 0; i < n.length() && j < NAME_MAX; i++) {
    const uint8_t c = n[i];
    if (c >= 0x20 && c != 0x7F) viewerName[j++] = c;
  }
  // Don't leave half of a multi-byte UTF-8 character at the end.
  while (j > 0 && ((uint8_t)viewerName[j - 1] & 0xC0) == 0xC0) j--;
  viewerName[j] = 0;

  EEPROM.write(0, NAME_MAGIC);
  for (int i = 0; i < NAME_MAX; i++) EEPROM.write(1 + i, viewerName[i]);
  EEPROM.commit();
  Serial.printf("Viewer name set: %s\n", viewerName);
}

// The name, or "Viewer <n>" from the device id (heartratemonitor-<n>) when
// none is set, so Grafana and HA always have a label for this device.
const char *viewerLabel() {
  if (viewerName[0]) return viewerName;
  static char fallback[24];
  const char *dash = strrchr(DEVICE_ID, '-');
  snprintf(fallback, sizeof(fallback), "Viewer %s", dash ? dash + 1 : DEVICE_ID);
  return fallback;
}

void publishViewer() {
  if (!mqtt.connected()) return;
  mqtt.publish(MQTT_TOPIC_VIEWER, viewerLabel(), true);
}

// Appends s to out as a JSON string literal.
void jsonString(String &out, const char *s) {
  out += '"';
  for (; *s; s++) {
    const char c = *s;
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if ((uint8_t)c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
    else out += c;
  }
  out += '"';
}

void handleStatus() {
  const bool hrStable = contact && hrGoodStreak >= HR_STABLE_CHECKS;
  const bool hrv = contact && pulse.hasHrv();
  const float r = hrv ? pulse.rmssd() : 0;

  String j;
  j.reserve(640);
  j += F("{\"device\":\"" DEVICE_ID "\",\"host\":");
  jsonString(j, hostName());
  j += F(",\"name\":");
  jsonString(j, viewerName);
  j += F(",\"contact\":");
  j += contact ? F("true") : F("false");
  j += F(",\"bpm\":");
  j += hrStable ? String(lroundf(pulse.heartRate())) : String(F("null"));
  j += F(",\"hrv\":");
  j += hrv ? String(r, 1) : String(F("null"));
  j += F(",\"stress\":");
  j += hrv && baseline.ready() ? String(baseline.stress(r)) : String(F("null"));
  j += F(",\"reaction\":");
  j += contact && lastReaction >= 0 ? String(lastReaction) : String(F("null"));
  j += F(",\"motion\":");
  j += contact && motionOk && motion.ready() ? String(lroundf(motion.activity())) : String(F("null"));
  j += F(",\"moving\":");
  j += contact && motionOk && motion.ready() ? (motion.moving(millis()) ? F("true") : F("false")) : F("null");
  j += F(",\"motionPause\":");
  j += contact && hardMotion() ? F("true") : F("false");
  j += F(",\"halfFixes\":");
  j += pulse.halvingResets();
  j += F(",\"doubleFixes\":");
  j += pulse.doublingResets();
  j += F(",\"quality\":");
  j += hrv ? String(lroundf(100 * pulse.hrvQuality())) : String(F("null"));
#if ENABLE_SPO2
  float spo2;
  const bool spo2Ok = contact && pulse.computeSpO2(spo2);
  j += F(",\"spo2\":");
  j += spo2Ok ? String(lroundf(spo2)) : String(F("null"));
  j += F(",\"spo2R\":");
  j += contact && pulse.spo2Ratio() > 0 ? String(pulse.spo2Ratio(), 3) : String(F("null"));
#endif
  j += F(",\"ir\":");
  j += lastIr;
  j += F(",\"rssi\":");
  j += WiFi.RSSI();
  j += F(",\"mqtt\":");
  j += mqtt.connected() ? F("true") : F("false");

  const int remaining = BASELINE_SAMPLES - (baseline.progress() * BASELINE_SAMPLES) / 100;
  j += F(",\"calibration\":{\"ready\":");
  j += baseline.ready() ? F("true") : F("false");
  j += F(",\"progress\":");
  j += baseline.progress();
  j += F(",\"baseline\":");
  j += baseline.ready() ? String(baseline.baseline(), 1) : String(F("null"));
  j += F(",\"beats\":");
  j += pulse.rrCount() < BASELINE_MIN_BEATS ? pulse.rrCount() : BASELINE_MIN_BEATS;
  j += F(",\"beatsNeeded\":" );
  j += BASELINE_MIN_BEATS;
  j += F(",\"paused\":");
  j += calibrationPaused ? F("true") : F("false");
  j += F(",\"secondsLeft\":");
  j += remaining * (HRV_PUBLISH_INTERVAL / 1000);
  j += F("}}");

  web.sendHeader(F("Cache-Control"), F("no-store"));
  web.send(200, F("application/json"), j);
}

void setupWeb() {
  web.on("/", HTTP_GET, []() { web.send_P(200, "text/html", WEB_PAGE); });
  web.on("/api/status", HTTP_GET, handleStatus);
  web.on("/api/identify", HTTP_POST, []() {
    startIdentify(IDENTIFY_DURATION);
    web.send(204);
  });
  web.on("/api/calibrate", HTTP_POST, []() {
    resetBaseline("requested from web page");
    web.send(204);
  });
  // "Mark moment": goes to the shared events topic (not retained, so an HA
  // restart doesn't replay it) as "<viewer>: <text>".
  web.on("/api/mark", HTTP_POST, []() {
    if (!mqtt.connected()) {
      web.send(503, F("text/plain"), F("Not connected to MQTT; moment not saved."));
      return;
    }
    String text = web.arg("text");
    text.trim();
    if (text.length() > 120) text = text.substring(0, 120);
    for (unsigned i = 0; i < text.length(); i++) {
      if ((uint8_t)text[i] < 0x20) text[i] = ' ';
    }
    String msg = String(viewerLabel()) + ": " + (text.length() ? text : String(F("Big moment")));
    const bool ok = mqtt.publish(MQTT_TOPIC_EVENTS, msg.c_str(), false);
    Serial.printf("Mark: %s (%s)\n", msg.c_str(), ok ? "sent" : "failed");
    if (ok) web.send(204);
    else web.send(503, F("text/plain"), F("Publish failed; try again."));
  });
  web.on("/api/name", HTTP_POST, []() {
    if (!web.hasArg("name")) {
      web.send(400, F("text/plain"), F("missing name"));
      return;
    }
    setViewerName(web.arg("name"));
    publishViewer();
    web.send(204);
  });
  web.onNotFound([]() { web.send(404, F("text/plain"), F("not found")); });
  web.begin();
}

void serviceNetwork() {
  if (WiFi.status() != WL_CONNECTED) return;  // auto-reconnect is on

  if (!otaStarted) setupOta();
  ArduinoOTA.handle();
  web.handleClient();

  if (mqtt.connected()) {
    mqtt.loop();
    // Accelerometer found or lost after connecting (sensor re-init).
    if (motionDiscovered != (int)motionOk) publishMotionDiscovery();
    return;
  }
  const unsigned long now = millis();
  if (now - lastMqttAttempt < MQTT_RETRY_INTERVAL) return;
  lastMqttAttempt = now;

  Serial.print("Connecting to MQTT... ");
  // Last will: the broker marks us offline if we vanish.
  if (mqtt.connect(DEVICE_ID, MQTT_USERNAME, MQTT_PASSWORD, MQTT_TOPIC_STATUS, 0, true, "offline")) {
    Serial.println("connected");
    mqtt.publish(MQTT_TOPIC_STATUS, "online", true);
    publishAllDiscovery();
    mqtt.publish(MQTT_TOPIC_CONTACT, contact ? "ON" : "OFF", true);
    contactPublished = true;
    mqtt.subscribe(MQTT_TOPIC_BASELINE_RESET);
    mqtt.subscribe(MQTT_TOPIC_IDENTIFY);
    publishBaselineState();
    publishViewer();
  } else {
    Serial.printf("failed, rc=%d\n", mqtt.state());
  }
  // A connect attempt can stall the loop long enough to overflow the FIFO;
  // serviceSensor() detects that via the overflow counter.
}

void publishReadings() {
  const unsigned long now = millis();

  if (now - lastRssiPublish >= RSSI_PUBLISH_INTERVAL && mqtt.connected()) {
    lastRssiPublish = now;
    publishFloat(MQTT_TOPIC_RSSI, WiFi.RSSI(), 0);
    // Repeat the contact state so Grafana's timeline has a recent value to
    // draw, not just the rare moments it changed.
    contactPublished = false;
  }
  if (mqtt.connected() && !contactPublished) {
    mqtt.publish(MQTT_TOPIC_CONTACT, contact ? "ON" : "OFF", true);
    contactPublished = true;
  }

  // Sensor off: publish nothing. HA expires the values (exp_aft), so
  // history and InfluxDB show a gap instead of misleading zeros.
  // Movement starting is published at once, so it lines up with the moment.
  if (contact && motionOk && motion.ready() && mqtt.connected() && !movingPublished &&
      motion.moving(now)) {
    movingPublished = true;
    mqtt.publish(MQTT_TOPIC_MOVING, "ON");
  }

  if (now - lastHrPublish >= HEARTRATE_PUBLISH_INTERVAL) {
    lastHrPublish = now;
    // A single passing check can be a lucky noisy window: require a streak.
    if (contact && pulse.hasHeartRate()) {
      if (hrGoodStreak < HR_STABLE_CHECKS) hrGoodStreak++;
    } else {
      hrGoodStreak = 0;
    }
    const bool hrStable = hrGoodStreak >= HR_STABLE_CHECKS;
    if (hrStable) {
      hrSum += pulse.heartRate();
      hrReadings++;
      if (mqtt.connected()) publishFloat(MQTT_TOPIC_HEARTRATE, pulse.heartRate(), 0);
    }
#if !DEBUG_PLOT
    Serial.printf("IR=%6u contact=%d ", lastIr, contact);
    if (hrStable) {
      Serial.printf("bpm=%.0f rr=%ums beats=%d ", pulse.heartRate(), pulse.lastRr(), pulse.rrCount());
    } else if (hrGoodStreak > 0) {
      Serial.printf("bpm=(%.0f, settling) ", pulse.heartRate());
    } else {
      Serial.print("bpm=-- ");
    }
    if (contact && pulse.hasHrv()) {
      Serial.printf("rmssd=%.1fms q=%.0f%% ", pulse.rmssd(), 100 * pulse.hrvQuality());
      if (baseline.ready()) {
        Serial.printf("stress=%d (baseline %.1fms) ", baseline.stress(pulse.rmssd()), baseline.baseline());
      } else {
        Serial.printf("stress=calibrating %d%% ", baseline.progress());
      }
    }
    if (lastReaction >= 0) Serial.printf("reaction=%d ", lastReaction);
    if (motionOk && motion.ready()) {
      Serial.printf("motion=%.0fmg%s ", motion.activity(), hardMotion() ? " (paused)" : motion.moving(now) ? " (moving)" : "");
    }
#if ENABLE_SPO2
    if (contact && pulse.spo2Ratio() > 0) {
      float spo2;
      if (pulse.computeSpO2(spo2)) Serial.printf("spo2=%.0f ", spo2);
      Serial.printf("R=%.3f ", pulse.spo2Ratio());
    }
#endif
    if (pulse.doublingResets()) Serial.printf("doubled=%u ", pulse.doublingResets());
    if (pulse.halvingResets()) Serial.printf("halved=%u ", pulse.halvingResets());
    Serial.printf("dropped=%u mqtt=%d\n", droppedSamples, mqtt.connected());
#endif
  }

  if (now - lastHrvPublish >= HRV_PUBLISH_INTERVAL) {
    lastHrvPublish = now;
    // Reaction: mean heart rate of this interval vs the viewer's recent level.
    // Needs most of the interval's readings, so a few lucky seconds don't count.
    lastReaction = -1;
    if (contact && hrReadings * HEARTRATE_PUBLISH_INTERVAL * 2 > HRV_PUBLISH_INTERVAL) {
      const float hr = hrSum / hrReadings;
      if (reaction.ready()) {
        lastReaction = reaction.score(hr);
        if (mqtt.connected()) publishFloat(MQTT_TOPIC_REACTION, lastReaction, 0);
      }
      reaction.addSample(hr);
    }
    hrSum = 0;
    hrReadings = 0;

    // Hand motion, every 10 s while the sensor is on (like the other readings).
    if (contact && motionOk && motion.ready() && mqtt.connected()) {
      publishFloat(MQTT_TOPIC_MOTION, motion.activity(), 0);
      movingPublished = motion.moving(now);
      mqtt.publish(MQTT_TOPIC_MOVING, movingPublished ? "ON" : "OFF");
    }
    if (contact && pulse.hasHrv()) {
      const float r = pulse.rmssd();
      // Calibrate only once the RMSSD window holds enough beats to be stable,
      // and only from clean windows: missed or extra beats inflate RMSSD, and
      // a baseline learned from them would make every later reading "stressed".
      if (!baseline.ready() && pulse.rrCount() >= BASELINE_MIN_BEATS) {
        const float q = pulse.hrvQuality();
        calibrationPaused = q < BASELINE_MIN_QUALITY;
        if (!calibrationPaused) {
          baseline.addSample(r);
          Serial.printf("Calibrating baseline: %d%% (window quality %.0f%%)\n", baseline.progress(), 100 * q);
          if (baseline.ready()) {
            Serial.printf("Baseline RMSSD: %.1f ms (saved)\n", baseline.baseline());
            saveBaseline();
          }
          publishBaselineState();
        } else {
          Serial.printf("Calibration paused: window quality %.0f%% < %.0f%%\n", 100 * q, 100 * BASELINE_MIN_QUALITY);
        }
      }
      if (mqtt.connected()) {
        publishFloat(MQTT_TOPIC_HRV, r, 1);
        // No stress value until this viewer's baseline is known.
        if (baseline.ready()) publishFloat(MQTT_TOPIC_STRESS, baseline.stress(r), 0);
      }
    }
  }

  // Off the skin for a long time: likely a different viewer next.
  if (!contact && (baseline.ready() || reaction.count() > 0) &&
      now - contactLostAt >= BASELINE_RESET_AFTER) {
    resetBaseline("sensor off for too long");
  }

#if ENABLE_SPO2
  if (now - lastSpo2Publish >= SPO2_PUBLISH_INTERVAL) {
    lastSpo2Publish = now;
    float spo2;
    if (contact && mqtt.connected() && pulse.computeSpO2(spo2)) {
      publishFloat(MQTT_TOPIC_SPO2, spo2, 0);
    }
  }
#else
  (void)lastSpo2Publish;
#endif
}

}  // namespace

void setup() {
  Serial.begin(115200);
  Serial.println();
  Serial.println(deviceName());
  Serial.printf("Hostname: %s\n", hostName());

  pinMode(LED_BUILTIN, OUTPUT);
  digitalWrite(LED_BUILTIN, HIGH);  // off
  // Flash the device number once at power-up.
  startIdentify(deviceNumber() * (BLINK_ON + BLINK_OFF) + 100);

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.hostname(hostName());
  WiFi.setSleepMode(WIFI_NONE_SLEEP);  // avoid latency spikes; USB powered
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);  // connects in the background

  wifiClient.setTimeout(1500);  // bound how long an MQTT connect can stall
  mqtt.setServer(MQTT_BROKER, MQTT_PORT);
  mqtt.setBufferSize(768);      // discovery payloads
  mqtt.setSocketTimeout(2);
  mqtt.setCallback(onMqttMessage);

  EEPROM.begin(EEPROM_SIZE);
  loadViewerName();
  loadBaseline();
  setupWeb();

  // SDA = D2 (GPIO4), SCL = D1 (GPIO5); setupSensor() starts the bus.
  sensorOk = setupSensor();
  lastSensorRetry = millis();
}

void loop() {
  if (!sensorOk && millis() - lastSensorRetry > 5000) {
    lastSensorRetry = millis();
    sensorOk = setupSensor();
  }

  serviceSensor();

  // A sensor that browns out (e.g. a supply dip when WiFi transmits) resets to
  // its defaults: it still answers on I2C but stops sampling, so the FIFO
  // stays empty with no errors. Set it up again if no samples arrive.
  if (sensorOk && !otaActive && millis() - lastSampleAt > SENSOR_STALL_MS) {
    Serial.println("Sensor stopped sampling (power glitch?), setting it up again");
    pulse.markGap();
    lastSensorRetry = millis();
    sensorOk = setupSensor();
  }

  serviceMotion();
  serviceNetwork();
  serviceSensor();  // drain again in case the network step took a while
  publishReadings();
  serviceIdentify();
}
