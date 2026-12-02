#include "wifi_portal.h"

#include <Arduino.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <esp_heap_caps.h>
#include <esp_mac.h>
#include <esp_random.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "adapter.h"
#include "can_bus.h"
#include "config.h"
#include "cpu_cores.h"
#include "frame_log.h"
#include "settings.h"
#include "ui.h"
#include "web_page.h"

namespace wifiportal {

namespace {

const IPAddress kApIp(192, 168, 4, 1);
const IPAddress kNetmask(255, 255, 255, 0);
constexpr uint32_t kClientPollMs = 1000;
constexpr uint32_t kApplyDelayMs = 1000;   // let the HTTP reply reach the browser first
constexpr uint16_t kDnsPort = 53;

WebServer s_server(80);
WiFiUDP s_dnsUdp;

portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
WifiSettings s_settings;          // guarded by s_mux
volatile bool s_wanted = false;
volatile bool s_active = false;
volatile uint8_t s_clients = 0;

// Owned by the portal task.
bool s_restartPending = false;
bool s_rebootPending = false;
uint32_t s_pendingSinceMs = 0;
uint32_t s_lastClientPollMs = 0;

WifiSettings currentSettings() {
    portENTER_CRITICAL(&s_mux);
    const WifiSettings s = s_settings;
    portEXIT_CRITICAL(&s_mux);
    return s;
}

void storeSettings(const WifiSettings& s) {
    portENTER_CRITICAL(&s_mux);
    s_settings = s;
    portEXIT_CRITICAL(&s_mux);
    settings::save(s);
}

void defaultSsid(char* out, size_t size) {
    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(out, size, "%s%02X%02X", WIFI_SSID_PREFIX, mac[4], mac[5]);
}

// 10 characters without look-alikes (l/1, o/0). Called with the radio on, so
// esp_random() is a true random source.
void generatePassword(char* out, size_t size) {
    static const char kChars[] = "abcdefghjkmnpqrstuvwxyz23456789";
    const size_t len = size - 1 < 10 ? size - 1 : 10;
    for (size_t i = 0; i < len; i++) out[i] = kChars[esp_random() % (sizeof(kChars) - 1)];
    out[len] = '\0';
}

// ---------------------------------------------------------------- JSON helpers

void jsonKey(String& j, const char* key) {
    if (j.length() > 1) j += ',';
    j += '"';
    j += key;
    j += "\":";
}

void jsonNum(String& j, const char* key, uint32_t v) {
    jsonKey(j, key);
    j += v;
}

void jsonBool(String& j, const char* key, bool v) {
    jsonKey(j, key);
    j += v ? "true" : "false";
}

void jsonStr(String& j, const char* key, const char* v) {
    jsonKey(j, key);
    j += '"';
    for (const char* p = v; *p; p++) {
        const char c = *p;
        if (c == '"' || c == '\\') {
            j += '\\';
            j += c;
        } else if ((uint8_t)c < 0x20) {
            char esc[8];
            snprintf(esc, sizeof(esc), "\\u%04x", (unsigned)(uint8_t)c);
            j += esc;
        } else {
            j += c;
        }
    }
    j += '"';
}

void jsonHex(String& j, const char* key, uint32_t v) {
    char buf[12];
    snprintf(buf, sizeof(buf), "%X", (unsigned)v);
    jsonStr(j, key, buf);
}

void sendJson(int code, const String& body) {
    s_server.sendHeader("Cache-Control", "no-store");
    s_server.send(code, "application/json", body);
}

void sendError(const char* message) {
    String j = "{";
    jsonBool(j, "ok", false);
    jsonStr(j, "error", message);
    j += '}';
    sendJson(400, j);
}

// ---------------------------------------------------------------- form parsing

bool argNumber(const char* name, uint32_t minV, uint32_t maxV, uint32_t& out) {
    if (!s_server.hasArg(name)) return true;   // field absent: keep the current value
    const String v = s_server.arg(name);
    char* end = nullptr;
    const unsigned long n = strtoul(v.c_str(), &end, 10);
    if (v.length() == 0 || *end != '\0' || n < minV || n > maxV) return false;
    out = (uint32_t)n;
    return true;
}

// maxV is enforced only for a value the user changed: the PC tool may have
// stored one outside the web limits, and resubmitting it unchanged must work.
bool argHex(const char* name, uint32_t maxV, uint32_t& out) {
    if (!s_server.hasArg(name)) return true;
    String v = s_server.arg(name);
    v.trim();
    if (v.startsWith("0x") || v.startsWith("0X")) v = v.substring(2);
    if (v.length() == 0) v = "0";
    char* end = nullptr;
    const unsigned long n = strtoul(v.c_str(), &end, 16);
    if (*end != '\0' || v.length() > 8) return false;
    if (n > maxV && (uint32_t)n != out) return false;
    out = (uint32_t)n;
    return true;
}

void argBool(const char* name, bool& out) {
    if (s_server.hasArg(name)) out = s_server.arg(name) == "1";
}

// "123, 7DF 18FF50E5" -> up to seeed::kMaxIds identifiers.
bool parseIdList(const String& text, seeed::IdList& out) {
    out.count = 0;
    const char* p = text.c_str();
    while (*p) {
        while (*p == ' ' || *p == ',' || *p == ';' || *p == '\n' || *p == '\r' || *p == '\t') p++;
        if (!*p) break;
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
        char* end = nullptr;
        const unsigned long id = strtoul(p, &end, 16);
        // Up to 32 bits: lists set by the PC tool are not range-checked either.
        if (end == p || id > 0xFFFFFFFFul || out.count >= seeed::kMaxIds) return false;
        if (*end && *end != ' ' && *end != ',' && *end != ';' && *end != '\n' && *end != '\r' && *end != '\t') return false;
        out.ids[out.count++] = (uint32_t)id;
        p = end;
    }
    return true;
}

// ---------------------------------------------------------------- handlers

void handleRoot() {
    s_server.sendHeader("Cache-Control", "no-store");
    s_server.send_P(200, "text/html; charset=utf-8", kIndexHtml);
}

void handleGetConfig() {
    uint32_t revision = 0;
    const PersistentSettings c = adapter::config(&revision);
    const UiSettings u = ui::settings();
    const WifiSettings w = currentSettings();

    String ids;
    for (size_t i = 0; i < c.idList.count; i++) {
        char buf[12];
        snprintf(buf, sizeof(buf), i ? ",%X" : "%X", (unsigned)c.idList.ids[i]);
        ids += buf;
    }

    String j;
    j.reserve(1024 + ids.length());
    j = "{";
    jsonNum(j, "rev", revision);
    jsonStr(j, "protocol", c.protocol == Protocol::Slcan ? "slcan" : "seeed");
    jsonNum(j, "speed", c.seeed.manualTiming ? 0 : c.seeed.speedCode);
    jsonNum(j, "mode", c.seeed.mode);
    jsonBool(j, "retransmit", !c.seeed.oneShot);
    jsonNum(j, "frameType", c.seeed.frameType);
    jsonHex(j, "filterId", c.seeed.filterId);
    jsonHex(j, "maskId", c.seeed.maskId);
    jsonBool(j, "fixed", c.seeed.fixedFormat);
    jsonBool(j, "forwardAtBoot", c.seeedForwardAtBoot);
    jsonNum(j, "idMode", c.idList.count ? c.idList.listType : 0);
    jsonStr(j, "ids", ids.c_str());
    jsonNum(j, "slcanBitrate", c.slcanCustomTiming ? 255 : c.slcanBitrateIndex);
    jsonBool(j, "slcanTs", c.slcanTimestamps);
    jsonBool(j, "slcanAckZ", c.slcanAckZ);
    jsonNum(j, "brightness", u.brightness);
    jsonBool(j, "flipped", u.flipped);
    jsonBool(j, "showBus", u.showBus);
    jsonBool(j, "showCounters", u.showCounters);
    jsonBool(j, "showErrors", u.showErrors);
    jsonBool(j, "showHost", u.showHost);
    jsonNum(j, "frameView", (uint32_t)u.frameView);
    jsonNum(j, "frameDir", (uint32_t)u.frameDir);
    jsonNum(j, "backlightOff", u.backlightOffMin);
    jsonStr(j, "ssid", w.ssid);
    jsonStr(j, "password", w.password);
    jsonNum(j, "channel", w.channel);
    jsonBool(j, "wifiBoot", w.startOnBoot);
    jsonStr(j, "firmware", FW_NAME);
    j += '}';
    sendJson(200, j);
}

// CAN part of the form. Returns nullptr on success or an error message.
const char* parseCanFields(PersistentSettings& c) {
    uint32_t v;
    if (s_server.hasArg("protocol")) {
        const String p = s_server.arg("protocol");
        if (p != "seeed" && p != "slcan") return "Protocollo non valido";
        c.protocol = p == "slcan" ? Protocol::Slcan : Protocol::Seeed;
    }
    v = c.seeed.manualTiming ? 0 : c.seeed.speedCode;
    if (!argNumber("speed", 0, 12, v)) return "Velocita' CAN non valida";
    if (v == 0) {
        if (!c.seeed.manualTiming) return "Velocita' CAN non valida";   // manual timing only comes from the PC tool
    } else {
        c.seeed.manualTiming = false;
        c.seeed.speedCode = (uint8_t)v;
    }
    v = c.seeed.mode;
    if (!argNumber("mode", 0, 3, v)) return "Modalita' non valida";
    c.seeed.mode = (uint8_t)v;
    bool retransmit = !c.seeed.oneShot;
    argBool("retransmit", retransmit);
    c.seeed.oneShot = !retransmit;
    v = c.seeed.frameType;
    if (!argNumber("frameType", 1, 2, v)) return "Tipo di frame non valido";
    c.seeed.frameType = (uint8_t)v;
    const uint32_t idMax = c.seeed.frameType == 0x02 ? 0x1FFFFFFFu : 0x7FFu;
    if (!argHex("filterId", idMax, c.seeed.filterId)) return "Filter ID non valido (esadecimale, max 7FF standard / 1FFFFFFF esteso)";
    if (!argHex("maskId", idMax, c.seeed.maskId)) return "Mask ID non valido (esadecimale, max 7FF standard / 1FFFFFFF esteso)";
    argBool("fixed", c.seeed.fixedFormat);
    argBool("forwardAtBoot", c.seeedForwardAtBoot);

    v = c.idList.count ? c.idList.listType : 0;
    if (s_server.hasArg("idMode")) {
        const String m = s_server.arg("idMode");
        if (m != "0" && m != "16" && m != "17") return "Modalita' lista ID non valida";
        v = (uint32_t)m.toInt();
    }
    if (s_server.hasArg("ids")) {
        static seeed::IdList list;   // portal task only (400 bytes, kept off the stack)
        if (!parseIdList(s_server.arg("ids"), list)) {
            return "Lista ID non valida: massimo 100 ID esadecimali separati da virgola";
        }
        c.idList = list;
    }
    if (v == 0 || c.idList.count == 0) {
        c.idList.listType = 0;
        c.idList.count = 0;
    } else {
        c.idList.listType = (uint8_t)v;
    }

    v = c.slcanCustomTiming ? 255 : c.slcanBitrateIndex;
    if (!argNumber("slcanBitrate", 0, 255, v) || (v > 9 && v != 255)) return "Bitrate SLCAN non valido";
    if (v != 255) {
        c.slcanCustomTiming = false;
        c.slcanBitrateIndex = (uint8_t)v;
    } else if (!c.slcanCustomTiming) {
        return "Bitrate SLCAN non valido";
    }
    argBool("slcanTs", c.slcanTimestamps);
    argBool("slcanAckZ", c.slcanAckZ);
    return nullptr;
}

void handlePostConfig() {
    // ---- CAN. If the settings changed (PC command) since the page loaded
    // them, the form holds stale values: leave the CAN settings alone.
    uint32_t revision = 0;
    const PersistentSettings current = adapter::config(&revision);
    PersistentSettings c = current;
    const bool canStale = s_server.hasArg("rev") && strtoul(s_server.arg("rev").c_str(), nullptr, 10) != revision;
    if (!canStale) {
        const char* error = parseCanFields(c);
        if (error) return sendError(error);
    }
    uint32_t v;

    // ---- display
    UiSettings u = ui::settings();
    v = u.brightness;
    if (!argNumber("brightness", 10, 255, v)) return sendError("Luminosita' non valida (10-255)");
    u.brightness = (uint8_t)v;
    argBool("flipped", u.flipped);
    argBool("showBus", u.showBus);
    argBool("showCounters", u.showCounters);
    argBool("showErrors", u.showErrors);
    argBool("showHost", u.showHost);
    v = (uint32_t)u.frameView;
    if (!argNumber("frameView", 0, 2, v)) return sendError("Vista frame non valida");
    u.frameView = (FrameView)v;
    v = (uint32_t)u.frameDir;
    if (!argNumber("frameDir", 0, 2, v)) return sendError("Direzione frame non valida");
    u.frameDir = (FrameDir)v;
    v = u.backlightOffMin;
    if (!argNumber("backlightOff", 0, 1440, v)) return sendError("Spegnimento schermo non valido (0-1440 minuti)");
    u.backlightOffMin = (uint16_t)v;

    // ---- WiFi
    const WifiSettings oldWifi = currentSettings();
    WifiSettings w = oldWifi;
    if (s_server.hasArg("ssid")) {
        String ssid = s_server.arg("ssid");
        ssid.trim();
        if (ssid.length() < 1 || ssid.length() > 32) return sendError("Nome rete (SSID) non valido: 1-32 caratteri");
        strncpy(w.ssid, ssid.c_str(), sizeof(w.ssid) - 1);
        w.ssid[sizeof(w.ssid) - 1] = '\0';
    }
    if (s_server.hasArg("password")) {
        const String pw = s_server.arg("password");
        if (pw.length() < 8 || pw.length() > 63) return sendError("Password WiFi non valida: 8-63 caratteri");
        strncpy(w.password, pw.c_str(), sizeof(w.password) - 1);
        w.password[sizeof(w.password) - 1] = '\0';
    }
    v = w.channel;
    if (!argNumber("channel", 1, 13, v)) return sendError("Canale WiFi non valido (1-13)");
    w.channel = (uint8_t)v;
    argBool("wifiBoot", w.startOnBoot);

    // ---- apply (everything validated)
    if (!canStale && !settings::sameCan(c, current)) adapter::requestConfig(c);
    ui::applySettings(u);
    const bool apChanged = strcmp(w.ssid, oldWifi.ssid) != 0 || strcmp(w.password, oldWifi.password) != 0 ||
                           w.channel != oldWifi.channel;
    storeSettings(w);
    if (apChanged && s_active) {
        s_restartPending = true;
        s_pendingSinceMs = millis();
    }

    String j = "{";
    jsonBool(j, "ok", true);
    jsonBool(j, "wifiRestart", apChanged);
    jsonBool(j, "canSkipped", canStale);
    j += '}';
    sendJson(200, j);
}

const char* stateName(BusState s) {
    switch (s) {
        case BusState::ErrorActive: return "active";
        case BusState::ErrorWarning: return "warning";
        case BusState::ErrorPassive: return "passive";
        case BusState::BusOff: return "busoff";
        case BusState::Recovering: return "recovering";
        case BusState::Closed:
        default: return "closed";
    }
}

void handleStatus() {
    const adapter::Status a = adapter::status();
    const CanStatus c = canbus::status();
    const uint32_t now = millis();
    const bool pcActive = (a.lastHostMs && now - a.lastHostMs < 3000) || (a.lastDrainMs && now - a.lastDrainMs < 3000);

    String j;
    j.reserve(1600);
    j = "{";
    jsonStr(j, "protocol", a.protocol == Protocol::Slcan ? "slcan" : "seeed");
    jsonBool(j, "open", c.open);
    jsonBool(j, "openFailed", a.openFailed);
    jsonNum(j, "bitrate", c.open ? c.bitrate : a.configuredBitrate);
    jsonNum(j, "mode", (uint32_t)(c.open ? c.mode : a.configuredMode));
    jsonStr(j, "state", stateName(c.state));
    jsonNum(j, "tec", c.tec);
    jsonNum(j, "rec", c.rec);
    jsonNum(j, "rx", c.rxFrames);
    jsonNum(j, "tx", c.txFrames);
    jsonNum(j, "busErrors", c.busErrors);
    jsonNum(j, "arbLost", c.arbLost);
    jsonNum(j, "txFail", c.txFailed + c.txDropped + a.framesRejected);
    jsonNum(j, "lost", c.rxDropped + c.rxMissed + c.rxOverrun + a.framesDiscarded);
    // Where frames are lost (see README, "Frame persi").
    jsonNum(j, "lostHw", c.rxOverrun);
    jsonNum(j, "lostDrv", c.rxMissed);
    jsonNum(j, "lostBuf", c.rxDropped);
    jsonNum(j, "lostPc", a.framesDiscarded);
    jsonNum(j, "txRejected", a.framesRejected);
    jsonNum(j, "txBus", c.txFailed + c.txDropped);
    jsonNum(j, "rxPeak", a.rxQueuePeak);
    jsonNum(j, "rxCap", (uint32_t)canbus::rxCapacity());
    jsonNum(j, "toPc", a.framesToHost);
    jsonNum(j, "fromPc", a.framesFromHost);
    jsonNum(j, "filtered", a.framesFiltered);
    jsonNum(j, "discarded", a.framesDiscarded);
    jsonNum(j, "noHost", a.framesNoHost);
    jsonStr(j, "pc", a.hostNotReading ? "notreading" : (pcActive ? "active" : "idle"));
    jsonNum(j, "uptime", now / 1000);
    jsonNum(j, "clients", s_clients);

    // What runs on which core (cpu_cores.h). Portal task only: static is fine.
    static cpucores::Snapshot cores;
    cpucores::snapshot(cores);
    jsonNum(j, "canCore", CAN_CORE);
    jsonBool(j, "coreOk", cores.exclusive());
    jsonBool(j, "canTaskOk", cores.canTaskOnCore);
    jsonKey(j, "canIrq");
    j += (int)cores.canIrqCore;
    jsonStr(j, "coreForeign", cores.foreign);
    // "name,core,priority;..." with core -1 = either core.
    String tasks;
    tasks.reserve(cores.taskCount * 20);
    for (size_t i = 0; i < cores.taskCount; i++) {
        const cpucores::TaskInfo& t = cores.tasks[i];
        char item[32];
        snprintf(item, sizeof(item), "%s%s,%d,%u", i ? ";" : "", t.name, (int)t.core, (unsigned)t.priority);
        tasks += item;
    }
    jsonStr(j, "tasks", tasks.c_str());
    j += '}';
    sendJson(200, j);
}

// Live frame log of the web page. GET /api/frames?since=<seq>&max=<n>
// Plain text, first line "#<next>,<skipped>,<restart>", then one frame per line:
// "<timeMs>,<flags>,<id hex>,<dlc>,<data hex>", flags 1 = sent by the PC,
// 2 = extended, 4 = remote. Without since: the last frames of the history.
// Frames come oldest first, max per request: a client that got a full batch
// asks again at once and catches up. One more than kMaxBehind frames behind
// (the page keeps 5000 anyway, and a browser cannot follow a full 1 Mbit/s
// bus) skips to the newest kMaxBehind; the skipped frames are counted.
void handleFrames() {
    constexpr size_t kMaxFrames = 1000;
    constexpr size_t kLineMax = 48;          // longest line: "4294967295,7,1FFFFFFF,8,1122334455667788" + LF = 41
    constexpr uint32_t kInitialFrames = 200;
    constexpr uint32_t kMaxBehind = 5000;
    static framelog::Entry* entries = nullptr;
    static char* text = nullptr;
    if (!entries) entries = (framelog::Entry*)heap_caps_malloc(kMaxFrames * sizeof(framelog::Entry), MALLOC_CAP_SPIRAM);
    if (!text) text = (char*)heap_caps_malloc(kMaxFrames * kLineMax + 64, MALLOC_CAP_SPIRAM);
    if (!entries || !text) {
        s_server.send(503, "text/plain", "no memory");
        return;
    }

    size_t max = 500;
    if (s_server.hasArg("max")) {
        const unsigned long m = strtoul(s_server.arg("max").c_str(), nullptr, 10);
        max = m < 1 ? 1 : (m > kMaxFrames ? kMaxFrames : (size_t)m);
    }
    const uint32_t head = framelog::head();
    const bool initial = !s_server.hasArg("since");
    uint32_t since = initial ? head - kInitialFrames : (uint32_t)strtoul(s_server.arg("since").c_str(), nullptr, 10);
    // A client ahead of the history: the adapter restarted since its last request.
    const bool restart = !initial && (int32_t)(since - head) > 0;
    if (restart) since = head - kInitialFrames;
    uint32_t from = since;
    if ((int32_t)(head - from) > (int32_t)kMaxBehind) from = head - kMaxBehind;

    uint32_t start = from;
    const size_t n = framelog::read(from, max, entries, &start);
    uint32_t skipped = 0;
    if (!initial && !restart && (int32_t)(start - since) > 0) skipped = start - since;

    static const char kHex[] = "0123456789ABCDEF";
    size_t len = (size_t)snprintf(text, 64, "#%u,%u,%u\n", (unsigned)(start + n), (unsigned)skipped, restart ? 1u : 0u);
    for (size_t i = 0; i < n; i++) {
        const framelog::Entry& e = entries[i];
        const unsigned flags = (e.tx() ? 1u : 0u) | (e.ext() ? 2u : 0u) | (e.rtr() ? 4u : 0u);
        len += (size_t)snprintf(text + len, kLineMax, "%u,%u,%X,%u,", (unsigned)e.timeMs, flags, (unsigned)e.id(),
                                (unsigned)e.dlc);
        if (!e.rtr()) {
            for (uint8_t b = 0; b < e.dlc; b++) {
                text[len++] = kHex[e.data[b] >> 4];
                text[len++] = kHex[e.data[b] & 0x0F];
            }
        }
        text[len++] = '\n';
    }
    s_server.sendHeader("Cache-Control", "no-store");
    s_server.send_P(200, "text/plain", text, len);
}

void handleAction() {
    const String what = s_server.arg("do");
    if (what == "reset") {
        adapter::resetCounters();
    } else if (what == "defaults") {
        // CAN and display settings back to factory values; WiFi credentials stay,
        // otherwise the browser would lose the connection with no way back.
        PersistentSettings d;
        settings::defaults(d);
        adapter::requestConfig(d);
        ui::applySettings(UiSettings());
    } else if (what == "reboot") {
        s_rebootPending = true;
        s_pendingSinceMs = millis();
    } else {
        return sendError("Azione sconosciuta");
    }
    String j = "{";
    jsonBool(j, "ok", true);
    j += '}';
    sendJson(200, j);
}

// Captive-portal DNS: every A query is answered with the access point address.
// Written here, with bounds checks, instead of using the core's DNSServer,
// which copies the query name without checking the packet length.
void serveDns() {
    const int size = s_dnsUdp.parsePacket();
    if (size <= 0) return;
    uint8_t buf[512];
    const int len = s_dnsUdp.read(buf, sizeof(buf));
    if (size > (int)sizeof(buf) || len < 12) return;   // oversized or truncated: drop

    const uint16_t flags = (uint16_t)((buf[2] << 8) | buf[3]);
    const uint16_t questions = (uint16_t)((buf[4] << 8) | buf[5]);
    if ((flags & 0x8000) || ((flags >> 11) & 0x0F) != 0 || questions == 0) return;   // not a standard query

    // Walk the first question's name (no compression allowed in a question).
    size_t p = 12;
    while (p < (size_t)len && buf[p] != 0) {
        if (buf[p] & 0xC0) return;
        p += (size_t)buf[p] + 1;
    }
    if (p + 5 > (size_t)len) return;   // terminating zero + type + class must be inside
    p++;
    const uint16_t qtype = (uint16_t)((buf[p] << 8) | buf[p + 1]);
    const uint16_t qclass = (uint16_t)((buf[p + 2] << 8) | buf[p + 3]);
    p += 4;
    const bool answer = (qtype == 1 || qtype == 255) && qclass == 1;   // A or ANY, class IN
    if (p + 16 > sizeof(buf)) return;

    // Reply: header + first question (+ one A record); other records dropped.
    buf[2] = (uint8_t)(0x84 | (buf[2] & 0x01));   // response, authoritative, RD copied
    buf[3] = 0x80;                                // recursion available, no error
    buf[4] = 0;
    buf[5] = 1;
    buf[6] = 0;
    buf[7] = answer ? 1 : 0;
    buf[8] = buf[9] = buf[10] = buf[11] = 0;
    size_t n = p;
    if (answer) {
        const uint8_t record[16] = {0xC0, 0x0C, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x04,
                                    kApIp[0], kApIp[1], kApIp[2], kApIp[3]};
        memcpy(&buf[n], record, sizeof(record));
        n += sizeof(record);
    }
    s_dnsUdp.beginPacket(s_dnsUdp.remoteIP(), s_dnsUdp.remotePort());
    s_dnsUdp.write(buf, n);
    s_dnsUdp.endPacket();
}

// Captive portal: phones probe a known URL after joining; anything but the
// expected answer makes them open the portal page.
void handleNotFound() {
    s_server.sendHeader("Location", String("http://") + kApIp.toString() + "/", true);
    s_server.send(302, "text/plain", "");
}

// ---------------------------------------------------------------- access point

void startAp() {
    WifiSettings w = currentSettings();
    WiFi.persistent(false);   // never write WiFi credentials to the IDF's own NVS area
    if (!WiFi.mode(WIFI_AP)) {
        s_wanted = false;
        return;
    }
    bool changed = false;
    if (w.ssid[0] == '\0') {
        defaultSsid(w.ssid, sizeof(w.ssid));
        changed = true;
    }
    if (w.password[0] == '\0') {
        generatePassword(w.password, sizeof(w.password));
        changed = true;
    }
    if (changed) storeSettings(w);

    WiFi.softAPConfig(kApIp, kApIp, kNetmask);
    if (!WiFi.softAP(w.ssid, w.password, w.channel, 0, WIFI_MAX_CLIENTS)) {
        WiFi.mode(WIFI_OFF);
        s_wanted = false;
        return;
    }
    s_dnsUdp.begin(kDnsPort);
    s_server.begin();
    s_active = true;
}

void stopAp() {
    s_server.stop();
    s_dnsUdp.stop();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_OFF);
    s_active = false;
    s_clients = 0;
}

void portalTask(void*) {
    for (;;) {
        if (s_wanted && !s_active) {
            startAp();
        } else if (!s_wanted && s_active) {
            stopAp();
        }

        if (s_active) {
            for (int i = 0; i < 4; i++) serveDns();
            s_server.handleClient();
        }
        // Read the clock after the handlers: they may have just set s_pendingSinceMs.
        const uint32_t now = millis();
        if (s_active && now - s_lastClientPollMs >= kClientPollMs) {
            s_lastClientPollMs = now;
            s_clients = WiFi.softAPgetStationNum();
        }
        if (s_restartPending && now - s_pendingSinceMs >= kApplyDelayMs) {
            s_restartPending = false;
            if (s_active) {
                stopAp();
                startAp();
            }
        }
        if (s_rebootPending && now - s_pendingSinceMs >= kApplyDelayMs) ESP.restart();

        vTaskDelay(pdMS_TO_TICKS(s_active ? 2 : 50));
    }
}

}  // namespace

