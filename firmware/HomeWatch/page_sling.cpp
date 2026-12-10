// Seed sling: fling Sprig's seeds from a twig slingshot at towers of wooden
// crates and stone slabs, and knock out the grumpy weed-beetles hiding in them.
// A beetle is out after a hard hit, a hard fall, or a block landing on it.
// Three seeds a level; the level is cleared when every beetle is gone, and
// each seed you didn't need is a 1000 bonus. 22 levels, then they loop with
// tougher beetles and crates. Seeds: brown (plain), grey nut (heavy), green
// burr (bouncy).
//   the aim swings up and down by itself
//   top button: lock / unlock the aim angle
//   hold bottom button: pull back (the longer, the harder)   let go: fling
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// Simple box physics: gravity, friction, stacking; blocks rest ("sleep")
// until something touches them, so towers stand still.
// At game over: 1-5 seeds for Sprig's garden (gardenAddSeeds), by levels cleared.
// Best score and level in flash (Preferences "games", keys "sling_best", "sling_lvl").

#include <Preferences.h>
#include "games.h"
#include "display.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_SKY = rgb(22, 40, 56), C_HILL = rgb(28, 58, 46), C_HILL2 = rgb(34, 70, 52);
constexpr uint16_t C_SOIL = rgb(74, 52, 34), C_GRASS = rgb(70, 140, 60), C_TEXT = rgb(220, 225, 215);
constexpr uint16_t C_DIM = rgb(120, 135, 125), C_GOLD = rgb(255, 210, 60), C_BAR = rgb(20, 34, 30);
constexpr uint16_t C_WOOD = rgb(176, 120, 62), C_WOOD_D = rgb(112, 72, 36), C_STONE = rgb(132, 138, 148);
constexpr uint16_t C_STONE_D = rgb(82, 86, 98), C_STONE_L = rgb(170, 175, 185), C_TWIG = rgb(120, 80, 45);
constexpr uint16_t C_BAND = rgb(120, 185, 80), C_DOT = rgb(235, 235, 210);
constexpr uint16_t C_SHELL = rgb(120, 70, 140), C_SHELL_D = rgb(70, 40, 90), C_HEAD = rgb(60, 45, 70);
constexpr uint16_t C_WEED = rgb(150, 200, 60), C_LEGS = rgb(40, 30, 45);
// Sprig, as on its own page.
constexpr uint16_t C_BODY = rgb(120, 205, 95), C_SHINE = rgb(175, 235, 145), C_LEAF = rgb(55, 165, 70);
constexpr uint16_t C_EYE = rgb(25, 30, 25), C_MOUTH = rgb(70, 30, 30);
constexpr uint16_t SEED_C[3] = {rgb(185, 135, 80), rgb(150, 145, 140), rgb(110, 175, 70)};

constexpr int GROUND_Y = 156, MAX_BODIES = 25;  // slot 0 is the seed in flight
constexpr float G = 300, H = 1.0f / 120, SLOP = 0.3f, MU = 0.6f, WAKE_V2 = 20 * 20, SLEEP_V = 8;
constexpr float LAUNCH_X = 40.5f, LAUNCH_Y = 112;
constexpr float SEED_R[3] = {4, 5, 4}, SEED_M[3] = {4, 9, 4}, SEED_E[3] = {0.3f, 0.12f, 0.6f};

enum Type : uint8_t { T_SEED, T_WOOD, T_STONE, T_BEETLE };
struct Body {
  float x, y, vx, vy, hw, hh, inv, mass;  // centre, velocity, half size
  Type type;
  uint8_t hp, still, kind;
  bool on, awake;
};
Body bodies[MAX_BODIES];

// ---- levels: x = left edge, y = height of the bottom above the ground ----
struct Def {
  char t;  // W wood, S stone, B beetle
  int16_t x, y, w, h;
};
const Def lvCrateHill[] = {{'W', 200, 0, 14, 14}, {'W', 214, 0, 14, 14}, {'W', 207, 14, 14, 14}, {'B', 208, 28, 12, 10},
                           {'B', 240, 0, 12, 10}};
const Def lvFenceRow[] = {{'W', 170, 0, 14, 14}, {'B', 171, 14, 12, 10}, {'W', 225, 0, 14, 14}, {'B', 226, 14, 12, 10},
                          {'W', 280, 0, 14, 14}, {'B', 281, 14, 12, 10}};
const Def lvHut[] = {{'W', 200, 0, 6, 24}, {'W', 234, 0, 6, 24}, {'W', 196, 24, 48, 6}, {'B', 214, 0, 12, 10},
                     {'B', 214, 30, 12, 10}, {'W', 262, 0, 14, 14}, {'B', 263, 14, 12, 10}};
const Def lvShelf[] = {{'S', 230, 0, 8, 50}, {'W', 200, 50, 68, 6}, {'B', 204, 56, 12, 10}, {'B', 228, 56, 12, 10},
                       {'B', 252, 56, 12, 10}, {'B', 262, 0, 12, 10}};
const Def lvSteps[] = {{'S', 180, 0, 30, 10}, {'W', 188, 10, 14, 14}, {'S', 215, 0, 30, 24}, {'B', 224, 24, 12, 10},
                       {'S', 250, 0, 30, 38}, {'B', 259, 38, 12, 10}, {'S', 285, 0, 30, 52}, {'B', 287, 52, 12, 10},
                       {'B', 301, 52, 12, 10}};
