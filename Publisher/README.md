# ESP32-S3 MQTT publisher

This PlatformIO project publishes the combined HX711 reading and the RD-03D
target decoded by RadarSensor.h to a Mosquitto broker. The broker and dashboard can run on separate
computers; both the ESP32 and dashboard must use the broker computer's LAN
address.

## Configure and build

1. In VS Code, open the `Publisher` folder as a PlatformIO project.
2. Copy `include/secrets.example.h` to `include/secrets.h`.
3. In `include/secrets.h`, set the Wi-Fi network, broker computer's LAN IPv4
   address, and MQTT username/password if broker authentication is enabled.
   Never use `127.0.0.1` for the ESP32: that address refers to the ESP32 itself.
4. Set `BED_ID` to the bed identifier for this sensor.
5. Build with PlatformIO. Connect the ESP32-S3 and use PlatformIO's Upload
   command to flash it. Use the Serial Monitor at 115200 baud for status.

`include/secrets.h` is ignored by Git so local Wi-Fi and MQTT credentials are
not committed.

From the `Publisher` folder, the equivalent PlatformIO commands are `pio run`,
`pio run -t upload`, and `pio device monitor`.

## Wiring used by this project

- HX711 `DT` -> ESP32-S3 GPIO 4; `SCK` -> GPIO 5; `VCC` -> 3V3; `GND` -> GND.
- Combine the four load cells as shown in the wiring diagram and connect them
  to one HX711. This measures **total bed load only**; it cannot report load per
  leg. Per-leg distribution requires four independent HX711 channels.
- RD-03D `TX` -> ESP32-S3 GPIO 16 (UART RX); `RX` -> GPIO 15 (UART TX);
  `GND` -> GND. Power the RD-03D from its documented 5V supply.
- The RD-03D serial link is 256000 baud, 8-N-1, with 3.3V UART logic. Ensure
  all devices share ground and do not connect 5V UART signals directly to ESP32
  pins.

HX711 values are sent as raw ADC counts, not calibrated kilograms. Calibrate
the load-cell assembly before treating readings as weight measurements.

## MQTT topics and subscriber

- `hospital/bed/<BED_ID>/weight/raw` contains JSON with a sequence number and
  the uncalibrated HX711 count.
- `hospital/bed/<BED_ID>/radar/target` contains JSON with the target position,
  distance, angle and speed. RadarSensor.h reports one target.
- The dashboard's **Sensors Status** tab shows the latest raw HX711 count and
  decoded radar targets. Decoded values are also written to Visual Studio Debug
  output. The subscriber does not yet apply fall-detection thresholds or
  generate clinical alerts.

## Broker and dashboard on other computers

On the broker computer, use its LAN IPv4 address (find it with `ipconfig`) and
configure Mosquitto to listen on that address. For a password-protected test
broker, create MQTT users with `mosquitto_passwd`, then use settings like:

```conf
listener 1883 <BROKER_PC_LAN_IP>
allow_anonymous false
password_file C:\mosquitto-data\passwords
```

Create the password-file directory first, then run `mosquitto_passwd -c
C:\mosquitto-data\passwords fallpublisher` and
`mosquitto_passwd C:\mosquitto-data\passwords falldashboard`. Enter each
password at the interactive prompt; do not put passwords directly on the
command line. Restart Mosquitto with this configuration.

Allow inbound TCP port 1883 only on the trusted private network, and use unique
MQTT credentials for the publisher and dashboard. Do not expose this listener
to the public internet.

On the dashboard computer, set the Windows user environment variable
`FALL_DETECTION_MQTT_HOST` to the broker computer's LAN IP or hostname. If
authentication is enabled, also set `FALL_DETECTION_MQTT_USERNAME` and
`FALL_DETECTION_MQTT_PASSWORD` to the dashboard's MQTT credentials. Restart
the dashboard after changing environment variables. Configure these under
Windows **Edit environment variables for your account**. If the host variable
is unset, the dashboard defaults to `127.0.0.1` for a broker on the same
computer.
