// Proximity finder: pick one WiFi access point or Bluetooth device, then walk
// around with the board. The closer you get, the stronger its signal (the
// number gets nearer to 0), so "warmer" means you're getting closer.
// It only reads the shared PASSIVE scanners (scan_wifi.h, scan_ble.h):
// nothing is sent to the device you're looking for.
//
// Step 1, the list: everything heard, strongest first (W = WiFi, B = Bluetooth).
//   lower: next   hold lower: previous   upper: track the selected one
// Step 2, tracking: a big signal number, a bar, the last minute as a graph,
// and "warmer" / "colder" / "steady" (the last 3 s against the 3 s before).
//   upper or lower: back to the list
//
// While tracking, only the scanner the target needs keeps running, so it gets
// as much radio time as possible. A WiFi target gets the WiFi scanner focused
// on its channel: several readings a second instead of one every ~5 s.
//
// Hidden cameras hands Finder a third kind of target (finderTrackHeard): a
// transmitter its listen-only check heard, such as a camera's WiFi chip. The
// listener (sniff.h) stays on that one channel and reads every frame it
// sends. Any tap goes back to Hidden cameras' list, with what it heard kept.

#include <new>  // std::nothrow
#include "scanner_pages.h"
#include "security_pages.h"  // camerasResume
#include "display.h"
#include "page_colors.h"
#include "settings.h"
#include "scan_wifi.h"
#include "scan_ble.h"
#include "sniff.h"

