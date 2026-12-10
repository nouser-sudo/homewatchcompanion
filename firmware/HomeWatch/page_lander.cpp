// Moon hopper: steer a little round pod (with a sprout for an antenna) down
// onto a landing pad on a cratered moon. Gravity pulls it down; the thruster
// pushes it the way it points and burns fuel. Touch down on a pad slowly,
// gently sideways and nearly upright, or it breaks. Smaller pads pay more
// (x2, x3, x5); a landing scores pad x (25 + fuel left). Each level has less
// fuel and rougher ground, and from level 3 a wind blows.
//   hold the lower button: lean left    hold the upper button: lean right
//   hold both: boost (the thruster pushes the way the pod points)
//   hold both for 1 s on the title, pause, landed or game-over screen: quit
//     (in flight both buttons are the boost: gameUsesBothButtons)
// Best score in flash (Preferences "games", key "moon_best"). Game over gives
// Sprig's garden 1-5 seeds, by levels landed.

#include <Preferences.h>
#include "games.h"
#include "display.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_SKY = rgb(6, 8, 20), C_STAR = rgb(150, 150, 175), C_GROUND = rgb(78, 76, 88), C_EDGE = rgb(150, 148, 160);
constexpr uint16_t C_PIT = rgb(58, 56, 68), C_HULL = rgb(212, 216, 226), C_HULL_DK = rgb(120, 126, 142), C_WINDOW = rgb(50, 110, 180);
constexpr uint16_t C_LEG = rgb(170, 172, 185), C_SPROUT = rgb(120, 205, 95), C_STEM = rgb(70, 140, 60);
constexpr uint16_t C_FLAME = rgb(255, 150, 50), C_FLAME_IN = rgb(255, 235, 140), C_PAD = rgb(240, 200, 70), C_BEACON = rgb(255, 80, 70);
constexpr uint16_t C_TEXT = rgb(220, 220, 235), C_DIM = rgb(115, 115, 140), C_GOLD = rgb(255, 210, 60);
constexpr uint16_t C_OK = rgb(90, 220, 110), C_BAD = rgb(240, 70, 60), C_WARN = rgb(240, 200, 60), C_BAND = rgb(22, 24, 44);

constexpr int TOP = 19;                       // the HUD band's height
constexpr float DEG = 0.01745329f;            // radians per degree
constexpr float GRAVITY = 40, THRUST = 100;   // px/s^2
constexpr float BURN = 10;                    // fuel units per second of thrust
constexpr float SAFE_VY = 25, SAFE_VX = 15, SAFE_TILT = 10 * DEG;
constexpr float TURN_RATE = 110 * DEG, MAX_TILT = 90 * DEG;
constexpr uint32_t ALONE_MS = 70;  // a button held alone this long leans (so pressing both a little apart doesn't)
constexpr float BODY_R = 6, FOOT_X = 7, FOOT_Y = 9;
constexpr int NPADS = 3, NPART = 40;

enum State : uint8_t { MH_TITLE, MH_PLAYING, MH_LANDED, MH_GAME_OVER, MH_PAUSED };
State state = MH_TITLE;
uint32_t stateMs = 0, lastMs = 0, lastDrawMs = 0, aloneMs = 0;
bool thrusting = false;
int8_t alone = 0;  // the button held on its own: -1 lower (lean left), 1 upper (lean right), 0 none or both

uint8_t ground[SCREEN_W];  // surface height (screen y) per column
struct Pad { int16_t x, y; uint8_t w, mult; };
Pad pads[NPADS];
uint32_t runSeed = 1, rs = 1;

float px = 160, py = 34, vx = 0, vy = 0, ang = 0;  // the pod: centre of the round body, velocity, tilt (+ = leaning right)
float fuel = 100, fuelMax = 100, wind = 0;
int level = 1, landed = 0, total = 0, best = 0, lastPoints = 0, lastMult = 0, seedsGiven = 0;

// Dust and explosion bits.
float partX[NPART], partY[NPART], partVx[NPART], partVy[NPART];
uint16_t partLife[NPART], partCol[NPART];
int partNext = 0;

void loadBest() {
  Preferences p;
  p.begin("games", true);
  best = p.getUInt("moon_best", 0);
  p.end();
}
void saveBest() {
  Preferences p;
  p.begin("games", false);
  p.putUInt("moon_best", best);
  p.end();
}

