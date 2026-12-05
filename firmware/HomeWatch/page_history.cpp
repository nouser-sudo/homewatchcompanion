// Device history: how many WiFi access points and Bluetooth devices were
// heard, for as long as the board has been on, as two lines on one graph.
//
// Two kinds of samples, both from the shared PASSIVE scanners (they only
// listen):
//   every minute  while a page has the scanners on (this one, WiFi,
//                 Bluetooth, Radar, the scanner tools): what was heard in that
//                 minute. Open this page to watch closely.
//   every 5 min   otherwise, in the background: historyService() turns the
//                 scanners on for a short listen (one WiFi sweep, ~8 s of
//                 Bluetooth) and counts what it heard. Skipped while the radio
//                 is busy (Attack/Leak watch, or a page using WiFi such as
//                 clock sync), so those minutes are gaps. A short listen hears a
//                 little less than a whole minute does.
// Samples live in PSRAM (16384 of them: ~11 days of minutes, or ~2 months of
// 5-minute samples) until the board restarts.
//   lower tap: 1 hour / 6 hours / 24 hours / 7 days

#include <new>  // std::nothrow
#include "scanner_pages.h"
#include "display.h"
#include "page_colors.h"
#include "scan_wifi.h"
#include "scan_ble.h"
#include "sniff.h"
#include "wifi_link.h"
#include "settings.h"  // batterySaver