namespace {

// ---- settings for this page ----
constexpr uint32_t LIST_SHOW_MS = 30000;     // list what was heard in the last 30 s
constexpr uint32_t LIST_REFRESH_MS = 2000;   // re-sort the list every 2 s (faster would make it jump about)
constexpr int ROWS = 8;                      // list rows on screen
constexpr uint32_t FRAME_MS = 100;           // tracking screen: 10 frames a second
constexpr int GRAPH_SECONDS = 60;            // the graph shows the last minute, one point a second
constexpr uint32_t QUIET_MS = 3000;          // say "not heard for ..." after this long
constexpr uint32_t REFIND_MS = 15000;        // WiFi target silent this long: sweep all channels to find it again
constexpr float TREND_DB = 3;                // "warmer"/"colder" needs this much change; less is "steady"
constexpr float SIGNAL_TOP = -30, SIGNAL_BOTTOM = -100;  // scale of the bar and the graph (dBm)
constexpr uint16_t HEADER_COLOR = TFT_GOLD;

enum Kind : uint8_t { KIND_WIFI, KIND_BLE, KIND_HEARD };  // HEARD: from Hidden cameras' listener

// Our copies of the scanner tables (about 10 KB). Allocated once with "new":
// allocations over 4 KB land in the board's big PSRAM, not its small internal RAM.
struct Tables {
  ApInfo aps[WIFI_MAX_APS];
  BleInfo devs[BLE_MAX_DEVICES];
};
Tables *t = nullptr;
int apCount = 0, devCount = 0;

// ---- step 1: the list ----
// The list in display order, strongest first. Each item says which table it
// is in and where, so nothing is copied twice.
struct Item {
  Kind kind;
  uint8_t index;  // position in t->aps or t->devs
};
Item items[WIFI_MAX_APS + BLE_MAX_DEVICES];
int itemCount = 0;
int sel = 0, top = 0;  // selected row, first row on screen
// The cursor follows a DEVICE, not a row number, so it stays on the same
// device when the list is re-sorted.
Kind selKind = KIND_WIFI;
uint8_t selAddr[6];
bool haveSel = false;
uint32_t listRefreshedMs = 0;

// ---- step 2: tracking ----
struct Target {
  Kind kind;
  uint8_t addr[6];
  uint8_t channel;  // WiFi and heard
  char label[48];
  uint16_t color;   // the label's colour
};
Target target;
bool tracking = false;
bool pendingHeard = false;  // finderTrackHeard() was called: start on that target
bool holdingSniff = false;  // the listener, while tracking a heard target
float perSecond[GRAPH_SECONDS];  // ring buffer: average dBm of each second, NAN = not heard that second
int secNext = 0;                 // where the next second goes
float secSum = 0;                // readings in the second being collected now
int secCount = 0;
uint32_t secStartMs = 0;
float level = NAN;            // smoothed signal for the big number (NAN = no reading yet)
uint32_t lastStamp = 0;       // tells a new reading from one we've already used
uint32_t lastHeardMs = 0;     // when the target was last heard
bool refinding = false;       // WiFi: sweeping all channels to find the target again
const char *shownTrend = "";
bool wasQuiet = false;
uint32_t lastFrameMs = 0, lastLogMs = 0;
bool redrawNow = true;

bool holdingWifi = false, holdingBle = false;  // which scanners this page holds right now

// Holds exactly the scanners we need and lets go of the others.
void holdScanners(bool wifi, bool ble) {
  if (wifi && !holdingWifi) wifiScanAcquire();
  if (!wifi && holdingWifi) wifiScanRelease();
  if (ble && !holdingBle) bleScanAcquire();
  if (!ble && holdingBle) bleScanRelease();
  holdingWifi = wifi;
  holdingBle = ble;
}

// ---- describing list items ----
const uint8_t *itemAddr(const Item &it) { return it.kind == KIND_WIFI ? t->aps[it.index].bssid : t->devs[it.index].addr; }

int itemRssi(const Item &it) {
  return it.kind == KIND_WIFI ? t->aps[it.index].rssi : (int)lroundf(t->devs[it.index].rssiAvg);
}

uint16_t itemColor(const Item &it) {
  if (it.kind == KIND_WIFI) return COLOR_WIFI;  // the WiFi and Bluetooth pages' colours (page_colors.h)
  return t->devs[it.index].tracker != TRACKER_NONE ? TFT_ORANGE : COLOR_BLUETOOTH;
}

void itemLabel(const Item &it, char *out, size_t n) {
  char addr[18];
  if (it.kind == KIND_WIFI) {
    const ApInfo &a = t->aps[it.index];
    if (a.ssid[0]) {
      char ssid[33];
      printableCopy(ssid, sizeof ssid, a.ssid);
      snprintf(out, n, "%s  ch %d", ssid, a.channel);
    } else {
      fmtAddr(addr, sizeof addr, a.bssid);
      snprintf(out, n, "(hidden) %s  ch %d", addr, a.channel);
    }
    return;
  }
  const BleInfo &d = t->devs[it.index];
  const char *what = d.tracker != TRACKER_NONE ? trackerName(d.tracker) : bleMakerName(d.company);
  if (settings.showAddresses) fmtAddr(addr, sizeof addr, d.addr);
  else snprintf(addr, sizeof addr, "(no name)");
  if (d.ownPhone) snprintf(out, n, "Your iPhone");  // recognised from pairing
  else if (d.name[0]) snprintf(out, n, "%s%s%s", d.name, what ? "  " : "", what ? what : "");
  else snprintf(out, n, "%s%s%s", addr, what ? "  " : "", what ? what : "");
}

// Moves the cursor to row k (wrapping round) and remembers which device that is.
void moveCursor(int k) {
  if (itemCount == 0) {
    haveSel = false;
    sel = top = 0;
    return;
  }
  sel = (k % itemCount + itemCount) % itemCount;
  selKind = items[sel].kind;
  memcpy(selAddr, itemAddr(items[sel]), 6);
  haveSel = true;
  if (sel < top) top = sel;  // scroll so the cursor stays on screen
  if (sel >= top + ROWS) top = sel - ROWS + 1;
}

void refreshList(uint32_t now) {
  listRefreshedMs = now;
  apCount = wifiScanSnapshot(t->aps, WIFI_MAX_APS, LIST_SHOW_MS, false);  // false: no Settings filters
  devCount = bleScanSnapshot(t->devs, BLE_MAX_DEVICES, LIST_SHOW_MS, false);
  // Both lists are already strongest first; "merge" them into one: each step
  // takes whichever of the two next candidates is stronger.
  itemCount = 0;
  int i = 0, j = 0;
  while (i < apCount || j < devCount) {
    bool takeAp = i < apCount && (j >= devCount || t->aps[i].rssi >= t->devs[j].rssiAvg);
    if (takeAp) items[itemCount++] = {KIND_WIFI, (uint8_t)i++};
    else items[itemCount++] = {KIND_BLE, (uint8_t)j++};
  }
  // Put the cursor back on the device it was on, wherever that moved to.
  int k = min(sel, max(0, itemCount - 1));
  if (haveSel)
    for (int r = 0; r < itemCount; r++)
      if (items[r].kind == selKind && !memcmp(itemAddr(items[r]), selAddr, 6)) {
        k = r;
        break;
      }
  if (top > max(0, itemCount - ROWS)) top = max(0, itemCount - ROWS);
  moveCursor(k);
}

void logSelection() {
  if (!haveSel) return;
  char label[48];
  itemLabel(items[sel], label, sizeof label);
  Serial.printf("[screen] Finder: > %d/%d  %s %4d dBm  %s\n", sel + 1, itemCount, items[sel].kind == KIND_WIFI ? "W" : "B",
                itemRssi(items[sel]), label);
}

void drawListScreen() {
  frame.fillSprite(TFT_BLACK);
  char right[24];
  snprintf(right, sizeof right, "%d heard", itemCount);
  drawHeader("Finder: pick one", right, HEADER_COLOR);
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);
  if (itemCount == 0) {
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString("Listening for WiFi and Bluetooth...", 8, 70);
  }
  for (int r = 0; r < ROWS && top + r < itemCount; r++) {
    const Item &it = items[top + r];
    int y = 20 + r * 16;
    if (top + r == sel) frame.fillRoundRect(1, y, SCREEN_W - 8, 16, 3, 0x1A5F);
    frame.setTextColor(itemColor(it));
    frame.drawString(it.kind == KIND_WIFI ? "W" : "B", 6, y);
    char num[8];
    snprintf(num, sizeof num, "%d", itemRssi(it));
    frame.setTextColor(TFT_LIGHTGREY);
    frame.setTextDatum(TR_DATUM);
    frame.drawString(num, 46, y);
    frame.setTextDatum(TL_DATUM);
    char label[48];
    itemLabel(it, label, sizeof label);
    frame.setTextColor(TFT_WHITE);
    drawClipped(label, 54, y, SCREEN_W - 54 - 10);
  }
  if (itemCount > ROWS) {  // scrollbar on the right edge
    int trackH = ROWS * 16;
    int barH = max(8, trackH * ROWS / itemCount);
    int barY = 20 + (trackH - barH) * top / max(1, itemCount - ROWS);
    frame.fillRect(SCREEN_W - 3, 20, 3, trackH, 0x2104);
    frame.fillRect(SCREEN_W - 3, barY, 3, barH, TFT_LIGHTGREY);
  }
  frame.setTextFont(1);
  frame.setTextColor(COLOR_WIFI);
  frame.drawString("W = WiFi", 4, 158);
  frame.setTextColor(COLOR_BLUETOOTH);
  frame.drawString("B = Bluetooth", 64, 158);
  drawHints("track", "next");
  pushFrame();
}

