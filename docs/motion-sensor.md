# Adding a motion sensor (accelerometer)

An accelerometer strapped next to the pulse sensor tells the firmware when a viewer's hand is moving. Heart rate rises when someone stands up, walks to the kitchen or waves their arms, not only when the game is exciting: on Dec 13 the biggest reaction peaks were at halftime. With an accelerometer, those moments show up as **Moving** in Home Assistant and Grafana, so a reaction peak can be read as "the game" or "got up".

It is optional. The firmware looks for the accelerometer at startup; a board without one works exactly as before.

## Parts

- One **GY-521** board (MPU-6050 accelerometer) per monitor. Usually sold in multi-packs. Boards with an MPU-6500 or MPU-9250 also work (same registers).
- Four short wires per monitor, and heat-shrink or tape.

## Wiring

The GY-521 joins the same four wires as the MAX30102, at the **hand end** of the cable. Both boards share the I2C bus (different addresses: MAX30102 0x57, MPU-6050 0x68), so the 4-core cable to the hand does not change.

```
  Wemos D1 Mini              4-core cable, up to ~1 m            at the hand
 ┌──────────────┐                                         ┌──────────────────┐
 │          3V3 ├──┐                                   ┌──┤ VIN              │
 │            G ├──┤═══════════════════════════════════├──┤ GND   MAX30102   │
 │     D2 (SDA) ├──┤        3V3 · G · SDA · SCL        ├──┤ SDA   fingertip  │
 │     D1 (SCL) ├──┘                                   ├──┤ SCL              │
 └──────────────┘                                      │  └──────────────────┘
                                                       │  ┌──────────────────┐
                                     same four wires,  ├──┤ VCC              │
                                     joined in parallel├──┤ GND   GY-521     │
                                                       ├──┤ SDA   MPU-6050   │
                                                       └──┤ SCL   back of    │
                                                          │       finger/hand│
                                                          │ AD0 INT XDA XCL: │
                                                          │ not connected    │
                                                          └──────────────────┘
```

| Wire in the cable | Wemos D1 Mini | MAX30102 | GY-521 |
|-------------------|---------------|----------|--------|
| Power             | 3V3           | VIN      | VCC    |
| Ground            | G             | GND      | GND    |
| Data              | D2 (GPIO4)    | SDA      | SDA    |
| Clock             | D1 (GPIO5)    | SCL      | SCL    |
| —                 | —             | INT: not connected | AD0, INT, XDA, XCL: not connected |

Notes:

- **Set the MAX30102's pull-up jumper to 3.3 V first** (see the main wiring notes). The GY-521 has its own pull-ups to 3.3 V; with the MAX30102 still pulling to 1.8 V the two would fight.
- Powering the GY-521's VCC from 3.3 V is fine: its regulator passes about 3.2 V through, enough for the MPU-6050.
- Leave AD0 unconnected: the board pulls it low, giving address 0x68. (Tied to 3.3 V it is 0x69; the firmware checks both.)
- Join the wires at the hand with a small solder splice or a 4-pin header, and cover it with heat-shrink.

## Mounting

- Fix the GY-521 so it moves with the hand: on the back of the same finger under the velcro strap, or on the back of the hand with its own strap. Loose, it rattles and reads as movement.
- Orientation doesn't matter; the firmware measures motion, not direction.
- Keep it off the optical window and away from the fingertip pad.

## First check

1. Flash as usual (USB or WiFi), then open the serial monitor.
2. At startup the log should say `Accelerometer at 0x68 (id 0x68): ready`. `No accelerometer (optional)` means it wasn't found: check the four wires and the pull-up jumper.
3. With the sensor on, each status line shows `motion=<n>mg`. Resting hand: about 5–10 mg. Fidgeting: 30–60. Waving or standing up: 100+. "(moving)" appears above `MOTION_THRESHOLD_MG` (30 mg) and stays for `MOTION_HOLD_MS` (10 s).
4. Adjust those two in `include/settings.h` if a still hand reads as moving, or if fidgeting is missed. These defaults are first guesses from simulated data, not yet checked on real hardware.

In Home Assistant each monitor with an accelerometer gets **Motion** (mg) and **Moving** (on/off). Grafana's **Moving** row shows when each viewer's hand was moving, right under **Room reaction**.
