// Leak watch: what nearby devices give away about themselves and their owners
// without anyone asking. Two views (upper tap switches; each switch starts
// listening afresh, since the radio does one at a time):
//
// WiFi: the network names phones and laptops call out for. Devices ask "is
// <network I remember> here?" to reconnect quickly, and that leaks where
// they've been (home, work, a hotel) and lets a fake access point answer to
// the name. Modern phones mostly send nameless probes from made-up
// ("randomized") addresses, often a new one per probe; a device naming your
// home network, or using its real address, is the one to look at.
// Rows: a device using its real address gets its own row. Made-up addresses
// asking for the same names are one row ("3 random addresses"), since they're
// usually one phone changing its address.
//
// Bluetooth: devices broadcasting a personal name ("Sam's AirPods") or a
// fixed address (the same one every day, so the device can be followed from
// place to place; phones change theirs every few minutes). Handy for checking
// your own gadgets: rename them in their app, or turn off "discoverable".
//
// PASSIVE: the radio only listens (sniff.h, scan_ble.h).
//   upper tap: WiFi / Bluetooth   lower tap: scroll   hold: only leaks / all

#include <new>  // std::nothrow
#include <esp_heap_caps.h>
#include "security_pages.h"
#include "display.h"
#include "sniff.h"
#include "scan_ble.h"

