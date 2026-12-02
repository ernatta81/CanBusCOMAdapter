#include "slcan_protocol.h"

namespace slcan {

namespace {

const char kHex[] = "0123456789ABCDEF";

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

}  // namespace

bool parseHex(const char* s, size_t n, uint32_t& out) {
    uint32_t v = 0;
    for (size_t i = 0; i < n; i++) {
        const int d = hexValue(s[i]);
        if (d < 0) return false;
        v = (v << 4) | (uint32_t)d;
    }
    out = v;
    return true;
}

bool parseFrame(const char* line, size_t len, CanFrame& out) {
    if (len < 1) return false;
    const char cmd = line[0];
    const bool ext = cmd == 'T' || cmd == 'R';
    const bool rtr = cmd == 'r' || cmd == 'R';
    if (cmd != 't' && cmd != 'T' && cmd != 'r' && cmd != 'R') return false;

    const size_t idLen = ext ? 8 : 3;
    if (len < 1 + idLen + 1) return false;
    uint32_t id;
    if (!parseHex(&line[1], idLen, id)) return false;
    if (id > (ext ? 0x1FFFFFFFu : 0x7FFu)) return false;

    const char dlcChar = line[1 + idLen];
    if (dlcChar < '0' || dlcChar > '8') return false;
    const uint8_t dlc = (uint8_t)(dlcChar - '0');

    const size_t dataPos = 1 + idLen + 1;
    const size_t dataLen = rtr ? 0 : 2u * dlc;
    if (len != dataPos + dataLen) return false;   // data bytes must match the DLC

    CanFrame f;
    f.id = id;
    f.ext = ext;
    f.rtr = rtr;
    f.dlc = dlc;
    for (uint8_t i = 0; !rtr && i < dlc; i++) {
        uint32_t b;
        if (!parseHex(&line[dataPos + 2u * i], 2, b)) return false;
        f.data[i] = (uint8_t)b;
    }
    out = f;
    return true;
}

size_t formatFrame(const CanFrame& f, bool timestamp, uint32_t timestampMs, char* out) {
    size_t n = 0;
    const uint8_t dlc = f.dlc > 8 ? 8 : f.dlc;
    if (f.ext) {
        out[n++] = f.rtr ? 'R' : 'T';
        for (int shift = 28; shift >= 0; shift -= 4) out[n++] = kHex[(f.id >> shift) & 0xF];
    } else {
        out[n++] = f.rtr ? 'r' : 't';
        for (int shift = 8; shift >= 0; shift -= 4) out[n++] = kHex[(f.id >> shift) & 0xF];
    }
    out[n++] = (char)('0' + dlc);
    for (uint8_t i = 0; !f.rtr && i < dlc; i++) {
        out[n++] = kHex[f.data[i] >> 4];
        out[n++] = kHex[f.data[i] & 0xF];
    }
    if (timestamp) {
        const uint32_t ts = timestampMs % 60000u;
        for (int shift = 12; shift >= 0; shift -= 4) out[n++] = kHex[(ts >> shift) & 0xF];
    }
    out[n++] = '\r';
    out[n] = '\0';
    return n;
}

bool isOpeningCommand(const char* line, size_t len) {
    if (len == 0) return false;
    switch (line[0]) {
        case 'C':
        case 'O':
        case 'L':
        case 'V':
        case 'v':
        case 'N':
        case 'F':
            return len == 1;
        case 'S':
            return len == 2 && line[1] >= '0' && line[1] <= '9';
        case 's': {
            uint32_t v;
            return len == 5 && parseHex(&line[1], 4, v);
        }
        case 'Z':
        case 'X':
            return len == 2 && (line[1] == '0' || line[1] == '1');
        default:
            return false;
    }
}

}  // namespace slcan
