#pragma once

#include <stddef.h>
#include <stdint.h>

#include "can_types.h"

// History of every frame seen by the adapter (received from the bus or sent by
// the PC), kept in a large ring buffer in PSRAM for the sniffer page of the
// display and the live log of the web page.
//
// Each frame gets a sequence number (0, 1, 2, ... since boot). The ring keeps
// the most recent capacity() frames; older ones are overwritten.
//
// One writer (the adapter task: add(), clear()), any number of readers in
// other tasks without locks: read() drops entries the writer overwrote while
// they were being copied.
namespace framelog {

struct Entry {
    uint32_t timeMs;   // millis() when the frame was received or queued
    uint32_t idFlags;  // bits 0-28 identifier, 29 extended, 30 remote, 31 sent by the PC
    uint8_t dlc;
    uint8_t data[8];

    uint32_t id() const { return idFlags & 0x1FFFFFFFu; }
    bool ext() const { return (idFlags >> 29) & 1u; }
    bool rtr() const { return (idFlags >> 30) & 1u; }
    bool tx() const { return (idFlags >> 31) & 1u; }
};

// Allocate the ring (PSRAM if available). Call once before the adapter task starts.
void begin();

// Writer only (adapter task).
void add(const CanFrame& f, bool tx, uint32_t timeMs);
void clear();   // forget everything recorded so far (Reset button)

// Sequence number the next frame will get.
uint32_t head();
// Oldest sequence number still stored (== head() when empty).
uint32_t first();
size_t capacity();

// Copy up to max frames starting at sequence number from (moved forward to
// first() if older). Returns the number copied; *start receives the sequence
// number of out[0].
size_t read(uint32_t from, size_t max, Entry* out, uint32_t* start);

}  // namespace framelog
