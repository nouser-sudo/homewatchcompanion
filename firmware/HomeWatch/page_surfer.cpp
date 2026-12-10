// Channel surfer: ride a little glider-board through towers made of the real
// WiFi around you. Every channel becomes a tower (2.4 GHz channels 1-13, plus
// the 5 GHz ones the PC version hears), one after another, alternating from
// the ground and from the sky; the busier and stronger the networks on a
// channel, the taller its tower. Quiet channels leave gaps. When a new scan
// comes in, the towers ahead grow or shrink to match. With no WiFi heard at
// all the level is flat (only the ground to avoid).
//   upper button: flap up       lower button: dive
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// Only the shared PASSIVE WiFi scanner is used (it just listens).
// Best distance in flash (Preferences "games", key "surf_best", metres).

#include <Preferences.h>
#include <new>
#include "games.h"
#include "display.h"
#include "scan_wifi.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_BG = rgb(14, 18, 40), C_PANEL = rgb(26, 30, 60), C_TEXT = rgb(220, 222, 240), C_DIM = rgb(115, 118, 150);
constexpr uint16_t C_GOLD = rgb(255, 210, 60), C_GROUND = rgb(40, 70, 60), C_WAVE = rgb(34, 44, 86);
constexpr uint16_t C_TOWER24 = rgb(60, 200, 170), C_TOWER5 = rgb(170, 110, 240);

constexpr int TOP = 18, GROUND_Y = SCREEN_H - 10, PLAY_H = GROUND_Y - TOP;
constexpr int MAX_TOWER = PLAY_H - 54;  // always leaves room to slip past
constexpr int SEG_W = 64, COL_W = 18, MAX_COLS = 8;
constexpr int PX = 64, PW = 14, PH = 8;  // the player's x and size
constexpr int MAX_CH = 40;

enum State : uint8_t { TITLE, PLAYING, GAME_OVER, PAUSED };
State state = TITLE;
uint32_t stateMs = 0, lastMs = 0, lastDrawMs = 0, lastScanCheckMs = 0, seenSweeps = 0;
int best = 0;
bool upWas = true, lowWas = true;

// The channels heard, and how tall each one's tower should be.
struct Chan {
  uint8_t ch, band;
  float h;  // target tower height in pixels (0 = quiet: a gap)
};
Chan chans[MAX_CH];
int nCh = 0, apsHeard = 0;
int cycle = 0;  // which channel the next tower is made from

// Towers on (or about to come on) the screen.
struct Col {
  float x, h;  // h eases towards its channel's target
  uint8_t ch, band;
  bool fromTop;
};
Col cols[MAX_COLS];
int nCols = 0, spawned = 0;

float py = 0, vy = 0, dist = 0, speed = 80, nextSpawnX = 0;
bool crashed = false;

ApInfo *aps = nullptr;  // scanner snapshot (allocated in enter, freed in leave)

void loadBest() {
  Preferences p;
  p.begin("games", true);
  best = p.getUInt("surf_best", 0);
  p.end();
}
void saveBest() {
  Preferences p;
  p.begin("games", false);
  p.putUInt("surf_best", best);
  p.end();
}

int metres() { return (int)(dist / 10); }

// Rebuilds the channel list from the scanner: the 13 2.4 GHz channels always,
// plus any 5 GHz channel that has a network on it. Height from the networks'
// summed strength: each counts (rssi + 95), so a -60 dBm network adds 35.
void readChannels() {
  for (int i = 0; i < 13; i++) chans[i] = {(uint8_t)(i + 1), 2, 0};
  nCh = 13;
  float busy[MAX_CH] = {};
  apsHeard = aps ? wifiScanSnapshot(aps, WIFI_MAX_APS, 20000, false) : 0;
  for (int i = 0; i < apsHeard; i++) {
    const ApInfo &a = aps[i];
    int k = -1;
    if (a.band == 2 && a.channel >= 1 && a.channel <= 13) k = a.channel - 1;
    else if (a.band == 5) {
      for (int j = 13; j < nCh; j++)
        if (chans[j].ch == a.channel) k = j;
      if (k < 0 && nCh < MAX_CH) {  // a new 5 GHz channel: insert it in order
        int at = nCh;
        while (at > 13 && chans[at - 1].ch > a.channel) chans[at] = chans[at - 1], busy[at] = busy[at - 1], at--;
        chans[at] = {a.channel, 5, 0};
        busy[at] = 0;
        nCh++;
        k = at;
      }
    }
    if (k >= 0) busy[k] += max(0, a.rssi + 95);
  }
  for (int i = 0; i < nCh; i++)
    chans[i].h = busy[i] <= 0 ? 0 : max(12.0f, MAX_TOWER * (1 - expf(-busy[i] / 60.0f)));
}

