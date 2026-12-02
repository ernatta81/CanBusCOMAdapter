#pragma once

#include <stddef.h>
#include <stdint.h>

#include "can_types.h"

// Serial protocol of the Seeed Studio "USB-CAN Analyzer" (114991193), the same
// device sold as Waveshare USB-CAN-A ("USB-CAN V7.x", STM32 + CH340).
//
// Host -> device
//   AA 55 <type> ... <checksum>        20-byte command (checksum = sum of bytes 2..18)
//     type 0x01  fixed-format data frame
//     type 0x02  CAN settings, then fixed 20-byte data frames
//     type 0x12  CAN settings, then variable-length data frames
//     type 0x03/0x13  same with manual bit timing
//     type 0x04  bus status query (device answers with a 20-byte 0x04 frame)
//     type 0x06  COM port baud rate (meaningless over USB, ignored)
//     type 0x07  transparent mode (not supported, ignored)
//     other types: unknown length, skipped until the host pauses
//   AA 55 10|11 <n> <id0 LE32> ... <checksum>   receive-ID list (5 + 4n bytes)
//   AA <info> <id LE16|LE32> <data> 55          variable-length data frame
//     info = 0xC0 | ext << 5 | rtr << 4 | dlc
//
// Device -> host: data frames in the format chosen by the last settings
// command, and status replies.
namespace seeed {

// The vendor tools send at most 100 IDs (V7.20) or 50 (Qt V2.x). A larger
// count is treated as garbage so that one bogus header cannot swallow ~1 KB.
constexpr size_t kMaxIds = 100;
constexpr size_t kMaxMessage = 5 + 4 * kMaxIds;

enum class MsgType : uint8_t {
    None,
    DataFrame,
    Settings,
    StatusQuery,
    BaudRate,
    RxIdList,
    Ignored,      // valid frame of a type this emulator does not act on
};

struct Settings {
    uint8_t speedCode = 0x03;      // 0x01 = 1M ... 0x0C = 5k
    bool manualTiming = false;     // timing given as STM32 bxCAN fields (36 MHz clock)
    uint8_t sjw = 0;               // index 0..3   (1..4 tq)
    uint8_t bs1 = 0;               // index 0..15  (1..16 tq)
    uint8_t bs2 = 0;               // index 0..7   (1..8 tq)
    uint16_t prescaler = 0;        // 1..1024
    uint8_t frameType = 0x01;      // 1 = standard, 2 = extended
    uint32_t filterId = 0;
    uint32_t maskId = 0;           // bit 1 = must match filterId, 0 = accept all
    uint8_t mode = 0;              // 0 normal, 1 loopback, 2 silent, 3 loopback + silent
    bool oneShot = false;          // true = no automatic retransmission
    bool fixedFormat = false;      // true = 20-byte data frames
};

struct IdList {
    uint8_t listType = 0;          // command type 0x10 or 0x11, 0 = none
    uint8_t count = 0;
    uint32_t ids[kMaxIds] = {};
};

struct Message {
    MsgType type = MsgType::None;
    CanFrame frame;
    Settings settings;
    IdList idList;
};

// Byte-at-a-time parser with resynchronisation on 0xAA and an inter-byte
// timeout, so garbage or truncated frames never block later traffic.
class Parser {
public:
    // Returns true when msg() holds a new, valid message. Call expire() first.
    bool feed(uint8_t b, uint32_t nowMs);
    // Drop a partial frame if the host went quiet for too long after its last
    // byte. quietSinceMs = last time the receive buffer was seen empty: a
    // delay on this side (bytes waiting unread) never expires a frame.
    void expire(uint32_t quietSinceMs);
    // True while a frame is being assembled.
    bool busy() const { return pos_ != 0; }
    void reset() { pos_ = 0; }
    const Message& msg() const { return msg_; }

private:
    // Skip: command type of unknown length (e.g. V8.00 offline lists), dropped
    // until the host pauses.
    enum class Kind : uint8_t { Command, Data, Skip };

    bool finishCommand();
    bool finishData();
    void restartWith(uint8_t b);

    uint8_t buf_[kMaxMessage] = {};
    size_t pos_ = 0;
    size_t expected_ = 0;
    Kind kind_ = Kind::Command;
    bool rtrUnpadded_ = false;
    uint32_t lastByteMs_ = 0;
    Message msg_;
};

// Bitrate for a speed code (0 if unknown).
uint32_t speedCodeToBitrate(uint8_t code);

// Encode a received frame for the host. out needs 20 bytes. Returns the length.
size_t encodeFrame(const CanFrame& f, bool fixedFormat, uint8_t* out);

// Encode the reply to a status query. out needs 20 bytes. Returns 20.
size_t encodeStatus(uint8_t rec, uint8_t tec, bool busOff, bool errorPassive, bool errorWarning, uint8_t* out);

}  // namespace seeed
