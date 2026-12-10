// Pebble tower: Sprig adds one pebble to a balanced cairn every 4 minutes the
// board is on. Pebbles come in all shapes and colours; now and then a gust of
// wind knocks the top few off (the taller the tower, the likelier). It is a
// record of board-on time: total pebbles placed, the tallest tower, and the
// height now.
//   top button: Sprig places a bonus pebble by hand (once every 10 minutes):
//               the pebble sways over the tower, press the top button again
//               when it is centred, or it slips off
//   bottom button: scroll the view down the tower (at the bottom: back to the top)
//   hold bottom button: scroll up (keep holding: on up)
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// The cairn catches up on the board-on time since it was last looked at
// (time with the board off doesn't count; a restart loses the gap, like the
// garden). Every 25 pebbles placed in all give a seed for Sprig's garden.
// Saved in flash (Preferences "games"): "peb_count" (pebbles placed in all),
// "peb_best" (tallest tower), "peb_tower" (the tower now: one shape byte a pebble).

#include <Preferences.h>
#include <math.h>
#include "games.h"
#include "display.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
// Sprig's colours, as on its own page.
constexpr uint16_t C_BODY = rgb(120, 205, 95), C_SHINE = rgb(175, 235, 145), C_LEAF = rgb(55, 165, 70);
constexpr uint16_t C_EYE = rgb(25, 30, 25), C_MOUTH = rgb(70, 30, 30);
constexpr uint16_t C_SKY = rgb(36, 44, 70), C_SKY2 = rgb(60, 70, 100), C_GROUND = rgb(70, 92, 60);
constexpr uint16_t C_GROUND2 = rgb(54, 74, 48), C_PANEL = rgb(22, 26, 40), C_WIND = rgb(170, 185, 215);
constexpr uint16_t C_TEXT = rgb(220, 222, 232), C_DIM = rgb(120, 125, 145), C_GOLD = rgb(255, 210, 60);
constexpr uint16_t C_GUIDE = rgb(90, 100, 130);
const uint16_t PEB_COL[8] = {rgb(150, 150, 160), rgb(185, 170, 150), rgb(120, 130, 150), rgb(200, 150, 120),
                             rgb(110, 115, 105), rgb(210, 205, 195), rgb(160, 120, 100), rgb(130, 155, 160)};

constexpr int MAX_TOWER = 160, PANEL_W = 112, TOWER_X = 212, BASE_Y = 156, VIEW_TOP = 20;
constexpr uint32_t PEBBLE_MS = 4UL * 60 * 1000, BONUS_MS = 10UL * 60 * 1000;
constexpr uint32_t MAX_CATCHUP = 360;  // pebbles at once (a day)
constexpr int SEED_EVERY = 25, CENTRE_TOL = 5;

uint8_t tower[MAX_TOWER];
int height = 0, best = 0;
uint32_t total = 0;

enum State : uint8_t { ST_TITLE, ST_RUN, ST_BALANCE };
State state = ST_TITLE;
bool loaded = false, follow = true, bonusUsed = false;
int viewPx = 0, awayPebbles = 0, awayGusts = 0;
uint32_t lastStepMs = 0, lastDrawMs = 0, bonusMs = 0, balanceMs = 0, gustMs = 0, placedMs = 0, slipMs = 0, msgMs = 0;
char msg[44] = "";

struct Fall {
  float x, y, vx, vy;
  uint8_t seed;
};
Fall falls[5];
int fallCount = 0;
float slipX = 0, slipY = 0, slipVx = 0, slipVy = 0;
uint8_t handSeed = 0;

// A pebble's look, from its shape byte.
int pebW(uint8_t s) { return 14 + (s % 5) * 4; }
int pebH(uint8_t s) { return 6 + ((s >> 3) % 3) * 2; }
int pebDx(uint8_t s) { return (int)((s >> 2) % 5) - 2; }
uint16_t pebCol(uint8_t s) { return PEB_COL[(s >> 5) & 7]; }
uint8_t newSeed() { return (uint8_t)random(256); }

