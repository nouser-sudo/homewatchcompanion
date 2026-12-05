// Sprig's berry catch: berries fall; move Sprig to catch them.
//   hold upper button: left        hold lower button: right
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// Red berries score 1, golden ones 5. Catching a rotten (brown) berry, or
// letting a good one drop, costs a heart; three hearts. It all speeds up.
// At the end Sprig eats what you caught: some food and joy for the real pet.
// Best score in flash (Preferences "games", key "berry_best").

#include <Preferences.h>
#include "games.h"
#include "display.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_SKY = rgb(16, 28, 38), C_SOIL = rgb(74, 52, 34), C_BODY = rgb(120, 205, 95), C_SHINE = rgb(175, 235, 145);
constexpr uint16_t C_LEAF = rgb(55, 165, 70), C_EYE = rgb(25, 30, 25), C_BERRY = rgb(230, 50, 70), C_GOLD = rgb(255, 210, 60);
constexpr uint16_t C_ROT = rgb(110, 80, 40), C_TEXT = rgb(220, 225, 215), C_HEART = rgb(255, 90, 120), C_DIM = rgb(110, 125, 115);

constexpr int GROUND_Y = 150, SPRIG_R = 13, MAX_BERRIES = 8;
constexpr float SPRIG_SPEED = 210;

enum State : uint8_t { TITLE, PLAYING, GAME_OVER, PAUSED };
State state = TITLE;
uint32_t stateMs = 0, lastMs = 0, lastDrawMs = 0, nextDropMs = 0;
float sprigX = SCREEN_W / 2;
int score = 0, best = 0, hearts = 3, caught = 0;
float fallSpeed = 60;
uint32_t dropEveryMs = 1100;
uint32_t happyUntil = 0, ouchUntil = 0;

enum Kind : uint8_t { K_RED, K_GOLD, K_ROT };
struct Berry {
  bool on;
  float x, y;
  Kind kind;
};
Berry berries[MAX_BERRIES];

void loadBest() {
  Preferences p;
  p.begin("games", true);
  best = p.getUInt("berry_best", 0);
  p.end();
}
void saveBest() {
  Preferences p;
  p.begin("games", false);
  p.putUInt("berry_best", best);
  p.end();
}

void startGame(uint32_t now) {
  for (auto &b : berries) b.on = false;
  score = caught = 0;
  hearts = 3;
  fallSpeed = 60;
  dropEveryMs = 1100;
  nextDropMs = now + 600;
  state = PLAYING;
  stateMs = now;
  Serial.println("[screen] Berry catch: new game");
}

void endGame(uint32_t now) {
  state = GAME_OVER;
  stateMs = now;
  bool record = score > best;
  if (record) best = score, saveBest();
  // Sprig eats the catch: a berry is worth a bit of food, the game some joy.
  if (caught) petTreat(min(caught, 30) * 1.0f, 5 + min(score, 50) / 5.0f);
  Serial.printf("[screen] Berry catch: game over, score %d (%d berries)%s\n", score, caught, record ? " (new best!)" : "");
}

void drop(uint32_t now) {
  for (auto &b : berries) {
    if (b.on) continue;
    b.on = true;
    b.x = 12 + random(SCREEN_W - 24);
    b.y = 24;
    int r = random(100);
    b.kind = r < 8 ? K_GOLD : r < 30 ? K_ROT : K_RED;
    break;
  }
  nextDropMs = now + dropEveryMs - random(dropEveryMs / 3);
}

void update(float dt, uint32_t now, const Input &in) {
  if (in.upperHeld && !in.lowerHeld) sprigX -= SPRIG_SPEED * dt;
  if (in.lowerHeld && !in.upperHeld) sprigX += SPRIG_SPEED * dt;
  sprigX = constrain(sprigX, (float)SPRIG_R, (float)(SCREEN_W - SPRIG_R));
  if ((int32_t)(now - nextDropMs) >= 0) drop(now);
  for (auto &b : berries) {
    if (!b.on) continue;
    b.y += fallSpeed * (b.kind == K_GOLD ? 1.3f : 1.0f) * dt;
    bool atMouth = b.y >= GROUND_Y - 2 * SPRIG_R && b.y <= GROUND_Y && fabsf(b.x - sprigX) <= SPRIG_R + 4;
    if (atMouth) {
      b.on = false;
      if (b.kind == K_ROT) {
        hearts--;
        ouchUntil = now + 600;
      } else {
        score += b.kind == K_GOLD ? 5 : 1;
        caught++;
        happyUntil = now + 400;
        fallSpeed = min(190.0f, fallSpeed + 3);
        dropEveryMs = max<uint32_t>(380, dropEveryMs - 18);
      }
    } else if (b.y > GROUND_Y + 4) {
      b.on = false;
      if (b.kind != K_ROT) {  // a good one fell on the ground
        hearts--;
        ouchUntil = now + 600;
      }
    }
    if (hearts <= 0) {
      endGame(now);
      return;
    }
  }
}

