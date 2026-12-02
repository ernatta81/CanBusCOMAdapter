#pragma once

#include <stdint.h>

// Classic CAN 2.0A/2.0B frame, independent of the TWAI driver types so that
// the protocol code does not depend on ESP-IDF headers.
struct CanFrame {
    uint32_t id = 0;      // 11-bit or 29-bit identifier
    uint8_t dlc = 0;      // 0..8
    bool ext = false;     // 29-bit identifier
    bool rtr = false;     // remote frame (no data)
    uint8_t data[8] = {};
};

struct CanRxFrame {
    CanFrame frame;
    uint32_t timestampMs = 0;   // milliseconds since boot at reception
};

// Controller operating mode.
enum class CanMode : uint8_t {
    Normal,          // participate in the bus (ACK, error frames)
    ListenOnly,      // receive only, never drive the bus
    Loopback,        // transmit without requiring ACK and receive own frames
    LoopbackSilent,  // frames from the host are echoed back internally, bus untouched
};

// Bit timing in ESP32-S3 TWAI terms (80 MHz APB clock).
struct CanTiming {
    uint32_t brp = 8;       // even, 2..16384
    uint8_t tseg1 = 15;     // 1..16
    uint8_t tseg2 = 4;      // 1..8
    uint8_t sjw = 3;        // 1..4
    bool tripleSampling = false;
};

struct CanConfig {
    CanTiming timing;
    CanMode mode = CanMode::Normal;
    bool oneShot = false;           // disable automatic retransmission
    // Hardware acceptance filter (SJA1000 semantics, mask bit 1 = don't care).
    uint32_t acceptanceCode = 0;
    uint32_t acceptanceMask = 0xFFFFFFFF;
    bool singleFilter = true;
};

enum class BusState : uint8_t {
    Closed,
    ErrorActive,
    ErrorWarning,
    ErrorPassive,
    BusOff,
    Recovering,
};

// Lawicel 'F' status flag bits (latched until read).
namespace LawicelFlag {
constexpr uint8_t RxFifoFull = 0x01;
constexpr uint8_t TxFifoFull = 0x02;
constexpr uint8_t ErrorWarning = 0x04;
constexpr uint8_t DataOverrun = 0x08;
constexpr uint8_t ErrorPassive = 0x20;
constexpr uint8_t ArbitrationLost = 0x40;
constexpr uint8_t BusError = 0x80;
}  // namespace LawicelFlag

struct CanStatus {
    bool open = false;
    CanMode mode = CanMode::Normal;
    uint32_t bitrate = 0;
    BusState state = BusState::Closed;
    uint8_t tec = 0;
    uint8_t rec = 0;
    uint32_t rxFrames = 0;       // frames received from the bus
    uint32_t txFrames = 0;       // frames handed to the controller
    uint32_t txFailed = 0;       // driver: transmissions that failed
    uint32_t txDropped = 0;      // frames the controller refused (bus-off, recovering)
    uint32_t rxDropped = 0;      // frames lost because the host did not read fast enough
    uint32_t rxMissed = 0;       // driver: frames lost in the driver RX queue
    uint32_t rxOverrun = 0;      // driver: hardware RX FIFO overruns
    uint32_t arbLost = 0;
    uint32_t busErrors = 0;
    uint32_t busOffCount = 0;
};
