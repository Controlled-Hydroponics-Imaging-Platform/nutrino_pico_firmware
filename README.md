# nutrino_pico_firmware

Firmware for the nutrino controller within our Controlled Hydroponic Imaging Platform (CHIP).

It monitors the nutrient tank (pH, EC, water temperature and water level) and publishes the readings
over MQTT. pH and EC are temperature-compensated using the water temperature probe, and both probes
can be calibrated remotely over MQTT.

Built on:

| Library | Version | Purpose |
|---|---|---|
| [pico_captive_connect](https://github.com/mohas95/pico_captive_connect) | v0.2.0 | Wi-Fi setup portal, MQTT, automatic reconnection |
| [pico_common_sensors_lib](https://github.com/mohas95/pico_common_sensors_lib) | v0.2.0 | Sensor drivers, pH/EC calibration |

---

## Hardware and circuit information

Please see the `assets` folder for the circuit diagram, PCB design and CAD files.

| Sensor | Interface | Pico pin |
|---|---|---|
| DFRobot Gravity pH (v2) | ADC1 | GP27 |
| DFRobot Gravity EC | ADC2 | GP28 |
| DS18B20 water temperature | 1-Wire (4.7 kΩ pull-up on the board) | GP1 |
| DFRobot A02YYUW water level | UART1, 9600 baud | GP4 (TX), GP5 (RX) |

---

## Build and installation

```bash
git clone git@github.com:Controlled-Hydroponics-Imaging-Platform/nutrino_pico_firmware.git
cd nutrino_pico_firmware
git submodule update --init --recursive

mkdir build && cd build
cmake ..                    # Pico 2 W by default; use cmake -DPICO_BOARD=pico_w .. for a Pico W
make -j$(nproc)
```

Then hold BOOTSEL while plugging in the Pico and copy `build/nutrino.uf2` to it.

If you already have the Pico SDK installed, `export PICO_SDK_PATH=/path/to/pico-sdk` before running
`cmake` to use it instead of downloading a fresh copy.

> **Note:** use `git submodule update --init --recursive` **without** `--remote`. `--remote` pulls whatever is
> newest on the libraries' main branch, so two builds of the same firmware commit can end up with
> different library code. Without it, you get exactly the library versions this firmware was tested with.

### Updating the libraries

```bash
cd lib/pico_captive_connect && git fetch --tags && git checkout v0.2.0 && cd ../..
cd lib/pico_common_sensors_lib && git fetch --tags && git checkout v0.2.0 && cd ../..
git add lib && git commit -m "Update libraries to v0.2.0"
```

---

## MQTT topics

| Topic | Direction | Content |
|---|---|---|
| `nutrino/sensor_out` | Pico → broker | JSON sensor data, every second |
| `nutrino/status_out` | Pico → broker | Calibration progress (every second while calibrating) and results |
| `nutrino/cmd` | broker → Pico | Commands: `calph`, `calec`, `cancel` |

### `nutrino/sensor_out`

```json
{"compensation_temp_c": 21.44, "distance_mm": 412.00, "ec_ms_cm": 1.38, "ec_voltage_mv": 226.40,
 "ph": 6.12, "ph_voltage_mv": 1745.20, "temp_fallback": 0.00, "temperature_c": 21.44}
```

| Key | Unit | Notes |
|---|---|---|
| `ph` | pH | Temperature-compensated |
| `ph_voltage_mv` | mV | Raw probe voltage, useful for checking calibration |
| `ec_ms_cm` | mS/cm | Compensated to 25 °C |
| `ec_voltage_mv` | mV | Raw probe voltage |
| `temperature_c` | °C | DS18B20 water temperature |
| `distance_mm` | mm | Distance from the ultrasonic sensor to the water surface |
| `compensation_temp_c` | °C | Temperature actually used for pH/EC compensation |
| `temp_fallback` | 0 / 1 | 1 = the DS18B20 has failed and 25 °C was used instead |

A failed or disconnected sensor is published as `null`. It recovers automatically when the sensor responds again.

### `nutrino/cmd`

Send the command as the whole message, for example:

```bash
mosquitto_pub -h <broker-ip> -t nutrino/cmd -m calph
```

| Command | Action |
|---|---|
| `calph` | Start pH calibration (probe in **pH 7** or **pH 4** buffer) |
| `calec` | Start EC calibration (probe in **1.413** or **12.88 mS/cm** buffer) |
| `cancel` | Stop any calibration in progress |

The same commands can be typed into the USB serial console.

### `nutrino/status_out`

While calibrating (every second):

```
Calibrating PH, PH:6.98, voltage_mv: 1512.30, neutral_voltage: 1500.00, acid_voltage: 2032.44, temp_c: 21.44, stable: 12/20
```

When it finishes:

```
PH calibration saved, neutral_voltage: 1512.30, acid_voltage: 2032.44
PH calibration failed (voltage never stabilised), neutral_voltage: ..., acid_voltage: ...
```

Possible results: `saved`, `failed (voltage not recognised as a buffer)`, `failed (voltage never stabilised)`, `cancelled`.

---

## Calibration procedure

1. Rinse the probe and put it in a buffer solution, with the DS18B20 in the same solution.
2. Send `calph` (or `calec`) to `nutrino/cmd`.
3. Watch `nutrino/status_out`. Once the voltage is stable for 20 readings (about 10 s), the calibration
   point is saved to flash and a result message is sent. It gives up after 30 s.
4. Repeat with the second buffer (pH 4 after pH 7, or 12.88 after 1.413).

Calibrations are kept across reboots and firmware updates.

---

## Pico captive connect interface

This project uses [pico captive connect](https://github.com/mohas95/pico_captive_connect) for Wi-Fi setup and MQTT.

1. **First boot:** with no saved Wi-Fi, the Pico starts a setup network.
   - Connect your phone or PC to **SSID** `PicoSetup`, **password** `pico1234`.
   - Your phone should show a "sign in to network" prompt. If not, open http://192.168.4.1/.
   - Enter your Wi-Fi credentials.
2. **Connected:** the Pico reboots and joins your Wi-Fi. Find its IP in your router's client list (hostname
   `pico-XXXXXX`), then open `http://<ip>/` to set the MQTT broker's IP address and port.
3. **Re-provision:** press **Re-Provision Wi-Fi** on the configuration page to return to setup mode
   (MQTT settings are kept). If the saved Wi-Fi can't be reached at boot, the Pico falls back to setup
   mode by itself and keeps retrying the saved network in the background.

---

## Reliability

- **Wi-Fi or broker outage:** the firmware reconnects automatically, re-subscribes to `nutrino/cmd` and resumes publishing.
- **Sensor failure:** the sensor's values become `null`; the others keep reporting. If the DS18B20 fails, pH/EC
  keep working uncompensated (`temp_fallback` = 1).
- **Hangs:** an 8 s hardware watchdog reboots the Pico if the main loop ever stops. The USB console prints
  `[BOOT] Rebooted by watchdog` after such a reset.