// A small seeded generator, so a level's ground is the same however it's drawn.
uint32_t rnd() { rs = rs * 1664525u + 1013904223u; return rs >> 8; }
int rndRange(int lo, int hi) { return lo + (int)(rnd() % (uint32_t)(hi - lo + 1)); }

int groundAt(float x) { return ground[constrain((int)x, 0, SCREEN_W - 1)]; }

void makeTerrain() {
  rs = runSeed ^ ((uint32_t)level * 2654435761u);
  int rough = min(34, 8 + level * 4);
  int ctrl[SCREEN_W / 16 + 1];
  int h = rndRange(115, 140);
  for (int i = 0; i <= SCREEN_W / 16; i++) {
    h = constrain(h + rndRange(-rough, rough), 88, 160);
    ctrl[i] = h;
  }
  for (int x = 0; x < SCREEN_W; x++) {
    int i = min(x / 16, SCREEN_W / 16 - 1);
    float f = (x - i * 16) / 16.0f;
    int g = (int)(ctrl[i] + (ctrl[i + 1] - ctrl[i]) * f) + rndRange(-1, 1);  // a little jagged
    ground[x] = (uint8_t)constrain(g, 80, 165);
  }
  int craters = min(4, 2 + level / 3);
  for (int c = 0; c < craters; c++) {  // a dip with a raised rim
    int cx = rndRange(10, SCREEN_W - 10), r = rndRange(8, 18), depth = rndRange(4, 9);
    for (int dx = -r - 3; dx <= r + 3; dx++) {
      int x = cx + dx;
      if (x < 0 || x >= SCREEN_W) continue;
      float d = dx / (float)r;
      int g = ground[x] + (fabsf(d) < 1 ? (int)(depth * (1 - d * d)) : -2);
      ground[x] = (uint8_t)constrain(g, 80, 165);
    }
  }
  // Three pads, one in each third of the screen, in a shuffled order.
  static const uint8_t mults[NPADS] = {2, 3, 5}, widths[NPADS] = {46, 32, 22};
  int zone[NPADS] = {0, 1, 2};
  for (int i = NPADS - 1; i > 0; i--) {
    int j = rndRange(0, i), t = zone[i];
    zone[i] = zone[j];
    zone[j] = t;
  }
  for (int k = 0; k < NPADS; k++) {
    Pad &p = pads[k];
    p.w = widths[k];
    p.mult = mults[k];
    int z0 = zone[k] * 106 + 6;
    p.x = (int16_t)rndRange(z0, z0 + 94 - p.w);
    int sum = 0;
    for (int x = p.x; x < p.x + p.w; x++) sum += ground[x];
    p.y = (int16_t)constrain(sum / p.w, 95, 158);
    for (int x = p.x; x < p.x + p.w; x++) ground[x] = (uint8_t)p.y;
  }
}

void resetPod() {
  fuelMax = max(35.0f, 100.0f - (level - 1) * 9.0f);
  fuel = fuelMax;
  px = random(40, SCREEN_W - 39);
  py = 34;
  vx = random(-20, 21);
  vy = 0;
  ang = 0;
  thrusting = false;
  wind = 0;
  if (level >= 3) wind = (random(2) ? 1 : -1) * min(18.0f, (level - 2) * 3.0f + random(0, 4));
}

void startLevel(uint32_t now) {
  makeTerrain();
  resetPod();
  state = MH_PLAYING;
  stateMs = now;
  Serial.printf("[screen] Moon hopper: level %d (fuel %d, wind %d)\n", level, (int)fuelMax, (int)wind);
}

void startGame(uint32_t now) {
  runSeed = (uint32_t)random(1, 0x7FFFFFFF);
  level = 1;
  landed = total = 0;
  Serial.println("[screen] Moon hopper: new game");
  startLevel(now);
}

void spawn(float x, float y, float svx, float svy, uint16_t lifeMs, uint16_t c) {
  int i = partNext;
  partNext = (partNext + 1) % NPART;
  partX[i] = x, partY[i] = y, partVx[i] = svx, partVy[i] = svy, partLife[i] = lifeMs, partCol[i] = c;
}

bool particlesAlive() {
  for (int i = 0; i < NPART; i++)
    if (partLife[i]) return true;
  return false;
}