namespace {

enum View : uint8_t { V_WIFI, V_BT };
View view = V_WIFI;
bool holdingSniff = false, holdingBle = false;

constexpr int VISIBLE = 4, ROW_H = 33, ROW_Y = 21;
ProbeDevice *devs = nullptr;  // ~7 KB: allocated once, lands in PSRAM
int count = 0;

struct Row {
  int rep;          // the most recently heard device of the row
  int members;      // addresses in it
  bool randomized, mine;
  int8_t rssi;      // strongest
  char names[96];
};
Row rows[PROBE_DEVICES];
int rowCount = 0, shown[PROBE_DEVICES], shownCount = 0, first = 0;
bool namedOnly = true;
uint32_t lastDrawMs = 0, lastLogMs = 0;
int loggedRows = -1;

bool leaksMine(const ProbeDevice &d) {
  for (int i = 0; i < d.ssidCount; i++)
    if (netsecIsMySsid(d.ssids[i])) return true;
  return false;
}

void namesOf(const ProbeDevice &d, char *out, size_t n) {
  out[0] = 0;
  for (int i = 0; i < d.ssidCount; i++) {
    strlcat(out, i ? ", " : "", n);
    strlcat(out, d.ssids[i], n);
  }
  if (d.ssidTotal > d.ssidCount) {
    char more[12];
    snprintf(more, sizeof more, " +%d", d.ssidTotal - d.ssidCount);
    strlcat(out, more, n);
  }
}

void refresh() {
  count = sniffProbes(devs, PROBE_DEVICES);  // most recent first
  rowCount = 0;
  for (int i = 0; i < count; i++) {
    const ProbeDevice &d = devs[i];
    char names[96];
    namesOf(d, names, sizeof names);
    int r = -1;
    if (d.randomized)
      for (int k = 0; k < rowCount && r < 0; k++)
        if (rows[k].randomized && !strcmp(rows[k].names, names)) r = k;
    if (r < 0) {
      r = rowCount++;
      Row &w = rows[r];
      w.rep = i;
      w.members = 0;
      w.randomized = d.randomized;
      w.mine = leaksMine(d);
      w.rssi = d.rssi;
      strlcpy(w.names, names, sizeof w.names);
    }
    rows[r].members++;
    rows[r].rssi = max(rows[r].rssi, d.rssi);
  }
  // Rows naming your network first, then real addresses that name networks,
  // then made-up ones that do, then the nameless.
  shownCount = 0;
  for (int pass = 0; pass < 4; pass++)
    for (int k = 0; k < rowCount; k++) {
      const Row &w = rows[k];
      bool named = w.names[0];
      int kind = w.mine ? 0 : named && !w.randomized ? 1 : named ? 2 : 3;
      if (kind == pass && (named || !namedOnly)) shown[shownCount++] = k;
    }
  if (first >= shownCount) first = 0;
}

void drawRow(const Row &w, int y, uint32_t now) {
  const ProbeDevice &d = devs[w.rep];
  char line[96], ago[12];
  frame.setTextFont(2);
  if (w.members > 1) snprintf(line, sizeof line, "%d random addresses", w.members);
  else snprintf(line, sizeof line, "%02X:%02X:%02X:%02X:%02X:%02X", d.mac[0], d.mac[1], d.mac[2], d.mac[3], d.mac[4], d.mac[5]);
  frame.setTextColor(w.mine ? TFT_ORANGE : TFT_WHITE);
  frame.drawString(line, 6, y);
  if (w.members == 1) {
    int x = 6 + frame.textWidth(line) + 8;
    frame.setTextColor(d.randomized ? TFT_DARKGREY : TFT_YELLOW);
    frame.drawString(d.randomized ? "random addr" : "real addr", x, y);
  }
  fmtDuration(ago, sizeof ago, (now - d.lastMs) / 1000);
  snprintf(line, sizeof line, "%d dBm  %s", w.rssi, ago);
  frame.setTextDatum(TR_DATUM);
  frame.setTextColor(TFT_DARKGREY);
  frame.drawString(line, SCREEN_W - 6, y);
  frame.setTextDatum(TL_DATUM);
  frame.setTextColor(w.mine ? TFT_ORANGE : w.names[0] ? TFT_LIGHTGREY : TFT_DARKGREY);
  drawClipped(w.names[0] ? w.names : "any network (no name given)", 16, y + 15, SCREEN_W - 22);
}

// ---- Bluetooth view ----
// What a device's address gives away: 2 fixed for life (a "public" address),
// 1 fixed until it restarts ("random static": earbuds, watches, sensors),
// 0 changes every few minutes (what phones and laptops do).
int addrFixed(const BleInfo &d) {
  if (d.addrType == 0) return 2;
  return (d.addr[0] & 0xC0) == 0xC0 ? 1 : 0;
}
// "Sam's AirPods", "SAM'S PHONE": a name with an owner in it.
bool personalName(const char *n) {
  for (const char *p = n + 1; *p; p++)
    if (*p == '\'' && (p[1] == 's' || p[1] == 'S') && (p[2] == ' ' || p[2] == 0)) return true;
  return false;
}
// Row kinds, most telling first: 0 personal name, 1 name + fixed address,
// 2 fixed address without a name, 3 name with a changing address. Devices
// with neither give nothing away and aren't listed.
enum BtKind : uint8_t { BT_PERSONAL, BT_NAMED_FIXED, BT_FIXED, BT_NAMED, BT_NOTHING };
BleInfo *ble = nullptr;  // ~14 KB snapshot, PSRAM
uint8_t btKind[BLE_MAX_DEVICES];
int btCount = 0, btShown[BLE_MAX_DEVICES], btShownCount = 0, btPersonal = 0, btNamedFixed = 0;

BtKind kindOf(const BleInfo &d) {
  bool named = d.name[0];
  int fixed = addrFixed(d);
  return named && personalName(d.name) ? BT_PERSONAL : named && fixed ? BT_NAMED_FIXED : fixed ? BT_FIXED : named ? BT_NAMED : BT_NOTHING;
}

void refreshBt() {
  btCount = ble ? bleScanSnapshot(ble, BLE_MAX_DEVICES, 120000, false) : 0;  // strongest first
  btShownCount = btPersonal = btNamedFixed = 0;
  for (int i = 0; i < btCount; i++) {
    btKind[i] = kindOf(ble[i]);
    btPersonal += btKind[i] == BT_PERSONAL;
    btNamedFixed += btKind[i] == BT_NAMED_FIXED;
  }
  for (int pass = BT_PERSONAL; pass < BT_NOTHING; pass++)
    for (int i = 0; i < btCount; i++)
      if (btKind[i] == pass && (pass <= BT_NAMED_FIXED || !namedOnly)) btShown[btShownCount++] = i;
  if (first >= btShownCount) first = 0;
}

void drawBtRow(int i, int y, uint32_t now) {
  const BleInfo &d = ble[i];
  BtKind k = (BtKind)btKind[i];
  char line[80], ago[12];
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);
  if (d.name[0]) strlcpy(line, d.name, sizeof line);
  else fmtAddr(line, sizeof line, d.addr);
  frame.setTextColor(k == BT_PERSONAL ? TFT_ORANGE : k == BT_NAMED_FIXED ? TFT_YELLOW : TFT_WHITE);
  drawClipped(line, 6, y, SCREEN_W - 100);
  fmtDuration(ago, sizeof ago, (now - d.lastSeenMs) / 1000);
  snprintf(line, sizeof line, "%d dBm  %s", d.rssi, ago);
  frame.setTextDatum(TR_DATUM);
  frame.setTextColor(TFT_DARKGREY);
  frame.drawString(line, SCREEN_W - 6, y);
  frame.setTextDatum(TL_DATUM);
  int fixed = addrFixed(d);
  const char *maker = bleMakerName(d.company);
  snprintf(line, sizeof line, "%s%s%s%s", k == BT_PERSONAL ? "says whose it is; " : "",
           fixed == 2 ? "fixed address" : fixed == 1 ? "same address until it restarts" : "changing address", maker ? ", " : "",
           maker ? maker : "");
  frame.setTextColor(k <= BT_NAMED_FIXED ? TFT_LIGHTGREY : TFT_DARKGREY);
  drawClipped(line, 16, y + 15, SCREEN_W - 22);
}

