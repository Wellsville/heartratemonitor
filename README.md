# Heart Rate Monitor

Live heart rate, heart rate variability (HRV) and a stress score for people watching sports at home.

Each viewer wears a small sensor on a fingertip. Each sensor's Wi-Fi board sends readings to Home Assistant. Grafana plots everyone side by side, with markers for scores and other big moments, so you can see who reacted to what. It supports up to 8 viewers, one device each.

## How it works

```
MAX30102 sensor ─► Wemos D1 Mini ─► MQTT ─► Home Assistant ─► InfluxDB ─► Grafana
 (fingertip)      (beat detection,          (auto-discovered    (history)   (dashboard)
                   HRV, stress)              sensors)
```

Each device measures:

- **Heart rate** (bpm), updated every second.
- **HRV**: RMSSD over the last ~2 minutes of beats, updated every 10 s.
- **Reaction** (0–100): how far heart rate is above that viewer's own level over the last 20 minutes (+20 bpm = 100), updated every 10 s. It shows moments: slow changes over the evening cancel out. No calibration needed; it starts after 3 minutes.
- **Stress** (0–100): how far HRV has dropped below that viewer's own resting baseline. Resting HRV varies a lot between people, so each viewer is calibrated first: 5 minutes of sitting quietly. The baseline is saved on the device.

Readings are only published when the signal is clean enough to trust. When the sensor is off or the signal is poor, charts show a gap instead of a wrong number.

## Hardware