const Def lvPorch[] = {{'S', 180, 0, 6, 30}, {'S', 214, 0, 6, 30}, {'S', 176, 30, 48, 6}, {'B', 194, 0, 12, 10},
                       {'W', 240, 0, 14, 14}, {'W', 254, 0, 14, 14}, {'W', 268, 0, 14, 14}, {'W', 247, 14, 14, 14},
                       {'W', 261, 14, 14, 14}, {'W', 254, 28, 14, 14}, {'B', 255, 42, 12, 10}};
const Def lvTallTower[] = {{'W', 240, 0, 14, 14}, {'W', 240, 14, 14, 14}, {'W', 240, 28, 14, 14}, {'W', 240, 42, 14, 14},
                           {'W', 240, 56, 14, 14}, {'B', 241, 70, 12, 10}, {'W', 272, 0, 14, 14}, {'W', 272, 14, 14, 14},
                           {'W', 272, 28, 14, 14}, {'B', 273, 42, 12, 10}, {'B', 210, 0, 12, 10}};
const Def lvTwoFloors[] = {{'S', 160, 0, 10, 20}, {'W', 220, 0, 6, 24}, {'W', 256, 0, 6, 24}, {'W', 216, 24, 50, 6},
                           {'B', 235, 0, 12, 10}, {'W', 222, 30, 6, 24}, {'W', 254, 30, 6, 24}, {'W', 218, 54, 46, 6},
                           {'B', 235, 30, 12, 10}, {'B', 235, 60, 12, 10}};
const Def lvTwinHuts[] = {{'W', 180, 0, 6, 24}, {'W', 214, 0, 6, 24}, {'W', 176, 24, 48, 6}, {'B', 194, 0, 12, 10},
                          {'B', 194, 30, 12, 10}, {'W', 250, 0, 6, 24}, {'W', 284, 0, 6, 24}, {'W', 246, 24, 48, 6},
                          {'B', 264, 0, 12, 10}, {'B', 264, 30, 12, 10}};
const Def lvGate[] = {{'S', 206, 0, 8, 44}, {'S', 266, 0, 8, 44}, {'S', 202, 44, 76, 8}, {'W', 220, 0, 14, 14},
                      {'B', 234, 0, 12, 10}, {'W', 246, 0, 14, 14}, {'W', 233, 14, 14, 14}, {'B', 216, 52, 12, 10},
                      {'B', 252, 52, 12, 10}};
const Def lvCrateWall[] = {{'W', 200, 0, 14, 14}, {'W', 214, 0, 14, 14}, {'W', 228, 0, 14, 14}, {'W', 200, 14, 14, 14},
                           {'W', 214, 14, 14, 14}, {'W', 228, 14, 14, 14}, {'W', 200, 28, 14, 14}, {'W', 214, 28, 14, 14},
                           {'W', 228, 28, 14, 14}, {'W', 200, 42, 14, 14}, {'W', 214, 42, 14, 14}, {'W', 228, 42, 14, 14},
                           {'B', 215, 56, 12, 10}, {'B', 260, 0, 12, 10}, {'B', 282, 0, 12, 10}};
const Def lvPyramid[] = {{'W', 190, 0, 14, 14}, {'W', 204, 0, 14, 14}, {'W', 218, 0, 14, 14}, {'W', 232, 0, 14, 14},
                         {'W', 246, 0, 14, 14}, {'W', 260, 0, 14, 14}, {'W', 197, 14, 14, 14}, {'W', 211, 14, 14, 14},
                         {'W', 225, 14, 14, 14}, {'W', 239, 14, 14, 14}, {'W', 253, 14, 14, 14}, {'W', 204, 28, 14, 14},
                         {'W', 218, 28, 14, 14}, {'W', 232, 28, 14, 14}, {'W', 246, 28, 14, 14}, {'B', 211, 42, 12, 10},
                         {'B', 239, 42, 12, 10}, {'B', 292, 0, 12, 10}};
const Def lvBunker[] = {{'S', 180, 0, 8, 26}, {'S', 200, 0, 8, 20}, {'S', 252, 0, 8, 20}, {'W', 196, 20, 68, 8},
                        {'B', 214, 0, 12, 10}, {'B', 234, 0, 12, 10}, {'W', 210, 28, 14, 14}, {'W', 236, 28, 14, 14},
                        {'B', 211, 42, 12, 10}, {'B', 237, 42, 12, 10}};
const Def lvLedge[] = {{'W', 180, 0, 14, 14}, {'W', 194, 0, 14, 14}, {'W', 187, 14, 14, 14}, {'S', 270, 0, 10, 70},
                       {'S', 250, 70, 60, 6}, {'B', 255, 76, 12, 10}, {'W', 270, 76, 14, 14}, {'B', 271, 90, 12, 10},
                       {'B', 291, 76, 12, 10}};
const Def lvRockPile[] = {{'S', 210, 0, 14, 14}, {'S', 224, 0, 14, 14}, {'S', 238, 0, 14, 14}, {'S', 252, 0, 14, 14},
                          {'S', 217, 14, 14, 14}, {'S', 231, 14, 14, 14}, {'S', 245, 14, 14, 14}, {'S', 224, 28, 14, 14},
                          {'S', 238, 28, 14, 14}, {'B', 225, 42, 12, 10}, {'B', 239, 42, 12, 10}, {'B', 284, 0, 12, 10},
                          {'B', 190, 0, 12, 10}};
const Def lvFortress[] = {{'S', 190, 0, 6, 30}, {'S', 230, 0, 6, 30}, {'S', 186, 30, 54, 6}, {'B', 207, 0, 12, 10},
                          {'S', 250, 0, 6, 30}, {'S', 290, 0, 6, 30}, {'S', 246, 30, 54, 6}, {'B', 267, 0, 12, 10},
                          {'W', 205, 36, 6, 24}, {'W', 280, 36, 6, 24}, {'W', 220, 36, 14, 14}, {'B', 221, 50, 12, 10},
                          {'W', 201, 60, 90, 6}, {'B', 240, 66, 12, 10}};