void drawBt(uint32_t now) {
  frame.fillSprite(TFT_BLACK);
  char right[40];
  snprintf(right, sizeof right, "BT  %d personal, %d fixed", btPersonal, btNamedFixed);
  drawHeader("Leak watch", right, btPersonal ? TFT_ORANGE : TFT_LIGHTGREY);
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);
  if (!btShownCount) {
    char line[64];
    frame.setTextColor(TFT_LIGHTGREY);
    if (btCount) snprintf(line, sizeof line, "%d devices heard, none give much away.", btCount);
    frame.drawString(btCount ? line : "Listening for Bluetooth... The board only listens.", 6, 40);
    frame.setTextColor(TFT_DARKGREY);
    if (btCount && namedOnly) frame.drawString("Hold the lower button to list all names.", 6, 60);
  }
  for (int i = 0; i < VISIBLE && first + i < btShownCount; i++) drawBtRow(btShown[first + i], ROW_Y + i * ROW_H, now);
  drawHints("WiFi", btShownCount > VISIBLE ? (namedOnly ? "scroll, hold: all" : "scroll, hold: leaks")
                                           : (namedOnly ? "hold: all" : "hold: leaks"));
  pushFrame();
}

void logBt() {
  Serial.printf("[leaks] Bluetooth: %d devices, %d personal names, %d named with a fixed address\n", btCount, btPersonal,
                btNamedFixed);
  for (int i = 0; i < btShownCount; i++) {
    const BleInfo &d = ble[btShown[i]];
    char a[18];
    fmtAddr(a, sizeof a, d.addr);
    static const char *KIND[] = {"PERSONAL", "named+fixed", "fixed", "named"};
    Serial.printf("[leaks]   %s %s (%s, %s, %d dBm)\n", KIND[btKind[btShown[i]]], d.name[0] ? d.name : "-", a,
                  addrFixed(d) == 2 ? "public" : addrFixed(d) ? "static" : "private", d.rssi);
  }
}

