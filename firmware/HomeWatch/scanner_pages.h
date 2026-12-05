#pragma once
// The scanner tools: pages that only READ the shared passive scanners
// (scan_wifi.h, scan_ble.h). None of them transmits anything, joins anyone
// else's network or connects to anyone's device.
//
//   radarPage     "Radar"             main page: everything heard, as blips  (page_radar.cpp)
//   finderPage    "Finder"            pick one device, then walk towards it  (page_finder.cpp)
//   walkerPage    "Signal walker"     one network's strength, to find dead spots (page_walker.cpp)
//   channelsPage  "Channel planner"   who uses which 2.4 GHz channel, and the quietest of 1/6/11 (page_channels.cpp)
//   trackersPage  "Tracker detector"  AirTag-style trackers, and how long they've been near you (page_trackers.cpp)
//   historyPage   "Device history"    how many networks/devices were heard, since the board started (page_history.cpp)
//
// To add them to the firmware (apps.cpp):
//   1. #include "scanner_pages.h"
//   2. add the pages to APPS[] under the section "Scanners" (radarPage is
//      already a main page under "Pages")
//   3. call historyService(now) from runServices()

#include "pages.h"

// ---- pages ----
// radarPage is declared in pages.h (it is one of the main pages).
extern const Page finderPage, walkerPage, channelsPage, trackersPage, historyPage;
// Open Finder on one transmitter the listen-only listener heard (Hidden
// cameras' "track"): its address, channel, a label and the label's colour.
void finderTrackHeard(const uint8_t mac[6], uint8_t ch, const char *label, uint16_t color);

// ---- background job: call it from runServices() every loop ----
// For the Device history graph, as long as the board is on: every minute in
// which some page had the scanners running, how many WiFi access points and
// Bluetooth devices were heard; and every 5 minutes otherwise, a short
// background listen of its own (the passive scanners, ~8 s), skipped while
// the radio is busy (Attack/Leak watch, or a page using WiFi such as clock sync).
void historyService(uint32_t nowMs);
