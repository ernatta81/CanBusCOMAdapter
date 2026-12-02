#pragma once

#include <stdint.h>

#include "config.h"
#include "seeed_protocol.h"

enum class Protocol : uint8_t { Seeed = 0, Slcan = 1 };

// CAN settings kept across power cycles (like the original adapter, which
// saves its configuration automatically). Owned by the adapter task.
struct PersistentSettings {
    Protocol protocol = Protocol::Seeed;

    // Seeed USB-CAN Analyzer emulation.
    seeed::Settings seeed;
    seeed::IdList idList;
    bool seeedForwardAtBoot = SEEED_FORWARD_BEFORE_HOST_COMMAND;   // forward before any PC command

    // SLCAN.
    uint8_t slcanBitrateIndex = 6;   // S0..S9
    bool slcanCustomTiming = false;  // 'sxxyy' given
    uint8_t slcanBtr0 = 0;
    uint8_t slcanBtr1 = 0;
    bool slcanTimestamps = false;    // 'Z1'
    bool slcanAckZ = false;          // 'X1': z/Z instead of CR after t/T/r/R
};

enum class FrameView : uint8_t { Off = 0, Log = 1, Table = 2 };
enum class FrameDir : uint8_t { Both = 0, RxOnly = 1, TxOnly = 2 };

// What the display shows.
struct UiSettings {
    uint8_t brightness = UI_BRIGHTNESS_HIGH;
    bool flipped = false;             // rotated by 180 degrees
    bool showBus = true;              // bus state + TEC/REC line
    bool showCounters = true;         // RX/TX counters line
    bool showErrors = true;           // error counters line
    bool showHost = true;             // PC link + format line
    FrameView frameView = FrameView::Log;
    FrameDir frameDir = FrameDir::Both;
    uint16_t backlightOffMin = 0;     // 0 = never switch the backlight off
};

// WiFi access point of the configuration portal.
struct WifiSettings {
    char ssid[33] = {};               // empty = WIFI_SSID_PREFIX + MAC
    char password[65] = {};           // empty = generate at the first start
    uint8_t channel = WIFI_DEFAULT_CHANNEL;
    bool startOnBoot = false;
};

namespace settings {

void defaults(PersistentSettings& s);

// True if both hold the same CAN settings (every field the PC or the web can set).
bool sameCan(const PersistentSettings& a, const PersistentSettings& b);

// Load from flash (defaults if nothing valid is stored).
void load(PersistentSettings& s);
void load(UiSettings& s);
void load(WifiSettings& s);

// Write to flash only if different from what is stored. Flash writes stall
// the TWAI interrupt (frames may be lost), so prefer calling this while the
// CAN channel is closed. NVS is thread-safe; each overload may be called from
// its owner task.
void save(const PersistentSettings& s);
void save(const UiSettings& s);
void save(const WifiSettings& s);

}  // namespace settings