void updateParticles(float dt) {
  uint16_t ms = (uint16_t)(dt * 1000);
  for (int i = 0; i < NPART; i++) {
    if (!partLife[i]) continue;
    partLife[i] = partLife[i] > ms ? partLife[i] - ms : 0;
    partVy[i] += GRAVITY * dt;
    partX[i] += partVx[i] * dt;
    partY[i] += partVy[i] * dt;
    if (partY[i] >= groundAt(partX[i])) partY[i] = groundAt(partX[i]) - 1, partVy[i] *= -0.3f, partVx[i] *= 0.6f;
  }
}

// Pod-local point (lx, ly) to the screen, for the current tilt.
void toScreen(float lx, float ly, float &ox, float &oy) {
  float c = cosf(ang), s = sinf(ang);
  ox = px + lx * c - ly * s;
  oy = py + lx * s + ly * c;
}

void land(uint32_t now, const Pad &p) {
  ang = 0;
  py = p.y - FOOT_Y;
  vx = vy = 0;
  thrusting = false;
  lastMult = p.mult;
  lastPoints = p.mult * (25 + (int)fuel);
  total += lastPoints;
  landed++;
  for (int i = 0; i < 24; i++) {
    float side = i % 2 ? 1 : -1;
    spawn(px + side * FOOT_X, p.y - 1, side * random(15, 60), -random(5, 30), random(400, 1000), i % 3 ? C_EDGE : C_DIM);
  }
  state = MH_LANDED;
  stateMs = now;
  Serial.printf("[screen] Moon hopper: landed on the x%d pad, +%d (total %d)\n", p.mult, lastPoints, total);
}

void crash(uint32_t now, const char *why) {
  for (int i = 0; i < NPART; i++) {
    float a = random(0, 360) * DEG, sp = random(20, 110);
    uint16_t c = i % 4 == 0 ? C_HULL : i % 4 == 1 ? C_FLAME_IN : i % 4 == 2 ? C_FLAME : C_BAD;
    spawn(px, py, cosf(a) * sp + vx * 0.3f, sinf(a) * sp - 40, random(500, 1400), c);
  }
  thrusting = false;
  state = MH_GAME_OVER;
  stateMs = now;
  bool record = total > best;
  if (record) best = total, saveBest();
  seedsGiven = constrain(landed, 1, 5);
  gardenAddSeeds(seedsGiven);
  Serial.printf("[screen] Moon hopper: crashed (%s) on level %d, score %d%s, +%d seeds\n", why, level, total,
                record ? " (new best!)" : "", seedsGiven);
}

void fly(uint32_t now, float dt, const Input &in) {
  // Steering: one button alone leans that way; both together boost.
  bool both = in.upperHeld && in.lowerHeld;
  int8_t a = both ? 0 : in.lowerHeld ? -1 : in.upperHeld ? 1 : 0;
  if (a != alone) alone = a, aloneMs = now;
  if (alone && now - aloneMs >= ALONE_MS) ang += alone * TURN_RATE * dt;
  ang = constrain(ang, -MAX_TILT, MAX_TILT);
  // Forces.
  thrusting = both && fuel > 0;
  float ax = wind, ay = GRAVITY;
  if (thrusting) {
    ax += sinf(ang) * THRUST;
    ay -= cosf(ang) * THRUST;
    fuel = max(0.0f, fuel - BURN * dt);
  }
  vx += ax * dt;
  vy += ay * dt;
  px += vx * dt;
  py += vy * dt;
  if (px < 8) px = 8, vx = fabsf(vx) * 0.3f;
  if (px > SCREEN_W - 8) px = SCREEN_W - 8, vx = -fabsf(vx) * 0.3f;
  if (py < TOP + 12) py = TOP + 12, vy = max(vy, 0.0f);
  // Thrust kicks up dust near the ground.
  float alt = groundAt(px) - (py + FOOT_Y);
  if (thrusting && alt < 40 && random(3) == 0) {
    float side = random(2) ? 1 : -1;
    spawn(px + side * 4, groundAt(px) - 1, side * random(30, 80), -random(5, 20), random(300, 700), C_DIM);
  }
  // Touching the ground?
  float fx[2], fy[2];
  toScreen(-FOOT_X, FOOT_Y, fx[0], fy[0]);
  toScreen(FOOT_X, FOOT_Y, fx[1], fy[1]);
  bool feet = fy[0] >= groundAt(fx[0]) || fy[1] >= groundAt(fx[1]);
  bool body = false;
  for (int i = 0; i < 8 && !body; i++) {
    float a = i * 45 * DEG, sx = px + cosf(a) * BODY_R, sy = py + sinf(a) * BODY_R;
    body = sy >= groundAt(sx);
  }
  if (body && !feet) return crash(now, "hit the rocks");
  if (!feet) return;
  for (int k = 0; k < NPADS; k++) {
    const Pad &p = pads[k];
    if (fx[0] < p.x - 1 || fx[1] > p.x + p.w + 1 || fx[1] < p.x - 1 || fx[0] > p.x + p.w + 1) continue;
    if (vy >= SAFE_VY) return crash(now, "too fast down");
    if (fabsf(vx) >= SAFE_VX) return crash(now, "too fast sideways");
    if (fabsf(ang) >= SAFE_TILT) return crash(now, "not upright");
    return land(now, p);
  }
  crash(now, "missed the pad");
}

