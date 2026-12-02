// CanBusCOMAdapter
// M5Stack CoreS3 SE + M5Stack Unit CAN (isolated, CA-IS3050G) as a USB-to-CAN
// adapter. The CoreS3 SE shows up as a USB COM port and emulates the Seeed
// Studio USB-CAN Analyzer; SLCAN (Lawicel) hosts are detected automatically.

#include <M5Unified.h>
#include <esp_log.h>
#include <esp_sleep.h>
#include <rom/ets_sys.h>
#include <stdarg.h>

#include "adapter.h"
#include "can_bus.h"
#include "config.h"
#include "host_port.h"
#include "ui.h"
#include "wifi_portal.h"

namespace {

void nullPutc(char) {}

int nullVprintf(const char*, va_list) { return 0; }

// Nothing but protocol bytes may reach the COM port: with the USB-Serial/JTAG
// the ESP-IDF console and ROM prints share it.
void silenceLogs() {
    esp_log_level_set("*", ESP_LOG_NONE);
    esp_log_set_vprintf(nullVprintf);
    ets_install_putc1(nullPutc);
    ets_install_putc2(nullPutc);
}

}  // namespace

void setup() {
    silenceLogs();
    // USB first, so the COM port is usable while the rest starts. Bytes the PC
    // sends meanwhile wait in the receive buffer.
    hostport::begin();
    // No ROM boot banner on the COM port after software/watchdog resets.
    esp_deep_sleep_disable_rom_logging();

    auto cfg = M5.config();
    cfg.serial_baudrate = 0;          // Serial is ours
    cfg.output_power = true;          // 5 V on the Grove port for the CAN unit
    cfg.external_rtc = false;         // keep Port A (G1/G2) free for the CAN unit
    cfg.external_imu = false;
    cfg.external_display_value = 0;
    cfg.external_speaker_value = 0;
    cfg.internal_imu = false;         // not fitted on the CoreS3 SE
    cfg.internal_mic = false;
    cfg.internal_spk = false;
    M5.begin(cfg);
    M5.Log.setLogLevel(m5::log_target_serial, ESP_LOG_NONE);
    silenceLogs();

    ui::begin();
    canbus::begin(CAN_TX_PIN, CAN_RX_PIN);
    adapter::begin();
    wifiportal::begin();   // after adapter::begin(): the portal reads its settings
}

void loop() {
    ui::update();
    delay(10);
}
