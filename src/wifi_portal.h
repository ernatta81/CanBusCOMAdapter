#pragma once

#include <stdint.h>

// WiFi access point with a captive configuration portal (http://192.168.4.1).
//
// A dedicated task owns WiFi, the DNS server and the web server; other tasks
// only flip the wanted state, so the display never blocks on WiFi start/stop.
namespace wifiportal {

struct Info {
    bool enabled = false;     // wanted state (display button / start-on-boot)
    bool active = false;      // access point running
    uint8_t clients = 0;      // connected stations
    char ssid[33] = {};
    char password[65] = {};   // empty until the first start generates one
};

// Load the WiFi settings, start the portal task, and turn the access point on
// if "start on boot" is set.
void begin();

void setEnabled(bool on);
void toggle();

Info info();

}  // namespace wifiportal