const Def lvLongBridge[] = {{'S', 170, 0, 6, 34}, {'S', 222, 0, 6, 34}, {'S', 274, 0, 6, 34}, {'W', 166, 34, 118, 6},
                            {'B', 192, 0, 12, 10}, {'B', 244, 0, 12, 10}, {'W', 186, 40, 14, 14}, {'B', 187, 54, 12, 10},
                            {'W', 240, 40, 14, 14}, {'B', 241, 54, 12, 10}};
const Def lvWatchtower[] = {{'S', 170, 0, 8, 40}, {'W', 200, 0, 6, 30}, {'W', 240, 0, 6, 30}, {'S', 196, 30, 54, 6},
                            {'B', 216, 0, 12, 10}, {'W', 202, 36, 6, 30}, {'W', 238, 36, 6, 30}, {'S', 198, 66, 50, 6},
                            {'B', 216, 36, 12, 10}, {'B', 217, 72, 12, 10}, {'W', 272, 0, 14, 14}, {'W', 272, 14, 14, 14},
                            {'W', 272, 28, 14, 14}, {'B', 273, 42, 12, 10}};
const Def lvBridge[] = {{'S', 180, 0, 8, 40}, {'S', 230, 0, 8, 40}, {'S', 280, 0, 8, 40}, {'W', 176, 40, 60, 6},
                        {'W', 236, 40, 56, 6}, {'B', 200, 0, 12, 10}, {'B', 252, 0, 12, 10}, {'W', 195, 46, 14, 14},
                        {'W', 255, 46, 14, 14}, {'B', 196, 60, 12, 10}, {'B', 256, 60, 12, 10}, {'S', 192, 70, 36, 6},
                        {'S', 252, 70, 36, 6}};
const Def lvKeep[] = {{'S', 170, 0, 10, 30}, {'W', 210, 0, 6, 26}, {'W', 254, 0, 6, 26}, {'W', 206, 26, 58, 6},
                      {'B', 226, 0, 12, 10}, {'W', 214, 32, 6, 26}, {'W', 250, 32, 6, 26}, {'W', 210, 58, 50, 6},
                      {'B', 229, 32, 12, 10}, {'W', 218, 64, 6, 22}, {'W', 246, 64, 6, 22}, {'W', 214, 86, 42, 6},
                      {'B', 229, 64, 12, 10}, {'B', 229, 92, 12, 10}};
const Def lvTwinTowers[] = {{'W', 190, 0, 6, 30}, {'W', 214, 0, 6, 30}, {'W', 186, 30, 38, 6}, {'B', 199, 0, 12, 10},
                            {'W', 190, 36, 6, 30}, {'W', 214, 36, 6, 30}, {'W', 186, 66, 38, 6}, {'B', 199, 36, 12, 10},
                            {'B', 199, 72, 12, 10}, {'W', 260, 0, 6, 30}, {'W', 284, 0, 6, 30}, {'W', 256, 30, 38, 6},
                            {'B', 269, 0, 12, 10}, {'W', 260, 36, 6, 30}, {'W', 284, 36, 6, 30}, {'W', 256, 66, 38, 6},
                            {'B', 269, 36, 12, 10}, {'B', 269, 72, 12, 10}};
const Def lvCitadel[] = {{'S', 180, 0, 8, 30}, {'S', 230, 0, 8, 30}, {'S', 280, 0, 8, 30}, {'S', 176, 30, 58, 6},
                         {'S', 234, 30, 58, 6}, {'B', 199, 0, 12, 10}, {'W', 190, 36, 6, 24},
                         {'W', 222, 36, 6, 24}, {'W', 246, 36, 6, 24}, {'W', 276, 36, 6, 24}, {'W', 186, 60, 46, 6},
                         {'W', 242, 60, 44, 6}, {'B', 203, 36, 12, 10}, {'B', 257, 36, 12, 10}, {'W', 200, 66, 14, 14},
                         {'W', 256, 66, 14, 14}, {'B', 201, 80, 12, 10}, {'B', 257, 80, 12, 10}};
struct Level {
  const Def *d;
  uint8_t n;
  const char *seeds;  // kinds of the 3 seeds: 0 plain, 1 heavy nut, 2 bouncy burr
  const char *name;
};
#define LV(a, s, nm) {a, (uint8_t)(sizeof(a) / sizeof(a[0])), s, nm}
// Easy to hard; after the last they loop with tougher beetles and crates.
const Level LEVELS[] = {
    LV(lvCrateHill, "000", "Crate hill"),     LV(lvFenceRow, "000", "Fence row"),
    LV(lvHut, "000", "The hut"),              LV(lvShelf, "002", "Plank shelf"),
    LV(lvSteps, "010", "Stepping stones"),    LV(lvPorch, "010", "Stone porch"),
    LV(lvTallTower, "002", "Tall tower"),     LV(lvTwoFloors, "001", "Two floors"),
    LV(lvTwinHuts, "020", "Twin huts"),       LV(lvGate, "101", "Stone gate"),
    LV(lvCrateWall, "012", "Crate wall"),     LV(lvPyramid, "020", "Crate pyramid"),
    LV(lvBunker, "110", "The bunker"),        LV(lvLedge, "102", "Cliff ledge"),
    LV(lvRockPile, "111", "Rock pile"),       LV(lvFortress, "011", "Fortress"),
    LV(lvLongBridge, "021", "Long bridge"),   LV(lvWatchtower, "112", "Watchtower"),
    LV(lvBridge, "121", "The bridge"),        LV(lvKeep, "112", "Wooden keep"),
    LV(lvTwinTowers, "212", "Twin towers"),   LV(lvCitadel, "111", "The citadel"),
};
constexpr int NUM_LEVELS = sizeof(LEVELS) / sizeof(LEVELS[0]);

