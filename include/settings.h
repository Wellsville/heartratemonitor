#ifndef SETTINGS_H
#define SETTINGS_H

// ---- Sensor ----------------------------------------------------------------
// LED drive current: 0x1F = 6.4 mA, 0x3F = 12.5 mA, 0x7F = 25 mA, 0xFF = 50 mA.
// Raise it if the "IR" value in the serial log is low or the pulse is weak;
// lower it if IR is near 262143 (saturated).
#define LED_POWER 0x7F

// ADC full scale in nA: 2048, 4096, 8192 or 16384. Larger = less likely to
// saturate at high LED current.
#define ADC_RANGE 16384

// Raw IR level above which the sensor counts as "on skin". Check the serial
// log with the sensor off and on the finger and pick a value in between.
#define CONTACT_THRESHOLD 20000

// I2C clock. 100 kHz is plenty for 100 samples/s and tolerates a longer
// cable to the hand; use 400000 only with short wires.
#define I2C_CLOCK 100000

// SpO2 from the red/IR ratio of ratios R (median over recent clean beats),
// converted with SpO2 = SPO2_A - SPO2_B * R. The default line is a generic
// approximation, not calibrated for this sensor: treat SpO2 as rough. To
// calibrate, wear a clip-on oximeter and note R (web page / serial log).
#define ENABLE_SPO2 1
#define SPO2_A 110.0f
#define SPO2_B 25.0f

// ---- Stress baseline -------------------------------------------------------
// Each viewer's resting HRV is learned from the first readings after the
// sensor goes on: BASELINE_SAMPLES readings, one per HRV_PUBLISH_INTERVAL
// (30 x 10 s = 5 minutes). Sit quietly during this time, before kick-off.
#define BASELINE_SAMPLES 30
// Beats in the RMSSD window before calibration samples are taken (~45 s).
#define BASELINE_MIN_BEATS 60
// Calibration readings are only taken when at least this fraction of the
// RMSSD window is clean consecutive beats; otherwise calibration pauses.
#define BASELINE_MIN_QUALITY 0.8f
// RMSSD drop (fraction of baseline) that counts as 100% stress.
#define STRESS_FULL_DROP 0.65f
// Off the skin this long = probably a different viewer: relearn baseline.
#define BASELINE_RESET_AFTER 300000       // ms

// ---- Reaction score --------------------------------------------------------
// Heart rate above this viewer's own recent level: the median of the last
// REACTION_WINDOW readings (one per HRV_PUBLISH_INTERVAL; 120 x 10 s = 20 min).
// A rise of REACTION_FULL_RISE bpm = 100. Published once REACTION_MIN_SAMPLES
// readings (3 min) are collected. Kept through short sensor-off breaks; reset
// with the stress baseline.
#define REACTION_WINDOW 120
#define REACTION_MIN_SAMPLES 18
#define REACTION_FULL_RISE 20.0f

// ---- Hand motion (optional accelerometer) ---------------------------------
// An MPU-6050 (GY-521 board) on the same I2C wires, strapped next to the pulse
// sensor, is detected at startup; without one these settings do nothing.
// Activity = RMS of hand motion over each second, in milli-g (resting hand
// ~5-10 mg). "Moving" = activity above MOTION_THRESHOLD_MG within the last
// MOTION_HOLD_MS. First guesses: tune from the serial log ("motion=") once the
// hardware is in.
#define MOTION_SAMPLE_RATE 50             // Hz
#define MOTION_THRESHOLD_MG 30.0f
#define MOTION_HOLD_MS 10000
// Hard motion (clapping, waving): above MOTION_HARD_MG, hand movements get
// counted as heartbeats, so beats are ignored until MOTION_HARD_HOLD_MS after
// the last such second. Heart rate, reaction, HRV and stress pause meanwhile.
#define MOTION_HARD_MG 200.0f
#define MOTION_HARD_HOLD_MS 2000

// ---- Publishing --------------------------------------------------------------
#define HEARTRATE_PUBLISH_INTERVAL 1000   // ms
// Heart rate is published only after the quality gate has passed this many
// checks in a row (one per HEARTRATE_PUBLISH_INTERVAL). Blocks brief bad reads.
#define HR_STABLE_CHECKS 3
#define HRV_PUBLISH_INTERVAL 10000        // ms (stress + RMSSD)
#define SPO2_PUBLISH_INTERVAL 10000       // ms
#define RSSI_PUBLISH_INTERVAL 60000       // ms
#define MQTT_RETRY_INTERVAL 5000          // ms
// How long "Identify" (web page / HA button) flashes the device number on
// the D1 Mini's blue LED.
#define IDENTIFY_DURATION 20000           // ms
#define HA_DISCOVERY_PREFIX "homeassistant"

// ---- Debug -------------------------------------------------------------------
// 1 = stream "ir,filtered" at 100 Hz for the Arduino/PlatformIO serial plotter
// (useful for finding a good spot and strap pressure). 0 = one status line per second.
#define DEBUG_PLOT 0

#endif