// ---- tracking ----

// The graph, the smoothing and the trend start over for a new target.
void resetTracking(uint32_t now, float startLevel, uint32_t seenMs) {
  for (int i = 0; i < GRAPH_SECONDS; i++) perSecond[i] = NAN;
  secNext = 0;
  secSum = 0;
  secCount = 0;
  secStartMs = now;
  level = startLevel;
  lastHeardMs = seenMs;
  refinding = false;
  shownTrend = "";
  wasQuiet = false;
  tracking = true;
  redrawNow = true;
}

// A transmitter Hidden cameras heard: the listener stays on its channel and
// reads every frame it sends (the scanners stay off: the radio is the listener's).
void startHeard(uint32_t now) {
  pendingHeard = false;
  holdScanners(false, false);
  sniffTrack(target.addr);
  sniffLockChannel(target.channel);
  lastStamp = 0;
  resetTracking(now, NAN, 0);
  Serial.printf("[screen] Finder: tracking %s heard on channel %d (listener stays on it)\n", target.label, target.channel);
}

// Back to Hidden cameras' list, which keeps what it heard: it takes the
// listener over before Finder lets go, so the listener never stops.
void handBackHeard() {
  sniffTrack(nullptr);
  sniffLockChannel(0);
  camerasResume();
  if (holdingSniff) sniffRelease(), holdingSniff = false;
  tracking = false;
  Serial.println("[screen] Finder: back to Hidden cameras");
  openPage(&camerasPage);
}

