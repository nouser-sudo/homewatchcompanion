// Router defense: packets race along two lanes toward your router. Red ones
// are attacks: zap them as they cross the gate with that lane's button (top
// lane, top button). Green ones are your own traffic: let them through.
// An attack reaching the router, or zapping your own traffic, costs the
// router some health (5). Faster and busier as it goes.
//   tap upper button: zap the top lane        tap lower button: the bottom lane
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// Best score in flash (Preferences "games", key "router_best").

#include <Preferences.h>
#include "games.h"
#include "display.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_BG = rgb(8, 14, 20), C_CABLE = rgb(40, 60, 80), C_GATE = rgb(90, 200, 255), C_ZAP = rgb(255, 255, 200);
constexpr uint16_t C_GOOD = rgb(80, 220, 120), C_BAD = rgb(240, 70, 80), C_ROUTER = rgb(150, 160, 180);
constexpr uint16_t C_TEXT = rgb(215, 225, 235), C_DIM = rgb(110, 125, 140), C_GOLD = rgb(255, 210, 60);

constexpr int LANE_Y[2] = {66, 128};
constexpr int GATE_X0 = 206, GATE_X1 = 252, ROUTER_X = 282;
constexpr int MAX_PACKETS = 12, HEALTH = 5;

enum State : uint8_t { TITLE, PLAYING, GAME_OVER, PAUSED };
State state = TITLE;
uint32_t stateMs = 0, lastMs = 0, lastDrawMs = 0, nextSpawnMs = 0, zapMs[2] = {}, hurtMs = 0;
int score = 0, best = 0, health = HEALTH;
float speed = 70;
uint32_t spawnEveryMs = 1400;
bool upWas = true, lowWas = true;

struct Packet {
  bool on, bad;
  uint8_t lane;
  float x;
};
Packet pk[MAX_PACKETS];
struct Spark {
  float x, y, vx, vy;
  uint8_t life;
  uint16_t c;
};
Spark sparks[24];

void loadBest() {
  Preferences p;
  p.begin("games", true);
  best = p.getUInt("router_best", 0);
  p.end();
}
void saveBest() {
  Preferences p;
  p.begin("games", false);
  p.putUInt("router_best", best);
  p.end();
}

void burst(float x, float y, uint16_t c) {
  int made = 0;
  for (auto &s : sparks) {
    if (s.life || made >= 8) continue;
    s.x = x, s.y = y, s.vx = random(-90, 91), s.vy = random(-90, 91), s.life = 10 + random(8), s.c = c;
    made++;
  }
}

void startGame(uint32_t now) {
  for (auto &p : pk) p.on = false;
  for (auto &s : sparks) s.life = 0;
  score = 0;
  health = HEALTH;
  speed = 70;
  spawnEveryMs = 1400;
  nextSpawnMs = now + 800;
  state = PLAYING;
  stateMs = now;
  Serial.println("[screen] Router defense: new game");
}

void gameOver(uint32_t now) {
  state = GAME_OVER;
  stateMs = now;
  bool record = score > best;
  if (record) best = score, saveBest();
  Serial.printf("[screen] Router defense: the router went down, score %d%s\n", score, record ? " (new best!)" : "");
}

void hurt(uint32_t now) {
  health--;
  hurtMs = now;
  if (health <= 0) gameOver(now);
}

void zap(int lane, uint32_t now) {
  zapMs[lane] = now;
  Packet *hit = nullptr;  // the packet furthest along inside the gate
  for (auto &p : pk)
    if (p.on && p.lane == lane && p.x >= GATE_X0 && p.x <= GATE_X1 && (!hit || p.x > hit->x)) hit = &p;
  if (!hit) return;
  hit->on = false;
  burst(hit->x, LANE_Y[lane], hit->bad ? C_BAD : C_GOOD);
  if (hit->bad) score++;
  else hurt(now);  // that was your own traffic
}

void update(float dt, uint32_t now) {
  if ((int32_t)(now - nextSpawnMs) >= 0) {
    for (auto &p : pk) {
      if (p.on) continue;
      p.on = true;
      p.lane = random(2);
      p.bad = random(100) < 55;
      p.x = -10;
      break;
    }
    nextSpawnMs = now + spawnEveryMs - random(spawnEveryMs / 2);
  }
  for (auto &p : pk) {
    if (!p.on) continue;
    p.x += speed * dt;
    if (p.x >= ROUTER_X - 6) {
      p.on = false;
      if (p.bad) {
        burst(ROUTER_X, LANE_Y[p.lane], C_BAD);
        hurt(now);
        if (state != PLAYING) return;
      } else {
        score++;  // your traffic got through
        speed = min(200.0f, speed + 1.5f);
        spawnEveryMs = max<uint32_t>(420, spawnEveryMs - 25);
      }
    }
  }
  for (auto &s : sparks)
    if (s.life) s.x += s.vx * dt, s.y += s.vy * dt, s.life--;
}

void drawPacket(const Packet &p) {
  int x = (int)p.x, y = LANE_Y[p.lane];
  uint16_t c = p.bad ? C_BAD : C_GOOD;
  frame.fillRoundRect(x - 7, y - 5, 14, 10, 2, c);
  frame.drawLine(x - 7, y - 5, x, y, C_BG);  // an envelope's flap
  frame.drawLine(x, y, x + 6, y - 5, C_BG);
  if (p.bad) frame.drawLine(x - 3, y + 1, x + 3, y + 4, C_BG), frame.drawLine(x - 3, y + 4, x + 3, y + 1, C_BG);
}

