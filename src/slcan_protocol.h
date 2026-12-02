#pragma once

#include <stddef.h>
#include <stdint.h>

#include "can_types.h"

// SLCAN / Lawicel CAN232-CANUSB ASCII protocol helpers (stateless).
// Command execution lives in the adapter, which owns the channel state.
namespace slcan {

constexpr size_t kMaxLine = 64;     // longest accepted command line (without CR)
constexpr size_t kMaxOutLine = 32;  // "T1FFFFFFF8112233445566778899EA5F\r" + NUL

// Parse a t/T/r/R line (without the terminator) into a frame.
bool parseFrame(const char* line, size_t len, CanFrame& out);

// Format a received frame: t/T/r/R line with optional 4-digit millisecond
// timestamp (0..59999) and the CR terminator. Returns the length.
size_t formatFrame(const CanFrame& f, bool timestamp, uint32_t timestampMs, char* out);

// Parse exactly n hex digits (either case). Returns false on a non-hex digit.
bool parseHex(const char* s, size_t n, uint32_t& out);

// True if the line is a well-formed command that a SLCAN host typically sends
// first (C, S, s, O, L, V, v, N, F, Z, X). Used to switch protocol safely.
bool isOpeningCommand(const char* line, size_t len);

}  // namespace slcan
