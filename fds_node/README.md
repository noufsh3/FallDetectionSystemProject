# Fall-detection node: ESP32-S3 + RD-03D radar + couch load cells

The ESP32-S3 reads the **RD-03D** radar (where people are) and the **4 load cells under the
couch** (whether someone is lying on it). It turns this into each person's position in the
digital twin (the same metres as `room_digital_twin.glb`), works out their velocity and jerk,
decides whether someone has fallen, and publishes everything over MQTT.

```
 PUBLISHER                         BROKER                         SUBSCRIBER
 RD-03D ─UART─┐                                                   WPF dashboard
              ├─ ESP32-S3 ─Wi-Fi/MQTT─> Mosquitto :1883 ─────────> (FallDetectionSystem)
 HX711 + 4 cells┘ (all processing)
 dashboard: http://<node IP>/      dashboard: http://localhost:8090   Dashboard + System Status tabs
```

## The three dashboards

| | What it shows | How to open it |
|---|---|---|
| **1. Publisher** (served by the ESP32) | Raw radar targets and frame rate, HX711 raw/kg, Wi-Fi, **whether it is connected to the broker**, every topic it sends (count, "not sent" while the broker is offline, last payload), a top-down room map. Buttons for tare / calibrate / people 1-3 / ack. | `http://<node IP>/` – the IP is printed on the serial monitor at boot and shown in the WPF dashboard's **System Status** tab. Works even when the broker is down. |
| **2. Broker** (`broker/broker_monitor.py`) | Every connected client, **who publishes** and **who subscribes** (and to what), each topic with its last message and who it was forwarded to, live activity, messages in/out per second, Mosquitto's `$SYS` statistics. | `python broker_monitor.py --start` in `broker/`, then `http://localhost:8090` |
| **3. Subscriber** (WPF app `FallDetectionSystem`) | Room 1000 live in the 3-D digital twin: up to 3 people where the node says they are, coloured by state (walking / still / possible fall / fallen), distance from the radar, zone (bed, chair 1/2, fall zone), couch load, room status, events, **Acknowledge fall**. | Run `FallDetectionSystem.exe`. |

## 1. Wiring

| From | To ESP32-S3 | Note |
|---|---|---|
| RD-03D 5V / GND | 5V / GND | |
| RD-03D TX | GPIO 16 | radar TX → ESP32 RX |
| RD-03D RX | GPIO 15 | radar RX → ESP32 TX |
| HX711 VCC / GND | **3V3** / GND | not 5V |
| HX711 DT, cell 1 (top left) | GPIO 4 | with a single HX711, use only this one: combined value |
| HX711 DT, cell 2 (top right) | GPIO 6 | needs its own HX711 |
| HX711 DT, cell 3 (bottom right) | GPIO 7 | needs its own HX711 |
| HX711 DT, cell 4 (bottom left) | GPIO 8 | needs its own HX711 |
| HX711 SCK (all) | GPIO 5 | shared; tare and calibrate again after adding chips |
| 4 load cells | HX711 E+, E−, A+, A− | full bridge; B+/B− unused |

## 2. Settings: `main/config.h`

* **Wi-Fi and broker:** `WIFI_SSID`, `WIFI_PASSWORD`, and `MQTT_BROKER_URI` =
  `mqtt://<LAN IP of the PC running Mosquitto>:1883` (not 127.0.0.1 – that is the ESP32 itself).
* **Where the radar is:** `RADAR_POS_X`, `RADAR_POS_Z` (twin metres) and `RADAR_YAW_DEG`.
  Room 1000: centre of the desk wall (x 1.455, z 3.55), facing back into the room (270°).
  The node sends this pose with every message, so the WPF twin always draws the radar where the
  firmware thinks it is – change it only here.
* `MAX_PEOPLE` (1–3), zones (couch, chairs, door), fall thresholds: see the comments in the file.

## 3. Build and flash (ESP-IDF 6.1, also 5.x)

```
cd fds_node
idf.py set-target esp32s3      # once
idf.py build
idf.py -p COM5 flash monitor   # your port
```

ESP-IDF 6 no longer bundles the MQTT client; `main/idf_component.yml` pulls `espressif/mqtt`
from the component registry on the first build (needs internet once).

## 4. Broker (do this on the PC that runs the dashboard)

1. **Stop the Mosquitto Windows service** if it is installed: it uses port 1883 with the default
   config, which only listens on 127.0.0.1, so the ESP32 can't reach it. As administrator:
   `net stop mosquitto` (and set the service to *Manual* in `services.msc` if it starts at boot).
2. Allow **port 1883** in Windows Firewall (inbound TCP) so the ESP32 can connect.
3. In `broker/`: `python broker_monitor.py --start` – starts Mosquitto with `mosquitto.conf` and the
   broker dashboard on http://localhost:8090.

How the broker dashboard knows who does what: Mosquitto publishes connects / subscribes /
disconnects live on `$SYS/broker/log/...` (`log_dest topic`), the monitor subscribes to `#` to see
every message and works out who it is forwarded to from the subscription table, and
`mosquitto.log` tells it which client published each topic. On Windows Mosquitto writes that file
in blocks, so the "published by" column can lag a few seconds behind; everything else is live.

