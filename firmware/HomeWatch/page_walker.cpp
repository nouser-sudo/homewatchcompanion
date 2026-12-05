// Signal walker: the live strength of ONE WiFi network (by name), for finding
// the dead spots in your home. Walk around and watch the number and the graph.
// It only reads the shared PASSIVE WiFi scanner (scan_wifi.h): it listens for
// the network's beacons and never joins it.
//
// It starts on your own network (the one in homewatch_config.h) if it's
// heard, otherwise the strongest one. To get several readings a second, the
// scanner listens only on that network's channel; every 15 s it sweeps all
// channels once, to notice networks that appeared or moved.
// Mesh systems use several access points with the same name: the strongest
// one is measured (it's roughly the one your phone would pick), and when
// there are several they're listed small on the right.
//
//   lower button: next network heard (A to Z)

#include "scanner_pages.h"
#include "display.h"
#include "scan_wifi.h"
#include "wifi_link.h"

namespace {

// ---- settings for this page ----
constexpr uint32_t TABLE_MS = 60000;              // networks heard in the last minute can be picked
constexpr uint32_t FULL_SWEEP_EVERY_MS = 15000;   // sweep all channels this often
constexpr uint32_t FULL_SWEEP_GIVE_UP_MS = 10000; // stop waiting for a full sweep after this
constexpr uint32_t QUIET_MS = 8000;               // say "not heard" after this (a full sweep takes ~5 s)
constexpr uint32_t REDRAW_MS = 250;               // redraw at least this often (new readings redraw at once)
constexpr int GRAPH_SECONDS = 60;                 // the graph: the last minute, one point a second
constexpr int MESH_LINES = 4;                     // access points listed on the right
constexpr float SIGNAL_TOP = -30, SIGNAL_BOTTOM = -100;  // scale of the bar and the graph (dBm)
constexpr uint16_t HEADER_COLOR = TFT_CYAN;

// Our copy of the scanner's table, strongest first. About 3.3 KB.
ApInfo aps[WIFI_MAX_APS];
int apCount = 0;
uint32_t seenSweeps = 0;  // the scanner's sweep counter when we last copied its table

char ssid[33] = "";  // the network we measure; "" = not chosen yet (remembered until restart)

// Which channel the scanner listens on, and the regular full sweep.
uint8_t focusCh = 0;  // 0 = all channels
bool fullSweep = false;
uint32_t fullSweepStartMs = 0, lastFullSweepMs = 0, sweepsAtStart = 0;

// The graph: a ring buffer of one value a second (the average of that
// second's readings, NAN if the network wasn't heard in it).
float perSecond[GRAPH_SECONDS];
int secNext = 0;
float secSum = 0;
int secCount = 0;
uint32_t secStartMs = 0;

float level = NAN;         // smoothed signal for the big number (NAN = no reading yet)
uint32_t lastHeardMs = 0;  // when the network was last heard (0 = not yet)
uint32_t lastDrawMs = 0, lastLogMs = 0;
const char *loggedQuality = "";

// A-to-Z order that ignores upper/lower case, but still tells "Home" and
// "HOME" apart so cycling never gets stuck between them.
int nameOrder(const char *a, const char *b) {
  int c = strcasecmp(a, b);
  return c ? c : strcmp(a, b);
}

// True if aps[k] is the first entry with its name (to count each name once).
bool firstWithName(int k) {
  for (int i = 0; i < k; i++)
    if (!strcmp(aps[i].ssid, aps[k].ssid)) return false;
  return true;
}

// The quality of a signal for everyday use, in words.
const char *qualityWord(float dbm) {
  if (dbm >= -55) return "excellent";
  if (dbm >= -67) return "good";
  if (dbm >= -75) return "fair";
  if (dbm >= -85) return "weak";
  return "unusable";
}

uint16_t qualityColor(float dbm) {
  if (dbm >= -55) return TFT_GREEN;
  if (dbm >= -67) return TFT_GREENYELLOW;
  if (dbm >= -75) return TFT_YELLOW;
  if (dbm >= -85) return TFT_ORANGE;
  return TFT_RED;
}

uint32_t silentMs(uint32_t now) {
  int32_t d = (int32_t)(now - lastHeardMs);
  return d > 0 ? (uint32_t)d : 0;
}

void resetGraph(uint32_t now) {
  for (int i = 0; i < GRAPH_SECONDS; i++) perSecond[i] = NAN;
  secNext = 0;
  secSum = 0;
  secCount = 0;
  secStartMs = now;
  level = NAN;
  lastHeardMs = 0;
}

// Closes each finished second: its average goes into the ring buffer.
void closeSeconds(uint32_t now) {
  while (now - secStartMs >= 1000) {
    perSecond[secNext] = secCount ? secSum / secCount : NAN;
    secNext = (secNext + 1) % GRAPH_SECONDS;
    secSum = 0;
    secCount = 0;
    secStartMs += 1000;
  }
}

// The channel of the strongest access point with our network's name; 0 if not heard.
uint8_t bestChannel() {
  for (int k = 0; k < apCount; k++)  // strongest first, so the first match is the best
    if (!strcmp(aps[k].ssid, ssid)) return aps[k].channel;
  return 0;
}

void setFocus(uint8_t ch) {
  if (ch == focusCh) return;
  focusCh = ch;
  wifiScanFocus(ch);
  if (ch) Serial.printf("[screen] Signal walker: listening on channel %d only\n", ch);
  else Serial.println("[screen] Signal walker: sweeping all channels");
}

void logChoice() {
  bool own = wifiLinkSsid()[0] && !strcmp(ssid, wifiLinkSsid());
  char name[33];
  printableCopy(name, sizeof name, ssid);
  Serial.printf("[screen] Signal walker: network \"%s\"%s\n", name, own ? " (your network)" : "");
}

void chooseDefault() {
  const char *own = wifiLinkSsid();
  if (own[0])
    for (int k = 0; k < apCount; k++)
      if (!strcmp(aps[k].ssid, own)) {
        strlcpy(ssid, own, sizeof ssid);
        logChoice();
        return;
      }
  for (int k = 0; k < apCount; k++)  // strongest first: the first named one
    if (aps[k].ssid[0]) {
      strlcpy(ssid, aps[k].ssid, sizeof ssid);
      logChoice();
      return;
    }
}

// lower button: the next name after ours in A-Z order (wrapping round to the first).
void nextNetwork(uint32_t now) {
  const char *next = nullptr, *firstName = nullptr;
  for (int k = 0; k < apCount; k++) {
    const char *name = aps[k].ssid;
    if (!name[0]) continue;  // hidden networks have no name to follow
    if (!firstName || nameOrder(name, firstName) < 0) firstName = name;
    if (nameOrder(name, ssid) > 0 && (!next || nameOrder(name, next) < 0)) next = name;
  }
  if (!next) next = firstName;
  if (!next || !strcmp(next, ssid)) return;  // nothing else to switch to
  strlcpy(ssid, next, sizeof ssid);
  logChoice();
  resetGraph(now);
  fullSweep = false;
  lastFullSweepMs = now;
  setFocus(bestChannel());
}

// After each sweep: the strongest reading of our network from that sweep.
void takeReading() {
  for (int k = 0; k < apCount; k++) {
    const ApInfo &a = aps[k];
    // lastSeenMs equals the sweep's time only for access points heard in that sweep.
    if (strcmp(a.ssid, ssid) || a.lastSeenMs != wifiScanLastSweepMs()) continue;
    level = isnan(level) ? a.rssi : level + (a.rssi - level) * 0.4f;  // smooth the jumpy readings a little
    secSum += a.rssi;
    secCount++;
    lastHeardMs = a.lastSeenMs;
    return;  // strongest first: this was the best one
  }
}

// Keeps the scanner on our network's channel, with a full sweep every 15 s.
void manageFocus(uint32_t now) {
  if (!ssid[0]) return;  // nothing chosen yet: keep sweeping all channels
  if (fullSweep) {
    // A listen on one channel takes ~0.15 s, a full sweep several seconds. So
    // the first sweep that finishes more than 1 s after we asked is the full one.
    bool done = (wifiScanSweeps() != sweepsAtStart && wifiScanLastSweepMs() - fullSweepStartMs > 1000) ||
                now - fullSweepStartMs > FULL_SWEEP_GIVE_UP_MS;
    if (!done) return;
    fullSweep = false;
    lastFullSweepMs = now;
  } else if (now - lastFullSweepMs >= FULL_SWEEP_EVERY_MS) {
    fullSweep = true;
    fullSweepStartMs = now;
    sweepsAtStart = wifiScanSweeps();
    setFocus(0);
    return;
  }
  setFocus(bestChannel());  // 0 if our network isn't heard: then sweep all channels
}

void drawStat(int x, const char *label, float v) {
  frame.setTextFont(1);
  frame.setTextColor(TFT_DARKGREY);
  frame.drawString(label, x, 64);
  char buf[8];
  if (isnan(v)) snprintf(buf, sizeof buf, "--");
  else snprintf(buf, sizeof buf, "%d", (int)lroundf(v));
  frame.setTextFont(2);
  frame.setTextColor(TFT_LIGHTGREY);
  frame.drawString(buf, x, 73);
}

void draw(uint32_t now) {
  frame.fillSprite(TFT_BLACK);
  frame.setTextDatum(TL_DATUM);

  // Header: which of the names heard this is, and the channel listened on.
  int names = 0, pos = 0;
  for (int k = 0; k < apCount; k++)
    if (aps[k].ssid[0] && firstWithName(k)) {
      names++;
      if (nameOrder(aps[k].ssid, ssid) <= 0) pos++;
    }
  char right[32];
  if (!ssid[0]) snprintf(right, sizeof right, "listening...");
  else if (focusCh) snprintf(right, sizeof right, "%d/%d  ch %d", pos, names, focusCh);
  else snprintf(right, sizeof right, "%d/%d  all ch", pos, names);
  drawHeader("Signal walker", right, HEADER_COLOR);

  if (!ssid[0]) {
    frame.setTextFont(2);
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString(wifiScanSweeps() ? "No named networks heard yet." : "Listening for networks...", 8, 70);
    drawHints(nullptr, "next network");
    pushFrame();
    return;
  }

  // The network's name, and whether it's yours.
  char name[33];
  printableCopy(name, sizeof name, ssid);
  bool own = wifiLinkSsid()[0] && !strcmp(ssid, wifiLinkSsid());
  frame.setTextFont(2);
  frame.setTextColor(TFT_WHITE);
  drawClipped(name, 6, 20, own ? 200 : SCREEN_W - 12);
  if (own) {
    frame.setTextColor(TFT_GREEN);
    frame.drawString("(your network)", 6 + min((int)frame.textWidth(name), 200) + 6, 20);
  }

  // The big number (font 6 has only digits and - . : so "dBm" is in font 2).
  bool quiet = lastHeardMs == 0 || silentMs(now) > QUIET_MS;
  char buf[24];
  if (isnan(level)) snprintf(buf, sizeof buf, "--");
  else snprintf(buf, sizeof buf, "%d", (int)lroundf(level));
  frame.setTextFont(6);
  frame.setTextColor(quiet ? TFT_DARKGREY : TFT_WHITE);
  frame.drawString(buf, 8, 38);
  int w = frame.textWidth(buf);
  frame.setTextFont(2);
  frame.drawString("dBm", 14 + w, 68);

  // Quality in words, or how long it has been silent.
  frame.setTextFont(4);
  if (lastHeardMs == 0) {
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString("listening", 150, 36);
  } else if (quiet) {
    frame.setTextColor(TFT_RED);
    frame.drawString("not heard", 150, 36);  // for how long: in the small print at the bottom
  } else {
    frame.setTextColor(qualityColor(level));
    frame.drawString(qualityWord(level), 150, 36);
  }

  // Lowest / average / highest of the last minute.
  float lo = NAN, hi = NAN, sum = 0;
  int n = 0;
  for (int i = 0; i < GRAPH_SECONDS; i++) {
    float v = perSecond[i];
    if (isnan(v)) continue;
    if (isnan(lo) || v < lo) lo = v;
    if (isnan(hi) || v > hi) hi = v;
    sum += v;
    n++;
  }
  drawStat(150, "min", lo);
  drawStat(205, "avg", n ? sum / n : NAN);
  drawStat(260, "max", hi);

  // The bar: empty at -100 dBm, full at -30 dBm.
  const int bx = 8, by = 91, bw = SCREEN_W - 16, bh = 8;
  frame.drawRect(bx, by, bw, bh, 0x4208);
  if (!isnan(level)) {
    float k = constrain((level - SIGNAL_BOTTOM) / (SIGNAL_TOP - SIGNAL_BOTTOM), 0.0f, 1.0f);
    frame.fillRect(bx + 1, by + 1, (int)((bw - 2) * k), bh - 2, quiet ? TFT_DARKGREY : qualityColor(level));
  }

  // Access points sharing this name (a mesh system), small on the right.
  int mesh = 0;
  for (int k = 0; k < apCount; k++)
    if (!strcmp(aps[k].ssid, ssid)) mesh++;
  const int gx = 8, gy = 102, gh = 46;
  const int gw = mesh >= 2 ? 200 : SCREEN_W - 16;
  if (mesh >= 2) {
    frame.setTextFont(1);
    frame.setTextColor(TFT_DARKGREY);
    char line[32];
    snprintf(line, sizeof line, "%d with this name:", mesh);
    frame.drawString(line, 214, gy + 1);
    int shown = 0;
    for (int k = 0; k < apCount && shown < MESH_LINES; k++) {
      const ApInfo &a = aps[k];
      if (strcmp(a.ssid, ssid)) continue;
      // The last 3 bytes of the address are enough to tell them apart.
      snprintf(line, sizeof line, "%02x:%02x:%02x c%-2d %d", a.bssid[3], a.bssid[4], a.bssid[5], a.channel, a.rssi);
      frame.setTextColor(shown == 0 ? TFT_LIGHTGREY : TFT_DARKGREY);
      frame.drawString(line, 214, gy + 11 + shown * 9);
      shown++;
    }
  }

  // The last minute, oldest on the left. Copy the ring buffer out in time order.
  float ordered[GRAPH_SECONDS];
  for (int i = 0; i < GRAPH_SECONDS; i++) ordered[i] = perSecond[(secNext + i) % GRAPH_SECONDS];
  drawGraph(gx, gy, gw, gh, ordered, GRAPH_SECONDS, SIGNAL_BOTTOM, SIGNAL_TOP, HEADER_COLOR);
  frame.setTextFont(1);
  frame.setTextColor(TFT_DARKGREY);
  frame.drawString("last minute", gx + 3, gy + 3);
  frame.setTextDatum(TR_DATUM);
  frame.drawString("-30", gx + gw - 3, gy + 3);
  frame.drawString("-100", gx + gw - 3, gy + gh - 10);
  frame.setTextDatum(TL_DATUM);

  // Small print, bottom left.
  if (quiet && lastHeardMs) {
    fmtDuration(buf, sizeof buf, silentMs(now) / 1000);
    char line[40];
    snprintf(line, sizeof line, "Not heard for %s.", buf);
    frame.setTextColor(TFT_RED);
    frame.drawString(line, 4, 155);
  } else if (fullSweep || !focusCh) {
    frame.drawString("Sweeping all channels...", 4, 155);
  } else {
    frame.drawString("Walk around to find weak spots.", 4, 155);
  }
  drawHints(nullptr, "next network");
  pushFrame();
}

void logReading(uint32_t now) {
  if (!ssid[0] || isnan(level)) return;
  bool quiet = silentMs(now) > QUIET_MS;
  const char *q = quiet ? "not heard" : qualityWord(level);
  if (q == loggedQuality && now - lastLogMs < 10000) return;  // log changes, and every 10 s
  loggedQuality = q;
  lastLogMs = now;
  if (quiet) Serial.printf("[screen] Signal walker: not heard for %lus\n", (unsigned long)(silentMs(now) / 1000));
  else Serial.printf("[screen] Signal walker: %d dBm, %s\n", (int)lroundf(level), q);
}

void enter() {
  Serial.println("[screen] Signal walker: open (lower: next network)");
  wifiScanAcquire();
  focusCh = 0;
  wifiScanFocus(0);  // all channels, until we know which channel our network is on
  fullSweep = false;
  lastFullSweepMs = millis();
  seenSweeps = wifiScanSweeps();
  apCount = wifiScanSnapshot(aps, WIFI_MAX_APS, TABLE_MS, false);  // what the scanner already knows
  resetGraph(millis());
  lastDrawMs = 0;
  loggedQuality = "";
  if (ssid[0]) logChoice();  // the network chosen on an earlier visit
  else chooseDefault();      // (logs its choice, if it finds one)
  if (ssid[0]) setFocus(bestChannel());
}

void leave() {
  wifiScanFocus(0);  // give the next page a scanner that sweeps every channel
  wifiScanRelease();
}

void tick(uint32_t now, const Input &in) {
  bool dirty = false;
  if (wifiScanSweeps() != seenSweeps) {  // new data from the scanner
    seenSweeps = wifiScanSweeps();
    apCount = wifiScanSnapshot(aps, WIFI_MAX_APS, TABLE_MS, false);  // false: no Settings filters
    if (!ssid[0]) {
      chooseDefault();
      if (ssid[0]) resetGraph(now);
    }
    takeReading();
    dirty = true;
  }
  if (in.lowerShort) {
    nextNetwork(now);
    dirty = true;
  }
  manageFocus(now);
  closeSeconds(now);
  if (dirty || now - lastDrawMs >= REDRAW_MS) {
    lastDrawMs = now;
    logReading(now);
    draw(now);
  }
}

}  // namespace

// PAGE_STAY_AWAKE: you carry the board around watching it, so the screen
// mustn't switch off (that would also stop the scan).
const Page walkerPage = {"Signal walker", enter, leave, tick, PAGE_STAY_AWAKE};
