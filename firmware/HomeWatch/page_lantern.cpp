// Lantern dive: you sink down a dark, endless well carrying a lantern. Rock
// ledges and spikes stick out of the walls; touch one and the dive is over.
// The lantern slowly burns down (only what's inside its light is drawn);
// catch the floating sparks to make it bright again. Light out = over too.
// The fall gets faster the deeper you go. Score = depth in metres.
//   hold the upper button: drift left     hold the lower button: drift right
//   (you keep drifting for a moment after letting go)
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// Best depth in flash (Preferences "games", key "lant_best").

#include <Preferences.h>
#include "games.h"
#include "display.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_DARK = rgb(4, 4, 9), C_AIR = rgb(22, 18, 30), C_WALL = rgb(64, 50, 44), C_WALL_LINE = rgb(46, 36, 32);
constexpr uint16_t C_LEDGE = rgb(96, 76, 60), C_LEDGE_TOP = rgb(150, 122, 92), C_SPIKE = rgb(190, 190, 200);
constexpr uint16_t C_SPARK = rgb(255, 230, 120), C_FLAME = rgb(255, 170, 50), C_BODY = rgb(120, 200, 255);
constexpr uint16_t C_TEXT = rgb(220, 215, 205), C_DIM = rgb(120, 110, 100), C_GOLD = rgb(255, 210, 60);

constexpr int TOP = 20;
constexpr int WL = 36, WR = SCREEN_W - 36;  // inner edges of the well's walls
constexpr int PY = 62;                      // the diver's screen y
constexpr int PR = 5;                       // the diver's radius (for hits)
constexpr int THICK = 9, SPIKE_H = 14;      // a ledge's thickness, a spike's base
constexpr int NOBS = 12, NSPARK = 8;
constexpr float LIGHT_START = 66, LIGHT_MAX = 92, LIGHT_MIN = 10, SPARK_LIGHT = 16;

enum Kind : uint8_t { LEDGE, SPIKE };
struct Obstacle {
  float y;      // map y of the top (0 = where the dive starts, grows downwards)
  int16_t a, b; // x extent; one end is on a wall
  uint8_t kind; // Kind
  bool used;
};
struct Spark {
  float y;
  int16_t x;
  bool alive;
};

enum State : uint8_t { TITLE, PLAYING, GAME_OVER, PAUSED };
State state = TITLE;
uint32_t stateMs = 0, lastMs = 0, lastDrawMs = 0, flashUntil = 0;
Obstacle obs[NOBS];
Spark sparks[NSPARK];
int nextObs = 0, nextSpark = 0;
float depth = 0, px = SCREEN_W / 2, vx = 0, light = LIGHT_START, fall = 45, spawnY = 0;
int best = 0;
bool burntOut = false;

void loadBest() {
  Preferences p;
  p.begin("games", true);
  best = p.getUInt("lant_best", 0);
  p.end();
}
void saveBest() {
  Preferences p;
  p.begin("games", false);
  p.putUInt("lant_best", best);
  p.end();
}

int score() { return (int)(depth / 10); }
float camY() { return depth - (PY - TOP); }  // map y at the top of the play area

void addObstacle(float y, int a, int b, uint8_t kind) {
  Obstacle &o = obs[nextObs];
  nextObs = (nextObs + 1) % NOBS;
  o.y = y, o.a = (int16_t)a, o.b = (int16_t)b, o.kind = kind, o.used = true;
}

