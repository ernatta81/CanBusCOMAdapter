#include "seeed_protocol.h"

#include <string.h>

#include "config.h"

namespace seeed {

namespace {

constexpr uint32_t kInterByteTimeoutMs = 200;
constexpr uint32_t kSkipIdleMs = 50;
constexpr size_t kCommandLen = 20;

// 20-byte command types known from the vendor tools.
bool isFixedLengthType(uint8_t type) {
    switch (type) {
        case 0x01: case 0x02: case 0x03: case 0x04: case 0x06: case 0x07:
        case 0x12: case 0x13: case 0x32: case 0x34:
            return true;
        default:
            return false;
    }
}

uint32_t le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void putLe32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

uint8_t checksum(const uint8_t* buf, size_t len) {
    // Sum of every byte between the 0xAA 0x55 header and the checksum itself.
    uint8_t sum = 0;
    for (size_t i = 2; i + 1 < len; i++) sum = (uint8_t)(sum + buf[i]);
    return sum;
}

}  // namespace

uint32_t speedCodeToBitrate(uint8_t code) {
    switch (code) {
        case 0x01: return 1000000;
        case 0x02: return 800000;
        case 0x03: return 500000;
        case 0x04: return 400000;
        case 0x05: return 250000;
        case 0x06: return 200000;
        case 0x07: return 125000;
        case 0x08: return 100000;
        case 0x09: return 50000;
        case 0x0A: return 20000;
        case 0x0B: return 10000;
        case 0x0C: return 5000;
        default: return 0;
    }
}

void Parser::restartWith(uint8_t b) {
    pos_ = 0;
    if (b == 0xAA) buf_[pos_++] = b;
}

void Parser::expire(uint32_t quietSinceMs) {
    const int32_t timeout = kind_ == Kind::Skip ? (int32_t)kSkipIdleMs : (int32_t)kInterByteTimeoutMs;
    // Signed: a reference older than the last byte means "never quiet since".
    if (pos_ != 0 && (int32_t)(quietSinceMs - lastByteMs_) > timeout) pos_ = 0;
}

bool Parser::feed(uint8_t b, uint32_t nowMs) {
    lastByteMs_ = nowMs;

    if (pos_ == 0) {
        if (b == 0xAA) buf_[pos_++] = b;
        return false;
    }

    if (pos_ == 1) {
        if (b == 0x55) {
            kind_ = Kind::Command;
            expected_ = 0;
            buf_[pos_++] = b;
        } else if ((b & 0xC0) == 0xC0 && (b & 0x0F) <= 8) {
            kind_ = Kind::Data;
            const uint8_t dlc = b & 0x0F;
            const bool ext = (b & 0x20) != 0;
            const bool rtr = (b & 0x10) != 0;
            const size_t idLen = ext ? 4 : 2;
            // Remote frames: python-can sends no data bytes, the vendor tool may
            // pad DLC bytes. Assume no padding and correct below if needed.
            expected_ = 2 + idLen + (rtr ? 0 : dlc) + 1;
            rtrUnpadded_ = rtr && dlc > 0;
            buf_[pos_++] = b;
        } else {
            restartWith(b);
        }
        return false;
    }

    if (kind_ == Kind::Skip) return false;   // pos_ stays non-zero until the host pauses

    buf_[pos_++] = b;

    if (kind_ == Kind::Command) {
        if (pos_ == 3) {
            if (b == 0x10 || b == 0x11) {
                expected_ = 0;
            } else if (isFixedLengthType(b)) {
                expected_ = kCommandLen;
            } else {
                kind_ = Kind::Skip;
                return false;
            }
        } else if (pos_ == 4 && expected_ == 0) {
            if (b > kMaxIds) {
                restartWith(b);
                return false;
            }
            expected_ = 5 + 4u * b;
        }
        if (expected_ != 0 && pos_ >= expected_) {
            const bool ok = finishCommand();
            pos_ = 0;
            return ok;
        }
        return false;
    }

    // Variable-length data frame.
    if (rtrUnpadded_ && pos_ == expected_ && b != 0x55) {
        // Not the end marker: the remote frame carries DLC padding bytes.
        const uint8_t info = buf_[1];
        const size_t idLen = (info & 0x20) ? 4 : 2;
        expected_ = 2 + idLen + (info & 0x0F) + 1;
        rtrUnpadded_ = false;
        return false;
    }
    if (pos_ >= expected_) {
        if (b == 0x55) {
            const bool ok = finishData();
            pos_ = 0;
            return ok;
        }
        restartWith(b);
    }
    return false;
}

bool Parser::finishData() {
    const uint8_t info = buf_[1];
    CanFrame f;
    f.ext = (info & 0x20) != 0;
    f.rtr = (info & 0x10) != 0;
    f.dlc = info & 0x0F;
    size_t p = 2;
    if (f.ext) {
        f.id = le32(&buf_[p]);
        p += 4;
        if (f.id > 0x1FFFFFFF) return false;
    } else {
        f.id = (uint32_t)buf_[p] | ((uint32_t)buf_[p + 1] << 8);
        p += 2;
        if (f.id > 0x7FF) return false;
    }
    if (!f.rtr) memcpy(f.data, &buf_[p], f.dlc);
    msg_.type = MsgType::DataFrame;
    msg_.frame = f;
    return true;
}

bool Parser::finishCommand() {
    const size_t len = expected_;
    if (checksum(buf_, len) != buf_[len - 1]) return false;

    const uint8_t type = buf_[2];
    switch (type) {
        case 0x01: {
            CanFrame f;
            f.ext = buf_[3] == 0x02;
            f.rtr = buf_[4] == 0x02;
            f.id = le32(&buf_[5]);
            f.dlc = buf_[9];
            if (f.dlc > 8) return false;
            if (f.id > (f.ext ? 0x1FFFFFFFu : 0x7FFu)) return false;
            if (!f.rtr) memcpy(f.data, &buf_[10], f.dlc);
            msg_.type = MsgType::DataFrame;
            msg_.frame = f;
            return true;
        }
        case 0x02:
        case 0x12: {
            if (speedCodeToBitrate(buf_[3]) == 0) return false;
            Settings s;
            s.speedCode = buf_[3];
            s.manualTiming = false;
            s.frameType = buf_[4] == 0x02 ? 0x02 : 0x01;
            s.filterId = le32(&buf_[5]);
            s.maskId = le32(&buf_[9]);
            s.mode = buf_[13] <= 3 ? buf_[13] : 0;
            s.oneShot = buf_[14] == 0x01;
            s.fixedFormat = type == 0x02;
            msg_.type = MsgType::Settings;
            msg_.settings = s;
            return true;
        }
        case 0x03:
        case 0x13: {
            // "Manual set bps": STM32 bxCAN fields, 36 MHz peripheral clock.
            Settings s;
            s.speedCode = 0;
            s.manualTiming = true;
            s.oneShot = buf_[3] != 0x01;   // 1 = automatic retransmission enabled
            s.frameType = buf_[4] == 0x02 ? 0x02 : 0x01;
            s.filterId = le32(&buf_[5]);
            s.maskId = le32(&buf_[9]);
            s.sjw = buf_[13] & 0x03;
            s.bs1 = buf_[14] & 0x0F;
            s.bs2 = buf_[15] & 0x07;
            s.prescaler = (uint16_t)(buf_[16] | (buf_[17] << 8));
            s.mode = buf_[18] <= 3 ? buf_[18] : 0;
            s.fixedFormat = type == 0x03;
            if (s.prescaler == 0 || s.prescaler > 1024) return false;
            msg_.type = MsgType::Settings;
            msg_.settings = s;
            return true;
        }
        case 0x04:
            msg_.type = MsgType::StatusQuery;
            return true;
        case 0x06:
            msg_.type = MsgType::BaudRate;
            return true;
        case 0x10:
        case 0x11: {
            IdList& l = msg_.idList;
            l.listType = type;
            l.count = buf_[3];
            for (size_t i = 0; i < l.count; i++) l.ids[i] = le32(&buf_[4 + 4 * i]);
            msg_.type = MsgType::RxIdList;
            return true;
        }
        default:
            msg_.type = MsgType::Ignored;
            return true;
    }
}

size_t encodeFrame(const CanFrame& f, bool fixedFormat, uint8_t* out) {
    const uint8_t dlc = f.dlc > 8 ? 8 : f.dlc;
    if (fixedFormat) {
        memset(out, 0, kCommandLen);
        out[0] = 0xAA;
        out[1] = 0x55;
        out[2] = 0x01;
        out[3] = f.ext ? 0x02 : 0x01;
        out[4] = f.rtr ? 0x02 : 0x01;
        putLe32(&out[5], f.id);
        out[9] = dlc;
        if (!f.rtr) memcpy(&out[10], f.data, dlc);
        out[19] = checksum(out, kCommandLen);
        return kCommandLen;
    }

    size_t n = 0;
    out[n++] = 0xAA;
    out[n++] = (uint8_t)(0xC0 | (f.ext ? 0x20 : 0) | (f.rtr ? 0x10 : 0) | dlc);
    if (f.ext) {
        putLe32(&out[n], f.id);
        n += 4;
    } else {
        out[n++] = (uint8_t)(f.id & 0xFF);
        out[n++] = (uint8_t)((f.id >> 8) & 0x07);
    }
    // Host parsers (vendor tool, python-can) read DLC bytes even for remote
    // frames, so remote frames are padded with zeros.
    for (uint8_t i = 0; i < dlc; i++) out[n++] = f.rtr ? 0 : f.data[i];
    out[n++] = 0x55;
    return n;
}

size_t encodeStatus(uint8_t rec, uint8_t tec, bool busOff, bool errorPassive, bool errorWarning, uint8_t* out) {
    memset(out, 0, kCommandLen);
    out[0] = 0xAA;
    out[1] = 0x55;
    out[2] = 0x04;
    const size_t base = SEEED_STATUS_LAYOUT ? 5 : 3;
    out[base + 0] = rec;
    out[base + 1] = tec;
    out[base + 2] = busOff ? 1 : 0;
    out[base + 3] = errorPassive ? 1 : 0;
    out[base + 4] = errorWarning ? 1 : 0;
    out[19] = checksum(out, kCommandLen);
    return kCommandLen;
}

}  // namespace seeed
