#include "settings.h"

#include <Preferences.h>
#include <string.h>

#include "config.h"

namespace settings {

namespace {

constexpr const char* kNamespace = "usbcan";
constexpr const char* kKeyMain = "cfg";
constexpr const char* kKeyIds = "ids";
constexpr const char* kKeyUi = "ui";
constexpr const char* kKeyWifi = "wifi";
// v2 added forwardAtBoot in a byte that v1 left reserved (zero).
constexpr uint8_t kVersion = 2;
constexpr uint8_t kUiVersion = 1;
constexpr uint8_t kWifiVersion = 1;

// Fixed-layout record (no pointers, no padding surprises across builds of
// this firmware). The receive-ID list is stored separately because it is large.
struct Record {
    uint8_t version;
    uint8_t protocol;
    uint8_t speedCode;
    uint8_t manualTiming;
    uint8_t sjw;
    uint8_t bs1;
    uint8_t bs2;
    uint8_t frameType;
    uint16_t prescaler;
    uint8_t mode;
    uint8_t oneShot;
    uint32_t filterId;
    uint32_t maskId;
    uint8_t fixedFormat;
    uint8_t idListType;
    uint8_t idCount;
    uint8_t slcanBitrateIndex;
    uint8_t slcanCustomTiming;
    uint8_t slcanBtr0;
    uint8_t slcanBtr1;
    uint8_t slcanTimestamps;
    uint8_t slcanAckZ;
    uint8_t forwardAtBoot;
    uint8_t reserved[6];
};

struct UiRecord {
    uint8_t version;
    uint8_t brightness;
    uint8_t flags;           // UiFlag bits
    uint8_t frameView;
    uint8_t frameDir;
    uint8_t reserved;
    uint16_t backlightOffMin;
};

namespace UiFlag {
constexpr uint8_t Flipped = 0x01;
constexpr uint8_t ShowBus = 0x02;
constexpr uint8_t ShowCounters = 0x04;
constexpr uint8_t ShowErrors = 0x08;
constexpr uint8_t ShowHost = 0x10;
}  // namespace UiFlag

struct WifiRecord {
    uint8_t version;
    uint8_t channel;
    uint8_t startOnBoot;
    uint8_t reserved;
    char ssid[33];
    char password[65];
};

// Read a fixed-size blob; false if missing or of another size.
template <typename T>
bool readBlob(Preferences& prefs, const char* key, T& out) {
    return prefs.getBytesLength(key) == sizeof(T) && prefs.getBytes(key, &out, sizeof(T)) == sizeof(T);
}

// Write a fixed-size blob unless the stored copy is identical (saves flash wear).
template <typename T>
void writeBlob(Preferences& prefs, const char* key, const T& value) {
    T stored;
    if (readBlob(prefs, key, stored) && memcmp(&stored, &value, sizeof(T)) == 0) return;
    prefs.putBytes(key, &value, sizeof(T));
}

Record toRecord(const PersistentSettings& s) {
    Record r;
    memset(&r, 0, sizeof(r));
    r.version = kVersion;
    r.protocol = (uint8_t)s.protocol;
    r.speedCode = s.seeed.speedCode;
    r.manualTiming = s.seeed.manualTiming;
    r.sjw = s.seeed.sjw;
    r.bs1 = s.seeed.bs1;
    r.bs2 = s.seeed.bs2;
    r.frameType = s.seeed.frameType;
    r.prescaler = s.seeed.prescaler;
    r.mode = s.seeed.mode;
    r.oneShot = s.seeed.oneShot;
    r.filterId = s.seeed.filterId;
    r.maskId = s.seeed.maskId;
    r.fixedFormat = s.seeed.fixedFormat;
    r.idListType = s.idList.listType;
    r.idCount = s.idList.count;
    r.slcanBitrateIndex = s.slcanBitrateIndex;
    r.slcanCustomTiming = s.slcanCustomTiming;
    r.slcanBtr0 = s.slcanBtr0;
    r.slcanBtr1 = s.slcanBtr1;
    r.slcanTimestamps = s.slcanTimestamps;
    r.slcanAckZ = s.slcanAckZ;
    r.forwardAtBoot = s.seeedForwardAtBoot;
    return r;
}

// Copy a string field, always NUL-terminated.
template <size_t N>
void copyString(char (&dst)[N], const char* src) {
    strncpy(dst, src, N - 1);
    dst[N - 1] = '\0';
}

}  // namespace

bool sameCan(const PersistentSettings& a, const PersistentSettings& b) {
    const seeed::Settings& x = a.seeed;
    const seeed::Settings& y = b.seeed;
    if (a.protocol != b.protocol || x.speedCode != y.speedCode || x.manualTiming != y.manualTiming ||
        x.sjw != y.sjw || x.bs1 != y.bs1 || x.bs2 != y.bs2 || x.prescaler != y.prescaler ||
        x.frameType != y.frameType || x.filterId != y.filterId || x.maskId != y.maskId || x.mode != y.mode ||
        x.oneShot != y.oneShot || x.fixedFormat != y.fixedFormat || a.seeedForwardAtBoot != b.seeedForwardAtBoot ||
        a.slcanBitrateIndex != b.slcanBitrateIndex || a.slcanCustomTiming != b.slcanCustomTiming ||
        a.slcanBtr0 != b.slcanBtr0 || a.slcanBtr1 != b.slcanBtr1 || a.slcanTimestamps != b.slcanTimestamps ||
        a.slcanAckZ != b.slcanAckZ || a.idList.listType != b.idList.listType || a.idList.count != b.idList.count) {
        return false;
    }
    return memcmp(a.idList.ids, b.idList.ids, a.idList.count * sizeof(uint32_t)) == 0;
}

void defaults(PersistentSettings& s) {
    s = PersistentSettings();
    s.seeed.speedCode = SEEED_DEFAULT_SPEED_CODE;
    s.seeed.frameType = SEEED_DEFAULT_FRAME_TYPE;
    s.seeed.mode = SEEED_DEFAULT_MODE;
    s.seeedForwardAtBoot = SEEED_FORWARD_BEFORE_HOST_COMMAND;
    s.slcanBitrateIndex = SLCAN_DEFAULT_BITRATE_INDEX;
}

void load(PersistentSettings& s) {
    defaults(s);
    Preferences prefs;
    if (!prefs.begin(kNamespace, true)) return;   // namespace not created yet

    Record r;
    if (readBlob(prefs, kKeyMain, r) && (r.version == 1 || r.version == kVersion)) {
        s.protocol = r.protocol == (uint8_t)Protocol::Slcan ? Protocol::Slcan : Protocol::Seeed;
        if (seeed::speedCodeToBitrate(r.speedCode) != 0) s.seeed.speedCode = r.speedCode;
        s.seeed.manualTiming = r.manualTiming && r.prescaler != 0;
        s.seeed.sjw = r.sjw & 0x03;
        s.seeed.bs1 = r.bs1 & 0x0F;
        s.seeed.bs2 = r.bs2 & 0x07;
        s.seeed.prescaler = r.prescaler;
        s.seeed.frameType = r.frameType == 0x02 ? 0x02 : 0x01;
        s.seeed.mode = r.mode <= 3 ? r.mode : 0;
        s.seeed.oneShot = r.oneShot != 0;
        s.seeed.filterId = r.filterId;
        s.seeed.maskId = r.maskId;
        s.seeed.fixedFormat = r.fixedFormat != 0;
        s.slcanBitrateIndex = r.slcanBitrateIndex <= 9 ? r.slcanBitrateIndex : SLCAN_DEFAULT_BITRATE_INDEX;
        s.slcanCustomTiming = r.slcanCustomTiming != 0;
        s.slcanBtr0 = r.slcanBtr0;
        s.slcanBtr1 = r.slcanBtr1;
        s.slcanTimestamps = r.slcanTimestamps != 0;
        s.slcanAckZ = r.slcanAckZ != 0;
        if (r.version >= 2) s.seeedForwardAtBoot = r.forwardAtBoot != 0;

        const size_t idBytes = (size_t)r.idCount * sizeof(uint32_t);
        if ((r.idListType == 0x10 || r.idListType == 0x11) && r.idCount > 0 &&
            prefs.getBytesLength(kKeyIds) == idBytes && prefs.getBytes(kKeyIds, s.idList.ids, idBytes) == idBytes) {
            s.idList.listType = r.idListType;
            s.idList.count = r.idCount;
        }
    }
    prefs.end();
}

void save(const PersistentSettings& s) {
    const Record r = toRecord(s);
    const size_t idBytes = (size_t)s.idList.count * sizeof(uint32_t);

    Preferences prefs;
    if (!prefs.begin(kNamespace, false)) return;

    writeBlob(prefs, kKeyMain, r);

    if (idBytes == 0) {
        if (prefs.isKey(kKeyIds)) prefs.remove(kKeyIds);
    } else {
        static uint32_t storedIds[seeed::kMaxIds];
        const bool idsSame = prefs.getBytesLength(kKeyIds) == idBytes &&
                             prefs.getBytes(kKeyIds, storedIds, idBytes) == idBytes &&
                             memcmp(storedIds, s.idList.ids, idBytes) == 0;
        if (!idsSame) prefs.putBytes(kKeyIds, s.idList.ids, idBytes);
    }
    prefs.end();
}

void load(UiSettings& s) {
    s = UiSettings();
    Preferences prefs;
    if (!prefs.begin(kNamespace, true)) return;
    UiRecord r;
    if (readBlob(prefs, kKeyUi, r) && r.version == kUiVersion) {
        s.brightness = r.brightness < 10 ? 10 : r.brightness;
        s.flipped = (r.flags & UiFlag::Flipped) != 0;
        s.showBus = (r.flags & UiFlag::ShowBus) != 0;
        s.showCounters = (r.flags & UiFlag::ShowCounters) != 0;
        s.showErrors = (r.flags & UiFlag::ShowErrors) != 0;
        s.showHost = (r.flags & UiFlag::ShowHost) != 0;
        s.frameView = r.frameView <= 2 ? (FrameView)r.frameView : FrameView::Log;
        s.frameDir = r.frameDir <= 2 ? (FrameDir)r.frameDir : FrameDir::Both;
        s.backlightOffMin = r.backlightOffMin;
    }
    prefs.end();
}

void save(const UiSettings& s) {
    UiRecord r;
    memset(&r, 0, sizeof(r));
    r.version = kUiVersion;
    r.brightness = s.brightness;
    r.flags = (s.flipped ? UiFlag::Flipped : 0) | (s.showBus ? UiFlag::ShowBus : 0) |
              (s.showCounters ? UiFlag::ShowCounters : 0) | (s.showErrors ? UiFlag::ShowErrors : 0) |
              (s.showHost ? UiFlag::ShowHost : 0);
    r.frameView = (uint8_t)s.frameView;
    r.frameDir = (uint8_t)s.frameDir;
    r.backlightOffMin = s.backlightOffMin;
    Preferences prefs;
    if (!prefs.begin(kNamespace, false)) return;
    writeBlob(prefs, kKeyUi, r);
    prefs.end();
}

void load(WifiSettings& s) {
    s = WifiSettings();
    Preferences prefs;
    if (!prefs.begin(kNamespace, true)) return;
    WifiRecord r;
    if (readBlob(prefs, kKeyWifi, r) && r.version == kWifiVersion) {
        r.ssid[sizeof(r.ssid) - 1] = '\0';
        r.password[sizeof(r.password) - 1] = '\0';
        copyString(s.ssid, r.ssid);
        copyString(s.password, r.password);
        s.channel = (r.channel >= 1 && r.channel <= 13) ? r.channel : WIFI_DEFAULT_CHANNEL;
        s.startOnBoot = r.startOnBoot != 0;
    }
    prefs.end();
}

void save(const WifiSettings& s) {
    WifiRecord r;
    memset(&r, 0, sizeof(r));
    r.version = kWifiVersion;
    r.channel = s.channel;
    r.startOnBoot = s.startOnBoot;
    copyString(r.ssid, s.ssid);
    copyString(r.password, s.password);
    Preferences prefs;
    if (!prefs.begin(kNamespace, false)) return;
    writeBlob(prefs, kKeyWifi, r);
    prefs.end();
}

}  // namespace settings
