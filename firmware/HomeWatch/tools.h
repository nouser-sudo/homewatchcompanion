#pragma once
// The small tool apps in the "Tools" section of the home menu.
//
// To add them to the firmware (apps.cpp):
//   1. #include "tools.h"
//   2. add the pages to APPS[] under the section "Tools"
//   3. call timersService(now) and batteryService(now) from runServices()

#include "pages.h"

// ---- pages ----
// page_clock.cpp
extern const Page clockPage;      // big clock; time from the PC (companion), the internet, or set by hand
void clockSetFromPc(long long unixMs, long tzOffsetSeconds);  // the companion's "@time" line
void clockSetFrom(long long unixMs, long tzSeconds, const char *source);  // source: "from the iPhone", ...
// page_phone.cpp
extern const Page phonePage;      // the iPhone: battery, model and clock over a paired Bluetooth link
void phoneService(uint32_t nowMs);  // keeps the link to a paired phone; nothing until one is paired
extern const Page timerPage;      // countdown timer with a flashing alarm
extern const Page stopwatchPage;  // stopwatch with laps
extern const Page focusPage;      // focus timer: 25 min focus / 5 min break (every 4th break 15 min)
// page_inet.cpp
extern const Page inetPage;        // internet health: working / slow / down, and whose side the problem is on
// page_pchealth.cpp
extern const Page dataPage;        // data used per network (phone hotspots), with a daily warning
// page_tools.cpp
extern const Page batteryPage;     // battery voltage, rough %, and the last hour as a graph
extern const Page flashlightPage;  // the whole screen as a lamp: white, warm white or red
extern const Page dicePage;        // d6, 2d6, d20, coin, 1-100

// ---- background jobs: call these from runServices() every loop ----
// Each one returns at once unless something is due, so they cost almost nothing.
void timersService(uint32_t nowMs);   // notices the countdown and focus timers reaching zero (page_clock.cpp)
void batteryService(uint32_t nowMs);  // samples the battery once a minute for the graph (page_tools.cpp);
                                      // on battery: warns when low and switches the board off before it's empty
int batteryMinutesLeft();             // on battery: a rough estimate from the last half hour, -1 unknown

// ---- USB or battery (page_tools.cpp) ----
void powerService(uint32_t nowMs);    // watches the USB lines for a PC, every 100 ms
bool usbHostActive();                 // a PC (any USB host) is sending on the USB lines right now
bool onExternalPower(int mv);         // USB power: over 4.5 V, a PC on the lines, or the battery charging

// ---- carrying the timers over a restart (page_clock.cpp) ----
// With a battery, plugging the board into a PC restarts it (the S3's USB port does
// that when the PC first opens it): HomeWatch.ino saves these just before and puts
// them back after. lostMs: about how long the restart took.
size_t timersSave(uint8_t *buf, size_t n);  // bytes written, 0 if buf is too small
void timersRestore(const uint8_t *buf, size_t n, uint32_t lostMs);