void startTracking(uint32_t now) {
  const Item &it = items[sel];
  target.kind = it.kind;
  memcpy(target.addr, itemAddr(it), 6);
  itemLabel(it, target.label, sizeof target.label);
  target.color = TFT_WHITE;
  uint32_t seenMs;
  if (it.kind == KIND_WIFI) {
    const ApInfo &a = t->aps[it.index];
    target.channel = a.channel;
    seenMs = a.lastSeenMs;
    lastStamp = a.lastSeenMs;  // wait for a NEW reading
    holdScanners(true, false);
    wifiScanFocus(a.channel);  // listen only on its channel: several readings a second
  } else {
    const BleInfo &d = t->devs[it.index];
    target.channel = 0;
    seenMs = d.lastSeenMs;
    lastStamp = d.adverts;
    holdScanners(false, true);
  }
  resetTracking(now, (float)itemRssi(it), seenMs);  // start from what the list showed
  if (it.kind == KIND_WIFI)
    Serial.printf("[screen] Finder: tracking WiFi %s (channel %d, scanner focused on it)\n", target.label, target.channel);
  else Serial.printf("[screen] Finder: tracking Bluetooth %s\n", target.label);
}

void backToList(uint32_t now) {
  tracking = false;
  wifiScanFocus(0);          // all channels again
  holdScanners(true, true);  // the list needs both scanners
  refreshList(now);
  redrawNow = true;
  Serial.printf("[screen] Finder: list, %d heard\n", itemCount);
  logSelection();
}

// Looks the target up in the scanner's table and takes any new reading.
void readTarget() {
  int rssi;
  uint32_t stamp, seenMs;
  if (target.kind == KIND_WIFI) {
    ApInfo a;
    if (!wifiScanFind(target.addr, a)) return;
    stamp = a.lastSeenMs;  // changes each time a sweep hears it
    seenMs = a.lastSeenMs;
    rssi = a.rssi;
    if (stamp != lastStamp && (refinding || a.channel != target.channel)) {
      // Heard again (or it moved channel): focus on its channel again.
      if (refinding) Serial.printf("[screen] Finder: found it again on channel %d\n", a.channel);
      target.channel = a.channel;
      wifiScanFocus(a.channel);
      refinding = false;
    }
  } else if (target.kind == KIND_HEARD) {
    int8_t r;
    uint32_t at, frames;
    if (!sniffTrackReading(r, at, frames)) return;
    stamp = frames;  // counts the frames it sent
    seenMs = at;
    rssi = r;
  } else {
    BleInfo d;
    if (!bleScanFind(target.addr, d)) return;
    stamp = d.adverts;  // counts the device's advertisements
    seenMs = d.lastSeenMs;
    rssi = d.rssi;  // the latest single reading (the scanner's own average is slower)
  }
  if (stamp == lastStamp) return;  // nothing new since last time
  lastStamp = stamp;
  lastHeardMs = seenMs;
  // Smooth the big number a little: readings jump about by several dB.
  level = isnan(level) ? rssi : level + (rssi - level) * 0.35f;
  secSum += rssi;
  secCount++;
}

