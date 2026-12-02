#include "ui.h"

#include <M5Unified.h>
#include <stdio.h>
#include <string.h>

#include "adapter.h"
#include "can_bus.h"
#include "config.h"
#include "frame_log.h"
#include "wifi_portal.h"

namespace ui {

namespace {

constexpr int kWidth = 320;
constexpr int kHeight = 240;
constexpr int kLineH = 18;
constexpr int kRowH = 16;
constexpr int kBarH = 30;
constexpr int kBarY = kHeight - kBarH;
constexpr int kButtons = 5;
constexpr int kButtonW = kWidth / kButtons;
constexpr size_t kMaxRows = 10;
constexpr size_t kMaxIds = 32;
constexpr uint32_t kInputRedrawMs = 40;   // fastest redraw while scrolling

enum MainButton { BtnWifi = 0, BtnQr, BtnLight, BtnReset, BtnSniff };
enum SniffButton { SbMain = 0, SbTop, SbUp, SbDown, SbLive };
enum class Page : uint8_t { Main, Sniff };
enum class Grab : uint8_t { None, Up, Down, List, Bar };   // what the finger is holding

// Sniffer page: every frame of the history, oldest at the top, newest at the
// bottom. Columns: time (s since boot), R/T, identifier, DLC, data bytes.
constexpr int kSnTop = 24;
constexpr int kSnRowH = 16;
constexpr int kSnRows = (kBarY - 2 - kSnTop) / kSnRowH;
constexpr int kSnTimeRight = 56;
constexpr int kSnDirX = 60;
constexpr int kSnIdX = 72;
constexpr int kSnDlcX = 140;
constexpr int kSnDataX = 154;
constexpr int kSnBytePitch = 19;
constexpr int kSnBarX = 312;        // scroll bar
constexpr int kSnBarW = 6;
constexpr int kSnBarTouchX = 284;   // a touch right of this jumps to that point of the history
constexpr uint32_t kSnRefreshMs = 200;
constexpr uint32_t kRepeatDelayMs = 400;
constexpr uint32_t kRepeatMs = 100;

M5Canvas s_canvas(&M5.Display);
bool s_useCanvas = false;

// Settings shared with the web portal.
portMUX_TYPE s_uiMux = portMUX_INITIALIZER_UNLOCKED;
UiSettings s_ui;                  // guarded by s_uiMux
volatile bool s_uiDirty = true;   // apply rotation/brightness at the next update()

// Owned by the loop task.
UiSettings s_active;              // settings in use
bool s_bright = true;             // Light button: configured or low brightness
bool s_backlightOff = false;
bool s_wakeTouch = false;         // the current touch only woke the screen
bool s_qrOpen = false;
bool s_rebaseline = false;
uint32_t s_lastTouchMs = 0;
uint32_t s_lastDrawMs = 0;
bool s_inputRedraw = false;       // redraw soon: the user changed something

// Sniffer page.
Page s_page = Page::Main;
bool s_follow = true;             // show the newest frames
uint32_t s_viewEnd = 0;           // paused: sequence number after the bottom row
Grab s_grab = Grab::None;
int s_dragY = 0;
uint32_t s_pressMs = 0;
uint32_t s_repeatAtMs = 0;

// Previous counters for the frames-per-second figures.
uint32_t s_prevRx = 0;
uint32_t s_prevTx = 0;
uint32_t s_prevMs = 0;
uint32_t s_rxRate = 0;
uint32_t s_txRate = 0;

const char* modeName(CanMode m) {
    switch (m) {
        case CanMode::ListenOnly: return "LISTEN ONLY";
        case CanMode::Loopback: return "LOOPBACK";
        case CanMode::LoopbackSilent: return "LOOP+SILENT";
        case CanMode::Normal:
        default: return "NORMAL";
    }
}

void busStateText(BusState st, const char*& text, uint16_t& color) {
    switch (st) {
        case BusState::ErrorActive: text = "OK (error active)"; color = TFT_GREEN; break;
        case BusState::ErrorWarning: text = "ERROR WARNING"; color = TFT_YELLOW; break;
        case BusState::ErrorPassive: text = "ERROR PASSIVE"; color = TFT_ORANGE; break;
        case BusState::BusOff: text = "BUS OFF"; color = TFT_RED; break;
        case BusState::Recovering: text = "RECOVERING"; color = TFT_RED; break;
        case BusState::Closed:
        default: text = "closed"; color = TFT_DARKGREY; break;
    }
}

void formatBitrate(uint32_t bitrate, char* out, size_t size) {
    if (bitrate == 0) {
        snprintf(out, size, "--- kbit/s");
    } else if (bitrate >= 1000000 && bitrate % 1000000 == 0) {
        snprintf(out, size, "%u Mbit/s", (unsigned)(bitrate / 1000000));
    } else if (bitrate % 1000 == 0) {
        snprintf(out, size, "%u kbit/s", (unsigned)(bitrate / 1000));
    } else {
        snprintf(out, size, "%u.%u kbit/s", (unsigned)(bitrate / 1000), (unsigned)((bitrate % 1000) / 100));
    }
}

// " 11 22 33" appended at out + n.
int appendBytes(const uint8_t* data, uint8_t dlc, char* out, int n, size_t size) {
    for (uint8_t i = 0; i < dlc && i < 8 && n > 0 && (size_t)n + 4 < size; i++) {
        n += snprintf(out + n, size - (size_t)n, " %02X", data[i]);
    }
    return n;
}

// " 11 22 33" (or " R" for a remote frame) appended at out + n.
int appendData(const CanFrame& f, char* out, int n, size_t size) {
    if (f.rtr) return n + snprintf(out + n, size - (size_t)n, " R%u", (unsigned)f.dlc);
    return appendBytes(f.data, f.dlc, out, n, size);
}

void formatLogRow(const framelog::Entry& e, char* out, size_t size) {
    int n = snprintf(out, size, e.ext() ? "%s %08X %u" : "%s %03X %u", e.tx() ? "TX" : "RX", (unsigned)e.id(),
                     (unsigned)e.dlc);
    if (e.rtr()) {
        snprintf(out + n, size - (size_t)n, " R");
        return;
    }
    appendBytes(e.data, e.dlc, out, n, size);
}

bool wantedDirection(bool tx, FrameDir dir) {
    return dir == FrameDir::Both || (dir == FrameDir::TxOnly) == tx;
}

void applyActiveSettings() {
    portENTER_CRITICAL(&s_uiMux);
    s_active = s_ui;
    s_uiDirty = false;
    portEXIT_CRITICAL(&s_uiMux);
    M5.Display.setRotation(s_active.flipped ? 3 : 1);
    if (s_backlightOff && s_active.backlightOffMin == 0) s_backlightOff = false;   // timeout disabled: wake up
    if (!s_backlightOff) M5.Display.setBrightness(s_bright ? s_active.brightness : UI_BRIGHTNESS_LOW);
}

// ---------------------------------------------------------------- drawing

template <typename G>
int drawStatus(G& g, const adapter::Status& a, const CanStatus& c, uint32_t now) {
    char buf[64];
    const bool seeed = a.protocol == Protocol::Seeed;

    // Header.
    g.fillRect(0, 0, kWidth, 22, seeed ? 0x1A5Eu : 0x780Fu);
    g.setFont(&fonts::Font2);
    g.setTextColor(TFT_WHITE);
    g.setTextDatum(top_left);
    g.drawString("USB-CAN Adapter", 6, 3);
    g.setTextDatum(top_right);
    g.drawString(seeed ? "Seeed USB-CAN" : "SLCAN / Lawicel", kWidth - 6, 3);
    g.setTextDatum(top_left);

    // Bitrate and channel state.
    formatBitrate(c.open ? c.bitrate : a.configuredBitrate, buf, sizeof(buf));
    g.setFont(&fonts::Font4);
    g.setTextColor(c.open ? TFT_WHITE : TFT_DARKGREY);
    g.drawString(buf, 6, 28);

    const char* badge = c.open ? "OPEN" : (a.openFailed ? "ERROR" : "CLOSED");
    const uint16_t badgeColor = c.open ? TFT_DARKGREEN : (a.openFailed ? TFT_RED : TFT_DARKGREY);
    g.fillRoundRect(kWidth - 96, 27, 90, 20, 4, badgeColor);
    g.setFont(&fonts::Font2);
    g.setTextColor(TFT_WHITE);
    g.setTextDatum(top_center);
    g.drawString(badge, kWidth - 51, 29);
    g.setTextColor(TFT_LIGHTGREY);
    g.drawString(modeName(c.open ? c.mode : a.configuredMode), kWidth - 51, 48);
    g.setTextDatum(top_left);

    int y = 66;
    if (s_active.showBus) {
        const char* stText;
        uint16_t stColor;
        busStateText(c.state, stText, stColor);
        g.setTextColor(TFT_LIGHTGREY);
        g.drawString("Bus:", 6, y);
        g.setTextColor(stColor);
        g.drawString(stText, 42, y);
        snprintf(buf, sizeof(buf), "TEC %u  REC %u", (unsigned)c.tec, (unsigned)c.rec);
        g.setTextColor(TFT_LIGHTGREY);
        g.setTextDatum(top_right);
        g.drawString(buf, kWidth - 6, y);
        g.setTextDatum(top_left);
        y += kLineH;
    }
    if (s_active.showCounters) {
        g.setTextColor(TFT_CYAN);
        snprintf(buf, sizeof(buf), "RX %u (%u/s)", (unsigned)c.rxFrames, (unsigned)s_rxRate);
        g.drawString(buf, 6, y);
        g.setTextColor(TFT_GREENYELLOW);
        snprintf(buf, sizeof(buf), "TX %u (%u/s)", (unsigned)c.txFrames, (unsigned)s_txRate);
        g.drawString(buf, 170, y);
        y += kLineH;
    }
    if (s_active.showErrors) {
        // RX losses by stage: controller FIFO (HW), driver queue (DRV), queue
        // towards the PC (BUF), PC not reading (PC). The largest one is named.
        const uint32_t stages[4] = {c.rxOverrun, c.rxMissed, c.rxDropped, a.framesDiscarded};
        static const char* const kStage[4] = {"HW", "DRV", "BUF", "PC"};
        uint32_t rxLost = 0;
        size_t worst = 0;
        for (size_t i = 0; i < 4; i++) {
            rxLost += stages[i];
            if (stages[i] > stages[worst]) worst = i;
        }
        const uint32_t txLost = c.txFailed + c.txDropped + a.framesRejected;
        g.setTextColor((c.busErrors | txLost | rxLost) ? TFT_ORANGE : TFT_DARKGREY);
        snprintf(buf, sizeof(buf), "Err %u  Arb %u  Lost RX %u%s%s  TX %u", (unsigned)c.busErrors,
                 (unsigned)c.arbLost, (unsigned)rxLost, rxLost ? " " : "", rxLost ? kStage[worst] : "",
                 (unsigned)txLost);
        g.drawString(buf, 6, y);
        y += kLineH;
    }
    if (s_active.showHost) {
        const bool hostActive = (a.lastHostMs != 0 && now - a.lastHostMs < 3000) ||
                                (a.lastDrainMs != 0 && now - a.lastDrainMs < 3000);
        if (a.hostNotReading) {
            g.setTextColor(TFT_ORANGE);
            g.drawString("PC: not reading", 6, y);
        } else {
            g.setTextColor(hostActive ? TFT_GREEN : TFT_DARKGREY);
            g.drawString(hostActive ? "PC: active" : "PC: idle", 6, y);
        }
        g.setTextColor(TFT_LIGHTGREY);
        if (seeed) {
            snprintf(buf, sizeof(buf), "%s  %s  filter %s", a.fixedFormat ? "FIXED-20" : "VARIABLE",
                     a.extFilter ? "EXT" : "STD", a.filterActive ? "ON" : "off");
        } else {
            snprintf(buf, sizeof(buf), "timestamp %s  filter %s", a.timestamps ? "ON" : "off",
                     a.filterActive ? "ON" : "off");
        }
        g.setTextDatum(top_right);
        g.drawString(buf, kWidth - 6, y);
        g.setTextDatum(top_left);
        y += kLineH;
    }

    const wifiportal::Info w = wifiportal::info();
    if (w.enabled) {
        g.setTextColor(TFT_SKYBLUE);
        if (w.active) {
            snprintf(buf, sizeof(buf), "WiFi %s  192.168.4.1  (%u)", w.ssid, (unsigned)w.clients);
        } else {
            snprintf(buf, sizeof(buf), "WiFi starting...");
        }
        g.drawString(buf, 6, y);
        y += kLineH;
    }
    return y;
}

template <typename G>
void drawLog(G& g, int y, size_t rows) {
    framelog::Entry log[16];
    uint32_t start = 0;
    const size_t n = framelog::read(framelog::head() - 16, 16, log, &start);
    char buf[64];
    size_t shown = 0;
    for (size_t k = 0; k < n && shown < rows; k++) {
        const framelog::Entry& e = log[n - 1 - k];   // newest first
        if (!wantedDirection(e.tx(), s_active.frameDir)) continue;
        formatLogRow(e, buf, sizeof(buf));
        g.setTextColor(e.tx() ? TFT_GREENYELLOW : TFT_CYAN);
        g.drawString(buf, 6, y + (int)shown * kRowH);
        shown++;
    }
    if (shown == 0) {
        g.setTextColor(TFT_DARKGREY);
        g.drawString("no frames yet", 6, y);
    }
}

template <typename G>
void drawTable(G& g, int y, size_t rows, uint32_t now) {
    adapter::IdEntry all[kMaxIds];
    const size_t total = adapter::idTable(all, kMaxIds);

    // Keep the wanted direction, sorted by identifier (RX before TX).
    adapter::IdEntry list[kMaxIds];
    size_t n = 0;
    for (size_t i = 0; i < total; i++) {
        if (!wantedDirection(all[i].tx, s_active.frameDir)) continue;
        size_t pos = n;
        while (pos > 0 && (list[pos - 1].frame.id > all[i].frame.id ||
                           (list[pos - 1].frame.id == all[i].frame.id && list[pos - 1].tx && !all[i].tx))) {
            list[pos] = list[pos - 1];
            pos--;
        }
        list[pos] = all[i];
        n++;
    }

    char buf[64];
    const size_t visible = n > rows ? rows - 1 : n;   // last row says how many are hidden
    for (size_t i = 0; i < visible; i++) {
        const adapter::IdEntry& e = list[i];
        const int ry = y + (int)i * kRowH;
        int len = snprintf(buf, sizeof(buf), e.frame.ext ? "%08X" : "%03X", (unsigned)e.frame.id);
        appendData(e.frame, buf, len, sizeof(buf));
        // Grey when the ID has gone quiet (no frame for 2 s).
        const bool stale = now - e.lastMs > 2000;
        g.setTextColor(stale ? TFT_DARKGREY : (e.tx ? TFT_GREENYELLOW : TFT_CYAN));
        g.drawString(buf, 6, ry);
        if (e.periodMs) {
            snprintf(buf, sizeof(buf), "%ums", (unsigned)e.periodMs);
        } else {
            snprintf(buf, sizeof(buf), "x%u", (unsigned)e.count);
        }
        g.setTextDatum(top_right);
        g.drawString(buf, kWidth - 6, ry);
        g.setTextDatum(top_left);
    }
    if (n > visible) {
        snprintf(buf, sizeof(buf), "+%u more IDs", (unsigned)(n - visible));
        g.setTextColor(TFT_DARKGREY);
        g.drawString(buf, 6, y + (int)visible * kRowH);
    }
    if (n == 0) {
        g.setTextColor(TFT_DARKGREY);
        g.drawString("no frames yet", 6, y);
    }
}

struct ButtonFace {
    const char* label;   // nullptr: arrow (see arrow)
    uint16_t color;
    uint16_t text;
    int8_t arrow;        // -1 up, +1 down
};

template <typename G>
void drawButtonBar(G& g, const ButtonFace (&buttons)[kButtons]) {
    g.setFont(&fonts::Font2);
    g.setTextDatum(middle_center);
    for (int i = 0; i < kButtons; i++) {
        const int x = i * kButtonW;
        const int cx = x + kButtonW / 2;
        const int cy = kBarY + kBarH / 2 + 1;
        g.fillRoundRect(x + 3, kBarY + 3, kButtonW - 6, kBarH - 5, 5, buttons[i].color);
        if (buttons[i].label) {
            g.setTextColor(buttons[i].text);
            g.drawString(buttons[i].label, cx, cy);
        } else if (buttons[i].arrow < 0) {
            g.fillTriangle(cx, cy - 6, cx - 8, cy + 5, cx + 8, cy + 5, buttons[i].text);
        } else {
            g.fillTriangle(cx, cy + 6, cx - 8, cy - 5, cx + 8, cy - 5, buttons[i].text);
        }
    }
    g.setTextDatum(top_left);
}

template <typename G>
void drawButtons(G& g) {
    const wifiportal::Info w = wifiportal::info();
    const ButtonFace buttons[kButtons] = {
        {w.active ? "WiFi ON" : (w.enabled ? "WiFi..." : "WiFi OFF"),
         w.active ? (uint16_t)TFT_DARKGREEN : (w.enabled ? (uint16_t)0x8400u : (uint16_t)0x2945u), TFT_WHITE, 0},
        {"QR", 0x2945u, w.active ? (uint16_t)TFT_WHITE : (uint16_t)TFT_DARKGREY, 0},
        {"Light", 0x2945u, TFT_WHITE, 0},
        {"Reset", 0x2945u, TFT_WHITE, 0},
        {"Sniff", 0x2945u, TFT_WHITE, 0},
    };
    drawButtonBar(g, buttons);
}

// ---------------------------------------------------------------- sniffer view

// Part of the history on screen. end = sequence number after the bottom row.
struct View {
    uint32_t first;   // oldest stored frame
    uint32_t count;   // frames stored
    uint32_t rows;    // rows filled on screen (count, at most kSnRows)
    uint32_t end;
};

View currentView() {
    const uint32_t head = framelog::head();
    View v;
    v.first = framelog::first();
    v.count = head - v.first;
    v.rows = v.count < (uint32_t)kSnRows ? v.count : (uint32_t)kSnRows;
    // Position of the bottom row, clamped: a paused view whose frames were
    // overwritten (or cleared) slides to the oldest page.
    int32_t pos = s_follow ? (int32_t)v.count : (int32_t)(s_viewEnd - v.first);
    if (pos < (int32_t)v.rows) pos = (int32_t)v.rows;
    if (pos > (int32_t)v.count) pos = (int32_t)v.count;
    v.end = v.first + (uint32_t)pos;
    return v;
}

// rows > 0: towards newer frames. Reaching the newest resumes the live view.
void scrollBy(int32_t rows) {
    const View v = currentView();
    int32_t pos = (int32_t)(v.end - v.first) + rows;
    if (pos < (int32_t)v.rows) pos = (int32_t)v.rows;
    if (pos >= (int32_t)v.count) {
        pos = (int32_t)v.count;
        if (rows > 0) s_follow = true;
    } else {
        s_follow = false;
    }
    s_viewEnd = v.first + (uint32_t)pos;
}

// Touch on the scroll bar strip: show that point of the history.
void jumpTo(int y) {
    const View v = currentView();
    const int trackH = kSnRows * kSnRowH;
    int rel = y - kSnTop;
    if (rel < 0) rel = 0;
    if (rel > trackH) rel = trackH;
    const uint32_t span = v.count - v.rows;
    const uint32_t pos = v.rows + (uint32_t)((uint64_t)span * (uint32_t)rel / (uint32_t)trackH);
    s_follow = pos >= v.count;
    s_viewEnd = v.first + pos;
}

void goTop() {
    const View v = currentView();
    s_follow = false;
    s_viewEnd = v.first + v.rows;
}

void toggleLive() {
    if (s_follow) {
        s_viewEnd = framelog::head();   // freeze on what is shown now
        s_follow = false;
    } else {
        s_follow = true;
    }
}

template <typename G>
void drawSniff(G& g) {
    const View v = currentView();
    framelog::Entry list[kSnRows];
    uint32_t start = 0;
    const size_t n = framelog::read(v.end - v.rows, v.rows, list, &start);
    char buf[32];

    g.fillScreen(TFT_BLACK);

    // Header: page name, live/paused, position.
    g.fillRect(0, 0, kWidth, 22, 0x1A5Eu);
    g.setFont(&fonts::Font2);
    g.setTextColor(TFT_WHITE);
    g.setTextDatum(top_left);
    g.drawString("Sniffer", 6, 3);
    g.fillRoundRect(96, 3, 64, 16, 4, s_follow ? (uint16_t)TFT_DARKGREEN : (uint16_t)0xC300u);
    g.setTextDatum(top_center);
    g.drawString(s_follow ? "LIVE" : "PAUSED", 128, 3);
    g.setTextDatum(top_right);
    const uint32_t newer = v.first + v.count - v.end;
    if (s_follow || newer == 0) {
        snprintf(buf, sizeof(buf), "%u frames", (unsigned)v.count);
    } else {
        snprintf(buf, sizeof(buf), "-%u / %u", (unsigned)newer, (unsigned)v.count);
    }
    g.drawString(buf, kWidth - 6, 3);
    g.setTextDatum(top_left);

    if (n == 0) {
        g.setTextColor(TFT_DARKGREY);
        g.setTextDatum(middle_center);
        g.drawString("no frames yet", kWidth / 2, kSnTop + kSnRows * kSnRowH / 2);
        g.setTextDatum(top_left);
    }
    for (size_t i = 0; i < n; i++) {
        const framelog::Entry& e = list[i];
        const int y = kSnTop + (int)i * kSnRowH;
        if (i & 1) g.fillRect(0, y, kSnBarX - 3, kSnRowH, 0x10A2u);   // zebra rows
        const uint16_t color = e.tx() ? TFT_GREENYELLOW : TFT_CYAN;

        g.setFont(&fonts::Font0);
        g.setTextColor(0x9CF3u);
        g.setTextDatum(top_right);
        snprintf(buf, sizeof(buf), "%u.%03u", (unsigned)(e.timeMs / 1000), (unsigned)(e.timeMs % 1000));
        g.drawString(buf, kSnTimeRight, y + 4);
        g.setTextDatum(top_left);

        g.setFont(&fonts::Font2);
        g.setTextColor(color);
        g.drawString(e.tx() ? "T" : "R", kSnDirX, y);
        snprintf(buf, sizeof(buf), e.ext() ? "%08X" : "%03X", (unsigned)e.id());
        g.drawString(buf, kSnIdX, y);
        g.setTextColor(TFT_LIGHTGREY);
        snprintf(buf, sizeof(buf), "%u", (unsigned)e.dlc);
        g.drawString(buf, kSnDlcX, y);
        if (e.rtr()) {
            g.setTextColor(TFT_DARKGREY);
            g.drawString("RTR", kSnDataX, y);
        } else {
            g.setTextColor(color);
            for (uint8_t b = 0; b < e.dlc && b < 8; b++) {
                snprintf(buf, sizeof(buf), "%02X", e.data[b]);
                g.drawString(buf, kSnDataX + b * kSnBytePitch, y);
            }
        }
    }

    // Scroll bar: thumb size = share of the history on screen.
    const int trackH = kSnRows * kSnRowH;
    g.fillRect(kSnBarX, kSnTop, kSnBarW, trackH, 0x2124u);
    if (v.count > 0) {
        int thumbH = (int)((uint64_t)trackH * v.rows / v.count);
        if (thumbH < 10) thumbH = 10;
        const uint32_t span = v.count - v.rows;
        const uint32_t topPos = v.end - v.rows - v.first;
        const int thumbY = span ? kSnTop + (int)((uint64_t)(trackH - thumbH) * topPos / span) : kSnTop;
        g.fillRect(kSnBarX, thumbY, kSnBarW, thumbH, s_follow ? (uint16_t)TFT_GREEN : (uint16_t)TFT_LIGHTGREY);
    }

    const uint16_t idle = 0x2945u;
    const uint16_t held = 0x5AEBu;
    const ButtonFace buttons[kButtons] = {
        {"Main", idle, TFT_WHITE, 0},
        {"Top", idle, TFT_WHITE, 0},
        {nullptr, s_grab == Grab::Up ? held : idle, TFT_WHITE, -1},
        {nullptr, s_grab == Grab::Down ? held : idle, TFT_WHITE, 1},
        {s_follow ? "Pause" : "Live", s_follow ? idle : (uint16_t)TFT_DARKGREEN, TFT_WHITE, 0},
    };
    drawButtonBar(g, buttons);
}

template <typename G>
void drawMain(G& g, uint32_t now) {
    const adapter::Status a = adapter::status();
    const CanStatus c = canbus::status();

    // Rates.
    const uint32_t dt = now - s_prevMs;
    if (s_rebaseline || c.rxFrames < s_prevRx || c.txFrames < s_prevTx) {
        // Counters were reset: start a new measurement window.
        s_rebaseline = false;
        s_rxRate = 0;
        s_txRate = 0;
        s_prevRx = c.rxFrames;
        s_prevTx = c.txFrames;
        s_prevMs = now;
    } else if (dt >= 1000) {
        s_rxRate = (c.rxFrames - s_prevRx) * 1000u / dt;
        s_txRate = (c.txFrames - s_prevTx) * 1000u / dt;
        s_prevRx = c.rxFrames;
        s_prevTx = c.txFrames;
        s_prevMs = now;
    }

    g.fillScreen(TFT_BLACK);
    const int y = drawStatus(g, a, c, now);

    if (s_active.frameView != FrameView::Off) {
        g.drawFastHLine(0, y + 2, kWidth, TFT_DARKGREY);
        const int top = y + 6;
        const int avail = kBarY - 2 - top;
        size_t rows = avail > 0 ? (size_t)(avail / kRowH) : 0;
        if (rows > kMaxRows) rows = kMaxRows;
        g.setFont(&fonts::Font2);
        if (rows > 0) {
            if (s_active.frameView == FrameView::Table) {
                drawTable(g, top, rows, now);
            } else {
                drawLog(g, top, rows);
            }
        }
    }
    drawButtons(g);
}

// "WIFI:T:WPA;S:<ssid>;P:<password>;;" with \ ; , : " escaped.
void wifiQrText(const wifiportal::Info& w, char* out, size_t size) {
    size_t n = 0;
    auto put = [&](const char* s, bool escape) {
        for (; *s && n + 2 < size; s++) {
            if (escape && strchr("\\;,:\"", *s)) out[n++] = '\\';
            out[n++] = *s;
        }
    };
    put("WIFI:T:WPA;S:", false);
    put(w.ssid, true);
    put(";P:", false);
    put(w.password, true);
    put(";;", false);
    out[n] = '\0';
}

// Text in the 128-pixel column next to the QR code: normal font when it fits,
// otherwise a small font wrapped over up to 3 lines. Returns the next y.
template <typename G>
int drawColumnText(G& g, const char* text, int x, int y) {
    const size_t len = strlen(text);
    if (len <= 17) {
        g.setFont(&fonts::Font2);
        g.drawString(text, x, y);
        return y + 16;
    }
    g.setFont(&fonts::Font0);
    char line[22];
    for (size_t pos = 0; pos < len && pos < 63; pos += 21) {
        const size_t n = len - pos < 21 ? len - pos : 21;
        memcpy(line, text + pos, n);
        line[n] = '\0';
        g.drawString(line, x, y);
        y += 10;
    }
    g.setFont(&fonts::Font2);
    return y + 2;
}

template <typename G>
void drawQr(G& g) {
    const wifiportal::Info w = wifiportal::info();
    g.fillScreen(TFT_WHITE);
    g.setTextColor(TFT_BLACK);
    g.setFont(&fonts::Font2);
    g.setTextDatum(top_left);
    if (!w.active) {
        g.setTextDatum(middle_center);
        g.drawString("WiFi is off", kWidth / 2, kHeight / 2);
        g.setTextDatum(top_left);
        return;
    }
    // Worst case: 32-character SSID and 63-character password, every
    // character escaped: 13 + 64 + 3 + 126 + 2 + NUL = 209 bytes.
    char text[224];
    wifiQrText(w, text, sizeof(text));
    g.qrcode(text, 6, 34, 172, 3);

    g.drawString("Scan to join", 6, 8);
    const int x = 186;
    int y = 34;
    g.setTextColor(TFT_DARKGREY);
    g.drawString("Network", x, y);
    g.setTextColor(TFT_BLACK);
    y = drawColumnText(g, w.ssid, x, y + 16) + 10;
    g.setTextColor(TFT_DARKGREY);
    g.drawString("Password", x, y);
    g.setTextColor(TFT_BLACK);
    y = drawColumnText(g, w.password, x, y + 16) + 10;
    g.setTextColor(TFT_DARKGREY);
    g.drawString("Then open", x, y);
    g.setTextColor(TFT_BLACK);
    g.drawString("192.168.4.1", x, y + 16);
    g.setTextColor(TFT_DARKGREY);
    g.drawString("Tap to close", x, kHeight - 24);
}

template <typename G>
void drawPage(G& g, uint32_t now) {
    if (s_qrOpen) {
        drawQr(g);
    } else if (s_page == Page::Sniff) {
        drawSniff(g);
    } else {
        drawMain(g, now);
    }
}

void redraw(uint32_t now) {
    if (s_useCanvas) {
        drawPage(s_canvas, now);
        s_canvas.pushSprite(0, 0);
    } else {
        M5.Display.startWrite();
        drawPage(M5.Display, now);
        M5.Display.endWrite();
    }
}

// ---------------------------------------------------------------- touch

// Finger down. Sniffer arrows act at once (and repeat while held); the list
// and the scroll bar can be dragged.
void onPress(int x, int y, uint32_t now) {
    s_grab = Grab::None;
    if (s_qrOpen || s_page != Page::Sniff) return;
    s_pressMs = now;
    if (y >= kBarY) {
        const int b = x / kButtonW;
        if (b == SbUp || b == SbDown) {
            s_grab = b == SbUp ? Grab::Up : Grab::Down;
            scrollBy(b == SbUp ? -(kSnRows - 1) : (kSnRows - 1));
            s_repeatAtMs = now + kRepeatDelayMs;
        }
    } else if (y >= kSnTop) {
        if (x >= kSnBarTouchX) {
            s_grab = Grab::Bar;
            jumpTo(y);
        } else {
            s_grab = Grab::List;
            s_dragY = y;
        }
    }
}

// Finger still down. Returns true if the view moved.
bool onHold(int y, uint32_t now) {
    switch (s_grab) {
        case Grab::Up:
        case Grab::Down: {
            if ((int32_t)(now - s_repeatAtMs) < 0) return false;
            // The longer the arrow is held, the bigger the steps.
            const uint32_t heldMs = now - s_pressMs;
            const int32_t pages = heldMs > 5000 ? 1000 : heldMs > 3000 ? 100 : heldMs > 1500 ? 10 : 1;
            const int32_t step = pages * (kSnRows - 1);
            scrollBy(s_grab == Grab::Up ? -step : step);
            s_repeatAtMs = now + kRepeatMs;
            return true;
        }
        case Grab::Bar:
            jumpTo(y);
            return true;
        case Grab::List: {
            // The list follows the finger: dragging down shows older frames.
            const int rows = (y - s_dragY) / kSnRowH;
            if (rows == 0) return false;
            scrollBy(-rows);
            s_dragY += rows * kSnRowH;
            return true;
        }
        case Grab::None:
        default:
            return false;
    }
}

// Short tap, on release.
void onTap(int x, int y) {
    if (s_qrOpen) {
        s_qrOpen = false;
        return;
    }
    if (y < kBarY) return;
    if (s_page == Page::Sniff) {
        switch (x / kButtonW) {
            case SbMain: s_page = Page::Main; break;
            case SbTop: goTop(); break;
            case SbLive: toggleLive(); break;
            default: break;   // arrows act on press
        }
        return;
    }
    switch (x / kButtonW) {
        case BtnWifi:
            wifiportal::toggle();
            break;
        case BtnQr:
            if (wifiportal::info().active) s_qrOpen = true;
            break;
        case BtnLight:
            s_bright = !s_bright;
            M5.Display.setBrightness(s_bright ? s_active.brightness : UI_BRIGHTNESS_LOW);
            break;
        case BtnReset:
            adapter::resetCounters();
            s_rebaseline = true;
            break;
        case BtnSniff:
            s_page = Page::Sniff;
            break;
        default:
            break;
    }
}

}  // namespace

void begin() {
    UiSettings u;
    settings::load(u);
    portENTER_CRITICAL(&s_uiMux);
    s_ui = u;
    portEXIT_CRITICAL(&s_uiMux);
    applyActiveSettings();

    s_canvas.setColorDepth(16);
    s_canvas.setPsram(true);
    s_useCanvas = s_canvas.createSprite(kWidth, kHeight) != nullptr;
    s_prevMs = millis();
    s_lastTouchMs = millis();
}

void update() {
    M5.update();
    const uint32_t now = millis();
    if (s_uiDirty) applyActiveSettings();

    const auto t = M5.Touch.getDetail();
    if (t.wasPressed()) {
        s_lastTouchMs = now;
        if (s_backlightOff) {
            s_backlightOff = false;
            s_wakeTouch = true;
            M5.Display.setBrightness(s_bright ? s_active.brightness : UI_BRIGHTNESS_LOW);
        }
        if (!s_wakeTouch) {
            onPress(t.x, t.y, now);
            if (s_grab != Grab::None) s_inputRedraw = true;
        }
    }
    if (t.isPressed()) {
        s_lastTouchMs = now;   // scrolling keeps the screen on
        if (!s_wakeTouch && onHold(t.y, now)) s_inputRedraw = true;
    }
    if (t.wasReleased()) {
        if (t.wasClicked() && !s_wakeTouch) {
            onTap(t.x, t.y);
            s_inputRedraw = true;   // show the effect at once
        }
        s_wakeTouch = false;
        if (s_grab != Grab::None) {
            s_grab = Grab::None;
            s_inputRedraw = true;   // arrow button no longer highlighted
        }
    }

    if (s_active.backlightOffMin && !s_backlightOff &&
        now - s_lastTouchMs > (uint32_t)s_active.backlightOffMin * 60000u) {
        s_backlightOff = true;
        s_qrOpen = false;
        M5.Display.setBrightness(0);
    }

    if (s_backlightOff) return;   // nothing to see: skip the drawing work
    const uint32_t interval = (s_page == Page::Sniff && !s_qrOpen) ? kSnRefreshMs : UI_REFRESH_MS;
    const uint32_t since = now - s_lastDrawMs;
    if (since < interval && !(s_inputRedraw && since >= kInputRedrawMs)) return;
    s_inputRedraw = false;
    s_lastDrawMs = now;
    redraw(now);
}

UiSettings settings() {
    portENTER_CRITICAL(&s_uiMux);
    const UiSettings u = s_ui;
    portEXIT_CRITICAL(&s_uiMux);
    return u;
}

void applySettings(const UiSettings& s) {
    portENTER_CRITICAL(&s_uiMux);
    s_ui = s;
    s_uiDirty = true;
    portEXIT_CRITICAL(&s_uiMux);
    settings::save(s);
}

}  // namespace ui