// ---- game state ----
enum State : uint8_t { TITLE, PLAYING, GAME_OVER, PAUSED };
enum Phase : uint8_t { AIM, FLY, CLEAR };
State state = TITLE;
Phase phase = AIM;
uint32_t stateMs = 0, lastMs = 0, lastDrawMs = 0, phaseMs = 0, cheerUntil = 0, clearMs = 0;
int level = 0, score = 0, best = 0, bestLevel = 0, seedsLeft = 3, beetles = 0, bonus = 0, prize = 0;
float aimPhase = 0, aimDeg = 40, power = 0, acc = 0;
bool locked = false, pulling = false, wakeAll = false, upWas = true, lowWas = true;

struct Fx {
  float x, y;
  int16_t val;
  uint16_t age;
  bool on;
};
Fx fx[8];

void loadBest() {
  Preferences p;
  p.begin("games", true);
  best = p.getUInt("sling_best", 0);
  bestLevel = p.getUInt("sling_lvl", 0);
  p.end();
}
void saveBest() {
  Preferences p;
  p.begin("games", false);
  p.putUInt("sling_best", best);
  p.putUInt("sling_lvl", bestLevel);
  p.end();
}

int loops() { return level / NUM_LEVELS; }
const Level &curLevel() { return LEVELS[level % NUM_LEVELS]; }
int seedKind(int i) { return curLevel().seeds[i] - '0'; }  // seed i of 3 (0 = first thrown)

float toughness(const Body &b) {
  float l = loops();
  switch (b.type) {
    case T_WOOD: return 170 * (1 + 0.15f * l);
    case T_STONE: return 320 * (1 + 0.1f * l);
    case T_BEETLE: return 75 * (1 + 0.25f * l);
    default: return 1e9f;
  }
}

void addFx(float x, float y, int val) {
  for (auto &f : fx)
    if (!f.on) {
      f = {x, y, (int16_t)val, 0, true};
      return;
    }
}

void destroy(Body &b) {
  if (!b.on) return;
  b.on = false;
  wakeAll = true;  // whatever it held up may fall now
  int pts = b.type == T_BEETLE ? 500 : b.type == T_STONE ? 100 : 50;
  score += pts;
  addFx(b.x, b.y, pts);
  if (b.type == T_BEETLE) {
    beetles--;
    cheerUntil = millis() + 900;
  }
}

// A hit with approach speed v; f weighs the other side's mass (1 = as heavy as this).
void hit(Body &b, float v, float f) {
  if (b.type == T_SEED || !b.on) return;
  float sev = v * f / toughness(b);
  if (sev >= 1) destroy(b);
  else if (sev >= 0.55f && --b.hp == 0) destroy(b);
}

void wake(Body &b) {
  b.awake = true;
  b.still = 0;
}

void collide(Body &a, Body &b) {
  float dx = b.x - a.x, dy = b.y - a.y;
  float ox = a.hw + b.hw - fabsf(dx);
  if (ox <= 0) return;
  float oy = a.hh + b.hh - fabsf(dy);
  if (oy <= 0) return;
  float rvx = b.vx - a.vx, rvy = b.vy - a.vy;
  if ((!a.awake || !b.awake) && rvx * rvx + rvy * rvy > WAKE_V2) wake(a), wake(b);
  float ia = a.awake ? a.inv : 0, ib = b.awake ? b.inv : 0;  // a resting body acts as solid ground
  if (ia + ib <= 0) return;
  float nx = 0, ny = 0, pen;
  if (ox < oy) nx = dx > 0 ? 1 : -1, pen = ox;
  else ny = dy > 0 ? 1 : -1, pen = oy;
  float corr = fmaxf(pen - SLOP, 0) / (ia + ib) * 0.8f;
  a.x -= nx * corr * ia, a.y -= ny * corr * ia;
  b.x += nx * corr * ib, b.y += ny * corr * ib;
  float vn = rvx * nx + rvy * ny;
  if (vn >= 0) return;  // already separating
  float e = -vn > 30 ? 0.15f : 0;
  float j = -(1 + e) * vn / (ia + ib);
  float tx = -ny, ty = nx, vt = rvx * tx + rvy * ty;
  float jt = constrain(-vt / (ia + ib), -MU * j, MU * j);
  float px = j * nx + jt * tx, py = j * ny + jt * ty;
  a.vx -= px * ia, a.vy -= py * ia;
  b.vx += px * ib, b.vy += py * ib;
  if (-vn > 40) {
    hit(a, -vn, 2 * b.mass / (a.mass + b.mass));
    hit(b, -vn, 2 * a.mass / (a.mass + b.mass));
  }
}

void ground(Body &b) {
  float over = b.y + b.hh - GROUND_Y;
  if (over > 0) {
    b.y -= over;
    if (b.vy > 0) {
      float v = b.vy;
      float e = b.type == T_SEED ? SEED_E[b.kind] : v > 40 ? 0.1f : 0;
      b.vy = v > 25 ? -v * e : 0;
      float mu = b.type == T_SEED ? 0.25f : MU, dv = mu * (1 + e) * v;
      b.vx = b.vx > 0 ? fmaxf(0, b.vx - dv) : fminf(0, b.vx + dv);
      if (v > 40) hit(b, v, 1.4f);
    }
  }
  if (b.x - b.hw < 0) {
    b.x = b.hw;
    if (b.vx < 0) b.vx = -b.vx * 0.3f;
  }
}

