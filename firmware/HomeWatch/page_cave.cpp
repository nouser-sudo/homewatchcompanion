// Cave flyer: fly a little glider through a winding cave that keeps narrowing.
//   hold either button: climb        let go: drop
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// Score = how far you got. Best in flash (Preferences "games", key "cave_best").

#include <Preferences.h>
#include "games.h"
#include "display.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_AIR = rgb(10, 12, 24), C_ROCK = rgb(70, 52, 40), C_EDGE = rgb(140, 110, 80), C_GLIDER = rgb(120, 220, 255);
constexpr uint16_t C_FLAME = rgb(255, 170, 60), C_TEXT = rgb(220, 215, 205), C_DIM = rgb(120, 110, 100), C_GOLD = rgb(255, 210, 60);

constexpr int TOP = 20, BOTTOM = SCREEN_H, COLW = 4, NCOL = SCREEN_W / COLW + 2;
constexpr int GLIDER_X = 64;
constexpr float GRAVITY = 260, THRUST = 440, MAX_VY = 170;

enum State : uint8_t { TITLE, PLAYING, CRASHED, PAUSED };
State state = TITLE;
uint32_t stateMs = 0, lastMs = 0, lastDrawMs = 0;
uint8_t topH[NCOL], botH[NCOL];  // rock from the top / bottom, per column (pixels)
int first = 0;                   // the ring's leftmost column
float shift = 0;                 // pixels the leftmost column has moved out
float y = 90, vy = 0, speed = 70, distance = 0;
float centre = 95, gap = 100;
int best = 0;

void loadBest() {
  Preferences p;
  p.begin("games", true);
  best = p.getUInt("cave_best", 0);
  p.end();
}
void saveBest() {
  Preferences p;
  p.begin("games", false);
  p.putUInt("cave_best", best);
  p.end();
}

int score() { return (int)(distance / 10); }

// The next column: the cave's middle wanders, and the gap narrows with distance.
void makeColumn(int i) {
  gap = max(42.0f, 100.0f - distance / 120.0f);
  centre += random(-4, 5);
  float lo = TOP + gap / 2 + 4, hi = BOTTOM - gap / 2 - 4;
  centre = constrain(centre, lo, hi);
  float g = gap;
  if (distance > 300 && random(40) == 0) g = gap * 0.7f;  // a rock pinch now and then
  topH[i] = (uint8_t)max(0.0f, centre - g / 2 - TOP);
  botH[i] = (uint8_t)max(0.0f, BOTTOM - (centre + g / 2));
}

void startGame(uint32_t now) {
  centre = 95;
  gap = 100;
  distance = 0;
  speed = 70;
  first = 0;
  shift = 0;
  for (int i = 0; i < NCOL; i++) makeColumn(i);
  y = 95;
  vy = 0;
  state = PLAYING;
  stateMs = now;
  Serial.println("[screen] Cave flyer: new game");
}

void crash(uint32_t now) {
  state = CRASHED;
  stateMs = now;
  bool record = score() > best;
  if (record) best = score(), saveBest();
  Serial.printf("[screen] Cave flyer: crashed at %d%s\n", score(), record ? " (new best!)" : "");
}

int col(int k) { return (first + k) % NCOL; }  // k = 0 is the leftmost on screen

void update(float dt, uint32_t now, bool thrust) {
  vy += (thrust ? -THRUST : GRAVITY) * dt;
  vy = constrain(vy, -MAX_VY, MAX_VY);
  y += vy * dt;
  speed = min(170.0f, 70 + distance / 60);
  float move = speed * dt;
  distance += move;
  shift += move;
  while (shift >= COLW) {  // the leftmost column has gone: a new one on the right
    shift -= COLW;
    makeColumn(first);
    first = (first + 1) % NCOL;
  }
  // The glider is about 10 x 6 pixels: check the columns it covers.
  for (int px = GLIDER_X - 5; px <= GLIDER_X + 5; px += 2) {
    int k = (int)((px + shift) / COLW);
    if (k < 0 || k >= NCOL) continue;
    int c = col(k);
    if (y - 3 < TOP + topH[c] || y + 3 > BOTTOM - botH[c]) {
      crash(now);
      return;
    }
  }
}