void loadPebbles() {
  if (loaded) return;
  loaded = true;
  Preferences p;
  p.begin("games", true);
  total = p.getUInt("peb_count", 0);
  best = p.getUShort("peb_best", 0);
  size_t n = p.getBytesLength("peb_tower");
  if (n > sizeof tower) n = 0;
  height = n ? (int)p.getBytes("peb_tower", tower, n) : 0;
  p.end();
  lastStepMs = millis();
}

void savePebbles() {
  Preferences p;
  p.begin("games", false);
  p.putUInt("peb_count", total);
  p.putUShort("peb_best", (uint16_t)best);
  if (height) p.putBytes("peb_tower", tower, height);
  else p.remove("peb_tower");
  p.end();
}

void say(const char *s, uint32_t now) {
  snprintf(msg, sizeof msg, "%s", s);
  msgMs = now;
}

// Pixel height of the bottom n pebbles.
int stackPx(int n) {
  int h = 0;
  for (int i = 0; i < n; i++) h += pebH(tower[i]) - 1;
  return h;
}
int towerCx(int n) {  // the sideways wobble of the stack up to pebble n
  int x = TOWER_X;
  for (int i = 0; i < n; i++) x += pebDx(tower[i]) / 2;
  return constrain(x, PANEL_W + 30, SCREEN_W - 30);
}

void place(uint8_t seed) {
  if (height >= MAX_TOWER) {  // so tall the top tumbles anyway: keep the bottom
    memmove(tower, tower + 20, MAX_TOWER - 20);
    height -= 20;
  }
  tower[height++] = seed;
  total++;
  if (height > best) best = height;
  if (total % SEED_EVERY == 0) gardenAddSeeds(1);
}

// A gust takes the top few; shown as a tumble when we're watching.
int gust(uint32_t now, bool live) {
  int n = min(height, 2 + (int)random(3));
  if (live) {
    fallCount = 0;
    for (int i = height - 1; i >= height - n && fallCount < 5; i--) {
      int cx = towerCx(i);
      falls[fallCount++] = {(float)cx, (float)(BASE_Y - stackPx(i + 1) + viewPx), 30.0f + random(60), -30.0f - random(40), tower[i]};
    }
    gustMs = now;
  }
  height -= n;
  return n;
}

// Catch up on board-on time: a pebble every PEBBLE_MS, and maybe a gust after it.
void grow(uint32_t now, bool live) {
  uint32_t steps = (now - lastStepMs) / PEBBLE_MS;
  if (!steps) return;
  lastStepMs += steps * PEBBLE_MS;
  steps = min(steps, MAX_CATCHUP);
  int gusts = 0, knocked = 0;
  while (steps--) {
    place(newSeed());
    if (random(1000) < height * 5) gusts++, knocked += gust(now, live && steps == 0);  // 10% at 20 high
  }
  if (live) {
    placedMs = now;
    char s[44];
    if (gusts) snprintf(s, sizeof s, "whoosh! a gust took %d pebbles", knocked);
    else snprintf(s, sizeof s, "Sprig adds a pebble: %d high", height);
    say(s, now);
    Serial.printf("[screen] Pebble tower: %s (%lu placed, tallest %d)\n", s, (unsigned long)total, best);
  } else {
    awayGusts += gusts;
  }
  savePebbles();
}

bool bonusReady(uint32_t now) { return !bonusUsed || now - bonusMs >= BONUS_MS; }

int handX(uint32_t now) {  // the pebble in Sprig's hand sways over the top
  float t = (now - balanceMs) / 1000.0f;
  return towerCx(height) + (int)(42 * sinf(t * 3.4f));
}

void startBalance(uint32_t now) {
  if (!bonusReady(now)) {
    char s[44];
    snprintf(s, sizeof s, "next bonus pebble in %d min", (int)((BONUS_MS - (now - bonusMs)) / 60000 + 1));
    say(s, now);
    return;
  }
  state = ST_BALANCE;
  balanceMs = now;
  handSeed = newSeed();
  follow = true;
  msg[0] = 0;
  Serial.println("[screen] Pebble tower: balancing a bonus pebble");
}

