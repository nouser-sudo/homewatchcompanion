// Starfence: hold the line against waves of geometric raiders.
//
// The play field is turned sideways to suit the buttons. Your ship sits on
// the button side (the right edge normally, the left edge when the screen is
// flipped) and moves up and down; it fires by itself toward the far side.
// A formation of raiders sweeps up and down and steps toward you every time it
// reaches the top or bottom. They shoot back now and then. Clear a wave and
// the next one is quicker. You have 3 lives; the game ends when they run out
// or when the formation reaches your side. Best score is kept in flash
// (Preferences namespace "games").
//     hold upper: ship up     hold lower: ship down     hold both 1 s: quit
//
// The raiders (all drawn from simple shapes):
//   prism  10 points  a teal diamond with a blinking core
//   kite   20 points  a coral dart with flapping fins
//   halo   30 points  a violet orb with a ring and a little moon
//
// Like Rally Bot, all the logic uses game coordinates with YOUR ship on the
// right; x is mirrored only when drawing (sx / sRectX) if the screen is flipped.
// Speeds are pixels per second and everything moves by speed * dt.

#include <Preferences.h>
#include "games.h"
#include "display.h"
#include "settings.h"

namespace {

// ---- colours (RGB565: 5 bits red, 6 green, 5 blue) -----------------------------------
constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
constexpr uint16_t C_BG = rgb(3, 3, 14);
constexpr uint16_t C_BAR = rgb(14, 16, 40);
constexpr uint16_t C_TEXT = rgb(200, 205, 225);
constexpr uint16_t C_DIM = rgb(110, 115, 145);
constexpr uint16_t C_SHIP = rgb(170, 255, 210);      // mint
constexpr uint16_t C_COCKPIT = rgb(20, 90, 80);
constexpr uint16_t C_FLAME = rgb(255, 170, 40);
constexpr uint16_t C_BULLET = rgb(255, 250, 150);
constexpr uint16_t C_RAIDER_SHOT = rgb(255, 60, 140);  // hot pink
constexpr uint16_t C_PRISM = rgb(40, 210, 175);      // teal
constexpr uint16_t C_KITE = rgb(255, 135, 75);       // coral
constexpr uint16_t C_KITE_FIN = rgb(255, 215, 130);
constexpr uint16_t C_HALO = rgb(170, 110, 255);      // violet
constexpr uint16_t C_HALO_RING = rgb(225, 195, 255);
constexpr uint16_t C_BURST_FADE = rgb(90, 60, 40);
const uint16_t STAR_COLOR[3] = {rgb(55, 55, 85), rgb(120, 120, 160), rgb(230, 230, 255)};
const float STAR_SPEED[3] = {18, 40, 75};  // far, middle and near stars, pixels per second

// ---- the field (game coordinates: your ship on the right) --------------------------
constexpr int BAR_H = 18;                 // score bar at the top
constexpr int FIELD_TOP = 20, FIELD_BOTTOM = 169;
constexpr float FIELD_MID = (FIELD_TOP + FIELD_BOTTOM) / 2.0f;
constexpr int SHIP_X = 298;               // centre of your ship
constexpr int SHIP_HALF_H = 7;
constexpr int NOSE = 10;                  // the nose is this far in front of the centre
constexpr int TAIL = 8;                   // the back is this far behind it

constexpr int COLS = 4, LANES = 5;        // the formation: 4 columns deep, 5 lanes tall
constexpr int COL_GAP = 24, LANE_GAP = 22;
constexpr int EN_HW = 8, EN_HH = 7;       // half width / half height of a raider
constexpr int STEP_X = 8;                 // how far the formation steps toward you at each turn
constexpr int BREAKTHROUGH_X = SHIP_X - NOSE - 2;  // a raider reaching this x has got through

constexpr int MAX_BULLETS = 4, MAX_RAIDER_SHOTS = 6, MAX_BURSTS = 8, STAR_COUNT = 40;
constexpr int BULLET_LEN = 6;

// ---- tuning --------------------------------------------------------------------------
constexpr float SHIP_SPEED = 150;
constexpr float BULLET_SPEED = 280;
constexpr uint32_t FIRE_EVERY_MS = 280;   // your automatic fire
constexpr uint32_t SAFE_MS = 1500;        // after a hit you can't be hit again for this long
constexpr uint32_t BANNER_MS = 1600;      // "wave cleared" pause
constexpr uint32_t DYING_MS = 1200;       // explosion before the game-over screen
constexpr uint32_t REPLAY_LOCK_MS = 1000; // ignore buttons this long after game over
constexpr uint32_t BURST_MS = 400;        // how long an explosion lasts
constexpr int START_LIVES = 3;

struct Kind {
  const char *name;
  int points;
};
const Kind KINDS[3] = {{"prism", 10}, {"kite", 20}, {"halo", 30}};
const uint16_t KIND_COLOR[3] = {C_PRISM, C_KITE, C_HALO};
// Column 0 is the farthest from you; the far columns are worth more.
int kindOfCol(int col) { return col == 0 ? 2 : col == 1 ? 1 : 0; }

// ---- game state ----------------------------------------------------------------------
enum State : uint8_t {
  TITLE,       // title screen
  PLAYING,
  WAVE_CLEAR,  // short pause between waves
  DYING,       // your ship is exploding
  GAME_OVER,
  PAUSED,      // we left the page mid-game (menu, or the screen went to sleep)
};
State state = TITLE, pausedFrom = PLAYING;
uint32_t stateMs = 0, lastMs = 0, lastDrawMs = 0;
bool flipped = false;

float shipY = FIELD_MID;
int lives = START_LIVES, wave = 1;
uint32_t score = 0, best = 0;
bool newBest = false;
const char *endReason = "";
uint32_t lastFireMs = 0;
uint32_t safeUntilMs = 0;                 // you can't be hit until this time
uint32_t lastRaiderShotMs = 0, raiderShotGapMs = 1500;

bool alive[COLS][LANES];                  // which raiders are still there
int aliveCount = 0;
float formX = 0, formY = 0;               // centre of the raider in column 0, lane 0
int formDir = 1;                          // +1 moving down, -1 moving up
float waveSpeed = 16;                     // up/down speed of this wave, pixels per second
float raiderShotSpeed = 110;

struct Shot {
  float x, y;
  bool live;
};
Shot bullets[MAX_BULLETS];                // yours (x = the bullet's far end)
Shot raiderShots[MAX_RAIDER_SHOTS];

struct Burst {  // a little explosion
  float x, y;
  uint32_t startMs;
  uint16_t color;
  bool live;
};
Burst bursts[MAX_BURSTS];

struct Star {
  float x, y;
  uint8_t layer;  // 0 far (slow, dim) .. 2 near (fast, bright)
};
Star stars[STAR_COUNT];
bool starsReady = false;

// ---- saving the best score -----------------------------------------------------------

void loadBest() {
  Preferences prefs;
  prefs.begin("games", false);
  best = prefs.getUInt("star_best", 0);
  prefs.end();
}

void saveBest() {  // only when a game ends with a new best, so flash wear is no concern
  Preferences prefs;
  prefs.begin("games", false);
  prefs.putUInt("star_best", best);
  prefs.end();
}

// ---- helpers -------------------------------------------------------------------------

// Screen x for a game x (mirrored when the screen is flipped).
int sx(float x) { return flipped ? SCREEN_W - 1 - (int)x : (int)x; }
// Screen x of the left edge of a rectangle w wide whose left edge is at game x.
int sRectX(float x, int w) { return flipped ? SCREEN_W - (int)x - w : (int)x; }

float raiderX(int col) { return formX + col * COL_GAP; }
float raiderY(int lane) { return formY + lane * LANE_GAP; }

// True while time t is still in the future. Written as a signed difference so
// it keeps working when millis() wraps around (after about 49 days).
bool notYet(uint32_t t, uint32_t now) { return (int32_t)(t - now) > 0; }

// The column of the raider nearest to you in a lane, or -1 if the lane is empty.
int frontCol(int lane) {
  for (int c = COLS - 1; c >= 0; c--)
    if (alive[c][lane]) return c;
  return -1;
}

void clearShots() {
  for (Shot &b : bullets) b.live = false;
  for (Shot &s : raiderShots) s.live = false;
}

void addBurst(float x, float y, uint16_t color, uint32_t now) {
  int slot = 0;  // a free slot, or the first one if all are busy
  for (int i = 0; i < MAX_BURSTS; i++)
    if (!bursts[i].live) {
      slot = i;
      break;
    }
  bursts[slot].x = x;
  bursts[slot].y = y;
  bursts[slot].startMs = now;
  bursts[slot].color = color;
  bursts[slot].live = true;
}

// ---- stars ---------------------------------------------------------------------------

void initStars() {
  for (Star &s : stars) {
    s.x = random(SCREEN_W);
    s.y = random(FIELD_TOP, FIELD_BOTTOM + 1);
    s.layer = random(3);
  }
}

// The stars stream past toward your side, as if you were flying at the raiders.
void moveStars(float dt) {
  for (Star &s : stars) {
    s.x += STAR_SPEED[s.layer] * dt;
    if (s.x >= SCREEN_W) {
      s.x -= SCREEN_W;
      s.y = random(FIELD_TOP, FIELD_BOTTOM + 1);
    }
  }
}

// ---- waves and the end of the game -----------------------------------------------------

void startWave(int n, uint32_t now) {
  wave = n;
  for (int c = 0; c < COLS; c++)
    for (int l = 0; l < LANES; l++) alive[c][l] = true;
  aliveCount = COLS * LANES;
  formX = 24 + min(n - 1, 5) * 6;  // later waves start a little closer
  formY = FIELD_MID - (LANES - 1) * LANE_GAP / 2.0f;
  formDir = 1;
  waveSpeed = fminf(16 + 4 * (n - 1), 60);
  raiderShotSpeed = fminf(110 + 12 * (n - 1), 220);
  clearShots();
  lastRaiderShotMs = now;
  raiderShotGapMs = 1500;  // a moment of calm at the start of each wave
}

void startGame(uint32_t now) {
  score = 0;
  lives = START_LIVES;
  newBest = false;
  shipY = FIELD_MID;
  safeUntilMs = now;
  lastFireMs = now;
  for (Burst &b : bursts) b.live = false;
  startWave(1, now);
  state = PLAYING;
  stateMs = now;
  Serial.printf("[screen] Starfence: game start, %d lives, best %lu\n", lives, (unsigned long)best);
}

// Your ship is gone (or the raiders got through): explode, then show game over.
void endGame(const char *reason, uint32_t now) {
  endReason = reason;
  addBurst(SHIP_X, shipY, C_SHIP, now);
  addBurst(SHIP_X, shipY, C_FLAME, now + 150);  // a second, later ring
  state = DYING;
  stateMs = now;
}

void finishGame(uint32_t now) {
  newBest = score > best;
  if (newBest) {
    best = score;
    saveBest();
  }
  state = GAME_OVER;
  stateMs = now;
  Serial.printf("[screen] Starfence: game over (%s), score %lu, wave %d, best %lu%s\n", endReason,
                (unsigned long)score, wave, (unsigned long)best, newBest ? " - new best!" : "");
}

void waveCleared(uint32_t now) {
  uint32_t bonus = 50 * wave;
  score += bonus;
  clearShots();
  state = WAVE_CLEAR;
  stateMs = now;
  Serial.printf("[screen] Starfence: wave %d cleared, bonus %lu, score %lu\n", wave, (unsigned long)bonus,
                (unsigned long)score);
}

void destroyRaider(int c, int l, uint32_t now) {
  alive[c][l] = false;
  aliveCount--;
  int k = kindOfCol(c);
  score += KINDS[k].points;
  addBurst(raiderX(c), raiderY(l), KIND_COLOR[k], now);
  Serial.printf("[screen] Starfence: hit a %s (+%d), score %lu, %d left in wave %d\n", KINDS[k].name,
                KINDS[k].points, (unsigned long)score, aliveCount, wave);
  if (aliveCount == 0) waveCleared(now);
}

void shipHit(uint32_t now) {
  lives--;
  for (Shot &s : raiderShots) s.live = false;
  if (lives <= 0) {
    Serial.println("[screen] Starfence: ship hit, no lives left");
    endGame("out of lives", now);
    return;
  }
  addBurst(SHIP_X, shipY, C_SHIP, now);
  safeUntilMs = now + SAFE_MS;
  Serial.printf("[screen] Starfence: ship hit, %d %s left\n", lives, lives == 1 ? "life" : "lives");
}

// ---- moving things -------------------------------------------------------------------

void moveShip(float dt, const Input &in) {
  if (in.upperHeld && !in.lowerHeld) shipY -= SHIP_SPEED * dt;
  if (in.lowerHeld && !in.upperHeld) shipY += SHIP_SPEED * dt;
  shipY = constrain(shipY, FIELD_TOP + SHIP_HALF_H, FIELD_BOTTOM - SHIP_HALF_H);
}

void fireIfReady(uint32_t now) {
  if (now - lastFireMs < FIRE_EVERY_MS) return;
  for (Shot &b : bullets)
    if (!b.live) {
      b.x = SHIP_X - NOSE - BULLET_LEN;
      b.y = shipY;
      b.live = true;
      lastFireMs = now;
      return;
    }
}

void moveBullets(float dt, uint32_t now) {
  for (Shot &b : bullets) {
    if (!b.live) continue;
    float oldX = b.x;
    b.x -= BULLET_SPEED * dt;
    if (b.x < -BULLET_LEN) {
      b.live = false;
      continue;
    }
    // Did it pass through a raider on the way from oldX to b.x? (Checking the
    // whole path, not just the new spot, means a fast bullet can't skip one.)
    // If it crossed two, the nearer one (largest x) is hit.
    int hitC = -1, hitL = -1;
    for (int c = 0; c < COLS; c++)
      for (int l = 0; l < LANES; l++) {
        if (!alive[c][l]) continue;
        float ex = raiderX(c), ey = raiderY(l);
        bool sameLane = fabsf(ey - b.y) <= EN_HH + 1;
        bool crossed = ex + EN_HW >= b.x && ex - EN_HW <= oldX + BULLET_LEN;
        if (sameLane && crossed && (hitC < 0 || c > hitC)) {
          hitC = c;
          hitL = l;
        }
      }
    if (hitC >= 0) {
      b.live = false;
      destroyRaider(hitC, hitL, now);
      if (state != PLAYING) return;  // that was the last one
    }
  }
}

void moveFormation(float dt, uint32_t now) {
  // Which lanes and columns still have raiders? The formation turns when its
  // outermost remaining raider reaches the top or bottom.
  int minLane = LANES, maxLane = -1, maxCol = -1;
  for (int c = 0; c < COLS; c++)
    for (int l = 0; l < LANES; l++)
      if (alive[c][l]) {
        minLane = min(minLane, l);
        maxLane = max(maxLane, l);
        maxCol = max(maxCol, c);
      }
  if (maxCol < 0) return;

  // Fewer raiders left = faster (up to 3.5 times the wave's speed).
  float killed = 1.0f - aliveCount / (float)(COLS * LANES);
  float speed = waveSpeed * (1.0f + 2.5f * killed);
  formY += formDir * speed * dt;

  float top = formY + minLane * LANE_GAP - EN_HH;
  float bottom = formY + maxLane * LANE_GAP + EN_HH;
  if (top < FIELD_TOP) {  // reached the top: turn round and step toward you
    formY += FIELD_TOP - top;
    formDir = 1;
    formX += STEP_X;
  } else if (bottom > FIELD_BOTTOM) {
    formY -= bottom - FIELD_BOTTOM;
    formDir = -1;
    formX += STEP_X;
  }

  if (raiderX(maxCol) + EN_HW >= BREAKTHROUGH_X) {
    Serial.println("[screen] Starfence: the raiders reached your side");
    endGame("the raiders reached your side", now);
  }
}

void raidersFire(uint32_t now) {
  if (now - lastRaiderShotMs < raiderShotGapMs) return;
  lastRaiderShotMs = now;
  // The next shot comes after a random gap; the gaps get shorter in later waves.
  float scale = fmaxf(0.35f, 1.0f - 0.12f * (wave - 1));
  raiderShotGapMs = (uint32_t)(random(700, 1700) * scale);

  int liveShots = 0;
  for (const Shot &s : raiderShots) liveShots += s.live;
  if (liveShots >= min(2 + wave, MAX_RAIDER_SHOTS)) return;

  // Pick a lane: half the time the one nearest your ship (they aim), otherwise
  // any lane that still has raiders. The front raider in that lane fires.
  int lane = -1;
  if (random(2) == 0) {
    float nearest = 1e9;
    for (int l = 0; l < LANES; l++) {
      float d = fabsf(raiderY(l) - shipY);
      if (frontCol(l) >= 0 && d < nearest) {
        nearest = d;
        lane = l;
      }
    }
  } else {
    int lanesLeft[LANES], n = 0;
    for (int l = 0; l < LANES; l++)
      if (frontCol(l) >= 0) lanesLeft[n++] = l;
    if (n) lane = lanesLeft[random(n)];
  }
  if (lane < 0) return;
  for (Shot &s : raiderShots)
    if (!s.live) {
      s.x = raiderX(frontCol(lane)) + EN_HW;
      s.y = raiderY(lane);
      s.live = true;
      return;
    }
}

void moveRaiderShots(float dt, uint32_t now) {
  for (Shot &s : raiderShots) {
    if (!s.live) continue;
    float oldX = s.x;
    s.x += raiderShotSpeed * dt;
    if (s.x > SCREEN_W + 4) {
      s.live = false;
      continue;
    }
    // Hit your ship? (Checks the whole path from oldX, like the bullets.)
    bool sameHeight = fabsf(s.y - shipY) <= SHIP_HALF_H + 2;
    bool crossed = s.x + 2 >= SHIP_X - NOSE && oldX - 2 <= SHIP_X + TAIL;
    if (sameHeight && crossed && !notYet(safeUntilMs, now)) {
      s.live = false;
      shipHit(now);
      if (state != PLAYING) return;
    }
  }
}

// ---- drawing -------------------------------------------------------------------------

void drawCentered(const char *s, int y, int font, uint16_t color) {
  frame.setTextFont(font);
  frame.setTextColor(color);
  frame.setTextDatum(MC_DATUM);  // (x, y) is the middle of the text
  frame.drawString(s, SCREEN_W / 2, y);
  frame.setTextDatum(TL_DATUM);
}

void drawStars() {
  for (const Star &s : stars) {
    if (s.layer == 2) frame.drawFastHLine(sRectX(s.x, 2), (int)s.y, 2, STAR_COLOR[2]);  // near stars streak a little
    else frame.drawPixel(sx(s.x), (int)s.y, STAR_COLOR[s.layer]);
  }
}

// One raider centred at game (x, y). alt switches between its two animation frames.
void drawRaider(int kind, float x, float y, bool alt) {
  int cx = sx(x), cy = (int)y;
  int f = flipped ? -1 : 1;  // on screen, +f points toward your ship
  switch (kind) {
    case 0:  // prism: a diamond with a blinking core and an eye facing you
      frame.fillTriangle(cx - 7, cy, cx + 7, cy, cx, cy - 7, C_PRISM);
      frame.fillTriangle(cx - 7, cy, cx + 7, cy, cx, cy + 7, C_PRISM);
      if (alt) {
        frame.fillTriangle(cx - 3, cy, cx + 3, cy, cx, cy - 3, C_BG);
        frame.fillTriangle(cx - 3, cy, cx + 3, cy, cx, cy + 3, C_BG);
      }
      frame.fillRect(cx + f * 4 - 1, cy - 1, 2, 2, TFT_WHITE);
      break;
    case 1: {  // kite: a dart pointing at you, with fins that flap
      frame.fillTriangle(cx + f * 8, cy, cx - f * 6, cy - 6, cx - f * 6, cy + 6, C_KITE);
      int finY = alt ? 4 : 7;
      int backX = cx - f * 7;
      frame.fillRect(backX - 1, cy - finY - 1, 3, 3, C_KITE_FIN);
      frame.fillRect(backX - 1, cy + finY - 1, 3, 3, C_KITE_FIN);
      frame.fillCircle(cx + f, cy, 1, C_BG);
      break;
    }
    default:  // halo: an orb with a ring and a little moon that hops round it
      frame.drawCircle(cx, cy, 8, C_HALO_RING);
      frame.fillCircle(cx, cy, 5, C_HALO);
      frame.fillCircle(cx + f * 2, cy, 1, C_HALO_RING);
      frame.fillCircle(cx, alt ? cy - 8 : cy + 8, 1, TFT_WHITE);
      break;
  }
}

// Your ship: an arrowhead pointing at the raiders, notched at the back.
void drawShip(float y, uint32_t now) {
  int cy = (int)y;
  int nose = sx(SHIP_X - NOSE), back = sx(SHIP_X + TAIL), notch = sx(SHIP_X + 3);
  frame.fillTriangle(nose, cy, back, cy - SHIP_HALF_H, notch, cy, C_SHIP);
  frame.fillTriangle(nose, cy, notch, cy, back, cy + SHIP_HALF_H, C_SHIP);
  int flame = 3 + (now / 50) % 3;  // the engine flickers
  frame.fillTriangle(notch, cy - 2, notch, cy + 2, sx(SHIP_X + 3 + flame), cy, C_FLAME);
  frame.fillCircle(sx(SHIP_X - 2), cy, 2, C_COCKPIT);
}

void drawLifeIcon(int cx, int cy) {
  int f = flipped ? 1 : -1;  // which way your ship points on screen
  frame.fillTriangle(cx + f * 6, cy, cx - f * 5, cy - 5, cx - f * 5, cy + 5, C_SHIP);
}

void drawBursts(uint32_t now) {
  // 8 directions, 10 pixels long; a burst is 8 dots flying outward.
  static const int8_t RAY[8][2] = {{10, 0}, {7, 7}, {0, 10}, {-7, 7}, {-10, 0}, {-7, -7}, {0, -10}, {7, -7}};
  for (Burst &b : bursts) {
    if (!b.live || notYet(b.startMs, now)) continue;
    uint32_t age = now - b.startMs;
    if (age >= BURST_MS) {
      b.live = false;
      continue;
    }
    float grow = 0.2f + 1.2f * age / BURST_MS;
    uint16_t c = age < BURST_MS / 2 ? b.color : C_BURST_FADE;
    for (const auto &r : RAY) frame.fillRect(sx(b.x + r[0] * grow) - 1, (int)(b.y + r[1] * grow) - 1, 2, 2, c);
  }
}

void drawBar() {
  frame.fillRect(0, 0, SCREEN_W, BAR_H, C_BAR);
  char buf[24];
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);
  snprintf(buf, sizeof buf, "%lu", (unsigned long)score);
  frame.setTextColor(TFT_WHITE);
  frame.drawString(buf, 4, 1);
  snprintf(buf, sizeof buf, "wave %d", wave);
  frame.setTextColor(C_DIM);
  frame.drawString(buf, 80, 1);
  for (int i = 0; i < lives; i++) drawLifeIcon(170 + i * 16, BAR_H / 2);
  snprintf(buf, sizeof buf, "best %lu", (unsigned long)max(best, score));
  frame.setTextDatum(TR_DATUM);
  frame.drawString(buf, SCREEN_W - 4, 1);
  frame.setTextDatum(TL_DATUM);
}

