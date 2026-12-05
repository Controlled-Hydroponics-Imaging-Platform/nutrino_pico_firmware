// Nutrino controller firmware — nutrient tank monitoring for CHIP.
//
// Sensors (see assets/nutrino_circuit_diagram_v1_1.pdf):
//   pH probe       DFRobot Gravity pH v2   GP27 (ADC1)
//   EC probe       DFRobot Gravity EC      GP28 (ADC2)
//   Water temp     DS18B20                 GP1  (4.7 kOhm pull-up on the board)
//   Water level    DFRobot A02YYUW         UART1: GP4 (TX) / GP5 (RX)
//
// pH and EC are temperature-compensated with the DS18B20 reading
// (falls back to 25 C if the DS18B20 fails).
//
// Libraries (git submodules in lib/):
//   pico_captive_connect v0.2.0, pico_common_sensors_lib v0.2.0
//
// MQTT:
//   nutrino/sensor_out  JSON sensor data every second (failed sensors are null)
//   nutrino/status_out  calibration progress and results
//   nutrino/cmd         commands: calph, calec, cancel   (also accepted on the USB console)

#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>

#include "pico/stdlib.h"
#include "hardware/uart.h"
#include "hardware/watchdog.h"

#include "pico_captive_connect.h"
#include "pico_common_sensors.h"

// ---- MQTT topics ----------------------------------------------------------------
#define MQTT_SENSOROUT_PUB_TOPIC "nutrino/sensor_out"
#define MQTT_STATUS_PUB_TOPIC "nutrino/status_out"
#define MQTT_CMD_SUB_TOPIC "nutrino/cmd"

// ---- Pins -----------------------------------------------------------------------
constexpr uint8_t PH_PIN = 27;
constexpr uint8_t EC_PIN = 28;
constexpr uint8_t ONEWIRE_PIN = 1;
constexpr uint UART_TX_PIN = 4;
constexpr uint UART_RX_PIN = 5;
#define ULTRASONIC_UART uart1

// ---- Timing ---------------------------------------------------------------------
constexpr uint32_t PUBLISH_PERIOD_MS = 1000;
constexpr uint32_t PUBLISH_RETRY_MS = 5000;      // after a failed publish
constexpr uint32_t STATUS_PERIOD_MS = 1000;      // calibration progress messages
constexpr uint32_t WATCHDOG_MS = 8000;           // ~8.3 s is the RP2040 maximum, ~16.7 s on RP2350

// ---- Temperature compensation -------------------------------------------------------
constexpr float FALLBACK_TEMP_C = 25.0f;
constexpr uint32_t TEMP_MAX_AGE_MS = 5000;

// ---- Calibration ---------------------------------------------------------------------
// Voltage must change by less than this between readings to count as stable.
constexpr float CAL_STABLE_THRESH_MV = 100.0f;

// ---------------------------------------------------------------------------------
// Sensors and converters (global so the mapping functions can use them)
// ---------------------------------------------------------------------------------
DS18B20_onewire water_temp(ONEWIRE_PIN);
DFR_PH_Analog ph_converter;
DFR_EC_Analog ec_converter;
DFR_CalibrationManager ph_cal(ph_converter, CAL_STABLE_THRESH_MV);
DFR_CalibrationManager ec_cal(ec_converter, CAL_STABLE_THRESH_MV);

static bool water_temp_valid() { return water_temp.ok() && !water_temp.isStale(TEMP_MAX_AGE_MS); }

// Temperature used for compensation. Never NAN, so a failed DS18B20 doesn't
// also wipe out the pH and EC readings.
static float water_c() { return water_temp_valid() ? water_temp.temp_c() : FALLBACK_TEMP_C; }

