#include "scan_wifi.h"
#include <WiFi.h>
#include <algorithm>
#include "settings.h"
#include "sniff.h"
#ifdef HOMEWATCH_PC
#include "wifi_pc.h"  // wifiPcAgeMs
#endif

namespace {

constexpr uint32_t KEEP_MS = 60000;           // forget an AP a minute after it was last heard
constexpr uint32_t ALL_MS_PER_CHANNEL = 250;  // beacons come every ~102 ms: this catches 2+ per AP
constexpr uint32_t FOCUS_MS = 150;
constexpr uint32_t ALL_GAP_MS = 1500;  // pause between full sweeps

ApInfo table[WIFI_MAX_APS];
int count = 0;
int users = 0;
uint8_t focus = 0;
bool scanning = false;
bool paused = false;  // a page needs the radio to itself for a moment
uint32_t sweeps = 0, lastSweepMs = 0, lastHeard = 0, startedMs = 0;

void start() {
  WiFi.persistent(false);
  if (WiFi.getMode() == WIFI_OFF) WiFi.mode(WIFI_STA);
  int16_t r = focus ? WiFi.scanNetworks(true, true, true, FOCUS_MS, focus)
                    : WiFi.scanNetworks(true, true, true, ALL_MS_PER_CHANNEL);
  scanning = (r == WIFI_SCAN_RUNNING);
  startedMs = millis();
}

void merge(int n, uint32_t now) {
  for (int i = 0; i < n; i++) {
    const uint8_t *b = WiFi.BSSID(i);
    int k = 0;
    while (k < count && memcmp(table[k].bssid, b, 6)) k++;
    if (k == count) {
      if (count < WIFI_MAX_APS) count++;
      else {  // full: replace the one heard longest ago
        k = 0;
        for (int j = 1; j < count; j++)
          if (table[j].lastSeenMs < table[k].lastSeenMs) k = j;
      }
      table[k].firstSeenMs = now;
      memcpy(table[k].bssid, b, 6);
    }
    strlcpy(table[k].ssid, WiFi.SSID(i).c_str(), sizeof table[k].ssid);
    table[k].rssi = WiFi.RSSI(i);
    table[k].channel = WiFi.channel(i);
#ifdef HOMEWATCH_PC
    // Windows says how long ago it heard each one; the first sweep also lists older ones.
    table[k].band = WiFi.band(i);
    table[k].centerCh = wifiPcCenterChannel(i);
    table[k].widthMhz = wifiPcWidthMhz(i);
    uint32_t age = wifiPcAgeMs(i);
    table[k].lastSeenMs = age <= 3000 ? now : now - age;
#else
    table[k].band = 2;
    table[k].lastSeenMs = now;
#endif
    const auto *rec = (const wifi_ap_record_t *)WiFi.getScanInfoByIndex(i);
    if (rec) {
      table[k].auth = rec->authmode;
      table[k].pairwise = rec->pairwise_cipher;
      table[k].group = rec->group_cipher;
      table[k].wps = rec->wps;
    }
  }
  WiFi.scanDelete();
  int kept = 0;
  for (int k = 0; k < count; k++)
    if (now - table[k].lastSeenMs <= KEEP_MS) table[kept++] = table[k];
  count = kept;
}

}  // namespace

void wifiScanAcquire() { users++; }
void wifiScanRelease() {
  if (users > 0) users--;
  if (!users) {
    focus = 0;
#ifdef HOMEWATCH_PC
    wifiPcFastScans(false);
#endif
  }
}
void wifiScanFocus(uint8_t channel) {
#ifdef HOMEWATCH_PC
  wifiPcFastScans(channel != 0);  // Windows can't listen on one channel: it scans more often instead
#endif
  focus = channel <= 14 ? channel : 0;
}
bool wifiScanRunning() { return users > 0; }
void wifiScanPause(bool pause) { paused = pause; }
bool wifiScanPaused() { return paused; }
bool wifiScanIdle() { return !scanning; }
uint32_t wifiScanSweeps() { return sweeps; }
uint32_t wifiScanLastSweepMs() { return lastSweepMs; }
int wifiScanLastHeard() { return lastHeard; }

void wifiScanService(uint32_t now) {
  if (scanning) {
    int16_t n = WiFi.scanComplete();
    if (n >= 0) {
      merge(n, now);
      scanning = false;
      sweeps++;
      lastSweepMs = now;
      lastHeard = n;
    } else if (n == WIFI_SCAN_FAILED || now - startedMs > 15000) {
      scanning = false;
      lastSweepMs = now;
    }
    return;
  }
  // No new sweep while the frame listener (sniff.h) or a page's own scan has the radio.
  if (users > 0 && !paused && !sniffBusy() && (focus || now - lastSweepMs >= ALL_GAP_MS)) start();
}

int wifiScanSnapshot(ApInfo *out, int max, uint32_t maxAgeMs, bool filtered) {
  uint32_t now = millis();
  int n = 0, floor = minSignalDbm();
  for (int k = 0; k < count && n < max; k++) {
    const ApInfo &a = table[k];
    if (now - a.lastSeenMs > maxAgeMs) continue;
    if (filtered && ((settings.hideHidden && !a.ssid[0]) || a.rssi < floor)) continue;
    out[n++] = a;
  }
  std::sort(out, out + n, [](const ApInfo &a, const ApInfo &b) { return a.rssi > b.rssi; });
  return n;
}

const char *wifiAuthName(uint8_t a) {
  static const char *N[] = {"open", "WEP", "WPA", "WPA2", "WPA/WPA2", "WPA2-Enterprise", "WPA3", "WPA2/WPA3", "WAPI"};
  return a < sizeof N / sizeof N[0] ? N[a] : "?";
}

const char *wifiCipherName(uint8_t c) {
  static const char *N[] = {"none", "WEP40", "WEP104", "TKIP", "CCMP", "TKIP+CCMP", "CMAC", "SMS4", "GCMP", "GCMP-256"};
  return c < sizeof N / sizeof N[0] ? N[c] : "?";
}

void wifiChannelLabel(char *out, size_t n, const ApInfo &a) {
  if (a.band == 6) snprintf(out, n, "6G %d", a.channel);
  else snprintf(out, n, "ch %d", a.channel);
}

bool wifiScanFind(const uint8_t bssid[6], ApInfo &out) {
  for (int k = 0; k < count; k++)
    if (!memcmp(table[k].bssid, bssid, 6)) {
      out = table[k];
      return true;
    }
  return false;
}
