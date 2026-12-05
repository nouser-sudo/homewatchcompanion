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
//   lower button: arches <-> bars (the crowding score of each channel)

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

void drawName(const ApInfo &a, uint16_t color) {
  char name[33];
  if (a.ssid[0]) printableCopy(name, sizeof name, a.ssid);
  else snprintf(name, sizeof name, "(hidden)");
  if (strlen(name) > 10) strcpy(name + 8, "..");  // keep labels short: they overlap easily
  frame.setTextFont(1);
  frame.setTextColor(color);
  frame.setTextDatum(BC_DATUM);
  frame.drawString(name, xFor(a.channel), max(yFor(a.rssi) - 2, TOP_Y + 8));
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

void draw() {
  frame.fillSprite(TFT_BLACK);
  char right[24];
  snprintf(right, sizeof right, "%d networks", apCount);
  drawHeader(barsView ? "Channels: crowding" : "Channels", right, HEADER_COLOR);
  if (apCount == 0) {
    frame.setTextFont(2);
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString(wifiScanSweeps() ? "No networks heard." : "Listening for networks...", 8, 70);
    drawHints(nullptr, barsView ? "arches" : "bars");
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
  else if (!own) snprintf(line, sizeof line, "Your network isn't heard.");
  else if (own == best) snprintf(line, sizeof line, "Your network is on %d already.", own);
  else snprintf(line, sizeof line, "Your network is on channel %d.", own);
  frame.drawString(line, 4, 158);
  drawHints(nullptr, barsView ? "arches" : "bars");
  pushFrame();
}

void logScores(uint32_t now) {
  if (best == loggedBest && now - lastLogMs < 10000) return;  // log changes, and every 10 s
  loggedBest = best;
  lastLogMs = now;
  char s1[8], s6[8], s11[8];
  fmtScore(s1, sizeof s1, score[1]);
  fmtScore(s6, sizeof s6, score[6]);
  fmtScore(s11, sizeof s11, score[11]);
  Serial.printf("[screen] Channel planner: %d networks; crowding ch1 %s, ch6 %s, ch11 %s dBm; least crowded: %d; yours: %d\n",
                apCount, s1, s6, s11, best, ownChannel());
}

void enter() {
  wifiScanAcquire();
  wifiScanFocus(0);  // every channel
  seenSweeps = wifiScanSweeps();
  apCount = wifiScanSnapshot(aps, WIFI_MAX_APS, SHOW_MS, false);  // what the scanner already knows; no Settings filters
  computeScores();
  dirty = true;
  loggedBest = -1;
  lastLogMs = 0;
  Serial.printf("[screen] Channel planner: %s view (lower: switch view)\n", barsView ? "bars" : "arches");
}

void leave() { wifiScanRelease(); }

void tick(uint32_t now, const Input &in) {
  if (in.lowerShort) {
    barsView = !barsView;
    Serial.printf("[screen] Channel planner: %s view\n", barsView ? "bars" : "arches");
    dirty = true;
  }
  if (wifiScanSweeps() != seenSweeps) {  // a sweep finished: new data
    seenSweeps = wifiScanSweeps();
    apCount = wifiScanSnapshot(aps, WIFI_MAX_APS, SHOW_MS, false);
    computeScores();
    if (apCount) logScores(now);
    dirty = true;
  }
  if (dirty) {
    dirty = false;
    draw();
  }
}

}  // namespace

const Page channelsPage = {"Channel planner", enter, leave, tick, 0};