float targetFor(uint8_t ch, uint8_t band) {
  for (int i = 0; i < nCh; i++)
    if (chans[i].ch == ch && chans[i].band == band) return chans[i].h;
  return 0;
}

void spawnCol(float x) {
  if (nCols >= MAX_COLS || !nCh) return;
  const Chan &c = chans[cycle % nCh];
  cycle = (cycle + 1) % nCh;
  Col &k = cols[nCols++];
  k.x = x;
  k.ch = c.ch;
  k.band = c.band;
  k.h = c.h;
  k.fromTop = spawned++ & 1;
}

void startGame(uint32_t now) {
  py = TOP + PLAY_H / 2;
  vy = 0;
  dist = 0;
  speed = 80;
  nCols = 0;
  spawned = 0;
  cycle = 0;
  crashed = false;
  for (float x = SCREEN_W; x < SCREEN_W + SEG_W * 2; x += SEG_W) spawnCol(x);  // the first towers start off the right edge: a run-up
  nextSpawnX = SCREEN_W + SEG_W * 2;
  state = PLAYING;
  stateMs = now;
  Serial.printf("[screen] Channel surfer: new game (%d channels, %d networks)\n", nCh, apsHeard);
}

void gameOver(uint32_t now) {
  state = GAME_OVER;
  stateMs = now;
  crashed = true;
  int m = metres();
  bool record = m > best;
  if (record) best = m, saveBest();
  int seeds = constrain(1 + m / 150, 1, 5);
  gardenAddSeeds(seeds);
  Serial.printf("[screen] Channel surfer: crashed at %d m%s, %d seeds\n", m, record ? " (new best!)" : "", seeds);
}

bool hits(const Col &c) {
  if (c.h <= 0) return false;
  if (PX + PW <= c.x || PX >= c.x + COL_W) return false;
  if (c.fromTop) return py < TOP + c.h;
  return py + PH > GROUND_Y - c.h;
}

void step(uint32_t now, float dt, bool flap, bool dive) {
  if (flap) vy = -165;
  if (dive) vy = max(vy, 0.0f) + 200;
  vy = min(vy + 430 * dt, 320.0f);
  py += vy * dt;
  if (py < TOP) py = TOP, vy = 0;  // bump the sky
  speed = min(170.0f, 80 + dist * 0.012f);
  float dx = speed * dt;
  dist += dx;
  nextSpawnX -= dx;
  for (int i = 0; i < nCols; i++) {
    Col &c = cols[i];
    c.x -= dx;
    float target = targetFor(c.ch, c.band);
    if (c.x > SCREEN_W) c.h = target;  // not on screen yet: re-shape at once
    else if (c.h < target) c.h = min(target, c.h + 30 * dt);  // on screen: grow / shrink visibly
    else if (c.h > target) c.h = max(target, c.h - 30 * dt);
  }
  int w = 0;  // drop towers that have gone off the left
  for (int i = 0; i < nCols; i++)
    if (cols[i].x + COL_W > -2) cols[w++] = cols[i];
  nCols = w;
  while (nextSpawnX < SCREEN_W + SEG_W && nCols < MAX_COLS) spawnCol(nextSpawnX), nextSpawnX += SEG_W;
  if (py + PH >= GROUND_Y) {
    py = GROUND_Y - PH;
    gameOver(now);
    return;
  }
  for (int i = 0; i < nCols; i++)
    if (hits(cols[i])) {
      gameOver(now);
      return;
    }
}