void drawBerry(int x, int y, Kind k) {
  uint16_t c = k == K_GOLD ? C_GOLD : k == K_ROT ? C_ROT : C_BERRY;
  frame.fillCircle(x, y, 5, c);
  frame.fillRect(x, y - 8, 2, 4, k == K_ROT ? C_ROT : C_LEAF);
  if (k != K_ROT) frame.drawPixel(x - 2, y - 2, TFT_WHITE);
  else frame.drawPixel(x + 1, y + 1, rgb(60, 40, 20));
}

void drawSprig(uint32_t now) {
  int x = (int)sprigX, y = GROUND_Y - SPRIG_R;
  frame.fillRect(x - 1, y - SPRIG_R - 7, 3, 9, C_LEAF);
  frame.fillTriangle(x, y - SPRIG_R - 4, x - 12, y - SPRIG_R - 10, x - 3, y - SPRIG_R, C_LEAF);
  frame.fillTriangle(x, y - SPRIG_R - 4, x + 12, y - SPRIG_R - 10, x + 3, y - SPRIG_R, C_LEAF);
  frame.fillCircle(x, y, SPRIG_R, C_BODY);
  frame.fillCircle(x - 4, y - 4, 3, C_SHINE);
  bool happy = (int32_t)(happyUntil - now) > 0, ouch = (int32_t)(ouchUntil - now) > 0;
  for (int s = -1; s <= 1; s += 2) {
    if (happy) frame.drawLine(x + s * 5 - 2, y - 1, x + s * 5, y - 3, C_EYE), frame.drawLine(x + s * 5, y - 3, x + s * 5 + 2, y - 1, C_EYE);
    else if (ouch) frame.drawLine(x + s * 5 - 2, y - 3, x + s * 5 + 2, y + 1, C_EYE), frame.drawLine(x + s * 5 - 2, y + 1, x + s * 5 + 2, y - 3, C_EYE);
    else frame.fillCircle(x + s * 5, y - 1, 2, C_EYE);
  }
  if (happy) frame.fillCircle(x, y + 5, 3, rgb(70, 30, 30));  // open mouth: munch
  else frame.drawFastHLine(x - 3, y + 5, 7, rgb(70, 30, 30));
}

void text(const char *t, int y, int font, uint16_t c) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(TC_DATUM);
  frame.drawString(t, SCREEN_W / 2, y);
  frame.setTextDatum(TL_DATUM);
}

void draw(uint32_t now) {
  frame.fillSprite(C_SKY);
  frame.fillRect(0, GROUND_Y, SCREEN_W, SCREEN_H - GROUND_Y, C_SOIL);
  char s[48];
  frame.setTextFont(2);
  frame.setTextColor(C_TEXT);
  frame.setTextDatum(TL_DATUM);
  snprintf(s, sizeof s, "Berry catch   %d", score);
  frame.drawString(s, 4, 2);
  frame.setTextDatum(TR_DATUM);
  snprintf(s, sizeof s, "best %d", best);
  frame.drawString(s, SCREEN_W - 50, 2);
  frame.setTextDatum(TL_DATUM);
  for (int i = 0; i < hearts; i++) {  // little hearts
    int hx = SCREEN_W - 40 + i * 12, hy = 9;
    frame.fillCircle(hx - 2, hy, 3, C_HEART);
    frame.fillCircle(hx + 2, hy, 3, C_HEART);
    frame.fillTriangle(hx - 5, hy + 1, hx + 5, hy + 1, hx, hy + 7, C_HEART);
  }
  for (auto &b : berries)
    if (b.on) drawBerry((int)b.x, (int)b.y, b.kind);
  drawSprig(now);
  if (state != PLAYING) {
    frame.fillRoundRect(50, 34, SCREEN_W - 100, 96, 8, rgb(20, 40, 30));
    bool blink = (now / 500) % 2;
    if (state == TITLE) {
      text("Sprig's berry catch", 42, 4, C_BODY);
      text("hold top / bottom: move left / right", 72, 2, C_TEXT);
      text("red 1, gold 5, avoid the brown ones", 88, 2, C_DIM);
      if (blink) text("press a button to start", 108, 2, C_GOLD);
    } else if (state == GAME_OVER) {
      text(score >= best && score ? "New best!" : "Yum, all done", 42, 4, C_GOLD);
      snprintf(s, sizeof s, "score %d: Sprig ate %d berries", score, caught);
      text(s, 74, 2, C_TEXT);
      snprintf(s, sizeof s, "best %d", best);
      text(s, 90, 2, C_DIM);
      if (blink && now - stateMs > 1000) text("press a button", 108, 2, C_GOLD);
    } else {
      text("Paused", 42, 4, C_TEXT);
      text("bottom button: new game", 80, 2, C_DIM);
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
  Serial.printf("[screen] Berry catch (best %d)\n", best);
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
      update(dt, now, in);
      break;
    case GAME_OVER:
      if (pressed && now - stateMs >= 1000) startGame(now);
      break;
    case PAUSED:
      if (in.upperShort) state = PLAYING, nextDropMs = now + 800;
      else if (in.lowerShort) startGame(now);
      break;
  }
  if (now - lastDrawMs < (state == PLAYING ? 30u : 100u)) return;
  lastDrawMs = now;
  draw(now);
}

}  // namespace

const Page berriesPage = {"Berry catch", enter, leave, tick, PAGE_GAME};