namespace {

// ---- settings ----
constexpr uint32_t MINUTE_MS = 60000;
constexpr uint32_t MIN_RUNNING_MS = 45000;  // a scanner must run this long in a minute for the minute to count
constexpr uint32_t BG_EVERY_MS = 5 * MINUTE_MS;  // background sample interval
constexpr uint32_t BG_LISTEN_MS = 8000;          // how long a background sample listens
constexpr int CAPACITY = 16384;
constexpr uint32_t REDRAW_MS = 1000;
constexpr uint32_t COUNT_EVERY_MS = 2000;
constexpr uint16_t HEADER_COLOR = TFT_SILVER;
constexpr uint16_t WIFI_COLOR = COLOR_WIFI;  // the same colours as the WiFi and Bluetooth pages (page_colors.h)
constexpr uint16_t BLE_COLOR = COLOR_BLUETOOTH;

// ---- the recorded history (kept by historyService, whatever page is showing) ----
struct Sample {
  uint32_t minute;   // minutes since boot when it was taken
  int16_t wifi, ble; // -1: that scanner wasn't listening
  uint8_t kind;      // 1 = a minute while watching, 5 = a 5-minute background listen
};
Sample *hist = nullptr;  // ring buffer in PSRAM
int head = 0, count = 0;
bool started = false;
uint32_t minuteStartMs = 0, lastServiceMs = 0, wifiRunMs = 0, bleRunMs = 0;
uint32_t samplesTaken = 0;  // counts up with every sample; the page notices new ones by it
uint32_t nextBgMs = 0, bgEndMs = 0;
bool bgHolding = false;           // a background listen holds the scanners right now
bool bgWifi = false, bgBle = false;  // which of the two it's recording
uint32_t lastWifiMinute = 0, lastBleMinute = 0;  // when pages last gave us a whole minute of each

// Space to copy the scanner tables into, just to count them (~10 KB, PSRAM).
struct Tables {
  ApInfo aps[WIFI_MAX_APS];
  BleInfo devs[BLE_MAX_DEVICES];
};
Tables *t = nullptr;
bool haveTables() {
  if (!t) t = new (std::nothrow) Tables;
  return t != nullptr;
}
int countWifi(uint32_t withinMs) { return haveTables() ? wifiScanSnapshot(t->aps, WIFI_MAX_APS, withinMs, false) : -1; }
int countBle(uint32_t withinMs) { return haveTables() ? bleScanSnapshot(t->devs, BLE_MAX_DEVICES, withinMs, false) : -1; }

void record(uint32_t nowMs, int wifi, int ble, uint8_t kind) {
  if (!hist) return;
  hist[head] = {nowMs / MINUTE_MS, (int16_t)wifi, (int16_t)ble, kind};
  head = (head + 1) % CAPACITY;
  if (count < CAPACITY) count++;
  samplesTaken++;
}

const Sample &nth(int i) { return hist[(head - count + i + CAPACITY) % CAPACITY]; }  // 0 = oldest

// ---- the page ----
struct Range {
  const char *name;
  uint32_t minutes;
};
const Range RANGES[] = {{"1 hour", 60}, {"6 hours", 360}, {"24 hours", 1440}, {"7 days", 10080}};
int rangeIdx = 1;
bool holding = false;
uint32_t lastDrawMs = 0, lastCountMs = 0, seenSamples = 0;
int wifiNow = -1, bleNow = -1;

void fmtSpan(char *out, size_t n, uint32_t minutes) {
  if (minutes < 60) snprintf(out, n, "%lu min ago", (unsigned long)minutes);
  else if (minutes < 2880) snprintf(out, n, "%lu h ago", (unsigned long)(minutes / 60));
  else snprintf(out, n, "%lu days ago", (unsigned long)(minutes / 1440));
}

// Bins over the range: each the highest count of the samples in it, or -1.
constexpr int MAX_BINS = 168;
struct Binned {
  int bins, wifi[MAX_BINS], ble[MAX_BINS];
  int wifiLo, wifiHi, bleLo, bleHi;  // over the range; -1 if nothing
};
Binned binned;  // static: ~1.4 KB, kept off the loop's stack

void binUp(uint32_t nowMin, const Range &r) {
  Binned &b = binned;
  b.bins = r.minutes <= 60 ? 60 : r.minutes <= 360 ? 120 : r.minutes <= 1440 ? 144 : 168;
  for (int i = 0; i < b.bins; i++) b.wifi[i] = b.ble[i] = -1;
  b.wifiLo = b.wifiHi = b.bleLo = b.bleHi = -1;
  // The range ends now; its start may be before the board was even on.
  int64_t start = (int64_t)nowMin - (int64_t)r.minutes;
  for (int i = 0; i < count; i++) {
    const Sample &s = nth(i);
    if ((int64_t)s.minute < start || s.minute > nowMin) continue;
    int k = min(b.bins - 1, (int)(((int64_t)s.minute - start) * b.bins / (int64_t)r.minutes));
    if (s.wifi >= 0) {
      b.wifi[k] = max(b.wifi[k], (int)s.wifi);
      b.wifiLo = b.wifiLo < 0 ? s.wifi : min(b.wifiLo, (int)s.wifi);
      b.wifiHi = max(b.wifiHi, (int)s.wifi);
    }
    if (s.ble >= 0) {
      b.ble[k] = max(b.ble[k], (int)s.ble);
      b.bleLo = b.bleLo < 0 ? s.ble : min(b.bleLo, (int)s.ble);
      b.bleHi = max(b.bleHi, (int)s.ble);
    }
  }
}

// One line: points joined across short gaps (background samples are 5
// minutes apart), a dot where a point stands alone.
void plot(const int *v, int bins, int gx, int gy, int gw, int gh, int top, int joinBins, uint16_t color) {
  int px = -1, py = 0, pi = -100;
  for (int i = 0; i < bins; i++) {
    if (v[i] < 0) continue;
    int x = gx + 1 + (gw - 3) * i / max(1, bins - 1);
    int y = gy + gh - 2 - (gh - 3) * min(v[i], top) / max(1, top);
    if (px >= 0 && i - pi <= joinBins) frame.drawLine(px, py, x, y, color);
    else frame.fillCircle(x, y, 1, color);
    px = x, py = y, pi = i;
  }
}

void drawCount(int x, const char *name, int now, int lo, int hi, uint16_t color) {
  char buf[40];
  if (now < 0) snprintf(buf, sizeof buf, "%s now --", name);
  else snprintf(buf, sizeof buf, "%s now %d", name, now);
  frame.setTextFont(2);
  frame.setTextColor(color);
  frame.drawString(buf, x, 20);
  if (hi >= 0) snprintf(buf, sizeof buf, "%s: min %d, max %d", RANGES[rangeIdx].name, lo, hi);
  else snprintf(buf, sizeof buf, "%s: nothing recorded", RANGES[rangeIdx].name);
  frame.setTextFont(1);
  frame.setTextColor(TFT_DARKGREY);
  frame.drawString(buf, x, 37);
}

void draw(uint32_t now) {
  const Range &r = RANGES[rangeIdx];
  uint32_t nowMin = now / MINUTE_MS;
  binUp(nowMin, r);
  const Binned &b = binned;
  frame.fillSprite(TFT_BLACK);
  char right[32];
  uint32_t left = (minuteStartMs + MINUTE_MS - now) / 1000;
  snprintf(right, sizeof right, "%s, next in %lus", r.name, (unsigned long)left);
  drawHeader("Device history", right, HEADER_COLOR);
  frame.setTextDatum(TL_DATUM);
  drawCount(6, "WiFi", wifiNow, b.wifiLo, b.wifiHi, WIFI_COLOR);
  drawCount(164, "Bluetooth", bleNow, b.bleLo, b.bleHi, BLE_COLOR);

  int top = max(5, max(b.wifiHi, b.bleHi));
  top = (top + 4) / 5 * 5;  // a round number at the top of the scale
  const int gx = 8, gy = 50, gw = SCREEN_W - 16, gh = 88;
  frame.drawRect(gx, gy, gw, gh, 0x2945);
  int joinBins = max(1, (int)((6 * b.bins + r.minutes - 1) / r.minutes));  // join across up to ~6 minutes
  plot(b.wifi, b.bins, gx, gy, gw, gh, top, joinBins, WIFI_COLOR);
  plot(b.ble, b.bins, gx, gy, gw, gh, top, joinBins, BLE_COLOR);

  char buf[24];
  frame.setTextFont(1);
  frame.setTextColor(TFT_DARKGREY);
  snprintf(buf, sizeof buf, "%d", top);
  frame.drawString(buf, gx + 3, gy + 3);
  frame.drawString("0", gx + 3, gy + gh - 10);
  fmtSpan(buf, sizeof buf, r.minutes);
  frame.drawString(buf, gx, gy + gh + 3);
  frame.setTextDatum(TC_DATUM);
  fmtSpan(buf, sizeof buf, r.minutes / 2);
  frame.drawString(buf, gx + gw / 2, gy + gh + 3);
  frame.setTextDatum(TR_DATUM);
  frame.drawString("now", gx + gw, gy + gh + 3);
  frame.setTextDatum(TL_DATUM);
  if (b.wifiHi < 0 && b.bleHi < 0) {
    frame.setTextFont(2);
    frame.setTextColor(TFT_DARKGREY);
    frame.setTextDatum(TC_DATUM);
    frame.drawString("Nothing recorded in this range yet:", gx + gw / 2, gy + 24);
    frame.drawString("the first minute appears in a minute or two.", gx + gw / 2, gy + 42);
    frame.setTextDatum(TL_DATUM);
    frame.setTextFont(1);
  }
  frame.setTextColor(TFT_DARKGREY);
  frame.drawString("Every minute while this or a scanner page is open,", 4, 152);
  frame.drawString("every 5 min in the background. Gaps: radio was busy.", 4, 161);
  drawHints(nullptr, "range");
  pushFrame();
}

void logSample() {
  const Sample &s = nth(count - 1);
  char w[8], b[8];
  if (s.wifi < 0) snprintf(w, sizeof w, "gap");
  else snprintf(w, sizeof w, "%d", s.wifi);
  if (s.ble < 0) snprintf(b, sizeof b, "gap");
  else snprintf(b, sizeof b, "%d", s.ble);
  Serial.printf("[screen] Device history: %s sample WiFi %s, Bluetooth %s (%d samples kept)\n",
                s.kind == 5 ? "background" : "minute", w, b, count);
}

void enter() {
  // Hold both scanners so every minute gets recorded while the page is open.
  wifiScanAcquire();
  wifiScanFocus(0);
  bleScanAcquire();
  holding = true;
  lastDrawMs = lastCountMs = 0;
  seenSamples = samplesTaken;
  int minutes = 0, background = 0;
  for (int i = 0; i < count; i++) (nth(i).kind == 5 ? background : minutes)++;
  Serial.printf("[screen] Device history: %d minute and %d background samples since boot\n", minutes, background);
}

void leave() {
  if (!holding) return;
  wifiScanRelease();
  bleScanRelease();
  holding = false;
}

void tick(uint32_t now, const Input &in) {
  if (in.lowerShort) {
    rangeIdx = (rangeIdx + 1) % (int)(sizeof RANGES / sizeof RANGES[0]);
    Serial.printf("[ui] Device history: last %s\n", RANGES[rangeIdx].name);
    lastDrawMs = 0;
  }
  if (now - lastCountMs >= COUNT_EVERY_MS || lastCountMs == 0) {
    lastCountMs = now ? now : 1;
    wifiNow = countWifi(MINUTE_MS);
    bleNow = countBle(MINUTE_MS);
  }
  if (samplesTaken != seenSamples) {
    seenSamples = samplesTaken;
    if (count) logSample();
    lastDrawMs = 0;
  }
  if (lastDrawMs == 0 || now - lastDrawMs >= REDRAW_MS) {
    lastDrawMs = now ? now : 1;
    draw(now);
  }
}

}  // namespace