void drawPlay(uint32_t now) {
  frame.fillSprite(C_BG);
  drawStars();
  bool alt = (now / 350) % 2;
  for (int c = 0; c < COLS; c++)
    for (int l = 0; l < LANES; l++)
      if (alive[c][l]) drawRaider(kindOfCol(c), raiderX(c), raiderY(l), alt);
  for (const Shot &b : bullets)
    if (b.live) frame.fillRect(sRectX(b.x, BULLET_LEN), (int)b.y - 1, BULLET_LEN, 2, C_BULLET);
  for (const Shot &s : raiderShots)
    if (s.live) frame.fillCircle(sx(s.x), (int)s.y, 2, C_RAIDER_SHOT);
  // While you are safe after a hit, the ship blinks.
  bool blinkOff = notYet(safeUntilMs, now) && (now / 100) % 2;
  if (state != DYING && !blinkOff) drawShip(shipY, now);
  drawBursts(now);
  drawBar();
  if (state == WAVE_CLEAR) {
    char buf[48];
    snprintf(buf, sizeof buf, "Wave %d cleared!", wave);
    drawCentered(buf, 74, 4, C_KITE_FIN);
    snprintf(buf, sizeof buf, "bonus %d   next: wave %d", 50 * wave, wave + 1);
    drawCentered(buf, 104, 2, C_TEXT);
  }
}

