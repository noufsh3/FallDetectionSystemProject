// ============================================================================
//  config.h  -  ALL user settings for the fall-detection node live here.
//
//  Coordinates are the digital twin's (room_digital_twin.glb), in metres:
//    origin = floor corner at the window wall,  +X across the room (0..2.91),
//    +Z along the room (0..3.55, desk wall at 3.55),  Y up (floor = 0).
// ============================================================================
#pragma once

// ---------------------------------------------------------------- people ----
// How many people to track at once: 1, 2 or 3.
//   1      -> radar runs in single-target mode (follows the strongest person)
//   2 or 3 -> radar runs in multi-target mode, extra targets are ignored
// Can also be changed at run time with the MQTT command  "people 2".
#define MAX_PEOPLE 1
// With 1 person the node uses the one-person tracker and fall rules in person.h.
// Place where people leave the room, in twin metres: centre and radius. Stopping or
// vanishing inside it is "left the room", not a fall.
#define EXIT_X 2.655f
#define EXIT_Z 0.68f
#define EXIT_R 0.70f

// ------------------------------------------------------------- network ------
// Wi-Fi and MQTT logins live in secrets.h, which is never uploaded.
// Copy secrets.example.h to secrets.h and fill it in.
#include "secrets.h"
#define WIFI_TX_POWER_QDBM 34   // Wi-Fi power in 0.25 dBm steps: 34 = 8.5 dBm (full is 80). Low keeps the radar stable.
#define MQTT_BROKER_URI "mqtt://192.168.8.12:1883"    // this PC (runs Mosquitto + the WPF dashboard)

// Room identity (matches RoomStatus.RoomNumber / Floor in the dashboard)
#define ROOM_NUMBER 1000
#define FLOOR_NUMBER 1
// Topics become  fds/room/<ROOM_NUMBER>/people, /status, /event, /cmd, /online, /node

// ---------------------------------------------------------------- pins ------
#define RADAR_RX_PIN 16     // ESP32 RX  <- RD-03D TX
#define RADAR_TX_PIN 15     // ESP32 TX  -> RD-03D RX
// Couch load cells, seen from above:      cell 1 (top left)      cell 2 (top right)
//                                         cell 4 (bottom left)   cell 3 (bottom right)
// One HX711 per cell gives four separate values. With a single HX711 on cell 1's pin
// and all cells wired together, only the combined value exists.
#define HX711_SCK_PIN 5     // SCK (clock), shared by every HX711
#define HX711_DT_CELL1 4    // top left   (the only one used with a single HX711)
#define HX711_DT_CELL2 6    // top right
#define HX711_DT_CELL3 7    // bottom right
#define HX711_DT_CELL4 8    // bottom left

// --------------------------------------------------------- room / twin ------
#define ROOM_WIDTH_X 2.91f
#define ROOM_LENGTH_Z 3.55f

// Where the radar is mounted, in twin coordinates (metres), and which way it faces.
// RADAR_YAW_DEG is measured on the floor plan from +X toward +Z:
//   0 = facing +X (from the window wall toward the couch/door wall)
//  90 = facing +Z (toward the desk wall)   180 = facing -X   270 = facing -Z
// Room 1000: centre of the desk wall (z = 3.55), facing back into the room (-Z).
// The dashboard and the twin read this pose from the node's messages, so this is
// the only place it needs changing.
#define RADAR_POS_X 1.455f
#define RADAR_POS_Z 3.55f
#define RADAR_YAW_DEG 270.0f
// The RD-03D's left/right sign isn't documented. Walk toward the window wall (x = 0);
// if the dot in the twin moves toward the door wall (x = 2.91) instead, set this to 1.
#define RADAR_FLIP_X 0

// Radar points further than this outside the walls are reflections -> ignored
#define ROOM_MARGIN 0.30f

// Bed zone = the couch (from the twin): x 2.00-2.90, z 1.15-2.20
#define COUCH_X0 2.00f
#define COUCH_X1 2.90f
#define COUCH_Z0 1.15f
#define COUCH_Z1 2.20f

// Chairs = possible fall points (from the twin). Floor zone = chair + 0.40 m.
#define CHAIR_COUNT 2
#define CHAIR_ZONE_MARGIN 0.40f
// {x0, x1, z0, z1}
#define CHAIR_BOXES {{0.95f, 1.55f, 0.48f, 1.05f}, {1.40f, 2.10f, 2.50f, 3.15f}}
#define CHAIR_NAMES {"chair_1", "chair_2"}
// Slowing to a stop within this distance of a chair seat counts as sitting down.
// A fall FROM the chair ends on the floor beside it and is still detected.
// The chairs have wheels: update CHAIR_BOXES if they live somewhere else.
#define CHAIR_SIT_MARGIN 0.15f

// Door (on the x = 2.91 wall, z 0.15-1.15). A person who disappears here left the room.
#define DOOR_X0 2.40f
#define DOOR_X1 2.91f
#define DOOR_Z0 0.10f
#define DOOR_Z1 1.25f

