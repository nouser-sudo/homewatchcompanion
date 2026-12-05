// Tracker detector: Bluetooth item trackers heard nearby (Apple Find My items
// such as AirTags, Tile, Samsung SmartTag, Google Find My Device tags) and how
// long each one has been around. A tracker that stays near you for a long
// time, especially while you move about, could be one someone slipped into
// your bag or car. It only reads the shared PASSIVE Bluetooth scanner
// (scan_ble.h): nothing is sent to the trackers.
//
// "Around for" is the time since the scanner first heard that address. The
// scanner forgets a device 2 minutes after it last heard it, so this counts
// time it was heard without a long break. Trackers heard for over 10 minutes
// are listed first, in orange. Your own trackers show up too, and trackers
// change their Bluetooth address now and then (then one tracker looks like a
// new one and its time starts again), so treat this as a guide, not proof.
//
//   lower button: scroll

#include <algorithm>  // std::sort
#include <new>        // std::nothrow
#include "scanner_pages.h"
#include "display.h"
#include "settings.h"
#include "scan_ble.h"
#include "seclog.h"

namespace {

// ---- settings for this page ----
constexpr uint32_t LONG_MS = 10UL * 60 * 1000;  // around longer than 10 minutes: highlight it
constexpr uint32_t REFRESH_MS = 1000;           // re-read the scanner once a second
constexpr int VISIBLE = 5;                      // entries on screen
constexpr int ENTRY_H = 25;                     // pixels per entry (two lines of text)
constexpr uint16_t HEADER_COLOR = TFT_ORANGE;

// Our copy of the scanner's table: about 6.6 KB, so it's allocated once with
// "new" and lands in the board's big PSRAM (allocations over 4 KB go there).
BleInfo *devs = nullptr;
int trackerCount = 0, longCount = 0;  // trackers, and how many of them were around 10+ min
int nearOwnerCount = 0;               // Apple devices with their owners: counted, not listed
int first = 0;                        // first entry on screen
uint32_t lastRefreshMs = 0, lastLogMs = 0;
int loggedCount = -1, loggedLong = -1;

uint32_t aroundMs(const BleInfo &d) { return d.lastSeenMs - d.firstSeenMs; }
bool isLong(const BleInfo &d) { return aroundMs(d) > LONG_MS; }

// Time since it was last heard. The scanner stamps lastSeenMs from its own
// task, so it can be a moment after our `now`: the signed difference turns
// that into 0 instead of a huge number.
uint32_t sinceMs(uint32_t now, uint32_t then) {
  int32_t d = (int32_t)(now - then);
  return d > 0 ? (uint32_t)d : 0;
}

void describe(const BleInfo &d, char *out, size_t n);  // below

// Copies the scanner's table and keeps only the trackers, sorted: those
// around for 10+ minutes first (longest first), then the rest, strongest first.
void refresh() {
  int n = bleScanSnapshot(devs, BLE_MAX_DEVICES, 120000, false);  // everything the scanner remembers, no filters
  // Apple devices next to their owners (everyone's phones and earbuds) also
  // send Find My frames; they're counted but not listed. Listed: Find My items
  // AWAY from their owner (AirTag-style), Tile, SmartTag and Google tags.
  trackerCount = nearOwnerCount = 0;
  for (int k = 0; k < n; k++) {
    if (devs[k].tracker == TRACKER_FINDMY) nearOwnerCount++;
    else if (devs[k].tracker != TRACKER_NONE) devs[trackerCount++] = devs[k];  // move trackers to the front
  }
  std::sort(devs, devs + trackerCount, [](const BleInfo &a, const BleInfo &b) {
    if (isLong(a) != isLong(b)) return isLong(a);         // long-present ones first
    if (isLong(a)) return aroundMs(a) > aroundMs(b);      // the longest first
    return a.rssiAvg > b.rssiAvg;                         // the rest: strongest first
  });
  longCount = 0;
  for (int k = 0; k < trackerCount; k++)
    if (isLong(devs[k])) longCount++;
  if (first >= trackerCount) first = 0;
  // Each tracker that stays near you for 10+ minutes goes to the Security log once.
  static uint8_t logged[8][6];
  static int loggedNext = 0, loggedN = 0;
  for (int k = 0; k < trackerCount; k++) {
    if (!isLong(devs[k])) continue;
    bool already = false;
    for (int j = 0; j < loggedN && !already; j++) already = !memcmp(logged[j], devs[k].addr, 6);
    if (already) continue;
    memcpy(logged[loggedNext], devs[k].addr, 6);
    loggedNext = (loggedNext + 1) % 8;
    loggedN = min(loggedN + 1, 8);
    char what[64];
    describe(devs[k], what, sizeof what);
    secLogAdd(3, "trackers", 0, "Tracker near you for %lu min: %s (..%02x:%02x). Not yours? Check bags, coat and car.",
              (unsigned long)(aroundMs(devs[k]) / 60000), what, devs[k].addr[4], devs[k].addr[5]);
  }
}

// What kind of tracker, e.g. "Tile", or "Tile (its name)" if it broadcasts a name.
void describe(const BleInfo &d, char *out, size_t n) {
  if (d.name[0]) snprintf(out, n, "%s (%s)", trackerName(d.tracker), d.name);
  else snprintf(out, n, "%s", trackerName(d.tracker));
}

void detailLine(const BleInfo &d, uint32_t now, char *out, size_t n) {
  char around[16], heard[16], addr[12] = "";
  fmtDuration(heard, sizeof heard, sinceMs(now, d.lastSeenMs) / 1000);
  if (settings.showAddresses) snprintf(addr, sizeof addr, "  ..%02x:%02x", d.addr[4], d.addr[5]);
  if (isLong(d))
    snprintf(out, n, "has been near you for %lu min, heard %s ago%s", (unsigned long)(aroundMs(d) / 60000), heard, addr);
  else {
    fmtDuration(around, sizeof around, aroundMs(d) / 1000);
    snprintf(out, n, "around for %s, heard %s ago%s", around, heard, addr);
  }
}

void draw(uint32_t now) {
  frame.fillSprite(TFT_BLACK);
  char right[32];
  if (longCount) snprintf(right, sizeof right, "%d heard, %d for 10+ min", trackerCount, longCount);
  else snprintf(right, sizeof right, "%d heard", trackerCount);
  drawHeader("Trackers", right, HEADER_COLOR);
  frame.setTextDatum(TL_DATUM);

  if (trackerCount == 0) {
    frame.setTextFont(2);
    frame.setTextColor(TFT_LIGHTGREY);
    frame.drawString("No trackers heard.", 8, 50);
    frame.setTextFont(1);
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString("Listening for Apple Find My (AirTag), Tile,", 8, 76);
    frame.drawString("Samsung SmartTag and Google Find My tags.", 8, 86);
  }

  for (int i = 0; i < VISIBLE && first + i < trackerCount; i++) {
    const BleInfo &d = devs[first + i];
    int y = 20 + i * ENTRY_H;
    bool lng = isLong(d);
    if (lng) frame.fillRect(0, y + 1, 3, ENTRY_H - 3, TFT_ORANGE);  // an orange mark on the left
    // Line 1: what it is, and its signal.
    char text[64];
    describe(d, text, sizeof text);
    frame.setTextFont(2);
    frame.setTextColor(lng ? TFT_ORANGE : TFT_WHITE);
    drawClipped(text, 8, y, SCREEN_W - 8 - 60);
    snprintf(text, sizeof text, "%d dBm", (int)lroundf(d.rssiAvg));
    frame.setTextColor(TFT_LIGHTGREY);
    frame.setTextDatum(TR_DATUM);
    frame.drawString(text, SCREEN_W - 6, y);
    frame.setTextDatum(TL_DATUM);
    // Line 2: how long it has been around, and when it was last heard.
    detailLine(d, now, text, sizeof text);
    frame.setTextFont(1);
    frame.setTextColor(lng ? TFT_ORANGE : TFT_DARKGREY);
    drawClipped(text, 8, y + 15, SCREEN_W - 12);
  }
  if (trackerCount > VISIBLE) {  // scrollbar on the right edge
    int trackH = VISIBLE * ENTRY_H;
    int barH = max(8, trackH * VISIBLE / trackerCount);
    int barY = 20 + (trackH - barH) * first / max(1, trackerCount - VISIBLE);
    frame.fillRect(SCREEN_W - 3, 20, 3, trackH, 0x2104);
    frame.fillRect(SCREEN_W - 3, barY, 3, barH, TFT_LIGHTGREY);
  }

  // The small print.
  frame.setTextFont(1);
  frame.setTextColor(TFT_DARKGREY);
  char note[64];
  snprintf(note, sizeof note, "+%d Apple devices near their owners (not listed).", nearOwnerCount);
  frame.drawString(note, 4, 146);
  frame.drawString("Your own trackers show too; only a guide.", 4, 157);
  if (trackerCount > VISIBLE) drawHints(nullptr, "scroll");
  pushFrame();
}

void logTrackers(uint32_t now) {
  bool changed = trackerCount != loggedCount || longCount != loggedLong;
  if (!changed && now - lastLogMs < 30000) return;  // log changes, and every 30 s
  if (changed && loggedCount >= 0 && now - lastLogMs < 3000) return;  // but not more than every 3 s
  loggedCount = trackerCount;
  loggedLong = longCount;
  lastLogMs = now;
  Serial.printf("[screen] Tracker detector: %d trackers, %d around for 10+ min (+%d Apple devices near owners)\n",
                trackerCount, longCount, nearOwnerCount);
  char text[64], detail[80];
  for (int k = 0; k < trackerCount && k < 10; k++) {
    describe(devs[k], text, sizeof text);
    detailLine(devs[k], now, detail, sizeof detail);
    Serial.printf("[screen] Tracker detector: %s%4d dBm  %s: %s\n", isLong(devs[k]) ? "! " : "  ",
                  (int)lroundf(devs[k].rssiAvg), text, detail);
  }
}

void enter() {
  if (!devs) devs = new (std::nothrow) BleInfo[BLE_MAX_DEVICES];  // nullptr if there's no room
  bleScanAcquire();  // keep the Bluetooth scan running while this page is open
  lastRefreshMs = 0;
  loggedCount = loggedLong = -1;
  first = 0;
  Serial.println("[screen] Tracker detector: open, listening for trackers (lower: scroll)");
  if (!devs) {
    Serial.println("[screen] Tracker detector: not enough memory");
    frame.fillSprite(TFT_BLACK);
    drawHeader("Trackers", "", HEADER_COLOR);
    frame.setTextFont(2);
    frame.setTextColor(TFT_RED);
    frame.drawString("Not enough memory.", 8, 70);
    pushFrame();
  }
}

void leave() { bleScanRelease(); }

void tick(uint32_t now, const Input &in) {
  if (!devs) return;
  bool dirty = false;
  if (in.lowerShort && trackerCount > VISIBLE) {
    first = first + VISIBLE >= trackerCount ? 0 : first + VISIBLE;
    Serial.printf("[screen] Tracker detector: entries %d-%d of %d\n", first + 1, min(first + VISIBLE, trackerCount),
                  trackerCount);
    dirty = true;
  }
  if ((in.lowerLong || in.lowerRepeat) && first > 0) {  // hold: back up, one entry at a time
    first--;
    dirty = true;
  }
  if (dirty || lastRefreshMs == 0 || now - lastRefreshMs >= REFRESH_MS) {
    lastRefreshMs = now ? now : 1;
    refresh();
    logTrackers(now);
    draw(now);
  }
}

}  // namespace

// PAGE_STAY_AWAKE: it has to stay open for 10+ minutes to spot a tracker that
// keeps following you, and the screen switching off would stop the scan.
const Page trackersPage = {"Tracker detector", enter, leave, tick, PAGE_STAY_AWAKE};