// ---- drawing ----

void text(const char *t, int y, int font, uint16_t c) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(TC_DATUM);
  frame.drawString(t, SCREEN_W / 2, y);
  frame.setTextDatum(TL_DATUM);
}

void line(float x0, float y0, float x1, float y1, uint16_t c) {
  float a, b, d, e;
  toScreen(x0, y0, a, b);
  toScreen(x1, y1, d, e);
  frame.drawLine((int)a, (int)b, (int)d, (int)e, c);
}

void tri(float x0, float y0, float x1, float y1, float x2, float y2, uint16_t c) {
  float a, b, d, e, f, g;
  toScreen(x0, y0, a, b);
  toScreen(x1, y1, d, e);
  toScreen(x2, y2, f, g);
  frame.fillTriangle((int)a, (int)b, (int)d, (int)e, (int)f, (int)g, c);
}

void dot(float lx, float ly, int r, uint16_t c) {
  float a, b;
  toScreen(lx, ly, a, b);
  frame.fillCircle((int)a, (int)b, r, c);
}

void drawPod(uint32_t now) {
  if (thrusting) {
    float len = 6 + random(0, 7);
    tri(-3, 4, 3, 4, 0, BODY_R + len, C_FLAME);
    tri(-1.5f, 4, 1.5f, 4, 0, BODY_R + len * 0.55f, C_FLAME_IN);
  }
  for (int s = -1; s <= 1; s += 2) {  // legs and feet
    line(s * 3, 4, s * FOOT_X, FOOT_Y, C_LEG);
    line(s * (FOOT_X - 2), FOOT_Y, s * (FOOT_X + 2), FOOT_Y, C_LEG);
  }
  // The sprout antenna: a stalk and two leaves.
  line(0, -BODY_R, 0, -BODY_R - 4, C_STEM);
  dot(-2, -BODY_R - 5, 1, C_SPROUT);
  dot(2, -BODY_R - 6, 1, C_SPROUT);
  dot(0, 0, (int)BODY_R, C_HULL);
  float cx, cy;
  toScreen(0, 0, cx, cy);
  frame.drawCircle((int)cx, (int)cy, (int)BODY_R, C_HULL_DK);
  line(-BODY_R + 1, 2, BODY_R - 1, 2, C_HULL_DK);  // a seam
  dot(0, -2, 2, C_WINDOW);
}

