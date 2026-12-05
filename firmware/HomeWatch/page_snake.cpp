// Snake: steer a growing snake to the berries without hitting a wall or itself.
//
//   tap upper button: turn left        tap lower button: turn right
//   (turns are relative to where the snake is heading, and act the moment a
//   button goes down; two quick taps queue up, so a U-turn is two taps)
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
//
// Every berry makes the snake one longer and a little faster. Now and then a
// golden berry shows up for a few seconds: worth 5. The best score is kept in
// flash (Preferences namespace "games", key "snake_best").

#include <Preferences.h>
#include "games.h"
#include "display.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_BG = rgb(10, 18, 14), C_GRID = rgb(16, 28, 22), C_WALL = rgb(60, 110, 80);
constexpr uint16_t C_HEAD = rgb(150, 235, 110), C_BODY = rgb(80, 190, 90), C_BODY_DARK = rgb(40, 120, 60);
constexpr uint16_t C_BERRY = rgb(230, 50, 70), C_LEAF = rgb(60, 170, 70), C_GOLD = rgb(255, 210, 60);
constexpr uint16_t C_TEXT = rgb(210, 220, 210), C_DIM = rgb(110, 130, 115), C_EYE = rgb(15, 20, 15);

// The field: 32 x 15 cells of 10 pixels, under a 20-pixel score bar.
constexpr int CELL = 10, COLS = 32, ROWS = 15, TOP = 20;
constexpr int MAX_LEN = COLS * ROWS;
constexpr float START_SPEED = 6, MAX_SPEED = 14, SPEED_STEP = 0.25f;  // steps per second
constexpr uint32_t GOLD_MS = 6000;  // how long a golden berry stays

enum State : uint8_t { TITLE, PLAYING, GAME_OVER, PAUSED };
State state = TITLE;
uint32_t stateMs = 0, lastStepMs = 0, lastDrawMs = 0;

uint8_t bodyX[MAX_LEN], bodyY[MAX_LEN];  // a ring: [head] is the head, then backwards
int head = 0, len = 0;
int dir = 0;  // 0 right, 1 down, 2 left, 3 up
int turns[2], turnCount = 0;  // queued turns: -1 left, +1 right
float speed = START_SPEED;
int score = 0, best = 0;
int foodX = 0, foodY = 0;
int goldX = -1, goldY = -1;
uint32_t goldUntil = 0;
bool upWas = false, lowWas = false;  // button states last frame: turns on the down edge

const int DX[4] = {1, 0, -1, 0}, DY[4] = {0, 1, 0, -1};

void loadBest() {
  Preferences p;
  p.begin("games", true);
  best = p.getUInt("snake_best", 0);
  p.end();
}

void saveBest() {
  Preferences p;
  p.begin("games", false);
  p.putUInt("snake_best", best);
  p.end();
}

int bx(int i) { return bodyX[(head - i + MAX_LEN) % MAX_LEN]; }  // i = 0 is the head
int by(int i) { return bodyY[(head - i + MAX_LEN) % MAX_LEN]; }

bool onSnake(int x, int y, int skipTail = 0) {
  for (int i = 0; i < len - skipTail; i++)
    if (bx(i) == x && by(i) == y) return true;
  return false;
}

void placeFood(int &x, int &y) {
  for (int tries = 0; tries < 2000; tries++) {
    x = random(COLS);
    y = random(ROWS);
    if (!onSnake(x, y) && !(x == foodX && y == foodY && &x != &foodX) && !(x == goldX && y == goldY)) return;
  }
}

void startGame(uint32_t now) {
  len = 3;
  head = 2;
  for (int i = 0; i < 3; i++) {
    bodyX[i] = 6 + i;
    bodyY[i] = ROWS / 2;
  }
  dir = 0;
  turnCount = 0;
  speed = START_SPEED;
  score = 0;
  goldX = goldY = -1;
  foodX = foodY = -1;
  placeFood(foodX, foodY);
  state = PLAYING;
  stateMs = lastStepMs = now;
  Serial.println("[screen] Snake: new game");
}

void endGame(uint32_t now) {
  state = GAME_OVER;
  stateMs = now;
  bool record = score > best;
  if (record) {
    best = score;
    saveBest();
  }
  Serial.printf("[screen] Snake: game over, score %d, length %d%s\n", score, len, record ? " (new best!)" : "");
}

void step(uint32_t now) {
  if (turnCount) {
    dir = (dir + turns[0] + 4) % 4;
    turns[0] = turns[1];
    turnCount--;
  }
  int nx = bx(0) + DX[dir], ny = by(0) + DY[dir];
  bool eats = nx == foodX && ny == foodY, gold = nx == goldX && ny == goldY;
  // Hitting a wall or itself ends it (the tail moves away this step, unless it grows).
  if (nx < 0 || ny < 0 || nx >= COLS || ny >= ROWS || onSnake(nx, ny, (eats || gold) ? 0 : 1)) {
    endGame(now);
    return;
  }
  head = (head + 1) % MAX_LEN;
  bodyX[head] = nx;
  bodyY[head] = ny;
  if (eats || gold) {
    if (len < MAX_LEN) len++;
    score += gold ? 5 : 1;
    speed = min(MAX_SPEED, speed + SPEED_STEP);
    if (gold) goldX = goldY = -1;
    else {
      placeFood(foodX, foodY);
      if (goldX < 0 && random(6) == 0) {  // sometimes a golden one for a few seconds
        placeFood(goldX, goldY);
        goldUntil = now + GOLD_MS;
      }
    }
  }
  if (goldX >= 0 && (int32_t)(now - goldUntil) > 0) goldX = goldY = -1;
}

