// Tower drop: a crane at the top swings a floor on a rope; let go and it
// falls onto your tower, carrying the swing's sideways speed with it. A floor
// that lands off-centre makes the tower crooked, and a crooked tower sways
// more (a simple spring: the top moves most). Land mostly off the edge and
// the floor falls off: that costs one of 3 lives. If the floors above any
// level lean past its edge, the tower topples: game over. A drop within 3 px
// of the floor below is perfect: it calms the sway and scores a bonus.
//   press either button: let go of the floor
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// Best height (floors) in flash (Preferences "games", key "tower_best").

#include <Preferences.h>
#include "games.h"
#include "display.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_TEXT = rgb(220, 220, 235), C_DIM = rgb(115, 115, 140), C_GOLD = rgb(255, 210, 60);
constexpr uint16_t C_STEEL = rgb(230, 170, 40), C_ROPE = rgb(170, 170, 180), C_GROUND = rgb(60, 90, 50);
constexpr uint16_t C_WINDOW = rgb(255, 230, 140), C_BAR = rgb(24, 26, 50);

constexpr int TOP = 20, GROUND = SCREEN_H - 4;  // screen y of the ground when the view hasn't scrolled
constexpr int FH = 14, FW = 60, BASE_W = 84;    // a floor's height and width, the foundation's width
constexpr int MAX_FLOORS = 120;
constexpr int PIVOT_X = SCREEN_W / 2, PIVOT_Y = TOP + 8, ROPE = 44;
constexpr int TOP_ON_SCREEN = 118;  // the view scrolls to keep the tower's top about here
constexpr float GRAVITY = 600, AMP = 0.75f;

enum State : uint8_t { TITLE, PLAYING, GAME_OVER, PAUSED };
enum Hook : uint8_t { HOOK_SWINGING, HOOK_FALLING, HOOK_WAITING };
State state = TITLE;
Hook hook = HOOK_SWINGING;
uint32_t stateMs = 0, lastMs = 0, lastDrawMs = 0, perfectUntil = 0, hookMs = 0;
int16_t floorX[MAX_FLOORS];  // centre x of each floor at rest (floor 0 is the foundation)
int floors = 0, lives = 3, points = 0, best = 0, streak = 0;
float swingT = 0, cam = 0;                   // swing clock, view scroll (map px)
float sway = 0, swayV = 0;                   // the top's sideways sway and its speed
float fx = 0, fy = 0, fvx = 0, fvy = 0;      // the falling floor (map coords: y up from the ground)
float lx = 0, ly = 0, lvx = 0, lvy = 0;      // a floor that missed, tumbling down
bool lostFalling = false;
int toppleAt = -1, toppleDir = 1;            // the level the tower broke above

void loadBest() {
  Preferences p;
  p.begin("games", true);
  best = p.getUInt("tower_best", 0);
  p.end();
}
void saveBest() {
  Preferences p;
  p.begin("games", false);
  p.putUInt("tower_best", best);
  p.end();
}

int height() { return floors - 1; }  // the foundation doesn't count
int widthOf(int i) { return i == 0 ? BASE_W : FW; }
uint16_t colourFor(int i) {
  static const uint16_t c[] = {rgb(200, 90, 70), rgb(80, 150, 200), rgb(220, 180, 90), rgb(120, 180, 110), rgb(170, 110, 190)};
  return i == 0 ? rgb(110, 110, 120) : c[i % 5];
}

// Where floor i is drawn right now: its resting place plus its share of the sway.
float swayedX(int i) {
  if (i == 0 || floors < 2) return floorX[i];
  float f = (float)i / (floors - 1);
  return floorX[i] + sway * f * sqrtf(f);
}

// How crooked the last few floors are (sum of steps between them).
float crookedness() {
  float c = 0;
  for (int i = max(2, floors - 6); i < floors; i++) c += fabsf((float)(floorX[i] - floorX[i - 1]));
  return c;
}

float swingAngle() { return AMP * sinf(swingT); }
float swingSpeed() { return min(4.6f, 2.0f + floors * 0.04f); }  // radians per second of the swing clock