void drawScene(uint32_t now) {
  frame.fillSprite(C_SKY);
  // Stars and a small ringed planet, fixed for the level.
  uint32_t seed = rs;
  rs = runSeed ^ ((uint32_t)level * 40503u) ^ 0x5A5A;
  for (int i = 0; i < 45; i++) {
    int x = rndRange(0, SCREEN_W - 1), y = rndRange(TOP, 150);
    if (y < ground[x] - 2) frame.drawPixel(x, y, i % 5 ? C_STAR : C_TEXT);
  }
  int plx = rndRange(30, SCREEN_W - 30), ply = rndRange(TOP + 16, TOP + 30);
  if (ply + 12 < ground[plx]) {
    frame.fillCircle(plx, ply, 7, rgb(150, 110, 190));
    frame.fillCircle(plx - 2, ply - 2, 3, rgb(185, 150, 220));
    frame.drawEllipse(plx, ply, 12, 3, rgb(200, 180, 120));
  }
  // The ground.
  for (int x = 0; x < SCREEN_W; x++) {
    frame.drawFastVLine(x, ground[x], SCREEN_H - ground[x], C_GROUND);
    frame.drawPixel(x, ground[x], C_EDGE);
  }
  for (int i = 0; i < 7; i++) {  // old pits seen in the rock
    int x = rndRange(10, SCREEN_W - 10), y = ground[x] + rndRange(8, 30), r = rndRange(3, 7);
    if (y + 3 < SCREEN_H) frame.fillEllipse(x, y, r, max(1, r / 3), C_PIT);
  }
  rs = seed;
  // Pads, their beacons and multipliers.
  bool beacon = (now / 400) % 2;
  frame.setTextFont(1);
  frame.setTextDatum(TC_DATUM);
  for (int k = 0; k < NPADS; k++) {
    const Pad &p = pads[k];
    frame.fillRect(p.x, p.y, p.w, 3, C_PAD);
    frame.fillRect(p.x, p.y + 3, p.w, SCREEN_H - p.y - 3, C_GROUND);
    if (beacon) frame.fillRect(p.x, p.y - 2, 2, 2, C_BEACON), frame.fillRect(p.x + p.w - 2, p.y - 2, 2, 2, C_BEACON);
    char s[4];
    snprintf(s, sizeof s, "x%d", p.mult);
    frame.setTextColor(C_PAD);
    frame.drawString(s, p.x + p.w / 2, p.y + 6);
  }
  frame.setTextDatum(TL_DATUM);
  for (int i = 0; i < NPART; i++)
    if (partLife[i]) frame.fillRect((int)partX[i], (int)partY[i], 2, 2, partCol[i]);
  if (state != MH_GAME_OVER && state != MH_TITLE) drawPod(now);
}

void drawHud() {
  frame.fillRect(0, 0, SCREEN_W, TOP, C_BAND);
  char s[24];
  frame.setTextFont(2);
  frame.setTextColor(C_TEXT);
  if (state == MH_TITLE) {
    frame.drawString("Moon hopper", 4, 1);
    snprintf(s, sizeof s, "best %d", best);
    frame.setTextDatum(TR_DATUM);
    frame.drawString(s, SCREEN_W - 4, 1);
    frame.setTextDatum(TL_DATUM);
    return;
  }
  snprintf(s, sizeof s, "L%d", level);
  frame.drawString(s, 2, 1);
  // Fuel.
  float f = fuel / fuelMax;
  frame.drawRect(24, 4, 52, 11, C_DIM);
  frame.fillRect(25, 5, (int)(50 * f), 9, f > 0.5f ? C_OK : f > 0.25f ? C_WARN : C_BAD);
  // Speeds (v = down) and altitude.
  snprintf(s, sizeof s, "v%d", (int)vy);
  frame.setTextColor(vy < SAFE_VY ? C_OK : C_BAD);
  frame.drawString(s, 82, 1);
  snprintf(s, sizeof s, "h%d", (int)vx);
  frame.setTextColor(fabsf(vx) < SAFE_VX ? C_OK : C_BAD);
  frame.drawString(s, 124, 1);
  snprintf(s, sizeof s, "alt %d", max(0, (int)(groundAt(px) - (py + FOOT_Y))));
  frame.setTextColor(C_TEXT);
  frame.drawString(s, 164, 1);
  snprintf(s, sizeof s, "%d", total);
  frame.setTextDatum(TR_DATUM);
  frame.setTextColor(C_GOLD);
  frame.drawString(s, 276, 1);
  frame.setTextDatum(TL_DATUM);
  // Tilt: a needle pointing the way the pod points, green when upright enough.
  frame.drawCircle(289, 9, 7, C_DIM);
  frame.drawLine(289, 9, 289 + (int)(sinf(ang) * 7), 9 - (int)(cosf(ang) * 7), fabsf(ang) < SAFE_TILT ? C_OK : C_BAD);
  if (wind != 0) {
    frame.setTextFont(1);
    frame.setTextColor(C_DIM);
    int n = constrain((int)(fabsf(wind) / 6) + 1, 1, 3);
    char w[10] = "wind ";
    for (int i = 0; i < n; i++) w[5 + i] = wind > 0 ? '>' : '<';
    w[5 + n] = 0;
    frame.drawString(w, 4, TOP + 3);
  }
}

