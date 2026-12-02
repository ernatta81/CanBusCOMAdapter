#include "adapter.h"

#include <Arduino.h>
#include <esp_mac.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "can_bus.h"
#include "can_timing.h"
#include "config.h"
#include "frame_log.h"
#include "host_port.h"
#include "seeed_protocol.h"
#include "slcan_protocol.h"

namespace adapter {

namespace {

constexpr size_t kIdTableSize = 32;
constexpr int kMaxForwardPerLoop = 64;
constexpr size_t kForwardBatchBytes = 64 * 20;   // 64 frames in the largest (fixed 20-byte) format
constexpr size_t kReadChunk = 64;            // bytes read from the PC per pass
constexpr size_t kMinTxSpaceForRead = 16;    // a 64-byte chunk holds at most 13 frames
constexpr uint32_t kTxStuckMs = 300;         // TX queue not moving this long: bus stuck
constexpr uint32_t kSwitchQuietMs = 200;     // no binary traffic for this long before SLCAN switch
constexpr uint32_t kStm32CanClockHz = 36000000;   // clock of the original adapter's bxCAN

// S0..S9 (S7 = 800k as in the Lawicel manual and the Linux kernel, S9 = 83.3k).
const uint32_t kSlcanBitrates[10] = {10000, 20000, 50000, 100000, 125000, 250000, 500000, 800000, 1000000, 83333};

// SLCAN session state, reset when the protocol changes (not persisted).
struct SlcanSession {
    uint32_t acceptanceCode = 0x00000000;
    uint32_t acceptanceMask = 0xFFFFFFFF;
    bool singleFilter = false;      // Lawicel default is dual filter mode ('W0')
    bool silent = false;            // CANable 'M1': open in listen-only mode
    bool oneShot = false;           // CANable 'A0': no automatic retransmission
    bool openListenOnly = false;
    bool pendingSave = false;
};

// Owned by the adapter task.
PersistentSettings s_cfg;
seeed::Parser s_seeed;
SlcanSession s_slcan;
char s_line[slcan::kMaxLine + 1];
size_t s_lineLen = 0;
bool s_lineOverflow = false;
bool s_lineGarbage = false;      // a non-ASCII byte arrived in the current line
bool s_binarySeen = false;
uint32_t s_lastBinaryMs = 0;     // last byte that was not printable ASCII / CR / LF
bool s_outputBlocked = false;
uint32_t s_stallSinceMs = 0;     // output blocked since (0 = not blocked)
size_t s_stallSpace = 0;
uint32_t s_txWaitSinceMs = 0;    // TX queue last seen moving while host reads were held back (0 = not held back)
uint32_t s_txProgressMark = 0;   // canbus::txProgress() at s_txWaitSinceMs
uint32_t s_rxQuietMs = 0;        // last time the host receive buffer was seen empty
bool s_seeedHostSeen = false;    // a Seeed command arrived since boot
uint32_t s_rxPeak = 0;           // highest CAN -> host queue fill since the last counter reset

// Published for the display.
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
Status s_status;                 // guarded by s_mux
IdEntry s_ids[kIdTableSize];     // guarded by s_mux
size_t s_idCount = 0;            // guarded by s_mux
volatile bool s_resetRequested = false;

// Configuration shared with the web portal.
SemaphoreHandle_t s_snapMutex = nullptr;
PersistentSettings s_snapshot;   // guarded by s_snapMutex
uint32_t s_snapRevision = 0;     // guarded by s_snapMutex, +1 at every change
QueueHandle_t s_cfgRequests = nullptr;   // PersistentSettings from the web portal

// ---------------------------------------------------------------- helpers

// Frame history (display, web page) and the per-ID table.
void logFrame(const CanFrame& f, bool tx, uint32_t timeMs) {
    framelog::add(f, tx, timeMs);
    portENTER_CRITICAL(&s_mux);
    size_t slot = kIdTableSize;
    size_t oldest = 0;
    for (size_t i = 0; i < s_idCount; i++) {
        const IdEntry& e = s_ids[i];
        if (e.frame.id == f.id && e.frame.ext == f.ext && e.tx == tx) {
            slot = i;
            break;
        }
        // Signed ages: RX timestamps and TX millis() may arrive slightly out of order.
        if ((int32_t)(timeMs - e.lastMs) > (int32_t)(timeMs - s_ids[oldest].lastMs)) oldest = i;
    }
    if (slot == kIdTableSize) {
        // New ID: take a free slot, or replace the one seen least recently.
        slot = s_idCount < kIdTableSize ? s_idCount++ : oldest;
        s_ids[slot] = IdEntry();
    }
    IdEntry& e = s_ids[slot];
    if (e.count > 0) e.periodMs = timeMs - e.lastMs;
    e.frame = f;
    e.tx = tx;
    e.lastMs = timeMs;
    e.count++;
    portEXIT_CRITICAL(&s_mux);
}

template <typename F>
void updateStatus(F fn) {
    portENTER_CRITICAL(&s_mux);
    fn(s_status);
    portEXIT_CRITICAL(&s_mux);
}

bool hostWrite(const void* data, size_t n) {
    if (hostport::writeSpace() < n) return false;
    return hostport::write((const uint8_t*)data, n) == n;
}

void replyOk() { hostWrite("\r", 1); }
void replyError() { hostWrite("\a", 1); }

CanMode seeedMode(uint8_t mode) {
    switch (mode) {
        case 1: return CanMode::Loopback;
        case 2: return CanMode::ListenOnly;
        case 3: return CanMode::LoopbackSilent;
        default: return CanMode::Normal;
    }
}

// Bitrate requested by Seeed settings (manual timing uses the 36 MHz STM32 clock).
uint32_t seeedBitrate(const seeed::Settings& s, uint16_t* samplePointPermille) {
    if (!s.manualTiming) {
        if (samplePointPermille) *samplePointPermille = 800;
        return seeed::speedCodeToBitrate(s.speedCode);
    }
    const uint32_t tq = 1u + (s.bs1 + 1u) + (s.bs2 + 1u);
    if (samplePointPermille) *samplePointPermille = (uint16_t)(((1u + s.bs1 + 1u) * 1000u) / tq);
    return kStm32CanClockHz / (tq * s.prescaler);
}

void publishConfig() {
    const PersistentSettings& c = s_cfg;
    xSemaphoreTake(s_snapMutex, portMAX_DELAY);
    if (!settings::sameCan(s_snapshot, c)) {
        s_snapshot = c;
        s_snapRevision++;
    }
    xSemaphoreGive(s_snapMutex);
    updateStatus([&](Status& st) {
        st.protocol = c.protocol;
        if (c.protocol == Protocol::Seeed) {
            st.configuredBitrate = seeedBitrate(c.seeed, nullptr);
            st.configuredMode = seeedMode(c.seeed.mode);
            st.fixedFormat = c.seeed.fixedFormat;
            st.extFilter = c.seeed.frameType == 0x02;
            st.filterActive = c.seeed.maskId != 0 || c.idList.count > 0;
            st.timestamps = false;
        } else {
            st.configuredBitrate = c.slcanCustomTiming
                                       ? cantiming::bitrateOf(cantiming::fromSja1000(c.slcanBtr0, c.slcanBtr1))
                                       : kSlcanBitrates[c.slcanBitrateIndex];
            st.configuredMode = s_slcan.openListenOnly ? CanMode::ListenOnly : CanMode::Normal;
            st.fixedFormat = false;
            st.extFilter = false;
            st.filterActive = s_slcan.acceptanceMask != 0xFFFFFFFF;
            st.timestamps = c.slcanTimestamps;
        }
    });
}

void setOpenFailed(bool failed) {
    updateStatus([&](Status& st) { st.openFailed = failed; });
}

// ---------------------------------------------------------------- Seeed mode

bool openSeeedChannel() {
    CanConfig c;
    uint16_t sp = 800;
    const uint32_t bitrate = seeedBitrate(s_cfg.seeed, &sp);
    bool ok = s_cfg.seeed.manualTiming ? cantiming::solve(bitrate, sp, c.timing, nullptr)
                                       : cantiming::forBitrate(bitrate, c.timing);
    if (ok) {
        c.mode = seeedMode(s_cfg.seeed.mode);
        c.oneShot = s_cfg.seeed.oneShot;
        // Accept everything in hardware; the Seeed filter is applied in software
        // because it compares whole identifiers, not SJA1000 register layouts.
        c.acceptanceCode = 0;
        c.acceptanceMask = 0xFFFFFFFF;
        c.singleFilter = true;
        ok = canbus::open(c);
    }
    publishConfig();
    setOpenFailed(!ok);
    return ok;
}

bool seeedAccept(const CanFrame& f) {
    const seeed::Settings& s = s_cfg.seeed;
    if (s.maskId != 0) {
        if ((f.ext ? 0x02 : 0x01) != s.frameType) return false;
        if ((f.id & s.maskId) != (s.filterId & s.maskId)) return false;
    }
    const seeed::IdList& l = s_cfg.idList;
    if (l.count > 0) {
        bool found = false;
        for (size_t i = 0; i < l.count && !found; i++) found = l.ids[i] == f.id;
        // 0x10: upload only the listed IDs, 0x11: block the listed IDs.
        return l.listType == 0x11 ? !found : found;
    }
    return true;
}

void sendSeeedStatus() {
    const CanStatus st = canbus::status();
    const bool busOff = st.state == BusState::BusOff || st.state == BusState::Recovering;
    const bool passive = st.state == BusState::ErrorPassive || st.tec >= 128 || st.rec >= 128;
    const bool warning = passive || st.state == BusState::ErrorWarning || st.tec >= 96 || st.rec >= 96;
    uint8_t out[20];
    const size_t n = seeed::encodeStatus(st.rec, st.tec, busOff, passive, warning, out);
    hostWrite(out, n);
}

void switchProtocol(Protocol p);

void handleSeeed(const seeed::Message& m) {
    s_seeedHostSeen = true;
    const bool switched = s_cfg.protocol != Protocol::Seeed;
    if (switched) {
        switchProtocol(Protocol::Seeed);
        // Behave like the original adapter at power-up: run with saved settings.
        if (m.type != seeed::MsgType::Settings) openSeeedChannel();
    }

    switch (m.type) {
        case seeed::MsgType::DataFrame:
            if (canbus::send(m.frame)) {
                logFrame(m.frame, true, millis());
                updateStatus([](Status& st) { st.framesFromHost++; });
            } else {
                updateStatus([](Status& st) { st.framesRejected++; });
            }
            break;

        case seeed::MsgType::Settings:
            s_cfg.seeed = m.settings;
            canbus::close();
            settings::save(s_cfg);
            openSeeedChannel();
            break;

        case seeed::MsgType::StatusQuery:
            sendSeeedStatus();
            break;

        case seeed::MsgType::RxIdList:
            s_cfg.idList.listType = m.idList.count > 0 ? m.idList.listType : 0;
            s_cfg.idList.count = m.idList.count;
            memcpy(s_cfg.idList.ids, m.idList.ids, (size_t)m.idList.count * sizeof(uint32_t));
            settings::save(s_cfg);
            publishConfig();
            break;

        case seeed::MsgType::BaudRate:   // COM baud rate: irrelevant over USB
        case seeed::MsgType::Ignored:
        case seeed::MsgType::None:
        default:
            break;
    }
}

// ---------------------------------------------------------------- SLCAN mode

void persistSlcan() {
    // Avoid flash writes while the controller is running.
    if (canbus::isOpen()) {
        s_slcan.pendingSave = true;
    } else {
        settings::save(s_cfg);
        s_slcan.pendingSave = false;
    }
}

bool openSlcanChannel(bool listenOnly) {
    CanConfig c;
    bool ok = true;
    if (s_cfg.slcanCustomTiming) {
        c.timing = cantiming::fromSja1000(s_cfg.slcanBtr0, s_cfg.slcanBtr1);
    } else {
        ok = cantiming::forBitrate(kSlcanBitrates[s_cfg.slcanBitrateIndex], c.timing);
    }
    if (ok) {
        c.mode = listenOnly ? CanMode::ListenOnly : CanMode::Normal;
        c.oneShot = s_slcan.oneShot;
        c.acceptanceCode = s_slcan.acceptanceCode;
        c.acceptanceMask = s_slcan.acceptanceMask;
        c.singleFilter = s_slcan.singleFilter;
        ok = canbus::open(c);
    }
    s_slcan.openListenOnly = ok && listenOnly;
    publishConfig();
    setOpenFailed(!ok);
    return ok;
}

void replyf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void replyf(const char* fmt, ...) {
    char out[16];
    va_list args;
    va_start(args, fmt);
    const int n = vsnprintf(out, sizeof(out), fmt, args);
    va_end(args);
    if (n > 0 && (size_t)n < sizeof(out)) hostWrite(out, (size_t)n);
}

uint16_t serialNumber() {
    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    return (uint16_t)((mac[4] << 8) | mac[5]);
}

bool isBinaryDigit(char c) { return c == '0' || c == '1'; }

void execSlcan(const char* line, size_t len) {
    const bool open = canbus::isOpen();
    const char cmd = line[0];

    switch (cmd) {
        case 'S':
            if (open || len != 2 || line[1] < '0' || line[1] > '9') return replyError();
            s_cfg.slcanBitrateIndex = (uint8_t)(line[1] - '0');
            s_cfg.slcanCustomTiming = false;
            persistSlcan();
            publishConfig();
            return replyOk();

        case 's': {
            uint32_t v;
            if (open || len != 5 || !slcan::parseHex(&line[1], 4, v)) return replyError();
            if (!cantiming::isValid(cantiming::fromSja1000((uint8_t)(v >> 8), (uint8_t)v))) return replyError();
            s_cfg.slcanBtr0 = (uint8_t)(v >> 8);
            s_cfg.slcanBtr1 = (uint8_t)v;
            s_cfg.slcanCustomTiming = true;
            persistSlcan();
            publishConfig();
            return replyOk();
        }

        case 'O':
        case 'L': {
            if (len != 1) return replyError();
            const bool listen = cmd == 'L' || s_slcan.silent;
            // python-can sends 'O' twice: re-opening in the same mode is not an error.
            if (open) return s_slcan.openListenOnly == listen ? replyOk() : replyError();
            return openSlcanChannel(listen) ? replyOk() : replyError();
        }

        case 'C':
            if (len != 1) return replyError();
            canbus::close();
            s_slcan.openListenOnly = false;
            if (s_slcan.pendingSave) persistSlcan();
            publishConfig();
            setOpenFailed(false);
            return replyOk();

        case 't':
        case 'T':
        case 'r':
        case 'R': {
            CanFrame f;
            if (!open || s_slcan.openListenOnly || !slcan::parseFrame(line, len, f)) return replyError();
            if (!canbus::send(f)) {
                updateStatus([](Status& st) { st.framesRejected++; });
                return replyError();
            }
            logFrame(f, true, millis());
            updateStatus([](Status& st) { st.framesFromHost++; });
            if (s_cfg.slcanAckZ) {
                hostWrite((cmd == 't' || cmd == 'r') ? "z\r" : "Z\r", 2);
            } else {
                replyOk();
            }
            return;
        }

        case 'F': {
            if (len != 1) return replyError();
            uint8_t flags = canbus::takeLawicelFlags();
            const CanStatus st = canbus::status();
            if (st.state == BusState::ErrorWarning) flags |= LawicelFlag::ErrorWarning;
            if (st.state == BusState::ErrorPassive) flags |= LawicelFlag::ErrorPassive | LawicelFlag::ErrorWarning;
            if (st.state == BusState::BusOff || st.state == BusState::Recovering) flags |= LawicelFlag::BusError;
            return replyf("F%02X\r", (unsigned)flags);
        }

        case 'V':
            if (len != 1) return replyError();
            return replyf("V%02u%02u\r", (unsigned)(SLCAN_HW_VERSION % 100), (unsigned)(SLCAN_SW_VERSION % 100));

        case 'v':
            if (len != 1) return replyError();
            return replyf("v%02u%02u\r", (unsigned)(FW_VERSION_MAJOR % 100), (unsigned)(FW_VERSION_MINOR % 100));

        case 'N':
            if (len != 1) return replyError();
            return replyf("N%04X\r", (unsigned)serialNumber());

        case 'Z':
            if (len != 2 || !isBinaryDigit(line[1])) return replyError();
            s_cfg.slcanTimestamps = line[1] == '1';
            persistSlcan();
            publishConfig();
            return replyOk();

        case 'X':
            if (len != 2 || !isBinaryDigit(line[1])) return replyError();
            s_cfg.slcanAckZ = line[1] == '1';
            persistSlcan();
            publishConfig();
            return replyOk();

        case 'M':
        case 'm': {
            if (len == 2 && isBinaryDigit(line[1])) {
                // CANable dialect: M0 = normal, M1 = silent (applies at the next open).
                s_slcan.silent = line[1] == '1';
                return replyOk();
            }
            uint32_t v;
            if (open || len != 9 || !slcan::parseHex(&line[1], 8, v)) return replyError();
            if (cmd == 'M') {
                s_slcan.acceptanceCode = v;
            } else {
                s_slcan.acceptanceMask = v;
            }
            publishConfig();
            return replyOk();
        }

        case 'W':
            if (len == 2 && isBinaryDigit(line[1])) {
                if (open) return replyError();
                s_slcan.singleFilter = line[1] == '1';
                return replyOk();
            }
            return len == 5 ? replyOk() : replyError();   // register write (CANHacker): ignored

        case 'A':
            if (len == 2 && isBinaryDigit(line[1])) {
                if (open) return replyError();
                s_slcan.oneShot = line[1] == '0';   // CANable: A0 = auto-retransmit off
                return replyOk();
            }
            // CAN232 'A' (poll all): frames are always forwarded automatically.
            return len == 1 ? replyOk() : replyError();

        case 'P':   // poll one frame: frames are forwarded automatically
        case 'U':   // UART baud rate: irrelevant over USB
        case 'Q':   // auto-startup
        case 'G':   // read register (CANHacker)
        case 'E':   // error register (CANHacker / CANable)
            return replyOk();

        default:
            return replyError();
    }
}

// ---------------------------------------------------------------- protocol

void switchProtocol(Protocol p) {
    canbus::close();
    s_cfg.protocol = p;
    s_slcan = SlcanSession();
    settings::save(s_cfg);
    publishConfig();
    setOpenFailed(false);
}

void handleLine(const char* line, size_t len, uint32_t now) {
    if (s_cfg.protocol != Protocol::Slcan) {
        // Only switch on an unambiguous SLCAN start-up command, and never right
        // after binary traffic (bytes left over from a broken Seeed frame).
        if (!slcan::isOpeningCommand(line, len)) return;
        if (s_binarySeen && now - s_lastBinaryMs < kSwitchQuietMs) return;
        switchProtocol(Protocol::Slcan);
    }
    execSlcan(line, len);
}

void clearLine() {
    s_lineLen = 0;
    s_lineOverflow = false;
    s_lineGarbage = false;
}

void markBinary(uint32_t now) {
    s_binarySeen = true;
    s_lastBinaryMs = now;
}

void processByte(uint8_t b, uint32_t now) {
    s_seeed.expire(s_rxQuietMs);
    if (s_seeed.busy() || b == 0xAA) {
        if (!s_seeed.busy()) clearLine();
        markBinary(now);
        if (s_seeed.feed(b, now)) handleSeeed(s_seeed.msg());
        return;
    }

    if (b == '\r' || b == '\n') {
        if (s_lineOverflow) {
            if (s_cfg.protocol == Protocol::Slcan) replyError();
        } else if (!s_lineGarbage && s_lineLen > 0) {
            s_line[s_lineLen] = '\0';
            handleLine(s_line, s_lineLen, now);
        }
        // Empty lines (python-can and CAN232 hosts send them to flush) are ignored.
        clearLine();
        return;
    }

    if (b >= 0x20 && b < 0x7F) {
        if (s_lineLen < slcan::kMaxLine) {
            s_line[s_lineLen++] = (char)b;
        } else {
            s_lineOverflow = true;
        }
        return;
    }

    // Any other byte (NUL, binary data) spoils the line up to the next CR/LF.
    // SLCAN hosts never send such bytes.
    s_lineGarbage = true;
    markBinary(now);
}

// ---------------------------------------------------------------- forwarding

// The PC stopped reading (typically the port was closed): drop what is queued
// so that the next program opening the port gets live traffic, not history.
// Forwarding carries on afterwards: a PC that was only busy for a while (a GUI
// lagging under heavy traffic) must not lose the stream until it sends a
// command again.
void discardBacklog() {
    hostport::discardPending();
    uint32_t dropped = 0;
    CanRxFrame r;
    while (canbus::peekRx(r, 0)) {
        canbus::popRx();
        logFrame(r.frame, false, r.timestampMs);
        dropped++;
    }
    s_stallSinceMs = 0;
    updateStatus([&](Status& st) {
        st.framesDiscarded += dropped;
        st.hostNotReading = true;
    });
}

// Frames are encoded into one batch and handed to USB with a single write:
// per-frame writes cost a lock and an endpoint check each, and start USB
// transfers that carry a single small frame.
void forwardFrames(uint32_t now) {
    static uint8_t batch[kForwardBatchBytes];   // adapter task only
    size_t used = 0;
    const size_t space = hostport::writeSpace();
    const size_t limit = space < sizeof(batch) ? space : sizeof(batch);
    uint32_t sent = 0;
    uint32_t filtered = 0;
    uint32_t noHost = 0;
    bool blocked = false;
    bool queueEmpty = false;

    const uint32_t queued = (uint32_t)canbus::rxQueued();
    if (queued > s_rxPeak) {
        s_rxPeak = queued;
        updateStatus([&](Status& st) { st.rxQueuePeak = queued; });
    }

    // No PC on the USB port (e.g. a USB charger): nothing to wait for, keep the
    // frames flowing to the display only.
    const bool hostPresent = hostport::connected();

    CanRxFrame r;
    uint8_t out[32];
    for (int i = 0; i < kMaxForwardPerLoop; i++) {
        if (!canbus::peekRx(r, 0)) {
            queueEmpty = true;
            break;
        }
        size_t n;
        if (!hostPresent) {
            canbus::popRx();
            logFrame(r.frame, false, r.timestampMs);
            noHost++;
            continue;
        }
        if (s_cfg.protocol == Protocol::Seeed) {
            if (!s_cfg.seeedForwardAtBoot && !s_seeedHostSeen) {
                canbus::popRx();
                logFrame(r.frame, false, r.timestampMs);
                noHost++;
                continue;
            }
            if (!seeedAccept(r.frame)) {
                canbus::popRx();
                logFrame(r.frame, false, r.timestampMs);
                filtered++;
                continue;
            }
            n = seeed::encodeFrame(r.frame, s_cfg.seeed.fixedFormat, out);
        } else {
            n = slcan::formatFrame(r.frame, s_cfg.slcanTimestamps, r.timestampMs, (char*)out);
        }
        if (used + n > limit) {
            // Batch full (more next pass) or the USB buffer is full.
            blocked = used + n > space;
            break;
        }
        memcpy(&batch[used], out, n);
        used += n;
        canbus::popRx();   // safe: the single writer never gets less space than measured
        sent++;
        logFrame(r.frame, false, r.timestampMs);
    }

    if (used > 0) hostport::write(batch, used);

    if (blocked && sent == 0) {
        // Keep the frame queued while the PC catches up; if the output makes no
        // progress at all for a while, the PC is not reading.
        s_outputBlocked = true;
        if (s_stallSinceMs == 0 || space > s_stallSpace) {
            s_stallSinceMs = now == 0 ? 1 : now;
            s_stallSpace = space;
        } else if (now - s_stallSinceMs >= HOST_STALL_DISCARD_MS) {
            discardBacklog();
        }
    } else if (sent > 0 || queueEmpty) {
        s_stallSinceMs = 0;
        // Partial batch because USB is nearly full: wait a tick before retrying.
        if (blocked) s_outputBlocked = true;
    }

    if (sent || filtered || noHost) {
        updateStatus([&](Status& st) {
            st.framesToHost += sent;
            st.framesFiltered += filtered;
            st.framesNoHost += noHost;
            if (sent) {
                st.lastDrainMs = now == 0 ? 1 : now;
                st.hostNotReading = false;
            }
        });
    }
}

// Hold back host data while the CAN transmit queue is nearly full, so that
// frames wait in the USB buffer (and the PC is held off by USB NAKs) instead
// of being dropped. A PC streaming frames faster than the bus can carry them
// (a file download with ISO-TP STmin = 0, for example) must never lose any.
// Reading resumes anyway when:
//  - the queue has not moved for kTxStuckMs (no ACK, bus-off), so commands
//    from the PC are still served; frames that do not fit are then rejected;
//  - the port has no flow control and its buffer is about to overflow: whole
//    frames are rejected here instead of bytes being lost mid-frame.
bool mayReadHost(uint32_t now) {
    if (!canbus::isOpen() || canbus::txSpace() >= kMinTxSpaceForRead) {
        s_txWaitSinceMs = 0;
        return true;
    }
    const uint32_t progress = canbus::txProgress();
    if (s_txWaitSinceMs == 0 || progress != s_txProgressMark) {
        s_txWaitSinceMs = now == 0 ? 1 : now;
        s_txProgressMark = progress;
    } else if (now - s_txWaitSinceMs >= kTxStuckMs) {
        return true;
    }
    if (hostport::flowControlled()) return false;
    return hostport::available() + 2 * kReadChunk >= hostport::rxCapacity();
}

void handleReset() {
    s_resetRequested = false;
    s_rxPeak = 0;
    portENTER_CRITICAL(&s_mux);
    s_status.hostRxBytes = 0;
    s_status.framesFromHost = 0;
    s_status.framesRejected = 0;
    s_status.framesToHost = 0;
    s_status.framesFiltered = 0;
    s_status.framesDiscarded = 0;
    s_status.framesNoHost = 0;
    s_status.rxQueuePeak = 0;
    s_idCount = 0;
    portEXIT_CRITICAL(&s_mux);
    framelog::clear();
}

// Seeed settings that need the controller restarted (the filter, the ID list
// and the output format are applied in software).
bool seeedChannelChanged(const seeed::Settings& a, const seeed::Settings& b) {
    return a.speedCode != b.speedCode || a.manualTiming != b.manualTiming || a.sjw != b.sjw || a.bs1 != b.bs1 ||
           a.bs2 != b.bs2 || a.prescaler != b.prescaler || a.mode != b.mode || a.oneShot != b.oneShot;
}

// New settings from the web portal, applied like settings from the PC. The
// channel is restarted only when something it depends on changed, so saving
// display or filter settings never interrupts the bus or an SLCAN session.
void applyRequestedConfig(const PersistentSettings& next) {
    const PersistentSettings prev = s_cfg;
    s_cfg = next;
    setOpenFailed(false);

    if (next.protocol != prev.protocol) {
        canbus::close();
        s_slcan = SlcanSession();
        settings::save(s_cfg);
        if (s_cfg.protocol == Protocol::Seeed) {
            openSeeedChannel();   // SLCAN stays closed until the PC sends 'O' or 'L'
        } else {
            publishConfig();
        }
        return;
    }

    if (s_cfg.protocol == Protocol::Seeed) {
        if (seeedChannelChanged(prev.seeed, next.seeed) || !canbus::isOpen()) {
            canbus::close();
            settings::save(s_cfg);
            openSeeedChannel();
        } else {
            settings::save(s_cfg);
            publishConfig();
        }
        return;
    }

    // SLCAN: the host owns the channel; new values apply at its next 'O'.
    persistSlcan();
    publishConfig();
}

void adapterTask(void*) {
    uint8_t buf[kReadChunk];
    for (;;) {
        uint32_t now = millis();
        if (hostport::available() == 0) s_rxQuietMs = now;
        const size_t n = mayReadHost(now) ? hostport::read(buf, sizeof(buf)) : 0;
        if (n > 0) {
            updateStatus([&](Status& st) {
                st.lastHostMs = now == 0 ? 1 : now;
                st.hostRxBytes += n;
            });
            for (size_t i = 0; i < n; i++) processByte(buf[i], now);
        }

        now = millis();
        s_outputBlocked = false;
        forwardFrames(now);
        if (s_resetRequested) handleReset();
        {
            static PersistentSettings request;   // adapter task only (keeps it off the stack)
            if (xQueueReceive(s_cfgRequests, &request, 0) == pdTRUE) applyRequestedConfig(request);
        }

        if (n == 0) {
            if (s_outputBlocked) {
                vTaskDelay(1);
            } else {
                // Sleep until a CAN frame arrives, at most one tick (USB polling).
                CanRxFrame tmp;
                canbus::peekRx(tmp, 1);
            }
        }
    }
}

}  // namespace

void begin() {
    framelog::begin();
    s_snapMutex = xSemaphoreCreateMutex();
    s_cfgRequests = xQueueCreate(1, sizeof(PersistentSettings));
    settings::load(s_cfg);
    publishConfig();
    if (s_cfg.protocol == Protocol::Seeed) openSeeedChannel();
    // SYSTEM_CORE with USB, display and WiFi (CAN_CORE belongs to the CAN task).
    // Priority above loop() and the portal so USB is always served first. The
    // task blocks whenever it has nothing to do: the idle task of SYSTEM_CORE is
    // watched by the task watchdog.
    xTaskCreatePinnedToCore(adapterTask, "adapter", 8192, nullptr, 5, nullptr, SYSTEM_CORE);
}

Status status() {
    portENTER_CRITICAL(&s_mux);
    const Status st = s_status;
    portEXIT_CRITICAL(&s_mux);
    return st;
}

size_t idTable(IdEntry* out, size_t max) {
    portENTER_CRITICAL(&s_mux);
    const size_t n = s_idCount < max ? s_idCount : max;
    for (size_t i = 0; i < n; i++) out[i] = s_ids[i];
    portEXIT_CRITICAL(&s_mux);
    return n;
}

PersistentSettings config(uint32_t* revision) {
    xSemaphoreTake(s_snapMutex, portMAX_DELAY);
    PersistentSettings c = s_snapshot;
    if (revision) *revision = s_snapRevision;
    xSemaphoreGive(s_snapMutex);
    return c;
}

void requestConfig(const PersistentSettings& s) { xQueueOverwrite(s_cfgRequests, &s); }

void resetCounters() {
    s_resetRequested = true;
    canbus::resetCounters();
}

}  // namespace adapter