void drawBerry(int cx, int cy, uint16_t c) {
  frame.fillCircle(cx, cy + 1, 4, c);
  frame.fillRect(cx, cy - 4, 2, 3, C_LEAF);
  frame.drawPixel(cx - 2, cy - 1, TFT_WHITE);
}

void drawField(uint32_t now) {
  frame.fillSprite(C_BG);
  for (int x = 0; x < COLS; x++)  // a faint checker, so movement reads well
    for (int y = x % 2; y < ROWS; y += 2) frame.fillRect(x * CELL, TOP + y * CELL, CELL, CELL, C_GRID);
  frame.drawRect(0, TOP - 1, SCREEN_W, ROWS * CELL + 2, C_WALL);
  // Score bar.
  frame.fillRect(0, 0, SCREEN_W, TOP - 1, rgb(20, 40, 28));
  frame.setTextFont(2);
  frame.setTextColor(C_TEXT);
  frame.setTextDatum(TL_DATUM);
  char s[40];
  snprintf(s, sizeof s, "Snake   score %d", score);
  frame.drawString(s, 4, 1);
  frame.setTextDatum(TR_DATUM);
  snprintf(s, sizeof s, "best %d   length %d", best, len);
  frame.drawString(s, SCREEN_W - 4, 1);
  frame.setTextDatum(TL_DATUM);
  // Berries.
  if (foodX >= 0) drawBerry(foodX * CELL + 5, TOP + foodY * CELL + 4, C_BERRY);
  if (goldX >= 0 && ((goldUntil - now) > 1500 || (now / 150) % 2)) drawBerry(goldX * CELL + 5, TOP + goldY * CELL + 4, C_GOLD);
  // The snake, tail first so the head is on top.
  for (int i = len - 1; i >= 0; i--) {
    int x = bx(i) * CELL, y = TOP + by(i) * CELL;
    uint16_t c = i == 0 ? C_HEAD : (i % 2 ? C_BODY : C_BODY_DARK);
    frame.fillRoundRect(x, y, CELL, CELL, i == 0 ? 3 : 2, c);
  }
  // Eyes, looking where it's going.
  int hx = bx(0) * CELL + 5, hy = TOP + by(0) * CELL + 5;
  int px = -DY[dir], py = DX[dir];  // sideways from the heading
  for (int side = -1; side <= 1; side += 2)
    frame.fillCircle(hx + DX[dir] * 2 + px * side * 2, hy + DY[dir] * 2 + py * side * 2, 1, C_EYE);
}

void drawCenteredText(const char *t, int y, int font, uint16_t c) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(TC_DATUM);
  frame.drawString(t, SCREEN_W / 2, y);
  frame.setTextDatum(TL_DATUM);
}

void drawPanel(uint32_t now, const char *title, const char *l1, const char *l2, const char *l3) {
  frame.fillRoundRect(40, 38, SCREEN_W - 80, 110, 8, rgb(12, 30, 20));
  frame.drawRoundRect(40, 38, SCREEN_W - 80, 110, 8, C_WALL);
  drawCenteredText(title, 46, 4, C_HEAD);
  drawCenteredText(l1, 78, 2, C_TEXT);
  drawCenteredText(l2, 96, 2, C_DIM);
  if ((now / 500) % 2) drawCenteredText(l3, 120, 2, C_GOLD);
}

void enter() {
  loadBest();
  upWas = lowWas = true;  // a button still held from the menu doesn't count as a turn
  if (state == PLAYING) state = PAUSED;
  lastDrawMs = 0;
  Serial.printf("[screen] Snake (best %d)\n", best);
}

void leave() {
  if (state == PLAYING) state = PAUSED;
}

void tick(uint32_t now, const Input &in) {
  bool upDown = in.upperHeld && !upWas, lowDown = in.lowerHeld && !lowWas;  // a button just went down
  upWas = in.upperHeld;
  lowWas = in.lowerHeld;
  bool pressed = in.upperShort || in.lowerShort;
  switch (state) {
    case TITLE:
      if (pressed) startGame(now);
      break;
    case PLAYING: {
      if ((upDown || lowDown) && turnCount < 2 && !(in.upperHeld && in.lowerHeld)) turns[turnCount++] = upDown ? -1 : 1;
      uint32_t stepMs = (uint32_t)(1000 / speed);
      if (now - lastStepMs >= stepMs) {
        lastStepMs += stepMs;
        if (now - lastStepMs > stepMs) lastStepMs = now;  // a slow frame: don't rush to catch up
        step(now);
      }
      break;
    }
    case GAME_OVER:
      if (pressed && now - stateMs >= 1000) startGame(now);
      break;
    case PAUSED:
      if (in.upperShort) {
        state = PLAYING;
        lastStepMs = now + 600;  // a moment to get ready
        turnCount = 0;
      } else if (in.lowerShort) {
        startGame(now);
      }
      break;
  }
  if (state == PLAYING || now - lastDrawMs >= 100) {
    if (state == PLAYING && now - lastDrawMs < 30) return;  // ~30 frames a second
    lastDrawMs = now;
    drawField(now);
    char a[40], b[40];
    if (state == TITLE) {
      snprintf(b, sizeof b, "best %d   hold both 1 s: quit", best);
      drawPanel(now, "Snake", "top button: turn left, bottom: right", b, "press a button to start");
    } else if (state == GAME_OVER) {
      snprintf(a, sizeof a, "score %d, length %d", score, len);
      snprintf(b, sizeof b, "best %d", best);
      drawPanel(now, score >= best && score ? "New best!" : "Game over", a, b, "press a button");
    } else if (state == PAUSED) {
      snprintf(a, sizeof a, "score %d so far", score);
      drawPanel(now, "Paused", a, "bottom button: new game", "top button: carry on");
    }
    pushFrame();
  }
}

}  // namespace

const Page snakePage = {"Snake", enter, leave, tick, PAGE_GAME};