void draw(uint32_t now) {
  drawScene(now);
  drawHud();
  char s[40];
  bool blink = (now / 500) % 2;
  if (state == MH_TITLE) {
    frame.fillRoundRect(14, 24, SCREEN_W - 28, 142, 8, C_BAND);
    text("Moon hopper", 28, 4, C_GOLD);
    text("hold bottom button: lean left", 56, 2, C_TEXT);
    text("hold top button: lean right", 72, 2, C_TEXT);
    text("hold both: boost", 88, 2, C_TEXT);
    text("(quit: hold both here, or when paused)", 104, 2, C_DIM);
    text("land slow & upright on a pad: x2 x3 x5", 120, 2, C_TEXT);
    if (blink) text("press a button to start", 142, 2, C_GOLD);
  } else if (state == MH_LANDED) {
    frame.fillRoundRect(60, 34, SCREEN_W - 120, 76, 8, C_BAND);
    text("Landed!", 40, 4, C_OK);
    snprintf(s, sizeof s, "x%d pad, %d fuel: +%d", lastMult, (int)fuel, lastPoints);
    text(s, 68, 2, C_TEXT);
    if (blink && millis() - stateMs > 900) text("press a button: next level", 88, 2, C_GOLD);
  } else if (state == MH_GAME_OVER && now - stateMs > 1200) {
    frame.fillRoundRect(50, 30, SCREEN_W - 100, 96, 8, C_BAND);
    text(total > 0 && total >= best ? "New best!" : "Crashed!", 36, 4, total > 0 && total >= best ? C_GOLD : C_BAD);
    snprintf(s, sizeof s, "score %d, best %d", total, best);
    text(s, 64, 2, C_TEXT);
    snprintf(s, sizeof s, "%d landed: +%d seed%s for Sprig", landed, seedsGiven, seedsGiven == 1 ? "" : "s");
    text(s, 82, 2, C_SPROUT);
    if (blink && now - stateMs > 1500) text("press a button", 102, 2, C_GOLD);
  } else if (state == MH_PAUSED) {
    frame.fillRoundRect(60, 40, SCREEN_W - 120, 86, 8, C_BAND);
    text("Paused", 48, 4, C_TEXT);
    text("bottom button: new game", 78, 2, C_DIM);
    if (blink) text("top button: carry on", 100, 2, C_GOLD);
  }
  pushFrame();
}

void enter() {
  loadBest();
  alone = 0;
  if (state == MH_PLAYING) state = MH_PAUSED;
  if (state == MH_TITLE) {  // something to look at behind the title
    runSeed = 12345;
    level = 1;
    makeTerrain();
  }
  lastMs = millis();
  lastDrawMs = 0;
  Serial.printf("[screen] Moon hopper (best %d)\n", best);
}

void leave() {
  gameUsesBothButtons(false);
  if (state == MH_PLAYING) state = MH_PAUSED;
  thrusting = false;
}

void tick(uint32_t now, const Input &in) {
  float dt = min<uint32_t>(now - lastMs, 50) / 1000.0f;
  lastMs = now;
  bool pressed = in.upperShort || in.lowerShort;
  updateParticles(dt);
  switch (state) {
    case MH_TITLE:
      if (pressed) startGame(now);
      break;
    case MH_PLAYING:
      fly(now, dt, in);
      break;
    case MH_LANDED:
      if (pressed && now - stateMs > 900) level++, startLevel(now);
      break;
    case MH_GAME_OVER:
      if (pressed && now - stateMs >= 1500) startGame(now);
      break;
    case MH_PAUSED:
      if (in.upperShort) state = MH_PLAYING, stateMs = now, Serial.println("[screen] Moon hopper: carry on");
      else if (in.lowerShort) startGame(now);
      break;
  }
  gameUsesBothButtons(state == MH_PLAYING);  // in flight, holding both is the boost, not "quit"
  bool busy = state == MH_PLAYING || particlesAlive() || (state == MH_GAME_OVER && now - stateMs < 1600);
  if (now - lastDrawMs < (busy ? 30u : 100u)) return;
  lastDrawMs = now;
  draw(now);
}

}  // namespace

const Page landerPage = {"Moon hopper", enter, leave, tick, PAGE_GAME};