void drawTitle(uint32_t now) {
  frame.fillSprite(C_BG);
  drawStars();
  drawCentered("Starfence", 20, 4, C_HALO_RING);
  bool alt = (now / 350) % 2;
  static const int ICON_X[3] = {110, 160, 210};
  for (int k = 0; k < 3; k++) {
    drawRaider(k, ICON_X[k], 50, alt);
    char pts[8];
    snprintf(pts, sizeof pts, "%d", KINDS[k].points);
    frame.setTextFont(2);
    frame.setTextColor(C_DIM);
    frame.setTextDatum(MC_DATUM);
    frame.drawString(pts, sx(ICON_X[k]), 70);
  }
  drawCentered("hold upper: up     hold lower: down", 90, 2, C_TEXT);
  drawCentered("your ship fires by itself", 106, 2, C_TEXT);
  char buf[24];
  snprintf(buf, sizeof buf, "best %lu", (unsigned long)best);
  drawCentered(buf, 124, 2, C_DIM);
  if ((now / 500) % 2 == 0) drawCentered("press a button to start", 142, 2, TFT_WHITE);
  drawCentered("hold both buttons to quit", 160, 2, C_DIM);
}

void drawGameOver(uint32_t now) {
  frame.fillSprite(C_BG);
  drawStars();
  drawCentered("Game over", 26, 4, C_KITE);
  drawCentered(endReason, 54, 2, C_TEXT);
  char buf[40];
  snprintf(buf, sizeof buf, "score %lu   wave %d", (unsigned long)score, wave);
  drawCentered(buf, 78, 2, TFT_WHITE);
  if (newBest) drawCentered("New best score!", 98, 2, C_PRISM);
  else {
    snprintf(buf, sizeof buf, "best %lu", (unsigned long)best);
    drawCentered(buf, 98, 2, C_DIM);
  }
  if (now - stateMs >= REPLAY_LOCK_MS && (now / 500) % 2 == 0)
    drawCentered("press a button to play again", 132, 2, TFT_WHITE);
  drawCentered("hold both buttons to quit", 156, 2, C_DIM);
}