// ------------------------------------------------------ weight (couch) ------
// Raw HX711 counts per kg. Calibrate once: put a known weight on the couch and
// send MQTT command "cal 20.0" (kg); the result is saved in flash.
#define SCALE_COUNTS_PER_KG 21000.0f
#define COUCH_OCCUPIED_KG 0.0f    // above this for COUCH_DEBOUNCE_MS -> someone is sitting on the couch
#define COUCH_EMPTY_KG 0.0f       // at or below this for COUCH_DEBOUNCE_MS -> the couch is empty
#define COUCH_DEBOUNCE_MS 1500
#define TARE_ON_BOOT 0            // 1 = zero the scale at every boot (couch must be empty!)

// ----------------------------------------- couch = reference point ----------
// While someone is on the couch, their position is taken as the couch centre,
// and the radar's position error there is learned as an offset that is then
// applied to every radar point (auto-calibration, saved in flash).
#define CALIB_ENABLED 1
#define CALIB_SETTLE_MS 3000      // couch weight must be steady this long first
#define CALIB_SEARCH_RADIUS 1.20f // radar track must be this close to the couch
#define CALIB_MAX_SPEED 0.20f     // ...and nearly still (m/s)
#define CALIB_RATE 0.10f          // learning rate per radar frame (0..1)
#define CALIB_MAX_OFFSET 0.75f    // never correct more than this (m)

// ------------------------------------------------------- tracking ------------
#define TRACK_GATE_M 0.80f        // max jump (m) for a measurement to join a track
#define TRACK_LOST_MS 2500        // track removed after this long without radar hits
#ifndef FILTER_ALPHA
#define FILTER_ALPHA 0.40f        // alpha-beta-gamma filter gains (position, velocity, acceleration)
#endif
#ifndef FILTER_BETA
#define FILTER_BETA 0.15f
#endif
#ifndef FILTER_GAMMA
#define FILTER_GAMMA 0.02f
#endif
#define JERK_SMOOTHING 0.50f      // EMA on jerk (0..1, higher = less smoothing)

// ------------------------------------------------------ fall detection -------
// The RD-03D gives a 2-D position (no height) ~10 times a second with a few cm
// of noise, so jerk (3rd derivative of position) is noisy. A fall is therefore
// detected in two steps:
//   1. SUSPECTED: the person was moving, then stopped abruptly or vanished, AND
//      their jerk spiked (absolute, or relative to their own walking baseline)
//      or the stop itself took less than ABRUPT_STOP_MS.
//   2. CONFIRMED: they then stay still / out of sight for FALL_CONFIRM_MS, not on
//      the bed (couch weight) and not at the door.
// Tune with the "jerk", "jerk_ratio" and "speed" values published on .../people.
#ifndef JERK_FALL_THRESHOLD
#define JERK_FALL_THRESHOLD 25.0f   // m/s^3, absolute jerk spike
#endif
#ifndef JERK_RATIO_THRESHOLD
#define JERK_RATIO_THRESHOLD 2.5f   // spike / the person's normal walking jerk
#endif
#ifndef ABRUPT_STOP_MS
#define ABRUPT_STOP_MS 300          // speed dropping from 80 % to ~0 faster than this = abrupt
#endif
#ifndef FALL_MIN_PRIOR_SPEED
#define FALL_MIN_PRIOR_SPEED 0.40f  // m/s, must have been moving within the last 1.5 s
#endif
#ifndef ABRUPT_STOP_SPEED
#define ABRUPT_STOP_SPEED 0.35f     // m/s, "stopped"
#endif
#define STILL_SPEED 0.15f           // m/s, below this = not moving
#ifndef FALL_CONFIRM_MS
#define FALL_CONFIRM_MS 5000        // stillness / disappearance needed to confirm
#endif
#define FALL_CANCEL_DISTANCE 0.80f  // walking this far after a suspicion cancels it
#define FALL_LATCH 1                // 1 = "fallen" stays until a nurse sends MQTT "ack"
                                    // 0 = also clears by itself when the person gets up and walks away
#define BED_FAST_EXIT_MS 800        // weight going from 80% of the person to ~0 this fast = rolled/fell off

// ------------------------------------------------------------ timing ---------
#define PEOPLE_PUBLISH_MS 200     // live positions (5 Hz)
#define STATUS_PUBLISH_MS 10000   // room status heartbeat (also sent on every change)
#define NODE_INFO_MS 10000        // node health on .../node (retained): IP, Wi-Fi, radar/scale health
#define PUBLISH_RAW 0             // 1 = also publish raw radar targets on .../raw

// ------------------------------------------------- publisher dashboard -------
// Web page served by the ESP32 itself: open http://<node IP>/ in a browser on the
// same network. It shows what the sensors report, the Wi-Fi/broker connection
// and every message sent. The IP is printed on the serial monitor at boot and
// published on fds/room/<ROOM>/node.
#define PUBLISHER_DASHBOARD 1
#define DASHBOARD_REFRESH_MS 300  // how often the page's data snapshot is rebuilt