void step() {
  float px[MAX_BODIES], py[MAX_BODIES];  // where each body was before this step
  for (int i = 0; i < MAX_BODIES; i++) {
    Body &b = bodies[i];
    px[i] = b.x, py[i] = b.y;
    if (!b.on || !b.awake) continue;
    b.vy += G * H;
    b.vx *= 0.999f;
    b.x += b.vx * H;
    b.y += b.vy * H;
  }
  for (int it = 0; it < 3; it++) {
    for (int i = 0; i < MAX_BODIES; i++)
      for (int k = i + 1; k < MAX_BODIES; k++)
        if (bodies[k].on && bodies[i].on) collide(bodies[i], bodies[k]);
    for (auto &b : bodies)
      if (b.on && b.awake) ground(b);
  }
  for (int i = 0; i < MAX_BODIES; i++) {
    Body &b = bodies[i];
    if (!b.on || !b.awake) continue;
    if (b.x - b.hw > SCREEN_W + 4) {  // slid off the right edge: gone
      if (b.type == T_BEETLE) destroy(b);
      else b.on = false, wakeAll = true;
      continue;
    }
    // Still = hardly moved this step. (A stack can keep a little leftover
    // speed that the contacts cancel every step, so speed alone won't do.)
    if (fabsf(b.x - px[i]) < SLEEP_V * H && fabsf(b.y - py[i]) < SLEEP_V * H && fabsf(b.vx) < 25 && fabsf(b.vy) < 25) {
      if (++b.still >= 40) b.awake = false, b.vx = b.vy = 0;
    } else b.still = 0;
  }
  if (wakeAll) {
    wakeAll = false;
    for (auto &b : bodies)
      if (b.on) wake(b);
  }
}

// A resting body whose support has gone wakes up and falls.
void checkSupports() {
  for (auto &b : bodies) {
    if (!b.on || b.awake) continue;
    float bot = b.y + b.hh;
    bool held = fabsf(bot - GROUND_Y) < 1.5f;
    for (auto &o : bodies) {
      if (held) break;
      if (&o == &b || !o.on) continue;
      float ox = fminf(b.x + b.hw, o.x + o.hw) - fmaxf(b.x - b.hw, o.x - o.hw);
      float oy = fminf(bot, o.y + o.hh) - fmaxf(b.y - b.hh, o.y - o.hh);
      held = (ox > 0.05f && fabsf(o.y - o.hh - bot) < 1.5f)  // standing on it
             || (ox > -1.5f && oy > -1.5f && o.y > b.y + 0.5f);  // wedged against a lower block (friction holds it)
    }
    if (!held) wake(b);
  }
}

bool allAsleep() {
  for (auto &b : bodies)
    if (b.on && b.awake) return false;
  return true;
}

void loadLevel(uint32_t now) {
  const Level &lv = curLevel();
  for (auto &b : bodies) b.on = false;
  for (auto &f : fx) f.on = false;
  beetles = 0;
  for (int i = 0; i < lv.n && i + 1 < MAX_BODIES; i++) {
    const Def &d = lv.d[i];
    Body &b = bodies[i + 1];
    b.type = d.t == 'B' ? T_BEETLE : d.t == 'S' ? T_STONE : T_WOOD;
    b.hw = d.w / 2.0f, b.hh = d.h / 2.0f;
    b.x = d.x + b.hw, b.y = GROUND_Y - d.y - b.hh;
    b.vx = b.vy = 0;
    b.mass = d.w * d.h * (b.type == T_STONE ? 0.03f : b.type == T_BEETLE ? 0.015f : 0.012f);
    b.inv = 1 / b.mass;
    b.hp = 2, b.still = 0, b.kind = 0;
    b.on = true, b.awake = false;
    if (b.type == T_BEETLE) beetles++;
  }
  seedsLeft = 3;
  phase = AIM;
  phaseMs = now;
  pulling = false;
  power = 0;
  acc = 0;
  if (level + 1 > bestLevel) bestLevel = level + 1, saveBest();
  Serial.printf("[screen] Seed sling: level %d (%s), %d beetles\n", level + 1, lv.name, beetles);
}

void startGame(uint32_t now) {
  level = 0;
  score = 0;
  locked = false;
  state = PLAYING;
  stateMs = now;
  Serial.println("[screen] Seed sling: new game");
  loadLevel(now);
}

void gameOver(uint32_t now) {
  state = GAME_OVER;
  stateMs = now;
  bool record = score > best;
  if (record) best = score;
  saveBest();
  int cleared = level;  // levels finished this game
  prize = cleared >= 14 ? 5 : cleared >= 8 ? 4 : cleared >= 4 ? 3 : cleared >= 1 ? 2 : 1;
  gardenAddSeeds(prize);
  Serial.printf("[screen] Seed sling: game over at level %d, score %d%s (+%d garden seeds)\n", level + 1, score,
                record ? " (new best!)" : "", prize);
}

float launchSpeed(float pw) { return 110 + pw * 230; }

void fire(uint32_t now) {
  int k = seedKind(3 - seedsLeft);
  Body &s = bodies[0];
  float a = aimDeg * DEG_TO_RAD, v = launchSpeed(power);
  s.type = T_SEED;
  s.kind = k;
  s.hw = s.hh = SEED_R[k];
  s.x = LAUNCH_X, s.y = LAUNCH_Y;
  s.vx = cosf(a) * v, s.vy = -sinf(a) * v;
  s.mass = SEED_M[k], s.inv = 1 / s.mass;
  s.hp = 1, s.still = 0;
  s.on = s.awake = true;
  seedsLeft--;
  pulling = false;
  phase = FLY;
  phaseMs = now;
}