void startGame(uint32_t now) {
  floors = 1;
  floorX[0] = PIVOT_X;
  lives = 3;
  points = 0;
  streak = 0;
  sway = swayV = 0;
  cam = 0;
  swingT = 0;
  hook = HOOK_SWINGING;
  lostFalling = false;
  toppleAt = -1;
  state = PLAYING;
  stateMs = now;
  Serial.println("[screen] Tower drop: new game");
}

void gameOver(uint32_t now, const char *why) {
  state = GAME_OVER;
  stateMs = now;
  bool record = height() > best;
  if (record) best = height(), saveBest();
  gardenAddSeeds(constrain(1 + points / 12, 1, 5));
  Serial.printf("[screen] Tower drop: %s at %d floors, %d points%s\n", why, height(), points, record ? " (new best!)" : "");
}

// Map y (up from the ground) to screen y.
int screenY(float wy) { return GROUND - (int)(wy - cam); }

void release() {
  float a = swingAngle(), w = swingSpeed() * AMP * cosf(swingT);
  int sx = PIVOT_X + (int)(ROPE * sinf(a));
  int sy = PIVOT_Y + (int)(ROPE * cosf(a));  // the floor's top centre on screen
  fx = sx;
  fy = (GROUND - sy) + cam;                  // map y of the floor's top
  fvx = ROPE * w * cosf(a);
  fvy = 0;
  hook = HOOK_FALLING;
}

void land(uint32_t now) {
  float topX = swayedX(floors - 1);
  float off = fx - topX;
  if (fabsf(off) > FW / 2) {  // mostly over the edge: it falls off
    lx = fx, ly = fy, lvx = fvx + (off > 0 ? 40 : -40), lvy = 0;
    lostFalling = true;
    lives--;
    streak = 0;
    swayV += off > 0 ? 6 : -6;
    hook = HOOK_WAITING;
    hookMs = now;
    Serial.printf("[screen] Tower drop: floor fell off, %d lives left\n", lives);
    if (lives <= 0) gameOver(now, "out of lives");
    return;
  }
  if (floors >= MAX_FLOORS) {
    gameOver(now, "reached the sky");
    return;
  }
  float restX = fx - sway;  // the sway part moves back as the tower settles
  if (fabsf(off) <= 3) {    // perfect
    restX = floorX[floors - 1];
    streak++;
    points += 1 + min(streak, 4);
    swayV *= 0.4f;
    sway *= 0.6f;
    perfectUntil = now + 700;
  } else {
    streak = 0;
    points += 1;
    swayV += off * 1.2f + fvx * 0.06f;
  }
  floorX[floors++] = (int16_t)constrain(restX, -2000.0f, 2000.0f);
  hook = HOOK_WAITING;
  hookMs = now;
}

// Do the floors above each level still rest on it? Returns the first level they don't.
int toppleLevel() {
  float sum = 0;
  int count = 0;
  for (int k = floors - 1; k >= 1; k--) {
    sum += swayedX(k);
    count++;
    float com = sum / count;  // centre of the floors above level k-1
    if (fabsf(com - swayedX(k - 1)) > widthOf(k - 1) / 2.0f + 6) return k - 1;  // a little grip
  }
  return -1;
}