void drop(uint32_t now) {
  int dx = handX(now) - towerCx(height);
  bonusUsed = true;
  bonusMs = now;
  state = ST_RUN;
  if (abs(dx) <= CENTRE_TOL) {
    place(handSeed);
    placedMs = now;
    char s[44];
    snprintf(s, sizeof s, "balanced! %d high", height);
    say(s, now);
    savePebbles();
    Serial.printf("[screen] Pebble tower: bonus pebble balanced (%d high)\n", height);
  } else {
    slipMs = now;
    slipX = handX(now), slipY = BASE_Y - stackPx(height) - 14;
    slipVx = dx > 0 ? 50 : -50, slipVy = -20;
    say("it slipped off: try again in 10 min", now);
    Serial.printf("[screen] Pebble tower: bonus pebble slipped (%d px off)\n", dx);
  }
}

// ---- drawing ----
void text(const char *t, int x, int y, int font, uint16_t c, uint8_t datum = TL_DATUM) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(datum);
  frame.drawString(t, x, y);
  frame.setTextDatum(TL_DATUM);
}

void drawPebble(int cx, int bottomY, uint8_t s) {
  int w = pebW(s), h = pebH(s), cy = bottomY - h / 2;
  frame.fillEllipse(cx, cy, w / 2, h / 2, pebCol(s));
  frame.drawFastHLine(cx - w / 4, cy - h / 2 + 2, w / 3, rgb(235, 235, 235));
  if (s & 1) frame.drawPixel(cx + w / 5, cy + 1, C_EYE);  // a speck
}

void drawSprig(int x, int groundY, uint32_t now) {  // as in Sprig's garden
  constexpr int r = 11;
  int y = groundY - r;
  bool happy = placedMs && now - placedMs < 1500, scared = gustMs && now - gustMs < 1500;
  if (happy) y -= (now / 150) % 2 * 3;
  frame.fillRect(x - 1, y - r - 6, 3, 8, C_LEAF);
  int droop = scared ? 5 : 0;
  frame.fillTriangle(x, y - r - 4, x - 10, y - r - 9 + droop * 2, x - 3, y - r, C_LEAF);
  frame.fillTriangle(x, y - r - 4, x + 10, y - r - 9 + droop * 2, x + 3, y - r, C_LEAF);
  frame.fillCircle(x, y, r, C_BODY);
  frame.fillCircle(x - 4, y - 4, 3, C_SHINE);
  for (int s = -1; s <= 1; s += 2) {
    if (happy) frame.drawLine(x + s * 4 - 2, y - 1, x + s * 4, y - 3, C_EYE), frame.drawLine(x + s * 4, y - 3, x + s * 4 + 2, y - 1, C_EYE);
    else frame.fillCircle(x + s * 4 - 1, y - 1, 2, C_EYE);  // looking at the tower
  }
  if (scared) frame.drawCircle(x, y + 5, 2, C_MOUTH);
  else frame.drawFastHLine(x - 3, y + 5, 7, C_MOUTH);
}

void drawPanel(uint32_t now) {
  frame.fillRect(0, 18, PANEL_W, SCREEN_H - 18, C_PANEL);
  char s[32];
  text("height now", 6, 22, 2, C_DIM);
  snprintf(s, sizeof s, "%d", height);
  text(s, 6, 36, 4, C_GOLD);
  snprintf(s, sizeof s, "tallest %d", best);
  text(s, 6, 64, 2, C_TEXT);
  snprintf(s, sizeof s, "placed %lu", (unsigned long)total);
  text(s, 6, 80, 2, C_TEXT);
  uint32_t left = (PEBBLE_MS - (now - lastStepMs)) / 1000;
  snprintf(s, sizeof s, "next %lu:%02lu", (unsigned long)(left / 60), (unsigned long)(left % 60));
  text(s, 6, 96, 2, C_DIM);
  if (bonusReady(now)) text("bonus ready", 6, 112, 2, C_BODY);
  else {
    snprintf(s, sizeof s, "bonus in %dm", (int)((BONUS_MS - (now - bonusMs)) / 60000 + 1));
    text(s, 6, 112, 2, C_DIM);
  }
}

