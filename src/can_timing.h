#pragma once

#include <stdint.h>

#include "can_types.h"

namespace cantiming {

constexpr uint32_t kClockHz = 80000000;   // TWAI clock = APB on ESP32-S3

// Bit timing for a bitrate. Common bitrates use a fixed table; any other
// bitrate is solved with a sample point close to 80 %. Returns false if no
// timing within 1 % of the requested bitrate exists.
bool forBitrate(uint32_t bitrate, CanTiming& out);

// Best timing for a bitrate and a sample point in per mille (e.g. 875).
// actualBitrate receives the bitrate really obtained. Returns false if the
// error is larger than 1 %.
bool solve(uint32_t bitrate, uint16_t samplePointPermille, CanTiming& out, uint32_t* actualBitrate);

// SJA1000 BTR0/BTR1 values for a 16 MHz oscillator (Lawicel 'sxxyy'),
// converted exactly to the 80 MHz TWAI clock.
CanTiming fromSja1000(uint8_t btr0, uint8_t btr1);

// Bitrate produced by a timing.
uint32_t bitrateOf(const CanTiming& t);

// Basic range check (BRP even and in range, segments in range).
bool isValid(const CanTiming& t);

}  // namespace cantiming