void begin() {
    WifiSettings w;
    settings::load(w);
    if (w.ssid[0] == '\0') defaultSsid(w.ssid, sizeof(w.ssid));
    portENTER_CRITICAL(&s_mux);
    s_settings = w;
    portEXIT_CRITICAL(&s_mux);

    s_server.enableDelay(false);
    s_server.on("/", HTTP_GET, handleRoot);
    s_server.on("/api/config", HTTP_GET, handleGetConfig);
    s_server.on("/api/config", HTTP_POST, handlePostConfig);
    s_server.on("/api/status", HTTP_GET, handleStatus);
    s_server.on("/api/frames", HTTP_GET, handleFrames);
    s_server.on("/api/action", HTTP_POST, handleAction);
    s_server.onNotFound(handleNotFound);

    s_wanted = w.startOnBoot;
    // SYSTEM_CORE (CAN_CORE belongs to the CAN task) at the idle priority.
    // WebServer busy-waits on slow clients (up to 5 s reading a request), and
    // the idle task of SYSTEM_CORE is watched by the task watchdog (5 s, panic):
    // at the same priority the idle task still gets its time slices.
    xTaskCreatePinnedToCore(portalTask, "portal", 8192, nullptr, tskIDLE_PRIORITY, nullptr, SYSTEM_CORE);
}

void setEnabled(bool on) { s_wanted = on; }

void toggle() { s_wanted = !s_wanted; }

Info info() {
    Info i;
    const WifiSettings w = currentSettings();
    i.enabled = s_wanted;
    i.active = s_active;
    i.clients = s_clients;
    memcpy(i.ssid, w.ssid, sizeof(i.ssid));
    memcpy(i.password, w.password, sizeof(i.password));
    return i;
}

}  // namespace wifiportal