void text(const char *t, int y, int font, uint16_t c) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(TC_DATUM);
  frame.drawString(t, SCREEN_W / 2, y);
  frame.setTextDatum(TL_DATUM);
}

void drawTower(const Col &c) {
  if (c.h <= 0) {  // a quiet channel: just a faint marker on the ground
    frame.drawFastHLine((int)c.x, GROUND_Y + 1, COL_W, C_DIM);
    return;
  }
  uint16_t col = c.band == 5 ? C_TOWER5 : C_TOWER24, dark = (col >> 1) & 0x7BEF;
  int h = (int)c.h, x = (int)c.x;
  int y = c.fromTop ? TOP : GROUND_Y - h;
  frame.fillRect(x, y, COL_W, h, dark);
  frame.fillRect(x + 3, y, COL_W - 6, h, col);
  for (int yy = y + 4; yy < y + h - 2; yy += 7) frame.drawFastHLine(x + 3, yy, COL_W - 6, dark);  // rungs
  int capY = c.fromTop ? y + h - 4 : y;
  frame.fillRect(x - 2, capY, COL_W + 4, 4, col);
  char s[6];
  snprintf(s, sizeof s, "%d", c.ch);
  frame.setTextFont(1);
  frame.setTextColor(TFT_WHITE);
  frame.setTextDatum(TC_DATUM);
  frame.drawString(s, x + COL_W / 2, c.fromTop ? capY - 9 : capY + 6);
  frame.setTextDatum(TL_DATUM);
}

void drawPlayer(uint32_t now) {
  int x = PX, y = (int)py;
  float tilt = constrain(vy / 300.0f, -1.0f, 1.0f);
  int nose = (int)(tilt * 3);
  // The board.
  frame.fillTriangle(x, y + PH - 2 - nose, x + PW, y + PH - 2 + nose, x, y + PH, C_GOLD);
  frame.drawLine(x, y + PH - 1, x + PW, y + PH - 1 + nose, rgb(200, 140, 30));
  // The rider: a round head and a scarf that flutters.
  frame.fillCircle(x + 7, y + 1, 3, rgb(250, 230, 210));
  frame.drawLine(x + 7, y + 3, x + 6, y + PH - 3, C_TEXT);
  int flutter = (now / 120) % 2;
  frame.drawLine(x + 5, y + 2, x - 3, y + 1 + flutter * 2, rgb(255, 90, 90));
  if (crashed)
    for (int k = 0; k < 6; k++)
      frame.drawLine(x + 7, y + 4, x + 7 + (int)(cosf(k * 1.05f) * 10), y + 4 + (int)(sinf(k * 1.05f) * 10), C_GOLD);
}

