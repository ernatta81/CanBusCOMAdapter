#include "frame_log.h"

#include <esp_heap_caps.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"

static_assert((FRAME_HISTORY_LEN & (FRAME_HISTORY_LEN - 1)) == 0, "FRAME_HISTORY_LEN must be a power of two");

namespace framelog {

namespace {

Entry* s_ring = nullptr;
uint32_t s_mask = 0;    // capacity - 1
uint32_t s_head = 0;    // next sequence number; stored by the writer with release semantics
uint32_t s_start = 0;   // head at the last clear()

uint32_t loadHead() { return __atomic_load_n(&s_head, __ATOMIC_ACQUIRE); }

uint32_t oldestFor(uint32_t head) {
    uint32_t count = head - __atomic_load_n(&s_start, __ATOMIC_ACQUIRE);
    if (count > s_mask + 1) count = s_mask + 1;
    return head - count;
}

}  // namespace

void begin() {
    if (s_ring) return;
    // Largest ring that fits; the history is a convenience, never worth failing for.
    const size_t sizes[] = {FRAME_HISTORY_LEN, 16384, 2048};
    for (size_t len : sizes) {
        s_ring = (Entry*)heap_caps_malloc(len * sizeof(Entry), MALLOC_CAP_SPIRAM);
        if (s_ring) {
            s_mask = (uint32_t)len - 1;
            return;
        }
    }
    s_ring = (Entry*)malloc(256 * sizeof(Entry));   // no PSRAM: a short history in internal RAM
    if (s_ring) s_mask = 255;
}

void add(const CanFrame& f, bool tx, uint32_t timeMs) {
    if (!s_ring) return;
    const uint32_t h = s_head;
    Entry& e = s_ring[h & s_mask];
    e.timeMs = timeMs;
    e.idFlags = (f.id & 0x1FFFFFFFu) | (f.ext ? 1u << 29 : 0u) | (f.rtr ? 1u << 30 : 0u) | (tx ? 1u << 31 : 0u);
    e.dlc = f.dlc > 8 ? 8 : f.dlc;
    memcpy(e.data, f.data, sizeof(e.data));
    // Publish only after the entry is complete.
    __atomic_store_n(&s_head, h + 1, __ATOMIC_RELEASE);
}

void clear() { __atomic_store_n(&s_start, s_head, __ATOMIC_RELEASE); }

uint32_t head() { return loadHead(); }

uint32_t first() { return oldestFor(loadHead()); }

size_t capacity() { return s_ring ? (size_t)s_mask + 1 : 0; }

size_t read(uint32_t from, size_t max, Entry* out, uint32_t* start) {
    const uint32_t h = loadHead();
    const uint32_t oldest = oldestFor(h);
    // Signed distances: sequence numbers wrap after 2^32 frames.
    if ((int32_t)(from - oldest) < 0) from = oldest;
    if ((int32_t)(from - h) > 0) from = h;
    size_t n = h - from;
    if (n > max) n = max;
    if (!s_ring) n = 0;
    for (size_t i = 0; i < n; i++) out[i] = s_ring[(from + (uint32_t)i) & s_mask];

    // The writer fills the slot of sequence h2 - capacity while it writes
    // sequence h2: anything older than h2 - capacity + 1 may be torn.
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    const uint32_t safe = loadHead() - s_mask;
    size_t skip = 0;
    if ((int32_t)(safe - from) > 0) {
        skip = safe - from;
        if (skip > n) skip = n;
        memmove(out, out + skip, (n - skip) * sizeof(Entry));
        n -= skip;
    }
    if (start) *start = from + (uint32_t)skip;
    return n;
}

}  // namespace framelog
