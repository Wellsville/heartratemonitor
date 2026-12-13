# Heart Rate Monitor

Real-time heart rate monitoring using a Wemos D1 Mini and a MAX30102 sensor strapped to a fingertip, to track viewers' heart rate, HRV and "stress" while watching sports at home. Up to 8 devices (one per viewer).

## Hardware

- **Microcontroller**: [Wemos D1 Mini (ESP8266)](https://www.amazon.com/dp/B0CL9CTXZH)
- **Sensor**: [MAX30102 Heart Rate/Pulse Oximeter](https://www.amazon.com/dp/B0FLCWSFBK), strapped to a fingertip

### Wiring

| MAX30102 | Wemos D1 Mini |
|----------|---------------|
| VIN      | 3V3           |
| GND      | G             |
| SDA      | D2 (GPIO4)    |
| SCL      | D1 (GPIO5)    |
| INT      | not connected |

- Common purple MAX30102 boards pull SDA/SCL up to 1.8 V, which is marginal for the ESP8266. If the sensor isn't found, move the board's pull-up jumper to 3.3 V, or add 4.7 kΩ pull-ups from SDA/SCL to 3V3.
- I2C runs at 100 kHz (`I2C_CLOCK` in `include/settings.h`), so a cable of up to about 1 m to the hand is fine. Use 4-core cable.

### Placement

- Strap the sensor to the pad of a fingertip with velcro: light, constant pressure (a fingernail should slide under the strap). Too tight squeezes the blood out and flattens the pulse (IR rises toward ~180k with little ripple); a good fit gave IR ~120–140k.
- The wrist does not work with this red/IR sensor (pulse was ~3% of the signal).
- Block ambient light, and insulate exposed pins (kapton tape, heat-shrink or hot glue), leaving the optical window clear.
- Tune `LED_POWER` and `CONTACT_THRESHOLD` from the serial log. Set `DEBUG_PLOT 1` to see the waveform in the serial plotter.
- SpO2 is on (`ENABLE_SPO2`) but uncalibrated: treat it as rough (see Design notes).

## Existing Infrastructure

- Home Assistant server
- InfluxDB (time-series database)
- Grafana (visualization)

## Tech Stack

- Platform: ESP8266 (PlatformIO/Arduino)
- Language: C++
- Libraries: SparkFun MAX3010x (sensor setup only; the FIFO is read directly), PubSubClient (MQTT)
- Data flow: Wemos D1 → MQTT (HA discovery) → Home Assistant → InfluxDB → Grafana

## MQTT

Topics are under `heartrate/<DEVICE_ID>/`:

| Topic     | Payload                      | Rate               |
|-----------|------------------------------|--------------------|
| `bpm`     | heart rate                   | 1 s                |
| `hrv`     | RMSSD in ms (~2 min window)  | 10 s               |
| `stress`  | 0–100, RMSSD drop vs this viewer's baseline | 10 s (after calibration) |
| `baseline` | baseline RMSSD in ms, retained (empty while calibrating) | on change |
| `calibration` | baseline progress %, retained | 10 s while calibrating |
| `viewer`  | viewer name set on the web page ("Viewer N" if unset), retained | on change / connect |
| `heartrate/events` (shared, not per device) | game event text: `🏈/🏒/🏆 …` from the HA score automation, `<viewer>: <text>` from "Mark moment"; not retained | on event |
| `baseline/reset` | send `RESET` to recalibrate (HA button) | command |
| `identify` | any payload: flash the LED (HA "Identify" button) | command |
| `spo2`    | % (rough, uncalibrated; only if `ENABLE_SPO2`) | 10 s     |
| `contact` | `ON`/`OFF`, retained         | on change + every 60 s |
| `rssi`    | WiFi dBm                     | 60 s               |
| `status`  | `online`/`offline` (LWT), retained | on connect   |

Nothing is published while the sensor is off the skin. bpm, hrv, stress and contact are discovered with `force_update`, so HA (and InfluxDB) records every reading, not only changes. HA entities expire, so history shows gaps instead of zeros. Devices appear in HA automatically through MQTT discovery.

## Commands

PlatformIO is at `~/.platformio/penv/bin/pio` if `pio` isn't on PATH.

```bash
# Build firmware
pio run -e d1_mini

# First flash via USB
pio run -e d1_mini -t upload && pio device monitor

# Later updates over WiFi (OTA password is in include/config.h)
HRM_OTA_PASSWORD=... pio run -e d1_mini_ota -t upload --upload-port hrmonitor1.local

# Host tests: beat detector (synthetic signal: [noise] [drift]) and stress baseline
g++ -O2 -std=c++17 -Isrc test/test_pulse.cpp src/pulse.cpp -o /tmp/test_pulse && /tmp/test_pulse 20 1000
g++ -O2 -std=c++17 -Isrc test/test_stress.cpp -o /tmp/test_stress && /tmp/test_stress

# Watch the device's MQTT traffic (mosquitto_sub exits cleanly with -W; don't wrap it in `timeout`)
mosquitto_sub -h <broker> -u <user> -P <pass> -t 'heartrate/heartratemonitor-1/#' -v -W 15
```

## Architecture

```
heartratemonitor/
├── CLAUDE.md
├── platformio.ini         # envs: d1_mini (USB), d1_mini_ota (WiFi)
├── include/
│   ├── config.h           # WiFi/MQTT/OTA credentials, DEVICE_ID (gitignored)
│   ├── config.example.h   # template for config.h
│   └── settings.h         # sensor + publishing tunables (no secrets)
├── src/
│   ├── main.cpp           # FIFO reading, contact detection, WiFi/MQTT/OTA, HA discovery
│   ├── pulse.h/.cpp       # filtering, beat detection, R-R validation, quality gate, HR, RMSSD, SpO2
│   ├── stress.h           # per-viewer HRV baseline and stress score
│   └── webpage.h          # web interface (HTML/JS in PROGMEM)
├── homeassistant/
│   └── game-events-automation.yaml  # Team Tracker scores (Bills, Sabres) -> heartrate/events (paste into HA)
├── grafana/
│   ├── generate_dashboard.py     # builds the JSON below; edit this, then regenerate
│   └── heartrate-dashboard.json  # import into Grafana (InfluxQL)
└── test/
    ├── test_pulse.cpp     # host-side test with synthetic PPG
    └── test_stress.cpp    # host-side test of the baseline/stress logic
```

### Design notes

- The sensor samples at 400 sps averaged ×4, giving 100 Hz output. `loop()` never blocks for long. The FIFO holds 32 samples (320 ms). An overflow is detected through `OVF_COUNTER` and treated as a gap.
- The SparkFun `checkForBeat()` isn't used: it truncates 18-bit samples to 16 bits. The SparkFun read API isn't used either: it buffers only 4 samples.
- Beats are timed at the steepest point of the systolic upstroke (smoothed slope + parabolic interpolation). This ignores breathing drift and gives about 3 ms of jitter on clean signals.
- I2C bus recovery runs before every sensor init. If the ESP resets mid-read (flash, OTA, crash), the sensor keeps power and can hold SDA low, so the bus looks empty. Clocking SCL frees it. The first transaction after recovery can still fail, so `begin()` is retried 3 times.
- Sensor watchdog: a MAX30102 that browns out (seen on a prototype with loose jumpers, right when WiFi transmits the discovery burst) resets to defaults and stops sampling while still answering on I2C, so the FIFO just stays empty. If no samples arrive for 1 s (`SENSOR_STALL_MS`), the sensor is set up again. Skipped during OTA, which shuts the sensor down on purpose.
- Quality gate (`hasHeartRate`): at least 6 accepted intervals, at least 7 of the last 10 beats accepted, and spread (MAD) of the last 8 intervals within 10% of the median. Nothing is published otherwise. Heart rate is published only after the gate passes 3 checks in a row (`HR_STABLE_CHECKS`).
- Stress is per viewer. After the sensor goes on, and once 60 beats are buffered, 30 RMSSD readings (5 min) are taken; their median becomes the baseline. A reading counts only if at least 80% of the RMSSD window is clean consecutive beats (`BASELINE_MIN_QUALITY`); otherwise calibration pauses, because missed or extra beats inflate RMSSD. Stress = drop below baseline, with a 65% drop = 100. The finished baseline is saved in flash (EEPROM bytes 40–44, after the viewer name) and restored at boot, so restarts, power cuts and OTA updates keep it; every reset clears the saved copy too. The baseline resets after 5 min off the skin, or from the HA button or web page (which also clears the beat history, so calibration uses only beats after the press; heart rate pauses ~10 s). Stress responds over 1–2 min; heart rate is the faster "moment" signal.
- Placement: a fingertip held by a velcro strap with constant pressure works (matched a watch at 74–77 bpm). The wrist does not work with this red/IR sensor: pulse was about 3% of the signal.
- SpO2: the Maxim reference algorithm (`spo2_algorithm.h`) was dropped; it was unreliable. Instead red and IR go through the same band-pass + slope filter, and for each accepted beat interval R = (RMS red slope / DC red) / (RMS IR slope / DC IR). The slope suppresses breathing drift, which otherwise pulls R toward 1. SpO2 = `SPO2_A` − `SPO2_B`·R (default 110 − 25R, a generic line, not calibrated) from the median R of the last 9 beats, only while the heart-rate quality gate passes. On a fingertip at rest R was ~0.44–0.53 (median ~0.50), reading 97–98% while a watch showed 97%; one reference point can only check the offset, not the slope. R is shown on the web page and serial log; to calibrate, compare with a clip-on oximeter and refit `SPO2_A`/`SPO2_B` in `settings.h`.
- For HRV, R-R intervals are rejected if they are outside 300–1500 ms or more than 30% from the recent median. RMSSD only pairs consecutive accepted beats, and drops successive differences above 20%.

### Hostname and identify

- `DEVICE_ID` (`heartratemonitor-N`) is the MQTT/HA id and stays as is: topics, HA entity ids and Grafana depend on it. The network hostname (mDNS, DHCP, OTA) is `hrmonitorN`, derived from the number in `DEVICE_ID`; `#define HOSTNAME` in `config.h` overrides it. The HA device name is likewise `Heart Rate Monitor N` (override: `#define DEVICE_NAME`), so a new board needs only `DEVICE_ID` changed. HA builds entity ids from the device name on first discovery and keeps them, so a board first announced under the wrong name gets ids like `heart_rate_monitor_1_*_2`: rename them in HA to `heart_rate_monitor_N_*` for Grafana.
- Identify: the D1 Mini's blue LED (GPIO2/D4, active low) flashes the device number (N flashes, 1.5 s pause, repeat) for `IDENTIFY_DURATION` (20 s). Triggered by the web page's "Blink light" button (`POST /api/identify`), the HA "Identify" button, or once at power-up.

### Web interface

- `http://hrmonitor<N>.local/` (e.g. `http://hrmonitor1.local/`): live heart rate, stress, HRV, a 2-minute heart-rate graph, calibration progress, a "Start calibration" button and the viewer's name. No login; it is meant for the home LAN.
- The page polls `GET /api/status` (JSON) once a second. `POST /api/calibrate` resets the baseline (same as the HA button). `POST /api/name` (form field `name`) saves the name. `POST /api/mark` (optional form field `text`, max 120 chars) publishes "<viewer>: <text>" (default "Big moment") to `heartrate/events`.
- The name is stored in flash (EEPROM emulation, 31 bytes max), so it survives restarts and reflashing. It is published retained on `viewer` and appears in HA as the "Viewer" sensor.
- `web.handleClient()` runs in `serviceNetwork()` between sensor reads. Polling at 4 requests/s plus page loads caused no dropped samples.

### Grafana

- The HA InfluxDB v2 integration writes each entity with tag `entity_id` (no domain) and field `value`. The dashboard selects by `entity_id =~ heart_rate_monitor_N_<metric>`, so renaming a device in HA doesn't break it, and new viewers appear as "Viewer N" automatically.
- The Grafana data source ("homeassistant") uses InfluxQL, so the dashboard queries are InfluxQL. They search all measurements (`FROM /.*/`) because HA names measurements after units, and a Grafana "rename by regex" transform turns `heart_rate_monitor_N_*` into "Viewer N". Hidden variables `name1`–`name8` then look up each device's latest `heart_rate_monitor_N_viewer` state (field `state`), and field overrides relabel "Viewer N" with it. With no name set, the firmware publishes "Viewer N", so a label always exists.
- Time-series panels set a minimum interval matching the publish rate (heart rate 2 s, stress/HRV 10 s, contact 1 m). Finer buckets are mostly empty and the line breaks into invisible dots.
- Game events: every device publishes a retained discovery config for one shared sensor, `sensor.game_events` (entity_id tag `game_events`, field `state`). The dashboard has two annotation queries on it: "Scores" (state starts with 🏈, 🏒 or 🏆, from the HA automation using the Team Tracker HACS integration; teams: Bills `sensor.nfl_buffalo_bills`, Sabres `sensor.nhl_buffalo_sabres`) and "Moments" (everything else). ESPN data behind Team Tracker lags TV by roughly 10–60 s, so score markers land after the reaction.
- The "now" panels query only the last minute, so a viewer with the sensor off shows "No data" instead of a stale value.

## Goals

- [x] Read heart rate data from MAX30102 sensor
- [x] Transmit data wirelessly from Wemos D1
- [x] Store readings in InfluxDB
- [x] Visualize real-time data in Grafana
- [ ] Integrate with Home Assistant for alerts/automations