void draw(uint32_t now) {
  // sky with a little gradient
  for (int i = 0; i < 4; i++) frame.fillRect(0, 18 + i * 38, SCREEN_W, 38, i < 2 ? C_SKY : C_SKY2);
  int topPx = stackPx(height);
  if (follow || state == ST_BALANCE) viewPx = max(0, topPx - (BASE_Y - VIEW_TOP - 40));
  // ground (only when the base is in view)
  if (BASE_Y + viewPx < SCREEN_H) {
    frame.fillRect(PANEL_W, BASE_Y + viewPx, SCREEN_W - PANEL_W, SCREEN_H - BASE_Y - viewPx, C_GROUND);
    frame.drawFastHLine(PANEL_W, BASE_Y + viewPx + 3, SCREEN_W - PANEL_W, C_GROUND2);
    drawSprig(SCREEN_W - 22, BASE_Y + viewPx, now);
  }
  // the tower
  int y = BASE_Y + viewPx;
  for (int i = 0; i < height; i++) {
    int h = pebH(tower[i]) - 1;
    if (y - h < SCREEN_H && y > VIEW_TOP - 10) drawPebble(towerCx(i) + pebDx(tower[i]), y, tower[i]);
    y -= h;
    if (y < 0) break;
  }
  // height marks every 10 pebbles on the left of the tower area
  y = BASE_Y + viewPx;
  for (int i = 0; i < height; i++) {
    y -= pebH(tower[i]) - 1;
    if ((i + 1) % 10 == 0 && y > VIEW_TOP && y < SCREEN_H) {
      char s[6];
      snprintf(s, sizeof s, "%d", i + 1);
      frame.drawFastHLine(PANEL_W + 2, y, 8, C_GUIDE);
      text(s, PANEL_W + 12, y - 4, 1, C_GUIDE);
    }
  }
  // the bonus pebble swaying over the top
  int topY = BASE_Y + viewPx - topPx;
  if (state == ST_BALANCE) {
    int hx = handX(now), cx = towerCx(height);
    frame.drawFastVLine(cx, topY - 30, 6, C_GOLD);
    drawPebble(hx, topY - 12, handSeed);
    frame.drawLine(hx, topY - 24, hx, topY - 12 - pebH(handSeed), C_LEAF);  // Sprig's vine holds it
  }
  // falling pebbles (a gust) and a slipped one
  if (gustMs && now - gustMs < 1600) {
    float t = (now - gustMs) / 1000.0f;
    for (int i = 0; i < fallCount; i++) {
      const Fall &f = falls[i];
      int fx = (int)(f.x + f.vx * t), fy = (int)(f.y + f.vy * t + 260 * t * t);
      if (fy < SCREEN_H + 10) drawPebble(fx, fy, f.seed);
    }
    for (int k = 0; k < 4; k++) {  // wind streaks
      int wx = PANEL_W + (int)((now - gustMs) / 3 + k * 53) % (SCREEN_W - PANEL_W);
      frame.drawFastHLine(wx, 40 + k * 22, 18, C_WIND);
    }
  }
  if (slipMs && now - slipMs < 1200) {
    float t = (now - slipMs) / 1000.0f;
    drawPebble((int)(slipX + slipVx * t), (int)(slipY + slipVy * t + 260 * t * t), handSeed);
  }
  drawPanel(now);
  frame.fillRect(0, 0, SCREEN_W, 18, C_PANEL);
  text("Pebble tower", 4, 1, 2, C_BODY);
  if (!follow && state != ST_BALANCE) text("scrolled", SCREEN_W - 4, 1, 2, C_DIM, TR_DATUM);
  if (state == ST_TITLE) {
    frame.fillRoundRect(20, 24, SCREEN_W - 40, 124, 8, C_PANEL);
    frame.drawRoundRect(20, 24, SCREEN_W - 40, 124, 8, C_GUIDE);
    text("Pebble tower", SCREEN_W / 2, 28, 4, C_GOLD, TC_DATUM);
    text("Sprig adds a pebble every 4 minutes", SCREEN_W / 2, 54, 2, C_DIM, TC_DATUM);
    text("top: a bonus pebble (every 10 min),", SCREEN_W / 2, 72, 2, C_TEXT, TC_DATUM);
    text("press top again when it's centred", SCREEN_W / 2, 88, 2, C_TEXT, TC_DATUM);
    text("bottom: scroll down (hold: up)", SCREEN_W / 2, 104, 2, C_TEXT, TC_DATUM);
    char s[48];
    if (awayPebbles) snprintf(s, sizeof s, "+%d pebbles while away, %d gust%s", awayPebbles, awayGusts, awayGusts == 1 ? "" : "s");
    if ((now / 500) % 2 || !awayPebbles) text("press a button", SCREEN_W / 2, 126, 2, C_GOLD, TC_DATUM);
    else text(s, SCREEN_W / 2, 126, 2, C_TEXT, TC_DATUM);
    pushFrame();
    return;
  }
  if (now - msgMs < 3000 && msg[0]) {
    int w = frame.textWidth(msg) + 10;
    int x = constrain((PANEL_W + SCREEN_W) / 2 - w / 2, PANEL_W, SCREEN_W - w);
    frame.fillRoundRect(x, 21, w, 18, 5, C_PANEL);
    text(msg, x + 5, 22, 2, C_GOLD);
  }
  if (state == ST_BALANCE) drawHints("drop", nullptr);
  else drawHints(bonusReady(now) ? "bonus" : nullptr, "scroll");
  pushFrame();
}

