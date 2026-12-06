// Channel planner: which 2.4 GHz WiFi channels the networks around you use,
// and which of channels 1, 6 and 11 is the least crowded: those three don't
// overlap each other, so they're the usual picks for your own router.
// It only reads the shared PASSIVE WiFi scanner (scan_wifi.h).
//
// A WiFi channel is about 22 MHz wide, but the channel numbers are only 5 MHz
// apart, so a network on channel 6 also spills over channels 4 to 8. Each
// network is drawn as an arch over the channels it covers (its channel +-2),
// as tall as its signal is strong. Your own network is the thick white one.
//
// The crowding score of a channel adds up the signal power of every network
// that overlaps it, weighted by how much it overlaps. Signal power in
// milliwatts is 10^(dBm/10): every 10 dB stronger is 10 times the power, so
// one strong neighbour counts more than several faint ones. Your own network
// is left out of the score (it doesn't get in its own way).
//
//   lower button: arches <-> bars (the crowding score of each channel);
//   the PC version adds a 5 GHz view after the bars

#include "scanner_pages.h"
#include "display.h"
#include "scan_wifi.h"
#include "wifi_link.h"

namespace {

// ---- settings for this page ----
constexpr uint32_t SHOW_MS = 20000;  // use networks heard in the last 20 s
constexpr int CHANNELS = 13;         // 2.4 GHz channels 1-13
constexpr uint16_t HEADER_COLOR = TFT_PINK;
constexpr float SIGNAL_TOP = -30, SIGNAL_BOTTOM = -100;  // vertical scale (dBm)

// ---- layout of the plot ----
constexpr int PX0 = 24, PX1 = 316;  // left/right edge: channel -1 to channel 15
constexpr int TOP_Y = 22, BASE_Y = 120;

// Colours for the arches; each network gets one picked by its address, so it
// keeps its colour while the list re-sorts.
const uint16_t PALETTE[] = {TFT_SKYBLUE, TFT_GREENYELLOW, TFT_ORANGE, TFT_MAGENTA, TFT_CYAN,
                            TFT_YELLOW,  TFT_PINK,        TFT_GOLD,   0x867F /*light violet*/, 0x07F0 /*mint*/};
constexpr int PALETTE_SIZE = sizeof(PALETTE) / sizeof(PALETTE[0]);

ApInfo aps[WIFI_MAX_APS];  // our copy of the scanner's table, strongest first (about 3.3 KB)
int apCount = 0;
uint32_t seenSweeps = 0;
float score[CHANNELS + 1];  // crowding of channels 1..13 in milliwatts ([0] unused)
int best = 0;               // the least crowded of 1, 6, 11 (0 = nothing heard yet)
bool barsView = false;      // false: arches, true: bars
bool dirty = true;
uint32_t lastLogMs = 0;
int loggedBest = -1;

#ifdef HOMEWATCH_PC
// The PC hears 5 GHz too (the board only hears 2.4 GHz): those networks get a
// view of their own, after the bars. 5 GHz channels are 20 MHz wide and don't
// overlap, but a network can bond 2, 4 or 8 of them (40, 80 or 160 MHz): it is
// drawn over every channel it covers and counts on each. Home routers mostly
// use 80 MHz blocks, so the pick is the least crowded block that needs no
// radar checks (channels 52-144 make a router listen for radar first and move
// off if it hears any).
const uint8_t CH5[] = {36,  40,  44,  48,  52,  56,  60,  64,  100, 104, 108, 112, 116,
                       120, 124, 128, 132, 136, 140, 144, 149, 153, 157, 161, 165};
constexpr int N5 = sizeof(CH5);
ApInfo aps5[WIFI_MAX_APS];
int ap5Count = 0;
float score5[N5];   // crowding of each 20 MHz channel in milliwatts
int best5 = 0;      // first channel of the least crowded radar-free block (36 or 149), 0 = nothing heard
bool view5 = false;
int loggedBest5 = -1;

bool isDfs(int ch) { return ch >= 52 && ch <= 144; }
int slot5(int ch) {
  for (int i = 0; i < N5; i++)
    if (CH5[i] == ch) return i;
  return -1;
}
int x5(float slot) { return PX0 + (int)lroundf((slot + 0.5f) * (PX1 - PX0) / N5); }
// The first and last 20 MHz channel a network covers.
void span5(const ApInfo &a, int &lo, int &hi) {
  int half = a.widthMhz > 20 ? a.widthMhz / 10 - 2 : 0;  // 40 -> 2, 80 -> 6, 160 -> 14 channel numbers
  int c = a.widthMhz > 20 && a.centerCh ? a.centerCh : a.channel;
  lo = c - half;
  hi = c + half;
}
float blockScore(int first) {
  float s = 0;
  for (int i = 0; i < N5; i++)
    if (CH5[i] >= first && CH5[i] <= first + 12) s += score5[i];
  return s;
}
#endif

// Channel number (may be a fraction, -1 to 15) -> x pixel.
int xFor(float ch) { return PX0 + (int)lroundf((ch + 1) * (PX1 - PX0) / 16.0f); }

// Signal (dBm) -> y pixel.
int yFor(float dbm) {
  float k = constrain((dbm - SIGNAL_BOTTOM) / (SIGNAL_TOP - SIGNAL_BOTTOM), 0.0f, 1.0f);
  return BASE_Y - (int)lroundf(k * (BASE_Y - TOP_Y));
}

bool isOwn(const ApInfo &a) { return wifiLinkSsid()[0] && !strcmp(a.ssid, wifiLinkSsid()); }

// How much two channels d numbers apart overlap: 1 = the same channel, 0 = not
// at all. Channels are 22 MHz wide and 5 MHz apart, so they stop overlapping
// at 5 apart (1 and 6, 6 and 11).
float overlap(int d) {
  float k = 1.0f - abs(d) * 5.0f / 22.0f;
  return k > 0 ? k : 0;
}

// Milliwatts -> dBm, the scale the rest of the screen uses.
float toDbm(float mw) { return 10.0f * log10f(mw); }

void computeScores() {
  for (int c = 1; c <= CHANNELS; c++) {
    score[c] = 0;
    for (int k = 0; k < apCount; k++) {
      const ApInfo &a = aps[k];
      if (isOwn(a) || a.channel < 1 || a.channel > 14) continue;
      score[c] += powf(10.0f, a.rssi / 10.0f) * overlap(c - a.channel);
    }
  }
  best = 0;
  if (apCount == 0) return;
  const int CANDIDATES[] = {1, 6, 11};
  for (int c : CANDIDATES)
    if (!best || score[c] < score[best]) best = c;
}

#ifdef HOMEWATCH_PC
void computeScores5() {
  for (int i = 0; i < N5; i++) score5[i] = 0;
  for (int k = 0; k < ap5Count; k++) {
    const ApInfo &a = aps5[k];
    if (isOwn(a)) continue;
    int lo, hi;
    span5(a, lo, hi);
    for (int i = 0; i < N5; i++)
      if (CH5[i] >= lo && CH5[i] <= hi) score5[i] += powf(10.0f, a.rssi / 10.0f);
  }
  best5 = 0;
  if (ap5Count) best5 = blockScore(149) < blockScore(36) ? 149 : 36;
}

// The scanner's table, split by band: the board's views get 2.4 GHz only.
void takeSnapshot() {
  int n = wifiScanSnapshot(aps, WIFI_MAX_APS, SHOW_MS, false);
  apCount = ap5Count = 0;
  for (int k = 0; k < n; k++) {
    if (aps[k].band == 5) aps5[ap5Count++] = aps[k];
    else if (aps[k].band == 2) aps[apCount++] = aps[k];
  }
  computeScores5();
}
#else
void takeSnapshot() { apCount = wifiScanSnapshot(aps, WIFI_MAX_APS, SHOW_MS, false); }
#endif

// The channel of the strongest access point of your own network (0 if not heard).
int ownChannel() {
  for (int k = 0; k < apCount; k++)
    if (isOwn(aps[k])) return aps[k].channel;
  return 0;
}

void fmtScore(char *out, size_t n, float mw) {
  if (mw <= 0) snprintf(out, n, "none");
  else snprintf(out, n, "%d", (int)lroundf(toDbm(mw)));
}

// The channel numbers along the bottom: 1, 6 and 11 brighter, the pick in green.
void drawChannelAxis() {
  frame.drawFastHLine(PX0, BASE_Y, PX1 - PX0, 0x4208);
  frame.setTextFont(1);
  frame.setTextDatum(TC_DATUM);
  for (int c = 1; c <= CHANNELS; c++) {
    bool isMain = c == 1 || c == 6 || c == 11;
    frame.setTextColor(c == best ? TFT_GREEN : isMain ? TFT_WHITE : TFT_DARKGREY);
    char s[4];
    snprintf(s, sizeof s, "%d", c);
    frame.drawString(s, xFor(c), BASE_Y + 3);
  }
  frame.setTextDatum(TL_DATUM);
}

// Faint lines at -50, -70 and -90 dBm, labelled on the left.
void drawLevelLines() {
  frame.setTextFont(1);
  frame.setTextColor(TFT_DARKGREY);
  frame.setTextDatum(TR_DATUM);
  const int LEVELS[] = {-50, -70, -90};
  for (int dbm : LEVELS) {
    int y = yFor(dbm);
    frame.drawFastHLine(PX0, y, PX1 - PX0, 0x2104);
    char s[6];
    snprintf(s, sizeof s, "%d", dbm);
    frame.drawString(s, PX0 - 3, y - 3);
  }
  frame.setTextDatum(TL_DATUM);
}

// One network as an arch from its channel - 2 to its channel + 2.
void drawArch(const ApInfo &a, uint16_t color, bool thick) {
  float peak = BASE_Y - yFor(a.rssi);  // height in pixels
  int px = 0, py = 0;
  for (int s = 0; s <= 16; s++) {
    float dx = -2.0f + s * 0.25f;            // -2 .. +2 channels from its centre
    float h = peak * (1.0f - dx * dx / 4.0f);  // a parabola: full height in the middle, 0 at the ends
    int x = xFor(a.channel + dx), y = BASE_Y - (int)lroundf(h);
    if (s > 0) {
      frame.drawLine(px, py, x, y, color);
      if (thick) frame.drawLine(px, py - 1, x, y - 1, color);
    }
    px = x;
    py = y;
  }
}

uint16_t colorFor(const ApInfo &a) {
  uint32_t h = 0;
  for (int i = 0; i < 6; i++) h = h * 31 + a.bssid[i];
  return PALETTE[h % PALETTE_SIZE];
}

void drawName(const ApInfo &a, uint16_t color, int x = -1) {
  char name[33];
  if (a.ssid[0]) printableCopy(name, sizeof name, a.ssid);
  else snprintf(name, sizeof name, "(hidden)");
  if (strlen(name) > 10) strcpy(name + 8, "..");  // keep labels short: they overlap easily
  frame.setTextFont(1);
  frame.setTextColor(color);
  frame.setTextDatum(BC_DATUM);
  frame.drawString(name, x >= 0 ? x : xFor(a.channel), max(yFor(a.rssi) - 2, TOP_Y + 8));
  frame.setTextDatum(TL_DATUM);
}

void drawArches() {
  drawLevelLines();
  // Weakest first, so the strong ones are drawn on top; your own network last of all.
  for (int k = apCount - 1; k >= 0; k--)
    if (aps[k].channel >= 1 && aps[k].channel <= 14 && !isOwn(aps[k])) drawArch(aps[k], colorFor(aps[k]), false);
  for (int k = apCount - 1; k >= 0; k--)
    if (isOwn(aps[k])) drawArch(aps[k], TFT_WHITE, true);
  // Names of the three strongest others, and of your own network.
  int named = 0;
  for (int k = 0; k < apCount && named < 3; k++)
    if (!isOwn(aps[k])) {
      drawName(aps[k], colorFor(aps[k]));
      named++;
    }
  for (int k = 0; k < apCount; k++)
    if (isOwn(aps[k])) {
      drawName(aps[k], TFT_WHITE);
      break;
    }
}

void drawBars() {
  drawLevelLines();
  frame.setTextFont(1);
  frame.setTextDatum(BC_DATUM);
  for (int c = 1; c <= CHANNELS; c++) {
    bool isMain = c == 1 || c == 6 || c == 11;
    uint16_t color = c == best ? TFT_GREEN : isMain ? TFT_YELLOW : 0x4208;
    if (score[c] > 0) {
      int y = yFor(toDbm(score[c]));
      frame.fillRect(xFor(c) - 6, y, 13, BASE_Y - y, color);
    }
    if (isMain) {  // the value over the three that matter
      char s[8];
      fmtScore(s, sizeof s, score[c]);
      frame.setTextColor(color);
      frame.drawString(s, xFor(c), (score[c] > 0 ? yFor(toDbm(score[c])) : BASE_Y) - 2);
    }
  }
  frame.setTextDatum(TL_DATUM);
  frame.setTextColor(TFT_DARKGREY);
  frame.drawString("crowding (dBm): signal overlapping each channel", PX0 + 2, TOP_Y);
}

#ifdef HOMEWATCH_PC
// One 5 GHz network as a flat-topped block over the channels it covers.
void drawBlock5(const ApInfo &a, uint16_t color, bool thick, int &centreX) {
  int lo, hi;
  span5(a, lo, hi);
  int s0 = slot5(lo), s1 = slot5(hi);
  centreX = -1;
  if (s0 < 0 || s1 < 0) return;  // channels this view doesn't show (169 and up)
  int half = (PX1 - PX0) / N5 / 2;
  int xl = x5(s0) - half + 1, xr = x5(s1) + half - 1, y = yFor(a.rssi);
  for (int t = 0; t < (thick ? 2 : 1); t++) {
    frame.drawLine(xl + t, BASE_Y, xl + 2 + t, y + t, color);
    frame.drawLine(xl + 2 + t, y + t, xr - 2 - t, y + t, color);
    frame.drawLine(xr - 2 - t, y + t, xr - t, BASE_Y, color);
  }
  centreX = (xl + xr) / 2;
}

// The strongest access point of your own network on 5 GHz (nullptr if not heard).
const ApInfo *own5() {
  for (int k = 0; k < ap5Count; k++)
    if (isOwn(aps5[k])) return &aps5[k];
  return nullptr;
}

void draw5() {
  frame.fillSprite(TFT_BLACK);
  char right[24];
  snprintf(right, sizeof right, "%d networks", ap5Count);
  drawHeader("Channels: 5 GHz", right, HEADER_COLOR);
  if (ap5Count == 0) {
    frame.setTextFont(2);
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString(wifiScanSweeps() ? "No 5 GHz networks heard." : "Listening for networks...", 8, 70);
    drawHints(nullptr, "2.4 GHz");
    pushFrame();
    return;
  }
  drawLevelLines();
  // The radar-check channels, shaded.
  int half = (PX1 - PX0) / N5 / 2;
  frame.fillRect(x5(slot5(52)) - half, BASE_Y + 1, x5(slot5(144)) - x5(slot5(52)) + 2 * half, 2, 0x5000);
  int xs[WIFI_MAX_APS];
  for (int k = ap5Count - 1; k >= 0; k--)
    if (!isOwn(aps5[k])) drawBlock5(aps5[k], colorFor(aps5[k]), false, xs[k]);
  for (int k = ap5Count - 1; k >= 0; k--)
    if (isOwn(aps5[k])) drawBlock5(aps5[k], TFT_WHITE, true, xs[k]);
  int named = 0;
  for (int k = 0; k < ap5Count && named < 3; k++)
    if (!isOwn(aps5[k]) && xs[k] >= 0) {
      drawName(aps5[k], colorFor(aps5[k]), xs[k]);
      named++;
    }
  for (int k = 0; k < ap5Count; k++)
    if (isOwn(aps5[k]) && xs[k] >= 0) {
      drawName(aps5[k], TFT_WHITE, xs[k]);
      break;
    }
  // Channel numbers: every other one, radar-check ones dimmer, the pick in green.
  frame.drawFastHLine(PX0, BASE_Y, PX1 - PX0, 0x4208);
  frame.setTextFont(1);
  frame.setTextDatum(TC_DATUM);
  for (int i = 0; i < N5; i += 2) {
    int c = CH5[i];
    bool picked = best5 && c >= best5 && c <= best5 + 12;
    frame.setTextColor(picked ? TFT_GREEN : isDfs(c) ? TFT_DARKGREY : TFT_WHITE);
    char s[4];
    snprintf(s, sizeof s, "%d", c);
    frame.drawString(s, x5(i), BASE_Y + 4);
  }
  frame.setTextDatum(TL_DATUM);

  char line[64];
  frame.setTextFont(2);
  frame.setTextColor(TFT_GREEN);
  snprintf(line, sizeof line, "Least crowded 80 MHz block: %d-%d", best5, best5 + 12);
  frame.drawString(line, 4, 136);
  frame.setTextFont(1);
  frame.setTextColor(TFT_LIGHTGREY);
  const ApInfo *o = own5();
  if (!wifiLinkSsid()[0]) snprintf(line, sizeof line, "(the PC isn't on WiFi)");
  else if (!o) snprintf(line, sizeof line, "Your network isn't heard on 5 GHz.");
  else {
    int lo, hi;
    span5(*o, lo, hi);
    if (lo == hi) snprintf(line, sizeof line, "Your network: channel %d (20 MHz).", lo);
    else snprintf(line, sizeof line, "Your network: %d-%d (%d MHz).", lo, hi, o->widthMhz);
  }
  frame.drawString(line, 4, 158);
  drawHints(nullptr, "2.4 GHz");
  pushFrame();
}
#endif

#ifdef HOMEWATCH_PC
const char *const BARS_NEXT = "5 GHz";  // the lower button's next view, from the bars
#else
const char *const BARS_NEXT = "arches";
#endif

void draw() {
#ifdef HOMEWATCH_PC
  if (view5) {
    draw5();
    return;
  }
#endif
  frame.fillSprite(TFT_BLACK);
  char right[24];
  snprintf(right, sizeof right, "%d networks", apCount);
  drawHeader(barsView ? "Channels: crowding" : "Channels", right, HEADER_COLOR);
  if (apCount == 0) {
    frame.setTextFont(2);
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString(wifiScanSweeps() ? "No networks heard." : "Listening for networks...", 8, 70);
    drawHints(nullptr, barsView ? BARS_NEXT : "bars");
    pushFrame();
    return;
  }
  if (barsView) drawBars();
  else drawArches();
  drawChannelAxis();

  // The recommendation.
  char line[64];
  frame.setTextFont(2);
  frame.setTextColor(TFT_GREEN);
  snprintf(line, sizeof line, "Least crowded of 1, 6, 11: channel %d", best);
  frame.drawString(line, 4, 136);
  // Where your own network is.
  frame.setTextFont(1);
  frame.setTextColor(TFT_LIGHTGREY);
  int own = ownChannel();
  if (!wifiLinkSsid()[0]) snprintf(line, sizeof line, "(your network isn't set up)");
#ifdef HOMEWATCH_PC
  else if (!own && own5()) snprintf(line, sizeof line, "Your network is on 5 GHz (the next view but one).");
#endif
  else if (!own) snprintf(line, sizeof line, "Your network isn't heard.");
  else if (own == best) snprintf(line, sizeof line, "Your network is on %d already.", own);
  else snprintf(line, sizeof line, "Your network is on channel %d.", own);
  frame.drawString(line, 4, 158);
  drawHints(nullptr, barsView ? BARS_NEXT : "bars");
  pushFrame();
}

void logScores(uint32_t now) {
#ifdef HOMEWATCH_PC
  bool same = best == loggedBest && best5 == loggedBest5;
#else
  bool same = best == loggedBest;
#endif
  if (same && now - lastLogMs < 10000) return;  // log changes, and every 10 s
  loggedBest = best;
  lastLogMs = now;
  char s1[8], s6[8], s11[8];
  fmtScore(s1, sizeof s1, score[1]);
  fmtScore(s6, sizeof s6, score[6]);
  fmtScore(s11, sizeof s11, score[11]);
  Serial.printf("[screen] Channel planner: %d networks; crowding ch1 %s, ch6 %s, ch11 %s dBm; least crowded: %d; yours: %d\n",
                apCount, s1, s6, s11, best, ownChannel());
#ifdef HOMEWATCH_PC
  loggedBest5 = best5;
  const ApInfo *o = own5();
  int lo = 0, hi = 0;
  if (o) span5(*o, lo, hi);
  Serial.printf("[screen] Channel planner 5 GHz: %d networks; least crowded 80 MHz block: %d-%d; yours: %d-%d\n",
                ap5Count, best5, best5 ? best5 + 12 : 0, lo, hi);
#endif
}

const char *viewName() {
#ifdef HOMEWATCH_PC
  if (view5) return "5 GHz";
#endif
  return barsView ? "bars" : "arches";
}

void enter() {
  wifiScanAcquire();
  wifiScanFocus(0);  // every channel
  seenSweeps = wifiScanSweeps();
  takeSnapshot();  // what the scanner already knows; no Settings filters
  computeScores();
  dirty = true;
  loggedBest = -1;
  lastLogMs = 0;
  Serial.printf("[screen] Channel planner: %s view (lower: switch view)\n", viewName());
}

void leave() { wifiScanRelease(); }

void tick(uint32_t now, const Input &in) {
  if (in.lowerShort) {
#ifdef HOMEWATCH_PC
    // arches -> bars -> 5 GHz -> arches
    if (view5) view5 = barsView = false;
    else if (barsView) view5 = true;
    else barsView = true;
#else
    barsView = !barsView;
#endif
    Serial.printf("[screen] Channel planner: %s view\n", viewName());
    dirty = true;
  }
  if (wifiScanSweeps() != seenSweeps) {  // a sweep finished: new data
    seenSweeps = wifiScanSweeps();
    takeSnapshot();
    computeScores();
#ifdef HOMEWATCH_PC
    if (apCount || ap5Count) logScores(now);
#else
    if (apCount) logScores(now);
#endif
    dirty = true;
  }
  if (dirty) {
    dirty = false;
    draw();
  }
}

}  // namespace

const Page channelsPage = {"Channel planner", enter, leave, tick, 0};