// Called every loop from runServices().
void historyService(uint32_t now) {
  if (!started) {
    hist = (Sample *)heap_caps_calloc(CAPACITY, sizeof(Sample), MALLOC_CAP_SPIRAM);
    minuteStartMs = lastServiceMs = now;
    nextBgMs = now + MINUTE_MS;  // the first background listen a minute after boot
    started = true;
    return;
  }
  uint32_t dt = now - lastServiceMs;
  lastServiceMs = now;

  // A background listen in progress: count what it heard once it's done.
  if (bgHolding) {
    if ((int32_t)(now - bgEndMs) >= 0) {
      record(now, bgWifi ? countWifi(BG_LISTEN_MS) : -1, bgBle ? countBle(BG_LISTEN_MS) : -1, 5);
      wifiScanRelease();
      bleScanRelease();
      bgHolding = false;
      Serial.printf("[history] background listen: WiFi %d, Bluetooth %d\n", hist ? hist[(head - 1 + CAPACITY) % CAPACITY].wifi : -1,
                    hist ? hist[(head - 1 + CAPACITY) % CAPACITY].ble : -1);
    }
  } else {
    // Minutes while pages have the scanners on.
    if (wifiScanRunning()) wifiRunMs += dt;
    if (bleScanRunning()) bleRunMs += dt;
  }

  if (now - minuteStartMs >= MINUTE_MS) {  // a minute has ended
    bool wifiOk = wifiRunMs >= MIN_RUNNING_MS, bleOk = bleRunMs >= MIN_RUNNING_MS;
    if (wifiOk || bleOk) record(now, wifiOk ? countWifi(MINUTE_MS) : -1, bleOk ? countBle(MINUTE_MS) : -1, 1);
    if (wifiOk) lastWifiMinute = now;
    if (bleOk) lastBleMinute = now;
    wifiRunMs = bleRunMs = 0;
    minuteStartMs += MINUTE_MS;
    if (now - minuteStartMs >= MINUTE_MS) minuteStartMs = now;  // fell far behind: start afresh
  }

  // Every 5 minutes: a short background listen for whichever of the two no
  // page has been recording (the WiFi page, say, only runs WiFi), unless the
  // radio is busy with something that needs it.
  if (!bgHolding && (int32_t)(now - nextBgMs) >= 0) {
    // Battery saver: every 15 minutes instead while running from the battery.
    nextBgMs = now + (onBattery() && settings.batterySaver ? 3 * BG_EVERY_MS : BG_EVERY_MS);
    bgWifi = !lastWifiMinute || now - lastWifiMinute >= BG_EVERY_MS;
    bgBle = !lastBleMinute || now - lastBleMinute >= BG_EVERY_MS;
    bool busy = sniffBusy() || wifiScanPaused() || wifiLinkWanted() || wifiLinkUp();
    if ((bgWifi || bgBle) && !busy) {
      wifiScanAcquire();  // both, even if only one is recorded: they share the radio politely
      bleScanAcquire();
      bgHolding = true;
      bgEndMs = now + BG_LISTEN_MS;
    }
  }
}

// PAGE_STAY_AWAKE: while it's open it records every minute, and the screen
// switching off would close it (and stop that).
const Page historyPage = {"Device history", enter, leave, tick, PAGE_STAY_AWAKE};
