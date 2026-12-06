#pragma once
// One shared, PASSIVE WiFi scanner for every page that wants access points
// (WiFi list, radar, finder, signal walker, channel planner, history).
// The radio only listens for the beacons access points broadcast anyway: no
// probe requests, nothing sent. Pages call wifiScanAcquire() on enter and
// wifiScanRelease() on leave; sweeps run only while someone holds it.

#include <Arduino.h>

#ifdef HOMEWATCH_PC
constexpr int WIFI_MAX_APS = 256;  // the PC version hears three bands
#else
constexpr int WIFI_MAX_APS = 64;
#endif

struct ApInfo {
  char ssid[33];  // "" for hidden networks
  uint8_t bssid[6];
  int8_t rssi;
  uint8_t channel;
  uint8_t band;   // 2 = 2.4 GHz (all the board hears), 5 or 6 (the PC version)
#ifdef HOMEWATCH_PC
  uint8_t centerCh, widthMhz;  // what it really covers: 20/40/80/160 MHz around centerCh (from its beacon)
#endif
  uint32_t firstSeenMs, lastSeenMs;
  // Security, from the beacon (what the access point announces to everyone):
  uint8_t auth;             // wifi_auth_mode_t: open, WEP, WPA, WPA2, WPA/WPA2, WPA2-Enterprise, WPA3, WPA2/WPA3, WAPI
  uint8_t pairwise, group;  // wifi_cipher_type_t (TKIP is the old, weak one; CCMP = AES)
  bool wps;                 // WPS (push-button / PIN setup) is offered
};
// Short names for the fields above, e.g. "WPA2", "CCMP".
const char *wifiAuthName(uint8_t auth);
const char *wifiCipherName(uint8_t cipher);
// "ch 6", "ch 36"; 6 GHz channels, whose numbers overlap 2.4 GHz's, as "6G 37".
void wifiChannelLabel(char *out, size_t n, const ApInfo &a);

void wifiScanAcquire();
void wifiScanRelease();
// 0 = sweep all channels (~3.5 s); 1-13 = listen only on that channel, for
// several updates a second (finder, signal walker).
void wifiScanFocus(uint8_t channel);
void wifiScanService(uint32_t nowMs);  // runs the sweeps; called from runServices()

// Access points heard within maxAgeMs, strongest first. filtered applies the
// Settings filters (hide unnamed networks, hide weaker than ...).
int wifiScanSnapshot(ApInfo *out, int max, uint32_t maxAgeMs, bool filtered);
bool wifiScanFind(const uint8_t bssid[6], ApInfo &out);
uint32_t wifiScanSweeps();      // sweeps finished so far; changes when there's new data
uint32_t wifiScanLastSweepMs();
int wifiScanLastHeard();        // access points heard in the last sweep
bool wifiScanRunning();         // someone holds the scanner
// For a page that needs the radio to itself for a moment (the fake-hotspot
// test's own scan): while paused no new sweep starts; wifiScanIdle() says
// whether one is still running. (Sweeps also wait while sniff.h listens.)
void wifiScanPause(bool pause);
bool wifiScanPaused();
bool wifiScanIdle();
