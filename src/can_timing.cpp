#include "can_timing.h"

namespace cantiming {

namespace {

struct Entry {
    uint32_t bitrate;
    CanTiming timing;
};

// brp / tseg1 / tseg2 / sjw. Sample point 80 % unless noted.
// Values match ESP-IDF TWAI_TIMING_CONFIG_xxx where IDF has a macro,
// except 800k which IDF sets at 68 % (here 80 %).
const Entry kTable[] = {
    {1000000, {4, 15, 4, 3, false}},
    {800000, {10, 7, 2, 2, false}},
    {500000, {8, 15, 4, 3, false}},
    {400000, {10, 15, 4, 3, false}},
    {250000, {16, 15, 4, 3, false}},
    {200000, {20, 15, 4, 3, false}},
    {125000, {32, 15, 4, 3, false}},
    {100000, {40, 15, 4, 3, false}},
    {83333, {48, 15, 4, 3, false}},
    {50000, {80, 15, 4, 3, false}},
    {33333, {120, 15, 4, 3, false}},
    {20000, {200, 15, 4, 3, false}},
    {10000, {400, 15, 4, 3, false}},
    {5000, {800, 15, 4, 3, false}},
};

uint32_t absDiff(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }

}  // namespace

uint32_t bitrateOf(const CanTiming& t) {
    const uint32_t tq = 1u + t.tseg1 + t.tseg2;
    if (t.brp == 0) return 0;
    return kClockHz / (t.brp * tq);
}

bool isValid(const CanTiming& t) {
    return t.brp >= 2 && t.brp <= 16384 && (t.brp % 2) == 0 && t.tseg1 >= 1 && t.tseg1 <= 16 &&
           t.tseg2 >= 1 && t.tseg2 <= 8 && t.sjw >= 1 && t.sjw <= 4;
}

bool solve(uint32_t bitrate, uint16_t samplePointPermille, CanTiming& out, uint32_t* actualBitrate) {
    if (bitrate == 0) return false;
    bool found = false;
    uint32_t bestErr = 0;
    uint32_t bestSpErr = 0;
    uint32_t bestTq = 0;

    // Total time quanta per bit: 8..25 (1 + tseg1(1..16) + tseg2(1..8)).
    for (uint32_t tq = 25; tq >= 8; --tq) {
        // BRP closest to the ideal value for this number of quanta, rounded to even.
        const uint64_t denom = (uint64_t)bitrate * tq;
        uint32_t brp = (uint32_t)(((uint64_t)kClockHz + denom / 2) / denom);
        brp = (brp + 1) & ~1u;
        for (uint32_t cand = (brp > 2 ? brp - 2 : 2); cand <= brp + 2; cand += 2) {
            if (cand < 2 || cand > 16384) continue;
            const uint32_t rate = kClockHz / (cand * tq);
            const uint32_t err = absDiff(rate, bitrate);

            // Phase segment 2 from the requested sample point.
            uint32_t tseg2 = (tq * (1000u - samplePointPermille) + 500u) / 1000u;
            if (tseg2 < 1) tseg2 = 1;
            if (tseg2 > 8) tseg2 = 8;
            uint32_t tseg1 = tq - 1u - tseg2;
            if (tseg1 > 16) {
                tseg1 = 16;
                tseg2 = tq - 1u - tseg1;
                if (tseg2 > 8) continue;
            }
            if (tseg1 < 1) continue;
            const uint32_t sp = ((1u + tseg1) * 1000u) / tq;
            const uint32_t spErr = absDiff(sp, samplePointPermille);

            const bool better = !found || err < bestErr || (err == bestErr && spErr < bestSpErr) ||
                                (err == bestErr && spErr == bestSpErr && tq > bestTq);
            if (better) {
                found = true;
                bestErr = err;
                bestSpErr = spErr;
                bestTq = tq;
                out.brp = cand;
                out.tseg1 = (uint8_t)tseg1;
                out.tseg2 = (uint8_t)tseg2;
                out.sjw = (uint8_t)(tseg2 < 3 ? tseg2 : 3);
                out.tripleSampling = false;
            }
        }
    }
    if (!found) return false;
    const uint32_t actual = bitrateOf(out);
    if (actualBitrate) *actualBitrate = actual;
    // CAN tolerates roughly +/-1 % between nodes in practice.
    return (uint64_t)absDiff(actual, bitrate) * 100u <= bitrate;
}

bool forBitrate(uint32_t bitrate, CanTiming& out) {
    for (const Entry& e : kTable) {
        if (e.bitrate == bitrate) {
            out = e.timing;
            return true;
        }
    }
    return solve(bitrate, 800, out, nullptr);
}

CanTiming fromSja1000(uint8_t btr0, uint8_t btr1) {
    // SJA1000 at 16 MHz: tq = 2 * (BRP + 1) / 16 MHz  ->  80 MHz BRP = 10 * (BRP + 1).
    CanTiming t;
    t.brp = 10u * ((btr0 & 0x3Fu) + 1u);
    t.sjw = (uint8_t)(((btr0 >> 6) & 0x03u) + 1u);
    t.tseg1 = (uint8_t)((btr1 & 0x0Fu) + 1u);
    t.tseg2 = (uint8_t)(((btr1 >> 4) & 0x07u) + 1u);
    t.tripleSampling = (btr1 & 0x80u) != 0;
    return t;
}

}  // namespace cantiming