void drawPaused() {
  frame.fillSprite(C_BG);
  drawStars();
  drawCentered("Paused", 34, 4, C_HALO_RING);
  char buf[64];
  snprintf(buf, sizeof buf, "score %lu   wave %d   lives %d", (unsigned long)score, wave, lives);
  drawCentered(buf, 68, 2, C_TEXT);
  drawCentered("upper: carry on     lower: new game", 100, 2, TFT_WHITE);
  drawCentered("hold both buttons to quit", 156, 2, C_DIM);
}

// ---- the page --------------------------------------------------------------------------

void enter() {
  flipped = settings.flip;
  lastMs = millis();
  lastDrawMs = 0;
  if (!starsReady) {
    initStars();
    starsReady = true;
  }
  loadBest();
  if (state == PAUSED) {
    Serial.printf("[screen] Starfence: paused, score %lu, wave %d, lives %d (upper: carry on, lower: new game)\n",
                  (unsigned long)score, wave, lives);
  } else {
    state = TITLE;
    stateMs = lastMs;
    Serial.printf("[screen] Starfence: title, best %lu (press a button to start)\n", (unsigned long)best);
  }
}

// Called when we go to the menu, and also when the screen goes to sleep: a
// game in progress is paused, not lost.
void leave() {
  if (state == PLAYING || state == WAVE_CLEAR) {
    pausedFrom = state;
    state = PAUSED;
    Serial.printf("[screen] Starfence: paused, score %lu, wave %d\n", (unsigned long)score, wave);
  } else if (state == DYING) {
    finishGame(millis());  // record the score now
  }
}

