#pragma once

// ---------------------------------------------------------------------------
// CanBusCOMAdapter - compile-time configuration
// ---------------------------------------------------------------------------

#define FW_NAME "CanBusCOMAdapter"
#define FW_VERSION_MAJOR 1
#define FW_VERSION_MINOR 0

// --- CAN transceiver pins --------------------------------------------------
// M5Stack Unit CAN (U085, CA-IS3050G) on the red Grove Port A of the CoreS3 SE.
// Grove wires: black GND, red 5V, yellow = CAN_TX (MCU -> transceiver TXD),
// white = CAN_RX (transceiver RXD -> MCU).
// Port A on CoreS3: yellow = G2, white = G1.
// If the unit is connected to Port B (G9 yellow / G8 white) or Port C
// (G17 yellow / G18 white) through a base, change the two numbers below.
#define CAN_TX_PIN 2
#define CAN_RX_PIN 1

// --- Core assignment --------------------------------------------------------
// The CAN task and the TWAI interrupt have core 1 to themselves; everything else
// (USB, adapter, display, WiFi portal) runs on core 0. It has to be this way
// round: the ESP-IDF system tasks (WiFi, lwIP, esp_timer, event loop) are pinned
// to core 0 in the precompiled framework and cannot be moved.
// Enforced for every task of the firmware, framework and libraries included, by
// a wrapper around xTaskCreatePinnedToCore (src/cpu_cores.cpp, linker flags in
// platformio.ini); the web page shows what actually runs on each core.
#define CAN_CORE 1
#define SYSTEM_CORE 0
#define CAN_TASK_NAME "can"

// --- TWAI driver ------------------------------------------------------------
#define CAN_DRIVER_TX_QUEUE_LEN 16   // frames buffered inside the TWAI driver
#define CAN_DRIVER_RX_QUEUE_LEN 256  // ~32 ms of a full 1 Mbit/s bus (headroom for WiFi activity)
#define CAN_TX_QUEUE_LEN 64          // host -> CAN frames waiting for the driver
// CAN -> host frames waiting for USB. The queue lives in PSRAM: 16384 frames
// (320 KB) hold about 2 s of a fully loaded 1 Mbit/s bus, so a PC that pauses
// reading for a moment (disk write, GUI busy) loses nothing. Without PSRAM
// the smaller internal-RAM queue is used.
#define CAN_RX_QUEUE_LEN_PSRAM 16384
#define CAN_RX_QUEUE_LEN 512

// Frame history for the sniffer page of the display and the live log of the
// web page (PSRAM, 20 bytes per frame, power of two). 131072 frames = 2.6 MB:
// about 16 s of a fully loaded 1 Mbit/s bus, 20 minutes at 100 frames/s.
#define FRAME_HISTORY_LEN 131072

// Automatically recover from bus-off (128 x 11 recessive bits, then restart).
#define CAN_AUTO_BUS_OFF_RECOVERY 1

// ESP32-S3 errata: in listen-only mode the controller may still drive dominant
// error flags. Forcing the controller to error-passive right after start (the
// same fix later ESP-IDF versions apply) prevents that.
#define CAN_LISTEN_ONLY_ERRATA_FIX 1

// --- USB CDC ------------------------------------------------------------------
// Both can be overridden from platformio.ini (the CH340 environment uses a
// larger TX buffer to ride out pauses of the PC at full bus load).
#ifndef HOST_RX_BUFFER_SIZE
#define HOST_RX_BUFFER_SIZE 4096
#endif
#ifndef HOST_TX_BUFFER_SIZE
#define HOST_TX_BUFFER_SIZE 4096
#endif
// Output blocked this long without progress = the PC is not reading (port
// closed): queued frames are discarded instead of delivered late. Long enough
// that a PC program busy for a moment under heavy traffic is not mistaken for
// a closed port.
#define HOST_STALL_DISCARD_MS 1000

// --- Seeed USB-CAN Analyzer emulation --------------------------------------
// Layout of the 20-byte bus status reply (command 0x04).
// 0 = layout read by the Seeed/Waveshare MFC tool "USB-CAN V7.x / V8.x"
//     (REC byte 3, TEC byte 4, bus-off 5, error passive 6, error warning 7)
// 1 = layout read by the Qt tool "USBCANV2.x" (same fields starting at byte 5)
#define SEEED_STATUS_LAYOUT 0

// Factory default of the web option "forward frames at power-up".
// 1 = forward immediately with the saved settings, like the original adapter
//     (needed when the configuration comes from the web page, not the PC tool).
// 0 = after power-up forward bus frames only once the PC has sent a Seeed
//     command, e.g. "Set and Start". This keeps binary frames away from SLCAN
//     programs opening the port.
#define SEEED_FORWARD_BEFORE_HOST_COMMAND 1

// Default settings used until the PC sends its own (then saved in flash).
#define SEEED_DEFAULT_SPEED_CODE 0x03    // 500 kbit/s
#define SEEED_DEFAULT_FRAME_TYPE 0x01    // standard
#define SEEED_DEFAULT_MODE 0x00          // normal

// --- SLCAN (Lawicel) ----------------------------------------------------------
#define SLCAN_DEFAULT_BITRATE_INDEX 6    // S6 = 500 kbit/s, used by 'O' without 'S'
#define SLCAN_HW_VERSION 10              // reported by 'V' as two decimal digits
#define SLCAN_SW_VERSION (FW_VERSION_MAJOR * 10 + FW_VERSION_MINOR)

// --- Display ------------------------------------------------------------------
#define UI_REFRESH_MS 250
#define UI_BRIGHTNESS_HIGH 160
#define UI_BRIGHTNESS_LOW 40

// --- WiFi configuration portal ---------------------------------------------
// Access point name: prefix + last 4 hex digits of the MAC. The password is
// random, generated at the first start and shown on the display (QR button).
#define WIFI_SSID_PREFIX "CAN-Adapter-"
#define WIFI_DEFAULT_CHANNEL 6
#define WIFI_MAX_CLIENTS 4