void draw(uint32_t now) {
  frame.fillSprite(TFT_BLACK);
  char right[40];
  int named = 0;
  bool mine = false;
  for (int k = 0; k < rowCount; k++) {
    named += rows[k].names[0] != 0;
    mine |= rows[k].mine;
  }
  snprintf(right, sizeof right, "WiFi  %d addr, %d named", count, named);
  drawHeader("Leak watch", right, mine ? TFT_ORANGE : TFT_LIGHTGREY);
  frame.setTextFont(2);
  if (!shownCount) {
    frame.setTextColor(TFT_LIGHTGREY);
    frame.drawString(count            ? "Only nameless probes so far (good: no names leaked)."
                     : SNIFF_POSSIBLE ? "Listening... The board only listens."
                                      : "Leak watch needs the board.", 6, 40);
    frame.setTextColor(TFT_DARKGREY);
    if (sniffNote()[0]) frame.drawString(sniffNote(), 6, 60);
    else if (count && namedOnly) frame.drawString("Hold the lower button to list those too.", 6, 60);
  }
  for (int i = 0; i < VISIBLE && first + i < shownCount; i++) drawRow(rows[shown[first + i]], ROW_Y + i * ROW_H, now);
  drawHints("Bluetooth", shownCount > VISIBLE ? (namedOnly ? "scroll, hold: all" : "scroll, hold: named")
                                              : (namedOnly ? "hold: all" : "hold: named"));
  pushFrame();
}

// The radio does one thing at a time: the WiFi listener or the Bluetooth scan.
void holdRadio(bool on) {
  bool wantSniff = on && view == V_WIFI, wantBle = on && view == V_BT;
  if (holdingSniff && !wantSniff) sniffRelease(), holdingSniff = false;
  if (holdingBle && !wantBle) bleScanRelease(), holdingBle = false;
  if (wantSniff && !holdingSniff) sniffAcquire(SNIFF_PROBES), holdingSniff = true;
  if (wantBle && !holdingBle) bleScanAcquire(), holdingBle = true;
}

void enter() {
  if (!devs) devs = new (std::nothrow) ProbeDevice[PROBE_DEVICES];
  if (!ble) ble = (BleInfo *)heap_caps_calloc(BLE_MAX_DEVICES, sizeof(BleInfo), MALLOC_CAP_SPIRAM);
  first = 0;
  lastDrawMs = 0;
  loggedRows = -1;
  holdRadio(true);
  Serial.printf("[screen] Leak watch (%s)\n", view == V_WIFI ? "WiFi" : "Bluetooth");
}

void leave() { holdRadio(false); }

void tick(uint32_t now, const Input &in) {
  if (!devs) return;
  if (in.upperShort) {
    view = view == V_WIFI ? V_BT : V_WIFI;
    first = 0;
    loggedRows = -1;
    holdRadio(true);
    Serial.printf("[ui] Leak watch: %s\n", view == V_WIFI ? "WiFi" : "Bluetooth");
  }
  int n = view == V_WIFI ? shownCount : btShownCount;
  if (in.lowerShort && n > VISIBLE) first = first + VISIBLE >= n ? 0 : first + VISIBLE;
  if (in.lowerLong) {
    namedOnly = !namedOnly;
    first = 0;
    loggedRows = -1;
    Serial.printf("[ui] Leak watch: %s\n", namedOnly ? "only leaks" : "all rows");
  }
  if (now - lastDrawMs < 300 && !in.any()) return;
  lastDrawMs = now;
  if (view == V_BT) {
    refreshBt();
    if (btShownCount != loggedRows && now - lastLogMs > 5000) {
      loggedRows = btShownCount;
      lastLogMs = now;
      logBt();
    }
    return drawBt(now);
  }
  refresh();
  if (rowCount != loggedRows && now - lastLogMs > 5000) {
    loggedRows = rowCount;
    lastLogMs = now;
    if (!SNIFF_POSSIBLE) Serial.println("[leaks] WiFi: not heard (the PC version can't listen: needs the board)");
    else Serial.printf("[leaks] WiFi: %d addresses in %d rows, %lu probes, %lu dropped\n", count, rowCount,
                       (unsigned long)sniffProbeFrames(), (unsigned long)sniffDropped());
    for (int i = 0; i < shownCount; i++) {
      const Row &w = rows[shown[i]];
      const ProbeDevice &d = devs[w.rep];
      Serial.printf("[leaks] WiFi:   %s%d address%s (%s, %d dBm): %s\n", w.mine ? "YOUR NETWORK " : "", w.members,
                    w.members == 1 ? "" : "es", w.randomized ? "random" : "REAL", w.rssi,
                    w.names[0] ? w.names : "any network");
      (void)d;
    }
  }
  draw(now);
}

}  // namespace

const Page probePage = {"Leak watch", enter, leave, tick, 0};