// How long the target has been silent, in ms. The Bluetooth scanner stamps
// lastSeenMs from its own task, so it can be a moment AFTER our `now`: the
// signed difference turns that into 0 instead of a huge unsigned number.
uint32_t silentMs(uint32_t now) {
  int32_t d = (int32_t)(now - lastHeardMs);
  return d > 0 ? (uint32_t)d : 0;
}

// Closes each finished second: its average goes into the graph's ring buffer.
void closeSeconds(uint32_t now) {
  while (now - secStartMs >= 1000) {
    perSecond[secNext] = secCount ? secSum / secCount : NAN;
    secNext = (secNext + 1) % GRAPH_SECONDS;
    secSum = 0;
    secCount = 0;
    secStartMs += 1000;
  }
}

// Average of the per-second values from `from` to `to` seconds ago
// (1 = the last finished second). NAN if none of them heard anything.
float averageAgo(int from, int to) {
  float sum = 0;
  int n = 0;
  for (int s = from; s <= to; s++) {
    float v = perSecond[(secNext - s + GRAPH_SECONDS) % GRAPH_SECONDS];
    if (!isnan(v)) {
      sum += v;
      n++;
    }
  }
  return n ? sum / n : NAN;
}

// Stronger signal = closer = "warmer", like the hide-and-seek game.
const char *trendWord() {
  float recent = averageAgo(1, 3), before = averageAgo(4, 6);
  if (isnan(recent) || isnan(before)) return "...";
  if (recent - before >= TREND_DB) return "warmer";
  if (before - recent >= TREND_DB) return "colder";
  return "steady";
}

uint16_t signalColor(float dbm) {
  return dbm >= -55 ? TFT_GREEN : dbm >= -70 ? TFT_YELLOW : dbm >= -85 ? TFT_ORANGE : TFT_RED;
}