// ---------------------------------------------------------------------------------
// Commands (from MQTT or the USB console)
// ---------------------------------------------------------------------------------
static void handle_command(const char *cmd, const char *source) {
    printf("[CMD] %s from %s\n", cmd, source);
    if (strcmp(cmd, "calph") == 0) {
        ph_cal.start();
    } else if (strcmp(cmd, "calec") == 0) {
        ec_cal.start();
    } else if (strcmp(cmd, "cancel") == 0) {
        ph_cal.cancel();
        ec_cal.cancel();
    } else {
        printf("[CMD] unknown command '%s' (use calph, calec or cancel)\n", cmd);
    }
}

// Copy an MQTT payload into a NUL-terminated string without surrounding whitespace.
static void payload_to_command(const char *payload, size_t len, char *out, size_t out_size) {
    while (len > 0 && isspace((unsigned char)*payload)) { payload++; len--; }
    while (len > 0 && isspace((unsigned char)payload[len - 1])) len--;
    if (len > out_size - 1) len = out_size - 1;
    memcpy(out, payload, len);
    out[len] = '\0';
}

// Runs inside net_task(), in main-loop context.
static void on_mqtt_cmd_message(const char *topic, const char *payload, size_t len) {
    printf("[MQTT RX] topic=%s payload=%.*s\n", topic, (int)len, payload);
    char cmd[32];
    payload_to_command(payload, len, cmd, sizeof(cmd));
    handle_command(cmd, "MQTT");
}

// ---------------------------------------------------------------------------------
// Calibration status messages
// ---------------------------------------------------------------------------------
static void publish_status(const char *msg) {
    printf("[STATUS] %s\n", msg);
    if (mqtt_is_connected() && !publish_mqtt(MQTT_STATUS_PUB_TOPIC, msg, strlen(msg))) {
        printf("[APP] Publish status failed\n");
    }
}

static const char *result_text(DFR_CalibrationManager::Result r) {
    switch (r) {
        case DFR_CalibrationManager::Result::Success:   return "saved";
        case DFR_CalibrationManager::Result::Rejected:  return "failed (voltage not recognised as a buffer)";
        case DFR_CalibrationManager::Result::Timeout:   return "failed (voltage never stabilised)";
        case DFR_CalibrationManager::Result::Cancelled: return "cancelled";
        default:                                        return "finished";
    }
}