// One more row of rock below the screen, and maybe a spark halfway to the next.
void spawnRow() {
  const int width = WR - WL;
  int r = random(100);
  uint8_t kind = random(100) < 35 + min(30, score() / 20) ? SPIKE : LEDGE;
  if (r < 18 && score() > 30) {
    // A pinch: rock from both sides with a hole somewhere in between.
    int hole = 74 - min(14, score() / 60);
    int h0 = random(WL + 20, WR - 20 - hole);
    addObstacle(spawnY, WL, h0, LEDGE);
    addObstacle(spawnY, h0 + hole, WR, LEDGE);
  } else {
    int len = random(40, width - 70);
    if (random(2)) addObstacle(spawnY, WL, WL + len, kind);
    else addObstacle(spawnY, WR - len, WR, kind);
  }
  float gap = random(40, 72) + fall * 0.35f;
  if (random(100) < 55) {
    Spark &s = sparks[nextSpark];
    nextSpark = (nextSpark + 1) % NSPARK;
    s.y = spawnY + gap / 2 + THICK / 2;
    s.x = (int16_t)random(WL + 12, WR - 12);
    s.alive = true;
  }
  spawnY += gap;
}

void startGame(uint32_t now) {
  for (auto &o : obs) o.used = false;
  for (auto &s : sparks) s.alive = false;
  nextObs = nextSpark = 0;
  depth = 0;
  px = SCREEN_W / 2;
  vx = 0;
  light = LIGHT_START;
  fall = 45;
  spawnY = SCREEN_H + 20;  // the first rock comes into view after a moment
  burntOut = false;
  state = PLAYING;
  stateMs = now;
  Serial.println("[screen] Lantern dive: new dive");
}

void gameOver(uint32_t now, bool lightOut) {
  state = GAME_OVER;
  stateMs = now;
  burntOut = lightOut;
  flashUntil = now + 250;
  bool record = score() > best;
  if (record) best = score(), saveBest();
  gardenAddSeeds(constrain(1 + score() / 100, 1, 5));
  Serial.printf("[screen] Lantern dive: %s at %d m%s\n", lightOut ? "light went out" : "hit the rock", score(),
                record ? " (new best!)" : "");
}

bool hitsObstacle(const Obstacle &o, float wy) {
  float top = o.y, cy = wy;  // the diver's map y
  if (o.kind == LEDGE) {
    float nx = constrain(px, (float)o.a, (float)o.b), ny = constrain(cy, top, top + THICK);
    float dx = px - nx, dy = cy - ny;
    return dx * dx + dy * dy < PR * PR;
  }
  // A spike: a triangle with its base on the wall and its tip pointing inwards.
  bool fromLeft = o.a == WL;
  float len = o.b - o.a;
  float along = fromLeft ? (px - PR) - o.a : o.b - (px + PR);  // how far from the wall the diver's near edge is
  if (along >= len) return false;
  along = max(0.0f, along);
  float half = SPIKE_H / 2.0f * (1 - along / len);
  return fabsf(cy - (top + SPIKE_H / 2.0f)) < half + PR * 0.7f;
}

void update(float dt, uint32_t now, bool left, bool right) {
  // Drifting, with some inertia.
  const float ACC = 420, MAXV = 150;
  if (left != right) vx += (left ? -ACC : ACC) * dt;
  else vx -= vx * min(1.0f, 3.0f * dt);
  vx = constrain(vx, -MAXV, MAXV);
  px += vx * dt;
  if (px < WL + PR) px = WL + PR, vx = fabsf(vx) * 0.3f;
  if (px > WR - PR) px = WR - PR, vx = -fabsf(vx) * 0.3f;
  // Falling, faster with depth.
  fall = min(170.0f, 45 + depth / 28);
  depth += fall * dt;
  while (spawnY < camY() + SCREEN_H + 40) spawnRow();
  // The lantern burns down, a little faster deeper down.
  light -= (3.2f + min(3.0f, depth / 3000)) * dt;
  float wy = depth;
  for (auto &s : sparks) {
    if (!s.alive) continue;
    if (s.y < camY() - 20) { s.alive = false; continue; }
    float dx = s.x - px, dy = s.y - wy;
    if (dx * dx + dy * dy < (PR + 7) * (PR + 7)) {
      s.alive = false;
      light = min(LIGHT_MAX, light + SPARK_LIGHT);
    }
  }
  for (auto &o : obs) {
    if (!o.used) continue;
    if (o.y < camY() - 30) { o.used = false; continue; }
    if (hitsObstacle(o, wy)) { gameOver(now, false); return; }
  }
  if (light < LIGHT_MIN) gameOver(now, true);
}

