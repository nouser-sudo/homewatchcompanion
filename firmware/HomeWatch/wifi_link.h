#pragma once
// Joining the home WiFi from homewatch_config.h, shared by everything that
// needs the network (such as the clock's time sync). Pages call
// wifiLinkAcquire() on enter and wifiLinkRelease() on leave; while anyone
// wants it, wifiLinkService() (run in the background) joins and rejoins.
// Only your own network from the config is ever joined.

#include <Arduino.h>

bool wifiLinkConfigured();   // SSID and password are filled in
void wifiLinkAcquire();
void wifiLinkRelease();
bool wifiLinkUp();           // joined, with an IP address
bool wifiLinkWanted();       // some page (such as clock sync) wants the network right now
const char *wifiLinkSsid();
const char *wifiLinkStatusText();  // e.g. "joined Home", "Home not found on 2.4 GHz"
void wifiLinkService(uint32_t nowMs);