void play(uint32_t now, float dt, const Input &in, bool upDown, bool lowDown, bool lowUp) {
  switch (phase) {
    case AIM:
      if (in.upperHeld && in.lowerHeld) {  // probably leaving: don't fling
        pulling = false;
        break;
      }
      if (now - phaseMs < 300) break;
      if (upDown && !pulling) locked = !locked;
      if (!pulling && !locked) {
        aimPhase += dt * 1.8f;
        aimDeg = 10 + 60 * (0.5f - 0.5f * cosf(aimPhase));
      }
      if (lowDown) pulling = true, power = 0;
      if (pulling) power = fminf(1, power + dt / 1.3f);
      if (lowUp && pulling) fire(now);
      break;
    case FLY: {
      Body &s = bodies[0];
      bool seedDone = !s.on || !s.awake || s.x > SCREEN_W + 10 || s.y > SCREEN_H + 20;
      uint32_t t = now - phaseMs;
      bool settled = seedDone && (allAsleep() || t > 9000) && t > 800;
      if (beetles <= 0 && t > 600 && (settled || t > 2500)) {
        s.on = false;
        bonus = seedsLeft * 1000;
        score += bonus;
        phase = CLEAR;
        clearMs = now;
        Serial.printf("[screen] Seed sling: level %d cleared, seed bonus %d, score %d\n", level + 1, bonus, score);
      } else if (settled || t > 12000) {
        s.on = false;
        if (seedsLeft <= 0) gameOver(now);
        else phase = AIM, phaseMs = now;
      }
      break;
    }
    case CLEAR:
      if (now - clearMs > 3000 || ((in.upperShort || in.lowerShort) && now - clearMs > 800)) {
        level++;
        loadLevel(now);
      }
      break;
  }
}

// ---- drawing ----
void text(const char *t, int y, int font, uint16_t c) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(TC_DATUM);
  frame.drawString(t, SCREEN_W / 2, y);
  frame.setTextDatum(TL_DATUM);
}

void drawSeed(int x, int y, int k) {
  int r = (int)SEED_R[k];
  frame.fillCircle(x, y, r, SEED_C[k]);
  if (k == 2)  // burr: little hooks all round
    for (int i = 0; i < 6; i++) {
      float a = i * 1.047f;
      frame.drawPixel(x + (int)(cosf(a) * (r + 1.5f)), y + (int)(sinf(a) * (r + 1.5f)), SEED_C[2]);
    }
  frame.drawPixel(x - r / 2, y - r / 2, k == 1 ? C_STONE_L : C_SHINE);
  if (k == 0) frame.drawFastVLine(x, y - r + 1, r, C_WOOD_D);  // the seed's seam
}

void drawBeetle(int cx, int cy, int hp, uint32_t now) {
  for (int i = -1; i <= 1; i++) frame.drawFastVLine(cx + i * 4, cy + 3, 3, C_LEGS);
  frame.fillEllipse(cx + 1, cy + 1, 6, 4, C_SHELL);
  frame.drawFastHLine(cx - 2, cy - 1, 8, C_SHELL_D);
  frame.drawPixel(cx + 3, cy + 2, C_SHELL_D);
  frame.drawPixel(cx, cy + 2, C_SHELL_D);
  // the weed sprouting from its back
  frame.drawLine(cx + 1, cy - 3, cx - 2, cy - 8, C_WEED);
  frame.drawLine(cx + 1, cy - 3, cx + 1, cy - 9, C_WEED);
  frame.drawLine(cx + 1, cy - 3, cx + 4, cy - 8, C_WEED);
  frame.drawPixel(cx - 1, cy - 6, C_WEED), frame.drawPixel(cx + 3, cy - 6, C_WEED);
  // head, facing the slingshot, with a cross little frown
  frame.fillCircle(cx - 5, cy + 1, 3, C_HEAD);
  if (hp > 1) {
    frame.drawPixel(cx - 6, cy + 1, TFT_WHITE);
    frame.drawLine(cx - 8, cy - 1, cx - 5, cy, TFT_WHITE);
  } else {  // dazed: an x for an eye and a star going round
    frame.drawLine(cx - 7, cy, cx - 5, cy + 2, TFT_WHITE);
    frame.drawLine(cx - 7, cy + 2, cx - 5, cy, TFT_WHITE);
    float a = now / 150.0f;
    frame.drawPixel(cx + (int)(cosf(a) * 5), cy - 10 + (int)(sinf(a) * 2), C_GOLD);
  }
  frame.drawLine(cx - 9, cy - 1, cx - 11, cy - 4, C_LEGS);  // feeler
}

