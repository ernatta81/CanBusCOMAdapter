#pragma once

#include "settings.h"

// Status screen and touch handling. begin() and update() only from the
// Arduino loop task: the display and touch driver are not thread-safe.
//
// Button bar at the bottom of the screen:
//   WiFi  - turn the configuration access point on/off
//   QR    - show a QR code to join the access point (WiFi on)
//   Light - toggle between the configured and a low brightness
//   Reset - reset the counters
// When the backlight has switched itself off, the first touch only wakes it.
namespace ui {

void begin();
void update();

// Display settings (thread-safe). applySettings() saves them to flash in the
// calling task and the screen picks them up at the next refresh.
UiSettings settings();
void applySettings(const UiSettings& s);

}  // namespace ui