void text(const char *t, int y, int font, uint16_t c) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(TC_DATUM);
  frame.drawString(t, SCREEN_W / 2, y);
  frame.setTextDatum(TL_DATUM);
}

void draw(uint32_t now) {
  float cam = camY();
  frame.fillSprite(C_AIR);
  // Walls, with joints that scroll past.
  frame.fillRect(0, TOP, WL, SCREEN_H - TOP, C_WALL);
  frame.fillRect(WR, TOP, SCREEN_W - WR, SCREEN_H - TOP, C_WALL);
  int off = (int)fmodf(cam, 24.0f);
  for (int y = TOP - off; y < SCREEN_H; y += 24) {
    if (y >= TOP) {
      frame.drawFastHLine(0, y, WL, C_WALL_LINE);
      frame.drawFastHLine(WR, y, SCREEN_W - WR, C_WALL_LINE);
    }
    int y2 = y + 12;
    if (y2 >= TOP && y2 < SCREEN_H) {
      frame.drawFastVLine(WL / 2, y, 12, C_WALL_LINE);
      frame.drawFastVLine(WR + (SCREEN_W - WR) / 2, y2, 12, C_WALL_LINE);
    }
  }
  // Rock.
  for (auto &o : obs) {
    if (!o.used) continue;
    int y = TOP + (int)(o.y - cam);
    if (y > SCREEN_H || y < TOP - SPIKE_H) continue;
    if (o.kind == LEDGE) {
      frame.fillRect(o.a, y, o.b - o.a, THICK, C_LEDGE);
      frame.drawFastHLine(o.a, y, o.b - o.a, C_LEDGE_TOP);
    } else if (o.a == WL) {
      frame.fillTriangle(o.a, y, o.a, y + SPIKE_H, o.b, y + SPIKE_H / 2, C_SPIKE);
    } else {
      frame.fillTriangle(o.b, y, o.b, y + SPIKE_H, o.a, y + SPIKE_H / 2, C_SPIKE);
    }
  }
  // The diver: a small round body under a swinging lantern.
  int dx = (int)px, dy = PY;
  bool alive = state != GAME_OVER;
  frame.fillCircle(dx, dy, PR, alive ? C_BODY : rgb(120, 60, 60));
  int lx = dx - (int)(vx / 40), ly = dy + 9;
  frame.drawLine(dx, dy + PR, lx, ly - 2, C_DIM);
  frame.fillRect(lx - 2, ly - 2, 5, 6, C_FLAME);
  // Darkness outside the light circle, one row at a time.
  float r = state == GAME_OVER && burntOut ? 0 : light;
  if (state == TITLE) r = LIGHT_START;
  for (int y = TOP; y < SCREEN_H; y++) {
    float d = y - ly;
    if (fabsf(d) >= r) {
      frame.drawFastHLine(0, y, SCREEN_W, C_DARK);
      continue;
    }
    int half = (int)sqrtf(r * r - d * d);
    if (lx - half > 0) frame.drawFastHLine(0, y, lx - half, C_DARK);
    if (lx + half < SCREEN_W) frame.drawFastHLine(lx + half, y, SCREEN_W - (lx + half), C_DARK);
  }
  // A faint glow ring at the light's edge.
  if (r > 4) frame.drawCircle(lx, ly, (int)r, rgb(40, 30, 20));
  // Sparks glow by themselves, so they show in the dark too (twinkling).
  for (auto &s : sparks) {
    if (!s.alive) continue;
    int y = TOP + (int)(s.y - cam);
    if (y < TOP || y >= SCREEN_H) continue;
    bool tw = ((now / 120) + s.x) % 3;
    frame.fillCircle(s.x, y, tw ? 2 : 3, C_SPARK);
    if (!tw) frame.drawFastHLine(s.x - 5, y, 11, C_SPARK), frame.drawFastVLine(s.x, y - 5, 11, C_SPARK);
  }
  if ((int32_t)(flashUntil - now) > 0) frame.fillRect(0, TOP, SCREEN_W, SCREEN_H - TOP, rgb(120, 40, 30));
  // Score bar, with a light meter.
  frame.fillRect(0, 0, SCREEN_W, TOP, rgb(30, 24, 20));
  frame.setTextFont(2);
  frame.setTextColor(C_TEXT);
  char s[40];
  snprintf(s, sizeof s, "Lantern  %d m", score());
  frame.drawString(s, 4, 2);
  frame.setTextDatum(TR_DATUM);
  snprintf(s, sizeof s, "best %d", best);
  frame.drawString(s, SCREEN_W - 4, 2);
  frame.setTextDatum(TL_DATUM);
  int mw = 80, mx = 140;
  frame.drawRect(mx, 6, mw, 8, C_DIM);
  float lf = state == PLAYING || state == PAUSED ? light : (burntOut ? 0 : light);
  int fillW = (int)((mw - 2) * constrain((lf - LIGHT_MIN) / (LIGHT_MAX - LIGHT_MIN), 0.0f, 1.0f));
  frame.fillRect(mx + 1, 7, fillW, 6, lf < 25 && (now / 250) % 2 ? rgb(255, 80, 40) : C_FLAME);
  if (state != PLAYING) {
    frame.fillRoundRect(50, 36, SCREEN_W - 100, 100, 8, rgb(30, 24, 20));
    bool blink = (now / 500) % 2;
    if (state == TITLE) {
      text("Lantern dive", 42, 4, C_SPARK);
      text("hold top button: drift left", 70, 2, C_TEXT);
      text("hold bottom button: drift right", 86, 2, C_TEXT);
      text("dodge the rock, catch sparks", 102, 2, C_DIM);
      if (blink) text("press a button to start", 118, 2, C_GOLD);
    } else if (state == GAME_OVER) {
      text(score() >= best && score() ? "New best!" : (burntOut ? "Light out!" : "Ouch!"), 44, 4, C_GOLD);
      snprintf(s, sizeof s, "depth %d m, best %d m", score(), best);
      text(s, 80, 2, C_TEXT);
      if (blink && now - stateMs > 1000) text("press a button", 108, 2, C_GOLD);
    } else {
      text("Paused", 46, 4, C_TEXT);
      text("bottom button: new dive", 80, 2, C_DIM);
      if (blink) text("top button: carry on", 104, 2, C_GOLD);
    }
  }
  pushFrame();
}