int main() {
    stdio_init_all();
    sleep_ms(3000);                             // time to open the USB console (watchdog not running yet)

    printf(watchdog_caused_reboot() ? "[BOOT] Rebooted by watchdog\n"
                                    : "[BOOT] Normal boot or manual reset\n");
    printf("[BOOT] pico_common_sensors v%s, pico_captive_connect v%s\n",
           PICO_COMMON_SENSORS_VERSION_STRING, PICO_CAPTIVE_CONNECT_VERSION_STRING);

    // Ultrasonic UART
    uart_init(ULTRASONIC_UART, 9600);
    gpio_set_function(UART_TX_PIN, GPIO_FUNC_UART);
    gpio_set_function(UART_RX_PIN, GPIO_FUNC_UART);

    // Load stored pH / EC calibrations
    ph_converter.begin();
    ec_converter.begin();

    // Sensors
    AnalogSensor ph_sensor(PH_PIN, [](float v) -> SensorData {
        const float mv = v * 1000.0f;
        return {{"ph", ph_converter.readPH(mv, water_c())}, {"ph_voltage_mv", mv}};
    });
    AnalogSensor ec_sensor(EC_PIN, [](float v) -> SensorData {
        const float mv = v * 1000.0f;
        return {{"ec_ms_cm", ec_converter.readEC(mv, water_c())}, {"ec_voltage_mv", mv}};
    });
    DFR_A02YYUW_Ultrasonic ultrasonic(ULTRASONIC_UART);

    // Temperature first, so pH/EC always use the newest value.
    Sensor *sensors[] = {&water_temp, &ph_sensor, &ec_sensor, &ultrasonic};
    for (Sensor *s : sensors) s->init();

    // Networking: returns immediately; Wi-Fi + MQTT connect in net_task().
    net_init();
    subscribe_mqtt(MQTT_CMD_SUB_TOPIC, on_mqtt_cmd_message);   // re-subscribed automatically after reconnects

    watchdog_enable(WATCHDOG_MS, true);

    SerialCommandReader console;
    SensorData all;
    absolute_time_t next_pub = get_absolute_time();
    absolute_time_t next_status = get_absolute_time();
    bool ph_was_calibrating = false;
    bool ec_was_calibrating = false;

    while (true) {
        watchdog_update();
        net_task();                             // Wi-Fi/MQTT reconnection, delivers MQTT commands

        if (const char *cmd = console.poll()) handle_command(cmd, "console");

        for (Sensor *s : sensors) {
            if (!s->read()) continue;
            mergeData(all, s->getData());
            // Feed calibration with every new probe reading (does nothing unless calibrating).
            if (s == &ph_sensor) ph_cal.task(ph_sensor.voltage() * 1000.0f, water_c());
            if (s == &ec_sensor) ec_cal.task(ec_sensor.voltage() * 1000.0f, water_c());
        }

        // Calibration finished? Report the result once.
        char msg[192];
        if (ph_was_calibrating && !ph_cal.isCalibrating()) {
            snprintf(msg, sizeof(msg), "PH calibration %s, neutral_voltage: %.2f, acid_voltage: %.2f",
                     result_text(ph_cal.lastResult()), ph_converter.neutralVoltage(), ph_converter.acidVoltage());
            publish_status(msg);
        }
        if (ec_was_calibrating && !ec_cal.isCalibrating()) {
            snprintf(msg, sizeof(msg), "EC calibration %s, k_low: %.4f, k_high: %.4f",
                     result_text(ec_cal.lastResult()), ec_converter.kLow(), ec_converter.kHigh());
            publish_status(msg);
        }
        ph_was_calibrating = ph_cal.isCalibrating();
        ec_was_calibrating = ec_cal.isCalibrating();

        // Once a second: console output + calibration progress.
        if (time_reached(next_status)) {
            next_status = make_timeout_time_ms(STATUS_PERIOD_MS);

            all["compensation_temp_c"] = water_c();
            all["temp_fallback"] = water_temp_valid() ? 0.0f : 1.0f;
            printf("%s\n", make_json_payload(all).c_str());

            if (ph_cal.isCalibrating()) {
                snprintf(msg, sizeof(msg),
                         "Calibrating PH, PH:%.2f, voltage_mv: %.2f, neutral_voltage: %.2f, acid_voltage: %.2f, "
                         "temp_c: %.2f, stable: %u/20",
                         ph_converter.phValue(), ph_sensor.voltage() * 1000.0f,
                         ph_converter.neutralVoltage(), ph_converter.acidVoltage(), water_c(), ph_cal.stableCount());
                publish_status(msg);
            }
            if (ec_cal.isCalibrating()) {
                snprintf(msg, sizeof(msg),
                         "Calibrating EC, EC:%.2f, voltage_mv: %.2f, k_low: %.4f, k_high: %.4f, "
                         "temp_c: %.2f, stable: %u/20",
                         ec_converter.ecValue(), ec_sensor.voltage() * 1000.0f,
                         ec_converter.kLow(), ec_converter.kHigh(), water_c(), ec_cal.stableCount());
                publish_status(msg);
            }
        }

        // Sensor data to MQTT.
        if (!all.empty() && mqtt_is_connected() && time_reached(next_pub)) {
            const std::string payload = make_json_payload(all);
            if (publish_mqtt(MQTT_SENSOROUT_PUB_TOPIC, payload.c_str(), payload.size())) {
                next_pub = make_timeout_time_ms(PUBLISH_PERIOD_MS);
            } else {
                printf("[APP] Publish failed, backing off\n");
                next_pub = make_timeout_time_ms(PUBLISH_RETRY_MS);
            }
        }

        sleep_ms(1);
    }
}
