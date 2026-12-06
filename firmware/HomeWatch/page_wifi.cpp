// Page 1: nearby WiFi access points, strongest first, from the shared passive
// scanner (scan_wifi.h): it only listens for beacons, never sends anything.
//   lower button: scroll

#include "pages.h"
#include "display.h"
#include "page_colors.h"
#include "scan_wifi.h"

namespace {

constexpr uint32_t SHOW_MS = 20000;  // list an AP for 20 s after it was last heard
ApInfo aps[WIFI_MAX_APS];
int apCount = 0, first = 0;
uint32_t seenSweeps = 0, lastDrawMs = 0;

void describe(const ApInfo &a, ListRow &r) {
  r.rssi = a.rssi;
  wifiChannelLabel(r.mid, sizeof r.mid, a);  // "ch 6", "ch 36", "6G 37"
  if (a.ssid[0]) {
    printableCopy(r.text, sizeof r.text, a.ssid);
    r.color = TFT_WHITE;
  } else {
    snprintf(r.text, sizeof r.text, "(hidden) %02X:%02X:%02X:%02X:%02X:%02X", a.bssid[0], a.bssid[1], a.bssid[2],
             a.bssid[3], a.bssid[4], a.bssid[5]);
    r.color = TFT_DARKGREY;
  }
}

void draw(uint32_t now) {
  static ListRow rows[WIFI_MAX_APS];
  for (int k = 0; k < apCount; k++) describe(aps[k], rows[k]);
  char title[32], right[24];
  bool any = wifiScanSweeps() > 0;
  snprintf(title, sizeof title, any ? "WiFi  %d networks" : "WiFi", apCount);
  if (!any) snprintf(right, sizeof right, "listening...");
  else snprintf(right, sizeof right, "%lus ago", (unsigned long)((now - wifiScanLastSweepMs()) / 1000));
  if (first >= apCount) first = 0;
#ifdef HOMEWATCH_PC
  constexpr int TEXT_X = 104;  // room for "ch 149", "6G 233"
#else
  constexpr int TEXT_X = 96;
#endif
  drawList(title, right, COLOR_WIFI, rows, apCount, first, TEXT_X,
           any ? "No access points heard." : "Listening for beacons...");
  pushFrame();
}

void refresh(uint32_t now) {
  apCount = wifiScanSnapshot(aps, WIFI_MAX_APS, SHOW_MS, true);
  if (wifiScanSweeps() != seenSweeps) {
    seenSweeps = wifiScanSweeps();
#ifdef HOMEWATCH_PC
    int perBand[3] = {0, 0, 0};
    for (int k = 0; k < apCount; k++) perBand[aps[k].band == 6 ? 2 : aps[k].band == 5 ? 1 : 0]++;
    Serial.printf("[wifi] sweep %lu heard %d; listing %d networks (2.4 GHz %d, 5 GHz %d, 6 GHz %d)\n",
                  (unsigned long)seenSweeps, wifiScanLastHeard(), apCount, perBand[0], perBand[1], perBand[2]);
#else
    Serial.printf("[wifi] sweep %lu heard %d; listing %d networks\n", (unsigned long)seenSweeps, wifiScanLastHeard(), apCount);
#endif
    ListRow r;
    for (int k = 0; k < apCount; k++) {
      describe(aps[k], r);
#ifdef HOMEWATCH_PC
      Serial.printf("[wifi] %2d. %4d dBm  %-6s  %s\n", k + 1, r.rssi, r.mid, r.text);
#else
      Serial.printf("[wifi] %2d. %4d dBm  ch %2d  %s\n", k + 1, r.rssi, aps[k].channel, r.text);
#endif
    }
  }
  draw(now);
}

void enter() {
  wifiScanAcquire();
  wifiScanFocus(0);
  seenSweeps = 0;
  lastDrawMs = 0;
  Serial.println("[screen] WiFi page");
}

void leave() { wifiScanRelease(); }

void tick(uint32_t now, const Input &in) {
  bool dirty = false;
  if (in.lowerShort && apCount > LIST_ROWS) {
    first = first + LIST_ROWS >= apCount ? 0 : first + LIST_ROWS;
    Serial.printf("[screen] WiFi page: rows %d-%d of %d\n", first + 1, min(first + LIST_ROWS, apCount), apCount);
    dirty = true;
  }
  if ((in.lowerLong || in.lowerRepeat) && first > 0) {  // hold: back up, one row at a time
    first--;
    Serial.printf("[screen] WiFi page: rows %d-%d of %d\n", first + 1, min(first + LIST_ROWS, apCount), apCount);
    dirty = true;
  }
  if (dirty || wifiScanSweeps() != seenSweeps || now - lastDrawMs > 500) {
    lastDrawMs = now;
    refresh(now);
  }
}

}  // namespace

const Page wifiPage = {"WiFi", enter, leave, tick, PAGE_MAIN};
