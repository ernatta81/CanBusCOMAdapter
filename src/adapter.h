#pragma once

#include <stddef.h>
#include <stdint.h>

#include "can_types.h"
#include "settings.h"

// Bridge between the USB COM port and the CAN bus.
//
// The protocol is detected automatically from what the PC sends:
//   - binary frames starting with 0xAA -> Seeed USB-CAN Analyzer protocol
//   - ASCII commands ending with CR    -> SLCAN (Lawicel)
// The last protocol used is remembered across power cycles. In Seeed mode the
// CAN channel opens at power-up with the saved settings, like the original
// adapter; in SLCAN mode it stays closed until the host sends 'O' or 'L'.
namespace adapter {

// Last frame seen for one identifier and direction.
struct IdEntry {
    CanFrame frame;
    bool tx = false;
    uint32_t count = 0;
    uint32_t lastMs = 0;
    uint32_t periodMs = 0;  // time between the last two frames (0 = seen once)
};

struct Status {
    Protocol protocol = Protocol::Seeed;
    bool openFailed = false;        // last open attempt was rejected (bad timing, driver error)
    uint32_t configuredBitrate = 0; // bitrate requested by the host
    CanMode configuredMode = CanMode::Normal;
    bool fixedFormat = false;       // Seeed: 20-byte data frames
    bool extFilter = false;         // Seeed: filter configured for extended IDs
    bool filterActive = false;      // Seeed: mask or ID list active
    bool timestamps = false;        // SLCAN: Z1
    uint32_t lastHostMs = 0;        // millis() of the last byte from the PC (0 = never)
    uint32_t lastDrainMs = 0;       // millis() of the last frame delivered to the PC (0 = never)
    bool hostNotReading = false;    // output stalled: the PC stopped reading (port closed?)
    uint32_t hostRxBytes = 0;
    uint32_t framesFromHost = 0;    // frames the PC asked to transmit (accepted)
    uint32_t framesRejected = 0;    // frames the PC sent that could not be queued
    uint32_t framesToHost = 0;      // frames forwarded to the PC
    uint32_t framesFiltered = 0;    // frames dropped by the Seeed filter / ID list
    uint32_t framesDiscarded = 0;   // frames dropped because the PC stopped reading (lost)
    uint32_t framesNoHost = 0;      // frames not sent: no PC on USB, or forwarding not started yet
    uint32_t rxQueuePeak = 0;       // highest CAN -> PC queue fill (frames) since the last reset
};

void begin();

Status status();

// Every frame is also recorded in framelog (frame_log.h), including frames
// received from the bus that were not forwarded (no PC connected, filtered).

// Copy up to max entries of the per-ID table (unordered). Returns the count.
size_t idTable(IdEntry* out, size_t max);

// Current CAN settings (thread-safe snapshot). revision changes whenever the
// settings change (PC command, web portal), so a stale web form can be detected.
PersistentSettings config(uint32_t* revision = nullptr);

// Apply and save new CAN settings (thread-safe, asynchronous): handled by the
// adapter task like a settings command from the PC.
void requestConfig(const PersistentSettings& s);

void resetCounters();

}  // namespace adapter