void enter() {
  loadBest();
  if (state == PLAYING) state = PAUSED;
  lastMs = millis();
  lastDrawMs = 0;
  Serial.printf("[screen] Lantern dive (best %d m)\n", best);
}

void leave() {
  if (state == PLAYING) state = PAUSED;
}

void tick(uint32_t now, const Input &in) {
  float dt = min<uint32_t>(now - lastMs, 50) / 1000.0f;
  lastMs = now;
  bool pressed = in.upperShort || in.lowerShort;
  switch (state) {
    case TITLE:
      if (pressed) startGame(now);
      break;
    case PLAYING:
      update(dt, now, in.upperHeld, in.lowerHeld);
      break;
    case GAME_OVER:
      if (pressed && now - stateMs >= 1000) startGame(now);
      break;
    case PAUSED:
      if (in.upperShort) state = PLAYING, vx = 0, Serial.println("[screen] Lantern dive: carry on");
      else if (in.lowerShort) startGame(now);
      break;
  }
  if (now - lastDrawMs < (state == PLAYING || (int32_t)(flashUntil - now) > 0 ? 33u : 100u)) return;
  lastDrawMs = now;
  draw(now);
}

}  // namespace

const Page lanternPage = {"Lantern dive", enter, leave, tick, PAGE_GAME};