void drawTrackScreen(uint32_t now) {
  frame.fillSprite(TFT_BLACK);
  char buf[48];
  if (target.kind == KIND_WIFI) {
    if (refinding) snprintf(buf, sizeof buf, "WiFi, all channels");
    else snprintf(buf, sizeof buf, "WiFi ch %d", target.channel);
  } else if (target.kind == KIND_HEARD) {
    snprintf(buf, sizeof buf, "heard, ch %d", target.channel);
  } else {
    snprintf(buf, sizeof buf, "Bluetooth");
  }
  drawHeader("Finder", buf, HEADER_COLOR);
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);
  frame.setTextColor(target.color);
  drawClipped(target.label, 6, 20, SCREEN_W - 12);

  bool quiet = silentMs(now) > QUIET_MS;
  // The big number. Font 6 has only digits and - . : so "dBm" is in font 2.
  if (isnan(level)) snprintf(buf, sizeof buf, "--");
  else snprintf(buf, sizeof buf, "%d", (int)lroundf(level));
  frame.setTextFont(6);
  frame.setTextColor(quiet ? TFT_DARKGREY : TFT_WHITE);
  frame.drawString(buf, 8, 38);
  int w = frame.textWidth(buf);
  frame.setTextFont(2);
  frame.drawString("dBm", 14 + w, 68);

  // Warmer / colder, or how long it has been silent.
  const char *word = trendWord();
  if (quiet) {
    fmtDuration(buf, sizeof buf, silentMs(now) / 1000);
    frame.setTextFont(4);
    frame.setTextColor(TFT_RED);
    frame.drawString("not heard", 160, 40);
    frame.setTextFont(2);
    char line[56];
    if (lastHeardMs) snprintf(line, sizeof line, "for %s", buf);
    else snprintf(line, sizeof line, "yet");  // a heard target before its first frame
    frame.drawString(line, 160, 66);
  } else {
    frame.setTextFont(4);
    frame.setTextColor(!strcmp(word, "warmer") ? TFT_ORANGE : !strcmp(word, "colder") ? TFT_SKYBLUE : TFT_LIGHTGREY);
    frame.drawString(word, 160, 40);
    frame.setTextFont(2);
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString("stronger = closer", 160, 66);
  }

  // The bar: empty at -100 dBm, full at -30 dBm.
  const int bx = 8, by = 88, bw = SCREEN_W - 16, bh = 9;
  frame.drawRect(bx, by, bw, bh, 0x4208);
  if (!isnan(level)) {
    float k = constrain((level - SIGNAL_BOTTOM) / (SIGNAL_TOP - SIGNAL_BOTTOM), 0.0f, 1.0f);
    frame.fillRect(bx + 1, by + 1, (int)((bw - 2) * k), bh - 2, quiet ? TFT_DARKGREY : signalColor(level));
  }

  // The last minute, oldest on the left. Copy the ring buffer out in time order.
  float ordered[GRAPH_SECONDS];
  for (int i = 0; i < GRAPH_SECONDS; i++) ordered[i] = perSecond[(secNext + i) % GRAPH_SECONDS];
  const int gx = 8, gy = 101, gw = SCREEN_W - 16, gh = 46;
  drawGraph(gx, gy, gw, gh, ordered, GRAPH_SECONDS, SIGNAL_BOTTOM, SIGNAL_TOP, TFT_GOLD);
  frame.setTextFont(1);
  frame.setTextColor(TFT_DARKGREY);
  frame.drawString("last minute", gx + 3, gy + 3);
  frame.setTextDatum(TR_DATUM);
  frame.drawString("-30", gx + gw - 3, gy + 3);
  frame.drawString("-100", gx + gw - 3, gy + gh - 10);
  frame.setTextDatum(TL_DATUM);

  // Small print at the bottom.
  if (target.kind == KIND_BLE) {
    frame.drawString("Phones change their Bluetooth", 4, 151);
    frame.drawString("address every ~15 min.", 4, 160);
  } else if (refinding) {
    frame.drawString("Not heard for a while: sweeping", 4, 151);
    frame.drawString("all channels to find it again.", 4, 160);
  } else if (target.kind == KIND_HEARD && !lastHeardMs) {
    char line[48];
    snprintf(line, sizeof line, "Waiting to hear it on channel %d.", target.channel);
    frame.drawString(line, 4, 151);
    frame.drawString("It only shows up while it sends.", 4, 160);
  } else {
    frame.drawString("Walk around: the number gets", 4, 151);
    frame.drawString("nearer to 0 as you get closer.", 4, 160);
  }
  const char *back = target.kind == KIND_HEARD ? "cameras" : "list";
  drawHints(back, back);
  pushFrame();
}

void logTracking(uint32_t now, bool quiet) {
  const char *word = trendWord();
  bool changed = (word != shownTrend) || (quiet != wasQuiet);
  if (!changed && now - lastLogMs < 5000) return;
  lastLogMs = now;
  shownTrend = word;
  wasQuiet = quiet;
  if (quiet && !lastHeardMs) Serial.println("[screen] Finder: waiting to hear it");
  else if (quiet) Serial.printf("[screen] Finder: not heard for %lus\n", (unsigned long)(silentMs(now) / 1000));
  else if (isnan(level)) Serial.println("[screen] Finder: waiting for a reading");
  else Serial.printf("[screen] Finder: %d dBm, %s\n", (int)lroundf(level), word);
}