| Part | Notes |
|------|-------|
| [Wemos D1 Mini (ESP8266)](https://www.amazon.com/dp/B0CL9CTXZH) | USB powered |
| [MAX30102 pulse sensor](https://www.amazon.com/dp/B0FLCWSFBK) | red/IR optical sensor |
| 4-core cable, up to ~1 m | sensor to board |
| [Black Finger Cot](https://www.amazon.com/dp/B0F7HCCJS2) | holds the sensor on the fingertip |
| [GY-521 (MPU-6050) accelerometer](https://www.amazon.com/dp/B0943SGP34), optional | tells when the viewer's hand is moving: [wiring and setup](docs/motion-sensor.md) |

### Wiring

| MAX30102 | D1 Mini |
|----------|---------|
| VIN | 3V3 |
| GND | G |
| SDA | D2 (GPIO4) |
| SCL | D1 (GPIO5) |
| INT | not connected |

Many purple MAX30102 boards pull SDA/SCL up to 1.8 V, which is marginal for the ESP8266. If the sensor isn't found, move the board's pull-up jumper to 3.3 V, or add 4.7 kΩ pull-ups from SDA and SCL to 3V3.

### Placement

Strap the sensor to the pad of a fingertip with light, constant pressure: snug, but loose enough to slide a fingernail under the strap. Keep the hand still and relaxed. A strap that is too tight squeezes the blood out and flattens the pulse. The wrist doesn't work with this sensor: its red/IR light picks up too little pulse there.

## Setup

### 1. Firmware

Requires [PlatformIO](https://platformio.org/).

```bash
cp include/config.example.h include/config.h
# edit include/config.h: Wi-Fi, MQTT broker and login, OTA password, DEVICE_ID
#   (give each device its own DEVICE_ID: heartratemonitor-1, heartratemonitor-2, ...)

pio run -e d1_mini -t upload && pio device monitor     # first flash, over USB
```

Later updates can go over Wi-Fi:

```bash
HRM_OTA_PASSWORD=<OTA password from config.h> \
  pio run -e d1_mini_ota -t upload --upload-port hrmonitor1.local
```

Sensor and publishing settings (LED power, contact threshold, calibration length, stress scale) are in `include/settings.h`.

### 2. Home Assistant

Each device shows up on its own through MQTT discovery, with heart rate, HRV, stress, baseline, calibration progress, sensor contact, viewer name, Wi-Fi signal and a **Reset Baseline** button. You need an MQTT broker, such as the Mosquitto add-on.

To store history, set up Home Assistant's [InfluxDB integration](https://www.home-assistant.io/integrations/influxdb/).

### 3. Grafana

Import `grafana/heartrate-dashboard.json` and pick your InfluxDB data source. The queries are InfluxQL. The dashboard shows:

- current heart rate, stress and HRV for every viewer;
- heart rate, reaction, stress and HRV over time (HRV with each viewer's baseline);
- **Room reaction**: how many viewers are reacting at the same minute. Two or more at once usually means something happened in the game;
- when each sensor was on;
- **Scores** (orange) and **Moments** (blue) markers across every chart.

Viewers are labelled with the names entered on their devices. To change the dashboard, edit `grafana/generate_dashboard.py` and regenerate the JSON:

```bash
python3 grafana/generate_dashboard.py grafana/heartrate-dashboard.json
```

### 4. Score markers (optional)

Score markers come from [Team Tracker](https://github.com/vasqued2/ha-teamtracker), a Home Assistant integration installed through HACS. It follows a team's live games using ESPN data.

1. Install Team Tracker and add a sensor for each team you follow.
2. Create an automation from `homeassistant/game-events-automation.yaml`: Settings → Automations & scenes → Create automation → Edit in YAML, then paste the file.
3. Replace the example team sensors in its `entity_id` list with your own.

It marks the start, every score (labelled TD, FG, Goal and so on, with ESPN's play description) and the final. Football and hockey get specific labels; other sports get a generic one.

ESPN data usually arrives 10–60 seconds after the play on TV, so score markers land a little after the reaction they caused.

## Using it

Open `http://hrmonitor1.local/` (`hrmonitor<N>`, from the number in `DEVICE_ID`) on a phone or computer on the same network. There is no login, so keep it on your home network. From there you can:

- see live heart rate, reaction, stress, HRV and a 2-minute heart-rate graph;
- enter the **viewer's name**;
- **Start calibration**. Sit still and relaxed for about 5 minutes, ideally before the game. The page shows progress, and pauses calibration if the signal is too noisy.
- **Mark moment**, with optional text such as "missed FG". This adds a blue marker to the Grafana charts.
- **Blink light**: the blue LED on the D1 Mini flashes the device number (3 flashes, pause, repeat for device 3) for 20 seconds, so you can tell which box is which. Home Assistant has the same "Identify" button on each device, and every device flashes its number once when it powers up.

The device recalibrates on its own if the sensor is off for more than 5 minutes, since that's probably a new viewer.

## Limitations

- This is a hobby project, not a medical device. The stress score only measures HRV relative to a resting baseline; it doesn't diagnose anything.
- Movement and changing finger pressure disturb the signal. Readings are best when the hand is resting.
- HRV changes over minutes, so stress responds over 1–2 minutes. Heart rate, and the reaction score built on it, is the faster signal for in-the-moment reactions.
- Stress compares with a baseline taken once, so it also reflects how the whole evening differs from calibration time. In a real game, one viewer calibrated around kickoff and then read 50–75% all game, while another read near 0. Reaction is the better signal for "who reacted to that play".
- SpO2 is a rough estimate: the conversion from the red/IR ratio isn't calibrated for this sensor. To calibrate it, compare against a clip-on oximeter and adjust `SPO2_A`/`SPO2_B` in `include/settings.h`.

## Development

Host-side tests for the beat detector (on a synthetic pulse signal), the stress logic, the reaction score and the motion detector:

```bash
g++ -O2 -std=c++17 -Isrc test/test_pulse.cpp src/pulse.cpp -o /tmp/test_pulse && /tmp/test_pulse 20 1000
g++ -O2 -std=c++17 -Isrc test/test_pulse.cpp src/pulse.cpp -o /tmp/test_pulse && /tmp/test_pulse 20 400 0.45 0.9  # strong secondary wave
g++ -O2 -std=c++17 -Isrc test/test_stress.cpp -o /tmp/test_stress && /tmp/test_stress
g++ -O2 -std=c++17 -Isrc test/test_reaction.cpp -o /tmp/test_reaction && /tmp/test_reaction
g++ -O2 -std=c++17 -Isrc test/test_motion.cpp -o /tmp/test_motion && /tmp/test_motion
```

Design notes covering signal processing, quality checks, calibration, MQTT topics and the Grafana queries are in [CLAUDE.md](CLAUDE.md).
