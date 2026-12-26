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
- Optional accelerometer: a GY-521 (MPU-6050) on the same four wires at the hand end, strapped to the back of the finger or hand. See [docs/motion-sensor.md](docs/motion-sensor.md) for the wiring sketch. Fitted to monitors 1–5 (Dec 19, 2026), all on the `motion-sensor` firmware. #4's first MAX30102 never answered on I2C (only the MPU-6050 at 0x68 showed in the scan) and was replaced.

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
| `reaction` | 0–100, heart rate above this viewer's 20‑min median (+20 bpm = 100) | 10 s (after 3 min) |
| `motion`  | hand motion in milli-g, RMS over 1 s (only with an accelerometer) | 10 s |
| `moving`  | `ON`/`OFF`: motion above `MOTION_THRESHOLD_MG` in the last 10 s (only with an accelerometer) | 10 s + at once when it turns on |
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

`MQTT_TOPIC_REACTION`, `MQTT_TOPIC_MOTION` and `MQTT_TOPIC_MOVING` have defaults in `main.cpp`, so older `config.h` files work unchanged. Motion and Moving are announced to HA only by boards with an accelerometer (others publish an empty config, which removes them). Nothing is published while the sensor is off the skin. bpm, hrv, stress, reaction and contact are discovered with `force_update`, so HA (and InfluxDB) records every reading, not only changes. HA entities expire, so history shows gaps instead of zeros. Devices appear in HA automatically through MQTT discovery.

## Commands

PlatformIO is at `~/.platformio/penv/bin/pio` if `pio` isn't on PATH.

```bash
# Build firmware
pio run -e d1_mini

# First flash via USB
pio run -e d1_mini -t upload && pio device monitor

# Later updates over WiFi (OTA password is in include/config.h)
HRM_OTA_PASSWORD=... pio run -e d1_mini_ota -t upload --upload-port hrmonitor1.local

# Host tests: beat detector (synthetic signal: [noise] [drift] [bump] [rr] [weak]), stress baseline, reaction score
g++ -O2 -std=c++17 -Isrc test/test_pulse.cpp src/pulse.cpp -o /tmp/test_pulse && /tmp/test_pulse 20 1000
/tmp/test_pulse 20 400 0.45 0.9   # strong secondary wave at ~67 bpm: must not read double
/tmp/test_pulse 20 400 0.15 0.7 10   # every other beat weak for 10 s at ~86 bpm: must not stay at half
g++ -O2 -std=c++17 -Isrc test/test_stress.cpp -o /tmp/test_stress && /tmp/test_stress
g++ -O2 -std=c++17 -Isrc test/test_reaction.cpp -o /tmp/test_reaction && /tmp/test_reaction
g++ -O2 -std=c++17 -Isrc test/test_motion.cpp -o /tmp/test_motion && /tmp/test_motion
g++ -O2 -std=c++17 -Isrc test/test_motion_gate.cpp src/pulse.cpp -o /tmp/test_gate && /tmp/test_gate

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
│   ├── reaction.h         # heart rate vs the viewer's rolling 20-min median
│   ├── motion.h           # hand motion from the optional accelerometer
│   └── webpage.h          # web interface (HTML/JS in PROGMEM)
├── docs/
│   └── motion-sensor.md   # optional accelerometer: parts, wiring sketch, mounting, tuning
├── homeassistant/
│   └── game-events-automation.yaml  # Team Tracker scores (Bills, Sabres) -> heartrate/events (paste into HA)
├── grafana/
│   ├── generate_dashboard.py     # builds the JSON below; edit this, then regenerate
│   └── heartrate-dashboard.json  # import into Grafana (InfluxQL)
└── test/
    ├── test_pulse.cpp     # host-side test with synthetic PPG
    ├── test_stress.cpp    # host-side test of the baseline/stress logic
    ├── test_reaction.cpp  # host-side test of the reaction score
    ├── test_motion.cpp    # host-side test of the motion detector
    └── test_motion_gate.cpp  # host-side test: hand movement must not read as heart rate
```

### Design notes