## 5. First start

1. **Tare:** with the couch empty, press **Tare** on the publisher dashboard (or send `tare` to
   `fds/room/1000/cmd`).
2. **Calibrate:** put a known weight on the couch (e.g. 20 kg), enter it and press **Calibrate**
   (`cal 20`). A negative result just means A+ and A− are swapped.
3. **Check left/right:** walk toward the window wall (x = 0). If the dot moves toward the door
   wall instead, set `RADAR_FLIP_X 1` and reflash.
4. **Couch reference point:** lie on the couch for a minute; the node learns any small error in the
   radar's mounting position from it. `reset_offset` clears it.

## 6. MQTT topics

| Topic | When | Payload (example) |
|---|---|---|
| `fds/room/1000/people` | 5× per second | `{"people":[{"id":1,"x":1.62,"z":0.86,"dist":2.80,"speed":0.78,"jerk":4.4,"state":"walking","zone":"chair_1_zone","seen":true,"src":"radar"}],"couch":{"kg":0.1,"occupied":false},"offset":{...},"radar":{"x":1.455,"z":3.55,"yaw":270,"flip_x":0}}` |
| `fds/room/1000/status` | on change + every 10 s, retained | `{"RoomNumber":1000,"Floor":1,"CurrentBedStatus":"InBed","Velocity":0.78,"Jerk":4.8,"attention":false,"people":1,"couch_kg":71.8}` |
| `fds/room/1000/event` | when something happens (QoS 1) | `{"RoomNumber":1000,"type":"fall","Details":"Abrupt stop (...), then no movement near chair_2","EventStatus":"Active","CurrentBedStatus":"FallRisk",...}` |
| `fds/room/1000/online` | retained; last will | `1` / `0` |
| `fds/room/1000/node` | every 10 s, retained | `{"ip":"192.168.8.31","dashboard":"http://192.168.8.31/","rssi":-52,"radar_ok":true,"radar_fps":9.9,"hx711_ok":true,...}` |
| `fds/room/1000/cmd` | you → node | `people 1/2/3`, `tare`, `cal <kg>`, `ack`, `reset_offset`, `status`, `reboot` |
| `fds/room/1000/reply` | node → you | `ok: ...` / `error: ...` |

Person states: `walking`, `still`, `on_couch`, `fall_suspected`, `fallen`.
Zones: `bed`, `chair_1`, `chair_2`, `chair_1_zone`, `chair_2_zone`, `door`, `floor`, `bed_side`.

## 7. How the fall decision works

The RD-03D gives a 2-D position (no height) about 10 times a second with a few centimetres of
noise, so jerk alone can't separate a fall from walking. The node uses it as one input:

1. **Possible fall:** the person was moving (≥ 0.4 m/s), then stopped abruptly or vanished, with a
   jerk spike (> 25 m/s³ or 2.5× their own walking jerk) or a stop faster than 0.3 s. Slowing to a
   stop at a chair counts as sitting down.
2. **Confirmed fall:** they then stay still / out of sight for 5 s, not on the couch (weight) and
   not at the door. Room status becomes `FallRisk` until someone sends `ack`.
3. **Fall from the bed:** the couch weight goes from 80 % to empty in under 0.8 s and nobody walks
   away.

These thresholds come from a simulation, not a real room: tune `JERK_RATIO_THRESHOLD`,
`ABRUPT_STOP_MS` and `FALL_CONFIRM_MS` while watching `speed`, `jerk` and `jerk_ratio` on the
publisher dashboard as you walk, stop, sit and do a safe fall onto a mattress.
Limits of a 2-D radar: it can't tell standing still from lying still, it loses people who don't
move at all, and mirror "ghost" targets can appear near walls (points outside the room are dropped).

## Files

```
main/config.h          all settings (Wi-Fi, broker, radar pose, zones, thresholds)
main/fds_core.h        tracking, couch reference point, jerk, fall logic (plain C++)
main/rd03d.h           RD-03D frame decoder
main/hx711.h           HX711 driver
main/person.h          one-person tracker and the three fall rules (same as radar_view/)
main/main.cpp          ESP-IDF app: UART, HX711, Wi-Fi, MQTT, flash storage, commands,
                       publisher dashboard (web server)
main/publisher_page.h  the publisher dashboard page
main/idf_component.yml espressif/mqtt dependency (ESP-IDF 6)
broker/mosquitto.conf  broker config (listener 1883, detailed logging for the broker dashboard)
broker/broker_monitor.py  broker dashboard (Python standard library only)
```

## Changes from the first version of this node

* Builds on **ESP-IDF 6.1** (MQTT from the component registry, `esp_driver_uart/gpio`).
* **Publisher dashboard** on the ESP32, plus a retained **`.../node`** health topic.
* `.../people` now includes each person's **distance from the radar** (`dist`) and the **radar pose**.
* Radar moved to the **desk wall (z 3.55) facing −Z**, as set for Room 1000.
* **Broker dashboard** (`broker_monitor.py`) and matching `mosquitto.conf`; the WebSocket listener
  and the browser viewer (with its demo mode) were left out – the WPF app is the subscriber.
* The PC simulation tests (`test/`) were not copied: there is no host C++ compiler here, so they
  could not be run.