void text(const char *t, int y, int font, uint16_t c) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(TC_DATUM);
  frame.drawString(t, SCREEN_W / 2, y);
  frame.setTextDatum(TL_DATUM);
}

void draw(uint32_t now) {
  frame.fillSprite(C_BG);
  for (int l = 0; l < 2; l++) {
    int y = LANE_Y[l];
    frame.fillRect(0, y - 1, ROUTER_X, 3, C_CABLE);
    bool zapping = now - zapMs[l] < 150;
    frame.drawRect(GATE_X0, y - 12, GATE_X1 - GATE_X0, 24, zapping ? C_ZAP : C_GATE);
    if (zapping) frame.fillRect(GATE_X0 + 1, y - 11, GATE_X1 - GATE_X0 - 2, 22, rgb(60, 80, 90));
    frame.setTextFont(1);
    frame.setTextColor(C_DIM);
    frame.drawString(l == 0 ? "top button" : "bottom button", GATE_X0, y + 14);
  }
  for (auto &p : pk)
    if (p.on) drawPacket(p);
  for (auto &s : sparks)
    if (s.life) frame.fillRect((int)s.x, (int)s.y, 2, 2, s.c);
  // The router, with blinking lights and its health.
  bool hurtNow = now - hurtMs < 300;
  frame.fillRoundRect(ROUTER_X, 50, 30, 92, 4, hurtNow ? C_BAD : C_ROUTER);
  frame.drawFastVLine(ROUTER_X + 8, 40, 10, C_ROUTER);
  frame.drawFastVLine(ROUTER_X + 22, 40, 10, C_ROUTER);
  for (int i = 0; i < HEALTH; i++)
    frame.fillCircle(ROUTER_X + 15, 62 + i * 16, 4, i < health ? ((now / (200 + i * 70)) % 2 ? C_GOOD : rgb(40, 120, 60)) : rgb(60, 30, 30));
  frame.fillRect(0, 0, SCREEN_W, 20, rgb(16, 28, 40));
  char s[48];
  frame.setTextFont(2);
  frame.setTextColor(C_TEXT);
  snprintf(s, sizeof s, "Router defense   %d", score);
  frame.drawString(s, 4, 2);
  frame.setTextDatum(TR_DATUM);
  snprintf(s, sizeof s, "best %d", best);
  frame.drawString(s, SCREEN_W - 4, 2);
  frame.setTextDatum(TL_DATUM);
  if (state != PLAYING) {
    frame.fillRoundRect(30, 34, SCREEN_W - 80, 100, 8, rgb(16, 28, 40));
    bool blink = (now / 500) % 2;
    if (state == TITLE) {
      text("Router defense", 42, 4, C_GATE);
      text("zap RED packets in the gate:", 72, 2, C_TEXT);
      text("top lane top button, bottom lane bottom", 88, 2, C_TEXT);
      text("let GREEN ones (your traffic) through", 104, 2, C_DIM);
      if (blink) text("press a button to start", 118, 2, C_GOLD);
    } else if (state == GAME_OVER) {
      text(score >= best && score ? "New best!" : "Router down!", 44, 4, C_GOLD);
      snprintf(s, sizeof s, "score %d, best %d", score, best);
      text(s, 80, 2, C_TEXT);
      if (blink && now - stateMs > 1000) text("press a button", 106, 2, C_GOLD);
    } else {
      text("Paused", 44, 4, C_TEXT);
      text("bottom button: new game", 80, 2, C_DIM);
      if (blink) text("top button: carry on", 106, 2, C_GOLD);
    }
  }
  pushFrame();
}

void enter() {
  loadBest();
  upWas = lowWas = true;
  if (state == PLAYING) state = PAUSED;
  lastMs = millis();
  lastDrawMs = 0;
  Serial.printf("[screen] Router defense (best %d)\n", best);
}

void leave() {
  if (state == PLAYING) state = PAUSED;
}

void tick(uint32_t now, const Input &in) {
  float dt = min<uint32_t>(now - lastMs, 50) / 1000.0f;
  lastMs = now;
  bool upDown = in.upperHeld && !upWas, lowDown = in.lowerHeld && !lowWas;  // zap the moment a button goes down
  upWas = in.upperHeld;
  lowWas = in.lowerHeld;
  bool pressed = in.upperShort || in.lowerShort;
  switch (state) {
    case TITLE:
      if (pressed) startGame(now);
      break;
    case PLAYING:
      if (upDown && !(in.upperHeld && in.lowerHeld)) zap(0, now);
      if (lowDown && !(in.upperHeld && in.lowerHeld)) zap(1, now);
      if (state == PLAYING) update(dt, now);
      break;
    case GAME_OVER:
      if (pressed && now - stateMs >= 1000) startGame(now);
      break;
    case PAUSED:
      if (in.upperShort) state = PLAYING, nextSpawnMs = now + 800;
      else if (in.lowerShort) startGame(now);
      break;
  }
  if (now - lastDrawMs < (state == PLAYING ? 30u : 100u)) return;
  lastDrawMs = now;
  draw(now);
}

}  // namespace

const Page routerGamePage = {"Router defense", enter, leave, tick, PAGE_GAME};
