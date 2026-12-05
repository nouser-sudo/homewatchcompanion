#pragma once
// Settings you can change on the device (Settings page), kept in flash so
// they survive restarts, plus the board's total-runtime counter.
//
// Deliberately NOT here: the WiFi details (they live in homewatch_config.h).

#include <Arduino.h>

// The main pages, in MAIN_PAGES order (apps.cpp).
constexpr int MAIN_PAGE_COUNT = 6;  // WiFi, Bluetooth, Radar, PC, Claude, iPhone

struct Settings {
  uint8_t version = 2;
  uint8_t brightness = 8;     // 1..10
  uint8_t timeoutIdx = 0;     // screen off after: 0 never, 1 = 1 min, 2 = 5 min, 3 = 15 min
  bool flip = false;          // false: USB-C on the right
  uint8_t mainPages = (1 << MAIN_PAGE_COUNT) - 1;  // which main pages the upper button cycles (bit = position)
  uint8_t startPage = 1;      // 0 home menu, 1..MAIN_PAGE_COUNT = that main page
  uint8_t unused1 = 0;        // unused; keeps the saved settings' layout
  bool unused2 = true;
  int8_t tzHalfHours = 0;     // time zone, in half hours from UTC (-24..+28)
  bool dst = false;           // daylight saving: +1 hour
  bool hideHidden = false;    // hide WiFi networks with no name
  uint8_t minSignalIdx = 0;   // hide signals weaker than: 0 off, 1 -90, 2 -80, 3 -70 dBm
  bool showAddresses = true;  // show addresses of unnamed devices
  // Added later: new fields go at the END so older saved settings still load.
  bool claudeAlert = true;    // jump to the Claude page when Claude needs your OK
  uint8_t pagesRev = 1;       // unused; kept so settings saved by the firmware that had it still load
  bool fahrenheit = false;    // temperatures in °F instead of °C
  uint8_t nightIdx = 2;       // night mode (dim, red): 0 off, 1 = 21-07 h, 2 = 22-07 h, 3 = 23-07 h, 4 always
  bool batterySaver = true;   // on battery: dimmer, screen off sooner, fewer background listens
  uint8_t dataWarnIdx = 2;    // warn when a metered network (a phone hotspot) passes this in a day:
                              // 0 off, 1 = 500 MB, 2 = 1 GB, 3 = 2 GB, 4 = 5 GB
  uint8_t mainPagesKnown = MAIN_PAGE_COUNT;  // main pages these settings knew of: newer ones start in the cycle
};
constexpr uint8_t ALL_MAIN_PAGES = (1 << MAIN_PAGE_COUNT) - 1;
extern Settings settings;
// A temperature (given in °C) in the unit chosen in Settings, and that unit's letter.
inline float shownTemp(float celsius) { return settings.fahrenheit ? celsius * 9.0f / 5.0f + 32.0f : celsius; }
inline char tempUnit() { return settings.fahrenheit ? 'F' : 'C'; }

void settingsBegin();     // load settings, count this boot
void settingsSave();      // write now
void settingsReset();     // back to defaults (and save)
void settingsService(uint32_t nowMs);  // call every loop: saves the runtime counter every minute

uint32_t totalRuntimeS();  // seconds this board has been on, over its whole life
uint32_t bootCount();
uint32_t screenTimeoutMs();  // 0 = never (on battery with the saver on: 5 min at most)
uint64_t dataWarnBytes();    // 0 = no warning
int minSignalDbm();          // -127 = no filter
long tzOffsetSeconds();      // the PC's time zone once the companion has sent it, else Settings'
void setPcTimeZone(long offsetSeconds);  // from the companion (daylight saving already included)
bool pcTimeZoneKnown();

// Prints free internal RAM, its low-water mark, the largest free block and free PSRAM.
void logMemory(const char *when);