void tick(uint32_t now, const Input &in) {
  // Seconds since the last frame. Capped, so after a hiccup nothing jumps far.
  uint32_t elapsed = now - lastMs;
  if (elapsed > 50) elapsed = 50;
  float dt = elapsed / 1000.0f;
  lastMs = now;
  // "Press a button" means a short press (released within 0.7 s). Holding both
  // to quit never makes one, so quitting can't start a new game by accident.
  bool pressed = in.upperShort || in.lowerShort;

  moveStars(dt);  // the stars always drift, even on the title screen
  switch (state) {
    case TITLE:
      if (pressed) startGame(now);
      break;
    case PLAYING:
      moveShip(dt, in);
      fireIfReady(now);
      moveBullets(dt, now);
      if (state == PLAYING) moveFormation(dt, now);
      if (state == PLAYING) {
        raidersFire(now);
        moveRaiderShots(dt, now);
      }
      break;
    case WAVE_CLEAR:
      moveShip(dt, in);
      if (now - stateMs >= BANNER_MS) {
        startWave(wave + 1, now);
        state = PLAYING;
        stateMs = now;
        Serial.printf("[screen] Starfence: wave %d begins\n", wave);
      }
      break;
    case DYING:
      if (now - stateMs >= DYING_MS) finishGame(now);
      break;
    case GAME_OVER:
      if (pressed && now - stateMs >= REPLAY_LOCK_MS) startGame(now);
      break;
    case PAUSED:
      if (in.upperShort) {
        state = pausedFrom;  // carry on where we were...
        stateMs = now;
        safeUntilMs = now + SAFE_MS;  // ...with a moment to get your bearings
        for (Shot &s : raiderShots) s.live = false;
        Serial.printf("[screen] Starfence: carry on, score %lu, wave %d\n", (unsigned long)score, wave);
      } else if (in.lowerShort) {
        startGame(now);
      }
      break;
  }

  bool action = state == PLAYING || state == WAVE_CLEAR || state == DYING;
  if (!action && now - lastDrawMs < 50) return;  // the still screens get ~20 frames a second
  if (action) drawPlay(now);
  else if (state == TITLE) drawTitle(now);
  else if (state == GAME_OVER) drawGameOver(now);
  else drawPaused();
  lastDrawMs = now;
  pushFrame();
}

}  // namespace

const Page shooterPage = {"Starfence", enter, leave, tick, PAGE_GAME};