void tickTracking(uint32_t now, const Input &in) {
  if (in.upperShort || in.lowerShort) {
    if (target.kind == KIND_HEARD) handBackHeard();
    else backToList(now);
    return;
  }
  readTarget();
  closeSeconds(now);
  // A WiFi target that has gone silent may have moved to another channel:
  // sweep all channels until it's heard again (then readTarget refocuses).
  if (target.kind == KIND_WIFI && !refinding && silentMs(now) > REFIND_MS) {
    refinding = true;
    wifiScanFocus(0);
    Serial.println("[screen] Finder: not heard for 15 s, sweeping all channels");
  }
  if (!redrawNow && now - lastFrameMs < FRAME_MS) return;
  redrawNow = false;
  lastFrameMs = now;
  logTracking(now, silentMs(now) > QUIET_MS);
  drawTrackScreen(now);
}

void tickList(uint32_t now, const Input &in) {
  bool moved = false;
  if (in.lowerShort) {
    moveCursor(sel + 1);
    moved = true;
  }
  if (in.lowerLong || in.lowerRepeat) {  // keep holding: on up, one at a time
    moveCursor(sel - 1);
    moved = true;
  }
  if (moved) {
    logSelection();
    redrawNow = true;
  }
  if (in.upperShort && haveSel) {
    startTracking(now);
    return;
  }
  if (now - listRefreshedMs >= LIST_REFRESH_MS) {
    refreshList(now);
    redrawNow = true;
  }
  if (redrawNow) {
    redrawNow = false;
    drawListScreen();
  }
}

void drawNoMemory() {
  frame.fillSprite(TFT_BLACK);
  drawHeader("Finder", "", HEADER_COLOR);
  frame.setTextFont(2);
  frame.setTextColor(TFT_RED);
  frame.drawString("Not enough memory for the finder.", 8, 70);
  pushFrame();
}

void enter() {
  holdingWifi = holdingBle = false;
  if (pendingHeard) {  // from Hidden cameras: straight to tracking (no tables needed)
    startHeard(millis());
    return;
  }
  if (!t) t = new (std::nothrow) Tables;  // nullptr if there's no room
  if (!t) {
    Serial.println("[screen] Finder: not enough memory");
    drawNoMemory();
    return;
  }
  tracking = false;
  haveSel = false;
  sel = top = 0;
  holdingWifi = holdingBle = false;
  wifiScanFocus(0);
  holdScanners(true, true);
  refreshList(millis());
  redrawNow = true;
  Serial.printf("[screen] Finder: list, %d heard (lower: next, hold lower: previous, upper: track)\n", itemCount);
  logSelection();
}

void leave() {
  wifiScanFocus(0);  // give the next page a scanner that sweeps every channel
  holdScanners(false, false);
  if (holdingSniff) {  // left while tracking a heard target (not via handBackHeard)
    sniffTrack(nullptr);
    sniffLockChannel(0);
    sniffRelease();
    holdingSniff = false;
  }
  tracking = false;
}

void tick(uint32_t now, const Input &in) {
  if (tracking && target.kind == KIND_HEARD) return tickTracking(now, in);
  if (!t) return;
  if (tracking) tickTracking(now, in);
  else tickList(now, in);
}

}  // namespace

// Hidden cameras' "track": Finder opens on one transmitter its listener heard.
// The listener is taken over here, before Hidden cameras lets go of it, so
// what it heard is kept for when you come back.
void finderTrackHeard(const uint8_t mac[6], uint8_t ch, const char *label, uint16_t color) {
  target.kind = KIND_HEARD;
  memcpy(target.addr, mac, 6);
  target.channel = ch;
  strlcpy(target.label, label, sizeof target.label);
  target.color = color;
  sniffAcquire(SNIFF_DATA);
  holdingSniff = true;
  pendingHeard = true;
  openPage(&finderPage);
}

// PAGE_STAY_AWAKE: you carry the board around watching it, so the screen
// mustn't switch off (that would also stop the scan).
const Page finderPage = {"Finder", enter, leave, tick, PAGE_STAY_AWAKE};