void draw(uint32_t now) {
  frame.fillSprite(C_BG);
  // Radio waves drifting behind.
  for (int x = 0; x < SCREEN_W; x += 2) {
    float ph = (x + dist * 0.3f) * 0.05f;
    frame.drawPixel(x, TOP + 40 + (int)(sinf(ph) * 10), C_WAVE);
    frame.drawPixel(x, TOP + 90 + (int)(sinf(ph * 0.7f + 1) * 14), C_WAVE);
  }
  frame.fillRect(0, GROUND_Y, SCREEN_W, SCREEN_H - GROUND_Y, C_GROUND);
  for (int x = -((int)dist % 16); x < SCREEN_W; x += 16) frame.drawFastVLine(x, GROUND_Y + 3, 4, rgb(60, 100, 85));
  for (int i = 0; i < nCols; i++) drawTower(cols[i]);
  if (state != TITLE) drawPlayer(now);

  frame.fillRect(0, 0, SCREEN_W, TOP, C_PANEL);
  char s[48];
  frame.setTextFont(2);
  frame.setTextColor(C_TEXT);
  snprintf(s, sizeof s, "Channel surfer   %d m", metres());
  frame.drawString(s, 4, 1);
  frame.setTextDatum(TR_DATUM);
  snprintf(s, sizeof s, "best %d m", best);
  frame.drawString(s, SCREEN_W - 4, 1);
  frame.setTextDatum(TL_DATUM);
  if (state == PLAYING && !apsHeard && now - stateMs < 4000) text("No WiFi heard: a flat level", 30, 2, C_DIM);

  if (state != PLAYING) {
    frame.fillRoundRect(30, 28, SCREEN_W - 60, 112, 8, C_PANEL);
    bool blink = (now / 500) % 2;
    if (state == TITLE) {
      text("Channel surfer", 34, 4, C_GOLD);
      text("Each WiFi channel nearby is a tower:", 62, 2, C_TEXT);
      text("busier channels stand taller.", 78, 2, C_TEXT);
      if (apsHeard) snprintf(s, sizeof s, "upper: flap up   lower: dive   (%d networks)", apsHeard);
      else snprintf(s, sizeof s, "upper: flap up   lower: dive   (no WiFi: flat)");
      text(s, 98, 2, C_DIM);
      if (blink) text("press a button to start", 118, 2, C_GOLD);
    } else if (state == GAME_OVER) {
      text(metres() >= best && metres() ? "New best!" : "Wiped out!", 34, 4, C_GOLD);
      snprintf(s, sizeof s, "%d m, best %d m", metres(), best);
      text(s, 70, 2, C_TEXT);
      snprintf(s, sizeof s, "%d channels, %d networks", nCh, apsHeard);
      text(s, 90, 2, C_DIM);
      if (blink && now - stateMs > 1000) text("press a button", 116, 2, C_GOLD);
    } else {
      text("Paused", 34, 4, C_TEXT);
      text("lower button: new game", 74, 2, C_DIM);
      if (blink) text("upper button: carry on", 98, 2, C_GOLD);
    }
  }
  pushFrame();
}

void enter() {
  loadBest();
  if (!aps) aps = new (std::nothrow) ApInfo[WIFI_MAX_APS];
  if (!aps) Serial.println("[screen] Channel surfer: not enough memory for the scan, the level stays flat");
  wifiScanAcquire();
  wifiScanFocus(0);  // every channel
  seenSweeps = wifiScanSweeps();
  readChannels();
  upWas = lowWas = true;
  if (state == PLAYING) state = PAUSED;
  lastMs = millis();
  lastDrawMs = lastScanCheckMs = 0;
  Serial.printf("[screen] Channel surfer (best %d m, %d networks)\n", best, apsHeard);
}

void leave() {
  if (state == PLAYING) state = PAUSED;
  wifiScanRelease();
  delete[] aps;
  aps = nullptr;
}

void tick(uint32_t now, const Input &in) {
  float dt = min<uint32_t>(now - lastMs, 50) / 1000.0f;
  lastMs = now;
  bool upDown = in.upperHeld && !upWas, lowDown = in.lowerHeld && !lowWas;  // act the moment a button goes down
  upWas = in.upperHeld;
  lowWas = in.lowerHeld;
  bool pressed = in.upperShort || in.lowerShort;
  if (now - lastScanCheckMs >= 500) {
    lastScanCheckMs = now;
    uint32_t sw = wifiScanSweeps();
    if (sw != seenSweeps) {
      seenSweeps = sw;
      readChannels();
    }
  }
  switch (state) {
    case TITLE:
      if (pressed) startGame(now);
      break;
    case PLAYING:
      step(now, dt, upDown, lowDown);
      break;
    case GAME_OVER:
      if (pressed && now - stateMs >= 1000) startGame(now);
      break;
    case PAUSED:
      if (in.upperShort) state = PLAYING, stateMs = now, lastMs = now;
      else if (in.lowerShort) startGame(now);
      break;
  }
  if (now - lastDrawMs < (state == PLAYING ? 30u : 100u)) return;
  lastDrawMs = now;
  draw(now);
}

}  // namespace

const Page surferPage = {"Channel surfer", enter, leave, tick, PAGE_GAME};