void drawBody(const Body &b, uint32_t now) {
  if (b.type == T_SEED) {
    drawSeed((int)b.x, (int)b.y, b.kind);
    return;
  }
  if (b.type == T_BEETLE) {
    drawBeetle((int)b.x, (int)b.y, b.hp, now);
    return;
  }
  int x = (int)lroundf(b.x - b.hw), y = (int)lroundf(b.y - b.hh), w = (int)lroundf(2 * b.hw), h = (int)lroundf(2 * b.hh);
  bool wood = b.type == T_WOOD;
  uint16_t dark = wood ? C_WOOD_D : C_STONE_D;
  frame.fillRect(x, y, w, h, wood ? C_WOOD : C_STONE);
  frame.drawRect(x, y, w, h, dark);
  if (wood) {
    if (w >= 10 && h >= 10) frame.drawLine(x + 1, y + 1, x + w - 2, y + h - 2, dark), frame.drawLine(x + 1, y + h - 2, x + w - 2, y + 1, dark);
    else if (w > h) frame.drawFastHLine(x + 2, y + h / 2, w - 4, dark);
    else frame.drawFastVLine(x + w / 2, y + 2, h - 4, dark);
  } else {
    for (int i = 0; i < 4; i++) frame.drawPixel(x + 2 + (i * 7 + w) % max(1, w - 3), y + 1 + (i * 5) % max(1, h - 2), C_STONE_L);
  }
  if (b.hp < 2) {  // cracked
    int cx = x + w / 2, cy = y + h / 2;
    frame.drawLine(cx - 2, y + 1, cx + 1, cy, TFT_BLACK);
    frame.drawLine(cx + 1, cy, cx - 1, y + h - 2, TFT_BLACK);
  }
}

void drawSprig(uint32_t now) {
  constexpr int r = 9;
  int x = 16, y = GROUND_Y - r;
  bool happy = (int32_t)(cheerUntil - now) > 0;
  if (happy) y -= (now / 120) % 2 * 3;  // hops
  frame.fillRect(x - 1, y - r - 5, 2, 6, C_LEAF);
  frame.fillTriangle(x, y - r - 3, x - 8, y - r - 7, x - 2, y - r, C_LEAF);
  frame.fillTriangle(x, y - r - 3, x + 8, y - r - 7, x + 2, y - r, C_LEAF);
  frame.fillCircle(x, y, r, C_BODY);
  frame.fillCircle(x - 3, y - 3, 2, C_SHINE);
  for (int s = -1; s <= 1; s += 2) {
    if (happy) frame.drawLine(x + s * 3 - 2, y, x + s * 3, y - 2, C_EYE), frame.drawLine(x + s * 3, y - 2, x + s * 3 + 2, y, C_EYE);
    else frame.fillRect(x + s * 3, y - 2, 2, 3, C_EYE);
  }
  if (happy) frame.fillCircle(x, y + 4, 2, C_MOUTH);
  else frame.drawFastHLine(x - 2, y + 4, 5, C_MOUTH);
}

void drawSling(uint32_t now) {
  // pouch: pulled back along the aim
  float a = aimDeg * DEG_TO_RAD, pull = phase == AIM ? (pulling ? 4 + power * 18 : 0) : 0;
  int px = (int)(LAUNCH_X - cosf(a) * pull), py = (int)(LAUNCH_Y + sinf(a) * pull);
  frame.drawLine(48, 110, px + 2, py, C_BAND);  // back band
  frame.drawLine(48, 111, px + 2, py + 1, C_BAND);
  frame.fillRect(38, 122, 5, GROUND_Y - 122, C_TWIG);
  frame.drawLine(39, 124, 33, 110, C_TWIG), frame.drawLine(40, 124, 34, 110, C_TWIG), frame.drawLine(40, 123, 35, 111, C_TWIG);
  frame.drawLine(41, 124, 47, 110, C_TWIG), frame.drawLine(42, 124, 48, 110, C_TWIG), frame.drawLine(41, 123, 46, 111, C_TWIG);
  frame.fillCircle(45, 117, 1, C_LEAF);  // a bud on the twig
  bool loaded = phase == AIM && state != TITLE && seedsLeft > 0;
  if (loaded) drawSeed(px, py, seedKind(3 - seedsLeft));
  frame.drawLine(33, 110, px - 2, py, C_BAND);  // front band
  frame.drawLine(33, 111, px - 2, py + 1, C_BAND);
  // seeds still to come, by the slingshot
  for (int i = (loaded ? 1 : 0); i < seedsLeft; i++) drawSeed(54 + i * 11 - (loaded ? 11 : 0), GROUND_Y - 5, seedKind(3 - seedsLeft + i));
  // the dotted aim arc
  if (loaded && state == PLAYING) {
    float pw = pulling ? power : 0.4f, v = launchSpeed(pw);
    float vx = cosf(a) * v, vy = -sinf(a) * v;
    int n = pulling ? 12 : 6;
    for (int i = 1; i <= n; i++) {
      float t = i * 0.07f, x = LAUNCH_X + vx * t, y = LAUNCH_Y + vy * t + 0.5f * G * t * t;
      if (y > GROUND_Y || x > SCREEN_W) break;
      if (pulling) frame.fillCircle((int)x, (int)y, 1, C_DOT);
      else frame.drawPixel((int)x, (int)y, C_DOT);
    }
  }
}