void update(float dt, uint32_t now, bool down) {
  swingT += swingSpeed() * dt;
  // The sway: a damped spring, less damped the more crooked the top is.
  float damp = constrain(1.5f - crookedness() * 0.03f, 0.25f, 1.5f);
  swayV += (-7.0f * sway - damp * swayV) * dt;
  sway += swayV * dt;
  sway = constrain(sway, -60.0f, 60.0f);
  // Keep the top in view.
  float target = max(0.0f, floors * FH - (float)(GROUND - TOP_ON_SCREEN));
  cam += (target - cam) * min(1.0f, 4 * dt);
  switch (hook) {
    case HOOK_SWINGING:
      if (down && now - stateMs > 300) release();
      break;
    case HOOK_FALLING: {
      fvy -= GRAVITY * dt;
      fy += fvy * dt;
      fx += fvx * dt;
      float topY = floors * FH;
      if (fy - FH <= topY && fy - FH - fvy * dt >= topY - 1) land(now);  // crossed the top this tick
      else if (fy < cam - 40) land(now);  // way off: treat it as a miss
      break;
    }
    case HOOK_WAITING:
      if (now - hookMs > 450) hook = HOOK_SWINGING, swingT = random(2) ? 0 : (float)PI;
      break;
  }
  if (state != PLAYING) return;
  int k = toppleLevel();
  if (k >= 0) {
    toppleAt = k;
    toppleDir = swayedX(floors - 1) > swayedX(k) ? 1 : -1;
    gameOver(now, "toppled");
  }
}

void text(const char *t, int y, int font, uint16_t c) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(TC_DATUM);
  frame.drawString(t, SCREEN_W / 2, y);
  frame.setTextDatum(TL_DATUM);
}

void drawFloor(int cx, int y, int w, uint16_t c, bool windows) {
  int x = cx - w / 2;
  frame.fillRect(x, y, w, FH - 1, c);
  if (!windows) return;
  for (int wx = x + 6; wx + 6 <= x + w - 4; wx += 12) frame.fillRect(wx, y + 4, 6, 5, C_WINDOW);
}

void draw(uint32_t now) {
  // The sky darkens (and gets stars) as the tower climbs.
  float hgt = min(1.0f, cam / 900.0f);
  frame.fillSprite(rgb((uint8_t)(70 - 60 * hgt), (uint8_t)(110 - 95 * hgt), (uint8_t)(170 - 130 * hgt)));
  if (hgt > 0.3f)
    for (int i = 0; i < 24; i++) frame.drawPixel((i * 97 + 13) % SCREEN_W, TOP + (i * 53 + (int)(cam / 8)) % (SCREEN_H - TOP), C_TEXT);
  int gy = screenY(0);
  if (gy < SCREEN_H) frame.fillRect(0, gy, SCREEN_W, SCREEN_H - gy, C_GROUND);
  // The tower (floors above a break slide off after toppling).
  float tt = state == GAME_OVER && toppleAt >= 0 ? (now - stateMs) / 1000.0f : 0;
  for (int i = 0; i < floors; i++) {
    int y = screenY((i + 1) * FH);
    float x = swayedX(i);
    if (toppleAt >= 0 && i > toppleAt) {
      float lift = (float)(i - toppleAt);
      x += toppleDir * (60 * tt * tt * (1 + lift * 0.2f));
      y += (int)(240 * tt * tt);
    }
    if (y > SCREEN_H || y < TOP - FH) continue;
    drawFloor((int)x, y, widthOf(i), colourFor(i), i > 0);
  }
  if (lostFalling && screenY(ly) < SCREEN_H) drawFloor((int)lx, screenY(ly), FW, colourFor(floors), true);
  // The crane: a girder with a trolley, the rope and the hanging floor.
  frame.fillRect(0, TOP, SCREEN_W, 5, C_STEEL);
  for (int x = 0; x < SCREEN_W; x += 10) frame.drawLine(x, TOP, x + 5, TOP + 4, rgb(150, 100, 20));
  frame.fillRect(PIVOT_X - 8, TOP + 3, 16, 6, rgb(80, 80, 90));
  if (state == PLAYING || state == PAUSED || state == TITLE) {
    if (hook == HOOK_SWINGING) {
      float a = state == TITLE ? AMP * sinf(now / 450.0f) : swingAngle();
      int hx = PIVOT_X + (int)(ROPE * sinf(a)), hy = PIVOT_Y + (int)(ROPE * cosf(a));
      frame.drawLine(PIVOT_X, PIVOT_Y, hx, hy, C_ROPE);
      drawFloor(hx, hy, FW, colourFor(floors), true);
    } else {
      frame.drawFastVLine(PIVOT_X, PIVOT_Y, 10, C_ROPE);
      if (hook == HOOK_FALLING) drawFloor((int)fx, screenY(fy), FW, colourFor(floors), true);
    }
  }
  // Score bar with lives.
  frame.fillRect(0, 0, SCREEN_W, TOP, C_BAR);
  char s[40];
  frame.setTextFont(2);
  frame.setTextColor(C_TEXT);
  snprintf(s, sizeof s, "Tower %d  pts %d", max(0, height()), points);
  frame.drawString(s, 4, 2);
  for (int i = 0; i < 3; i++) frame.fillRect(170 + i * 12, 6, 9, 8, i < lives ? rgb(230, 80, 80) : rgb(60, 60, 80));
  frame.setTextDatum(TR_DATUM);
  snprintf(s, sizeof s, "best %d", best);
  frame.drawString(s, SCREEN_W - 4, 2);
  frame.setTextDatum(TL_DATUM);
  if ((int32_t)(perfectUntil - now) > 0) text("Perfect!", 34, 4, C_GOLD);
  if (state != PLAYING) {
    frame.fillRoundRect(50, 40, SCREEN_W - 100, 90, 8, C_BAR);
    bool blink = (now / 500) % 2;
    if (state == TITLE) {
      text("Tower drop", 46, 4, C_GOLD);
      text("press a button to let go of the floor", 76, 2, C_TEXT);
      text("land it straight, 3 lives", 92, 2, C_DIM);
      if (blink) text("press a button to start", 110, 2, C_GOLD);
    } else if (state == GAME_OVER) {
      text(height() >= best && height() ? "New best!" : (toppleAt >= 0 ? "Toppled!" : "Out of floors!"), 46, 4, C_GOLD);
      snprintf(s, sizeof s, "%d floors, %d points, best %d", height(), points, best);
      text(s, 80, 2, C_TEXT);
      if (blink && now - stateMs > 1000) text("press a button", 104, 2, C_GOLD);
    } else {
      text("Paused", 46, 4, C_TEXT);
      text("bottom button: new game", 80, 2, C_DIM);
      if (blink) text("top button: carry on", 104, 2, C_GOLD);
    }
  }
  pushFrame();
}