- The sensor samples at 400 sps averaged ×4, giving 100 Hz output. `loop()` never blocks for long. The FIFO holds 32 samples (320 ms). An overflow is detected through `OVF_COUNTER` and treated as a gap.
- The SparkFun `checkForBeat()` isn't used: it truncates 18-bit samples to 16 bits. The SparkFun read API isn't used either: it buffers only 4 samples.
- Beats are timed at the steepest point of the systolic upstroke (smoothed slope + parabolic interpolation). This ignores breathing drift and gives about 3 ms of jitter on clean signals.
- I2C bus recovery runs before every sensor init. If the ESP resets mid-read (flash, OTA, crash), the sensor keeps power and can hold SDA low, so the bus looks empty. Clocking SCL frees it. The first transaction after recovery can still fail, so `begin()` is retried 3 times.
- Sensor watchdog: a MAX30102 that browns out (seen on a prototype with loose jumpers, right when WiFi transmits the discovery burst) resets to defaults and stops sampling while still answering on I2C, so the FIFO just stays empty. If no samples arrive for 1 s (`SENSOR_STALL_MS`), the sensor is set up again. Skipped during OTA, which shuts the sensor down on purpose.
- Doubling check: a strong secondary (dicrotic) wave about halfway between beats can be counted as a beat of its own. This happens at slow resting rates right after the R-R history restarts, while the refractory period is only 300 ms. The doubled rhythm is regular, so it passes the quality gate (Dec 13: a viewer at ~66 bpm read 137 seven seconds after "Start calibration" cleared the history, and 151 five minutes later, each for 3 s). After each accepted beat, the filtered waveform's correlation one detected interval back is compared with two and three intervals back (the sum of the last 2 or 3 intervals, if ≤ 1.5 s). Repeating much better after 2–3 intervals (≥ 0.6, and 0.4 above the 1-interval value) on two checks in a row restarts the history, with a refractory floor of 3/4 of the real heartbeat until 3 intervals are in. Heart rate is withheld while a check is pending. In simulation (`test_pulse` with `[bump] [rr]`) it removes doubling for secondary waves up to ~45% of the pulse height at ~67 bpm (was ~80% of reported seconds doubled), with no false restarts on clean or noisy signals. It does not fix every case: a secondary wave nearly as large as the pulse, or rates near 50 bpm and below, can still be miscounted (the original code fails there too). The count is logged as `doubled=` on the serial line.
- Halving check, the mirror image of the doubling check: if every other heartbeat is missed, the detected interval is two heartbeats, and the refractory period (60% of it) then blocks every real beat in between, so the detector stays locked at half the rate. A doubling restart on alternating strong/weak beats (hand motion) locks it the same way, through its 3/4-of-interval refractory floor. In the Dec 19 Bills–Bears game, 16% and 28% of the readings of two viewers were ~46 bpm instead of ~92, for minutes at a time; two others, in the 70s, were barely affected. After each accepted beat, the waveform's correlation half a detected interval back is checked: ≥ 0.6 on two checks in a row restarts the history with a refractory floor of 60% of the half interval. Heart rate is withheld while a check is pending. In simulation (`test_pulse` with `[weak]`), 10–30 s of alternate beats at 15% height at 86–100 bpm used to lock 4 of 20 runs at half for the rest of the run (117–164 s); now none stay locked (at most 18 s at half, during a 30 s weak stretch), with no false restarts on clean, noisy or strong-secondary-wave signals. Logged as `halved=` on the serial line.
- Quality gate (`hasHeartRate`): at least 6 accepted intervals, at least 7 of the last 10 beats accepted, and spread (MAD) of the last 8 intervals within 10% of the median. Nothing is published otherwise. Heart rate is published only after the gate passes 3 checks in a row (`HR_STABLE_CHECKS`).
- Stress is per viewer. After the sensor goes on, and once 60 beats are buffered, 30 RMSSD readings (5 min) are taken; their median becomes the baseline. A reading counts only if at least 80% of the RMSSD window is clean consecutive beats (`BASELINE_MIN_QUALITY`); otherwise calibration pauses, because missed or extra beats inflate RMSSD. Stress = drop below baseline, with a 65% drop = 100. The finished baseline is saved in flash (EEPROM bytes 40–44, after the viewer name) and restored at boot, so restarts, power cuts and OTA updates keep it; every reset clears the saved copy too. The baseline resets after 5 min off the skin, or from the HA button or web page (which also clears the beat history, so calibration uses only beats after the press; heart rate pauses ~10 s). Stress responds over 1–2 min; heart rate is the faster "moment" signal.
- Reaction (`reaction.h`): mean of the published heart rates over each 10 s interval (needs > 5 of them), compared with the median of the last 120 such readings (20 min); +20 bpm = 100. It is published after 18 readings (3 min). Unlike stress, it needs no calibration and follows slow drift over the evening, so it shows moments. On Dec 13 the stress score mostly reflected when each viewer calibrated: one sat at 50–75% all game, another near 0. History is kept through short sensor-off breaks and cleared with the baseline (reset button, or `BASELINE_RESET_AFTER` off the skin). Replayed on the Dec 13 per-second data, each viewer averaged ~10 and was ≥ 50 only 5–8% of the time. Peaks matched a GB touchdown (2 viewers within 4 min) and the game-winning drive. But the largest peaks were at halftime, when everyone got up: heart rate also rises with standing and moving, so not every peak is the game. Peaks shared by several viewers at once are the best sign of a game moment.
- Motion (`motion.h`, optional MPU-6050 at 0x68/0x69 on the same bus): found at each sensor setup by WHO_AM_I (0x68, 0x70, 0x71, 0x73), set to accelerometer only, ±2 g, ~21 Hz low-pass, read every 20 ms (`MOTION_SAMPLE_RATE`). Each axis is low-passed with a ~1 s time constant to follow gravity as the hand tilts; the RMS of what remains over each 1 s window is the activity in mg. Moving = above 30 mg (`MOTION_THRESHOLD_MG`) within the last 10 s (`MOTION_HOLD_MS`). In simulation a resting hand reads ~7 mg, a slow 30° tilt over 30 s ~19 mg, fidgeting ~40, waving 300+. First real readings (Dec 19, 2026, a few seconds each): hand at rest #4 3–5 mg, #3 8–16, #1 17–27, #2 16–28 (with a spike to 41); waving 100–600. #1 and #2 at rest sit near the 30 mg threshold, so Moving may flicker for them on small fidgets: check the Moving timeline after a game, strap the accelerometer firmer first, then consider raising `MOTION_THRESHOLD_MG` to ~40–50. 20 failed reads in a row turn motion off until the next sensor setup. Moving itself filters nothing; only hard motion does (next note).
- Hard-motion pause: above 200 mg (`MOTION_HARD_MG`), and for 2 s after (`MOTION_HARD_HOLD_MS`), samples are blanked (`PulseProcessor::blankSample()`) instead of searched for beats, because regular hand movement passes the quality gate as a heartbeat. In a 3-minute test on #4 (Dec 26, 2026), light movement (100–160 mg) read fine, but above ~200 mg heart rate climbed to 99 and 112 and fell back to 80–88 within seconds of stopping, reaction hit 100 and RMSSD rose from 25 to 44 ms. Blanking drops the last 2 s of beats (motion is noticed ~1 s late), keeps older intervals for HRV, and needs 6 fresh beats before heart rate returns, so each pause lasts ~7 s (simulated) plus the 3-check streak after the hold. The cost is a gap in heart rate and reaction while someone claps or waves. Only on boards with an accelerometer. `test_motion_gate` covers it.
- The half-rate and double-rate restart counts are on the web page and in `/api/status` (`halfFixes`, `doubleFixes`), counted since power-up; sensor-off and calibration don't clear them, a restart does. `motionPause` is true while beats are blanked.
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
- The "Reaction" time series uses the same 10 s minimum interval and colour bands as Stress.
- "Moving" is a state timeline under Room reaction (orange = hand moving), from `heart_rate_monitor_N_moving`; empty for boards without an accelerometer.
- "Room reaction" counts viewers whose reaction is ≥ 50 (`ROOM_THRESHOLD` in the generator) in the same 1-minute bucket, as coloured bars (1 yellow, 2 orange, 3+ red). It is one InfluxQL subquery: each viewer's max per bucket, then `count` where ≥ 50, `fill(0)`. All reaction sensors share the `%` measurement, so the result is one series. On the Dec 13 replay, 2+ viewers at once flagged the 9:30 GB TD, the Bills TD before half, halftime, and a 10:55 big play with no score marker; it missed the final drive, which only one viewer reacted to.
- The "now" panels query only the last minute, so a viewer with the sensor off shows "No data" instead of a stale value.

## Goals

- [x] Read heart rate data from MAX30102 sensor
- [x] Transmit data wirelessly from Wemos D1
- [x] Store readings in InfluxDB
- [x] Visualize real-time data in Grafana
- [ ] Integrate with Home Assistant for alerts/automations