void enter() {
  loadPebbles();
  uint32_t before = total;
  int hBefore = height;
  awayGusts = 0;
  grow(millis(), false);
  awayPebbles = total - before;
  state = ST_TITLE;
  follow = true;
  fallCount = 0;
  lastDrawMs = 0;
  msg[0] = 0;
  Serial.printf("[screen] Pebble tower: %d high (was %d), tallest %d, %lu placed, +%d while away (%d gusts)\n", height,
                hBefore, best, (unsigned long)total, awayPebbles, awayGusts);
}

void leave() {
  if (state == ST_BALANCE) state = ST_RUN;  // the bonus stays unused
  grow(millis(), false);
  savePebbles();
}

void tick(uint32_t now, const Input &in) {
  grow(now, state != ST_TITLE);
  int maxView = max(0, stackPx(height) - (BASE_Y - VIEW_TOP - 40));
  switch (state) {
    case ST_TITLE:
      if (in.upperShort || in.lowerShort) {
        state = ST_RUN;
        Serial.println("[screen] Pebble tower: watching");
      }
      break;
    case ST_RUN:
      if (in.upperShort) startBalance(now);
      if (in.lowerShort) {  // down the tower; from the bottom back to the top
        if (follow) follow = false, viewPx = maxView;
        if (viewPx == 0) follow = true;
        else viewPx = max(0, viewPx - 60);
      }
      if (in.lowerLong || in.lowerRepeat) {  // up the tower
        follow = false;
        viewPx = min(maxView, viewPx + 60);
        if (viewPx >= maxView) follow = true;
      }
      break;
    case ST_BALANCE:
      if (in.upperShort && now - balanceMs > 250) drop(now);
      break;
  }
  bool anim = state == ST_BALANCE || (gustMs && now - gustMs < 1600) || (slipMs && now - slipMs < 1200) ||
              (placedMs && now - placedMs < 1500) || in.any();
  if (now - lastDrawMs < (anim ? 33u : 150u)) return;
  lastDrawMs = now;
  draw(now);
}

}  // namespace

const Page pebblePage = {"Pebble tower", enter, leave, tick, PAGE_GAME};