bool upWas = true, lowWas = true;

void enter() {
  loadBest();
  upWas = lowWas = true;
  if (state == PLAYING) state = PAUSED;
  lastMs = millis();
  lastDrawMs = 0;
  Serial.printf("[screen] Tower drop (best %d)\n", best);
}

void leave() {
  if (state == PLAYING) state = PAUSED;
}

void tick(uint32_t now, const Input &in) {
  float dt = min<uint32_t>(now - lastMs, 50) / 1000.0f;
  lastMs = now;
  bool down = (in.upperHeld && !upWas) || (in.lowerHeld && !lowWas);  // let go the moment a button goes down
  upWas = in.upperHeld;
  lowWas = in.lowerHeld;
  bool pressed = in.upperShort || in.lowerShort;
  if (lostFalling) {
    lvy -= GRAVITY * dt, ly += lvy * dt, lx += lvx * dt;
    if (screenY(ly) > SCREEN_H + 20) lostFalling = false;
  }
  switch (state) {
    case TITLE:
      if (pressed) startGame(now);
      break;
    case PLAYING:
      update(dt, now, down);
      break;
    case GAME_OVER:
      if (pressed && now - stateMs >= 1000) startGame(now);
      break;
    case PAUSED:
      if (in.upperShort) state = PLAYING, stateMs = now, Serial.println("[screen] Tower drop: carry on");
      else if (in.lowerShort) startGame(now);
      break;
  }
  bool moving = state == PLAYING || lostFalling || (state == GAME_OVER && toppleAt >= 0 && now - stateMs < 1500);
  if (now - lastDrawMs < (moving || state == TITLE ? 33u : 100u)) return;
  lastDrawMs = now;
  draw(now);
}

}  // namespace

const Page towerPage = {"Tower drop", enter, leave, tick, PAGE_GAME};
