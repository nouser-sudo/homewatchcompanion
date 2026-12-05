// Page 2: nearby Bluetooth LE devices, strongest first, from the shared
// passive scanner (scan_ble.h): it only listens to advertisements, never
// sends scan requests, never advertises or connects. Names only show when a
// device puts one in its advertisement.
//   lower button: scroll

#include "pages.h"
#include "display.h"
#include "page_colors.h"
#include "settings.h"
#include "scan_ble.h"

namespace {

constexpr uint32_t SHOW_MS = 30000;  // list a device for 30 s after it was last heard
constexpr int MAX_ROWS = 64;
BleInfo devs[MAX_ROWS];
int devCount = 0, first = 0;
uint32_t lastDrawMs = 0, lastLogMs = 0;

void describe(const BleInfo &d, ListRow &r) {
  r.rssi = (int)lroundf(d.rssiAvg);
  r.mid[0] = 0;
  const char *maker = bleMakerName(d.company);
  if (d.name[0]) {
    snprintf(r.text, sizeof r.text, "%s", d.name);
    r.color = TFT_WHITE;
  } else {
    char a[18];
    if (settings.showAddresses) fmtAddr(a, sizeof a, d.addr);
    else snprintf(a, sizeof a, "(no name)");
    snprintf(r.text, sizeof r.text, "%s%s%s", a, maker ? "  " : "", maker ? maker : "");
    r.color = TFT_DARKGREY;
  }
  if (d.tracker != TRACKER_NONE) r.color = TFT_ORANGE;  // trackers stand out
  if (d.ownPhone) {  // the iPhone paired on the iPhone page: its changing address, recognised
    snprintf(r.text, sizeof r.text, "Your iPhone");
    r.color = TFT_GREEN;
  }
}

void draw(uint32_t now) {
  static ListRow rows[MAX_ROWS];
  for (int k = 0; k < devCount; k++) describe(devs[k], rows[k]);
  char title[32];
  snprintf(title, sizeof title, "Bluetooth  %d devices", devCount);
  if (first >= devCount) first = 0;
  drawList(title, "live", COLOR_BLUETOOTH, rows, devCount, first, 56, "Listening for advertisements...");
  pushFrame();
}

void enter() {
  bleScanAcquire();
  lastDrawMs = lastLogMs = 0;
  Serial.println("[screen] Bluetooth page");
}

void leave() { bleScanRelease(); }

void tick(uint32_t now, const Input &in) {
  bool dirty = false;
  if (in.lowerShort && devCount > LIST_ROWS) {
    first = first + LIST_ROWS >= devCount ? 0 : first + LIST_ROWS;
    Serial.printf("[screen] Bluetooth page: rows %d-%d of %d\n", first + 1, min(first + LIST_ROWS, devCount), devCount);
    dirty = true;
  }
  if ((in.lowerLong || in.lowerRepeat) && first > 0) {  // hold: back up, one row at a time
    first--;
    Serial.printf("[screen] Bluetooth page: rows %d-%d of %d\n", first + 1, min(first + LIST_ROWS, devCount), devCount);
    dirty = true;
  }
  if (dirty || now - lastDrawMs >= 500) {  // the list is live: refresh twice a second
    lastDrawMs = now;
    devCount = bleScanSnapshot(devs, MAX_ROWS, SHOW_MS, true);
    if (now - lastLogMs >= 5000) {
      lastLogMs = now;
      Serial.printf("[ble] %d devices (%lu adverts so far)\n", devCount, (unsigned long)bleScanAdverts());
      ListRow r;
      for (int k = 0; k < devCount && k < 12; k++) {
        describe(devs[k], r);
        Serial.printf("[ble] %2d. %4d dBm  %s%s%s\n", k + 1, r.rssi, r.text, devs[k].tracker ? "  TRACKER: " : "",
                      devs[k].tracker ? trackerName(devs[k].tracker) : "");
      }
    }
    draw(now);
  }
}

}  // namespace

const Page blePage = {"Bluetooth", enter, leave, tick, PAGE_MAIN};