void text(const char *t, int yy, int font, uint16_t c) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(TC_DATUM);
  frame.drawString(t, SCREEN_W / 2, yy);
  frame.setTextDatum(TL_DATUM);
}

void draw(uint32_t now, bool thrust) {
  frame.fillSprite(C_AIR);
  for (int k = 0; k < NCOL; k++) {
    int c = col(k), x = k * COLW - (int)shift;
    if (topH[c]) frame.fillRect(x, TOP, COLW, topH[c], C_ROCK), frame.drawFastHLine(x, TOP + topH[c] - 1, COLW, C_EDGE);
    if (botH[c]) frame.fillRect(x, BOTTOM - botH[c], COLW, botH[c], C_ROCK), frame.drawFastHLine(x, BOTTOM - botH[c], COLW, C_EDGE);
  }
  // The glider: a dart pointing right, a flame while climbing.
  int gy = (int)y;
  float tilt = constrain(vy / MAX_VY, -1.0f, 1.0f) * 3;
  frame.fillTriangle(GLIDER_X + 6, gy + (int)tilt, GLIDER_X - 5, gy - 4, GLIDER_X - 5, gy + 4, C_GLIDER);
  if (thrust && state == PLAYING && (now / 60) % 2) frame.fillTriangle(GLIDER_X - 6, gy - 2, GLIDER_X - 6, gy + 2, GLIDER_X - 11, gy, C_FLAME);
  // Score bar.
  frame.fillRect(0, 0, SCREEN_W, TOP, rgb(30, 24, 20));
  frame.setTextFont(2);
  frame.setTextColor(C_TEXT);
  char s[40];
  snprintf(s, sizeof s, "Cave flyer   %d", score());
  frame.drawString(s, 4, 2);
  frame.setTextDatum(TR_DATUM);
  snprintf(s, sizeof s, "best %d", best);
  frame.drawString(s, SCREEN_W - 4, 2);
  frame.setTextDatum(TL_DATUM);
  if (state != PLAYING) {
    frame.fillRoundRect(60, 40, SCREEN_W - 120, 90, 8, rgb(30, 24, 20));
    bool blink = (now / 500) % 2;
    if (state == TITLE) {
      text("Cave flyer", 48, 4, C_GLIDER);
      text("hold a button: climb, let go: drop", 80, 2, C_TEXT);
      if (blink) text("press a button to start", 106, 2, C_GOLD);
    } else if (state == CRASHED) {
      text(score() >= best && score() ? "New best!" : "Crashed!", 48, 4, C_GOLD);
      snprintf(s, sizeof s, "distance %d, best %d", score(), best);
      text(s, 82, 2, C_TEXT);
      if (blink && now - stateMs > 1000) text("press a button", 106, 2, C_GOLD);
    } else {
      text("Paused", 48, 4, C_TEXT);
      text("bottom button: new game", 82, 2, C_DIM);
      if (blink) text("top button: carry on", 106, 2, C_GOLD);
    }
  }
  pushFrame();
}

void enter() {
  loadBest();
  if (state == PLAYING) state = PAUSED;
  lastMs = millis();
  lastDrawMs = 0;
  Serial.printf("[screen] Cave flyer (best %d)\n", best);
}

void leave() {
  if (state == PLAYING) state = PAUSED;
}

void tick(uint32_t now, const Input &in) {
  float dt = min<uint32_t>(now - lastMs, 50) / 1000.0f;
  lastMs = now;
  bool thrust = in.upperHeld || in.lowerHeld;
  bool pressed = in.upperShort || in.lowerShort;
  switch (state) {
    case TITLE:
      if (pressed) startGame(now);
      break;
    case PLAYING:
      update(dt, now, thrust);
      break;
    case CRASHED:
      if (pressed && now - stateMs >= 1000) startGame(now);
      break;
    case PAUSED:
      if (in.upperShort) state = PLAYING, vy = 0;
      else if (in.lowerShort) startGame(now);
      break;
  }
  if (now - lastDrawMs < (state == PLAYING ? 30u : 100u)) return;
  lastDrawMs = now;
  draw(now, thrust);
}

}  // namespace

const Page cavePage = {"Cave flyer", enter, leave, tick, PAGE_GAME};