void draw(uint32_t now) {
  frame.fillSprite(C_SKY);
  frame.fillCircle(250, 215, 100, C_HILL);
  frame.fillCircle(80, 225, 95, C_HILL2);
  frame.fillRect(0, GROUND_Y, SCREEN_W, SCREEN_H - GROUND_Y, C_SOIL);
  frame.drawFastHLine(0, GROUND_Y, SCREEN_W, C_GRASS);
  for (int x = 3; x < SCREEN_W; x += 9) frame.drawPixel(x, GROUND_Y - 1, C_GRASS);
  for (int i = 1; i < MAX_BODIES; i++)
    if (bodies[i].on) drawBody(bodies[i], now);
  drawSling(now);
  if (bodies[0].on) drawBody(bodies[0], now);
  drawSprig(now);
  for (auto &f : fx) {
    if (!f.on) continue;
    int r = 2 + f.age / 70;
    if (f.age < 400) {
      uint16_t c = f.age < 200 ? C_DOT : C_DIM;
      frame.drawCircle((int)f.x - 3, (int)f.y, r, c);
      frame.drawCircle((int)f.x + 3, (int)f.y - 2, r - 1, c);
    }
    char s[8];
    snprintf(s, sizeof s, "+%d", f.val);
    frame.setTextFont(1);
    frame.setTextColor(f.val >= 500 ? C_GOLD : C_TEXT);
    frame.setTextDatum(BC_DATUM);
    frame.drawString(s, (int)f.x, (int)f.y - 8 - f.age / 40);
    frame.setTextDatum(TL_DATUM);
  }
  // header
  char s[48];
  frame.fillRect(0, 0, SCREEN_W, 18, C_BAR);
  frame.setTextFont(2);
  frame.setTextColor(C_TEXT);
  snprintf(s, sizeof s, "Seed sling  L%d  %d", level + 1, score);
  frame.drawString(s, 4, 1);
  frame.setTextDatum(TR_DATUM);
  frame.setTextColor(C_DIM);
  snprintf(s, sizeof s, "best %d (L%d)", best, bestLevel);
  frame.drawString(s, SCREEN_W - 4, 1);
  frame.setTextDatum(TL_DATUM);
  if (state == PLAYING && phase == AIM) {
    frame.setTextFont(1);
    frame.setTextColor(locked ? C_GOLD : C_DIM);
    snprintf(s, sizeof s, "%d deg%s", (int)aimDeg, locked ? " locked" : "");
    frame.drawString(s, 4, 22);
  }
  bool blink = (now / 500) % 2;
  if (state == PLAYING && phase == CLEAR) {
    frame.fillRoundRect(70, 40, SCREEN_W - 140, 60, 8, C_BAR);
    text("Level clear!", 46, 4, C_GOLD);
    snprintf(s, sizeof s, "%d seed%s left: +%d", bonus / 1000, bonus == 1000 ? "" : "s", bonus);
    text(s, 76, 2, C_TEXT);
  } else if (state == PLAYING && phase == AIM && now - phaseMs < 1500) {
    snprintf(s, sizeof s, "Level %d: %s", level + 1, curLevel().name);
    text(s, 40, 2, C_GOLD);
  }
  if (state != PLAYING) {
    frame.fillRoundRect(30, 26, SCREEN_W - 60, 112, 8, C_BAR);
    if (state == TITLE) {
      text("Seed sling", 32, 4, C_BODY);
      text("the aim swings by itself; top button: lock it", 60, 2, C_TEXT);
      text("hold bottom: pull back, let go: fling", 76, 2, C_TEXT);
      text("knock out every weed-beetle, 3 seeds", 92, 2, C_DIM);
      if (blink) text("press a button to start", 114, 2, C_GOLD);
    } else if (state == GAME_OVER) {
      text(score >= best && score ? "New best!" : "Out of seeds", 32, 4, C_GOLD);
      snprintf(s, sizeof s, "level %d, score %d", level + 1, score);
      text(s, 62, 2, C_TEXT);
      snprintf(s, sizeof s, "+%d seed%s for Sprig's garden", prize, prize == 1 ? "" : "s");
      text(s, 80, 2, C_BODY);
      snprintf(s, sizeof s, "best %d, level %d", best, bestLevel);
      text(s, 96, 2, C_DIM);
      if (blink && now - stateMs > 1200) text("press a button", 116, 2, C_GOLD);
    } else {
      text("Paused", 32, 4, C_TEXT);
      text("bottom button: new game", 72, 2, C_DIM);
      if (blink) text("top button: carry on", 98, 2, C_GOLD);
    }
  }
  pushFrame();
}

void enter() {
  loadBest();
  upWas = lowWas = true;
  pulling = false;
  if (state == PLAYING) state = PAUSED;
  lastMs = millis();
  lastDrawMs = 0;
  Serial.printf("[screen] Seed sling (best %d, level %d)\n", best, bestLevel);
}

void leave() {
  if (state == PLAYING) state = PAUSED;
  pulling = false;
}

void tick(uint32_t now, const Input &in) {
  uint32_t el = min<uint32_t>(now - lastMs, 50);
  lastMs = now;
  float dt = el / 1000.0f;
  bool upDown = in.upperHeld && !upWas, lowDown = in.lowerHeld && !lowWas, lowUp = !in.lowerHeld && lowWas;
  upWas = in.upperHeld;
  lowWas = in.lowerHeld;
  bool pressed = in.upperShort || in.lowerShort;
  switch (state) {
    case TITLE:
      if (pressed) startGame(now);
      break;
    case PLAYING:
      play(now, dt, in, upDown, lowDown, lowUp);
      break;
    case GAME_OVER:
      if (pressed && now - stateMs >= 1200) startGame(now);
      break;
    case PAUSED:
      if (in.upperShort) state = PLAYING, phaseMs = now, pulling = false;
      else if (in.lowerShort) startGame(now);
      break;
  }
  bool moving = false;
  if (state == PLAYING || state == GAME_OVER) {
    acc += dt;
    while (acc >= H) step(), acc -= H;
    checkSupports();
    moving = !allAsleep();
  }
  for (auto &f : fx)
    if (f.on && (f.age += el) > 900) f.on = false;
  bool fast = moving || (state == PLAYING && phase != CLEAR);
  if (now - lastDrawMs < (fast ? 33u : 100u)) return;
  lastDrawMs = now;
  draw(now);
}

}  // namespace

const Page slingPage = {"Seed sling", enter, leave, tick, PAGE_GAME};
