// Brickfall: knock down the wall of bricks with the ball; don't let it past you.
//
//   Your paddle is on the side with the buttons (the right edge, or the left
//   when the screen is flipped); the wall of bricks stands on the far side.
//     hold upper button: paddle up        hold lower button: paddle down
//     hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
//
// The ball leaves the paddle at an angle that depends on where it hits (the
// ends send it off steeply) and speeds up a little with every return. Darker
// bricks take two hits, grey ones three. Clearing the wall starts the next
// level (a new pattern, a faster ball, and a life back, up to 5). Three lives.
// The best score is kept in flash (Preferences "games", key "brick_best").
//
// Like Rally Bot, the logic always pretends your paddle is on the right; only
// the drawing mirrors x when the screen is flipped.

#include <Preferences.h>
#include "games.h"
#include "display.h"
#include "settings.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_BG = rgb(12, 10, 26), C_BAR = rgb(28, 22, 52), C_WALL = rgb(90, 80, 150);
constexpr uint16_t C_PADDLE = rgb(90, 220, 255), C_BALL = rgb(255, 240, 200), C_TEXT = rgb(215, 210, 235);
constexpr uint16_t C_DIM = rgb(120, 115, 150), C_GOLD = rgb(255, 210, 60), C_STEEL = rgb(150, 155, 170);
const uint16_t COL_COLORS[] = {rgb(240, 80, 90),  rgb(250, 140, 60), rgb(250, 200, 70), rgb(140, 220, 90),
                               rgb(80, 200, 200), rgb(90, 140, 250), rgb(180, 110, 240)};

// The court (game coordinates: your paddle on the right).
constexpr int BAR_H = 20, TOP = 22, BOTTOM = 167, LEFT = 4;
constexpr int PADDLE_X = 304, PADDLE_W = 5, PADDLE_H = 32;
constexpr int BALL_R = 3;
constexpr int BCOLS = 7, BROWS = 9;  // bricks: columns (across) x rows (down)
constexpr int BRICK_X0 = 10, BRICK_Y0 = 23, BRICK_W = 12, BRICK_H = 14, BRICK_GAP = 2;
constexpr float PADDLE_SPEED = 230, MAX_SPEED = 330, MAX_ANGLE = 55 * DEG_TO_RAD;
constexpr uint32_t SERVE_MS = 1000;

enum State : uint8_t { TITLE, SERVING, PLAYING, LEVEL_DONE, GAME_OVER, PAUSED };
State state = TITLE;
uint32_t stateMs = 0, lastMs = 0, lastDrawMs = 0;
bool flipped = false;

uint8_t hp[BCOLS][BROWS];  // hits left per brick (0 = gone)
int bricksLeft = 0;
float padY = (TOP + BOTTOM) / 2.0f;
float ballX = 0, ballY = 0, ballVX = 0, ballVY = 0, ballSpeed = 0;
int level = 1, lives = 3, score = 0, best = 0;

struct Bit {  // a fleck of a broken brick
  float x, y, vx, vy;
  uint16_t c;
  uint8_t life;
};
Bit bits[24];

void loadBest() {
  Preferences p;
  p.begin("games", true);
  best = p.getUInt("brick_best", 0);
  p.end();
}
void saveBest() {
  Preferences p;
  p.begin("games", false);
  p.putUInt("brick_best", best);
  p.end();
}

int sx(float gx) { return flipped ? SCREEN_W - 1 - (int)gx : (int)gx; }
int sxRect(int gx, int w) { return flipped ? SCREEN_W - gx - w : gx; }
int brickX(int c) { return BRICK_X0 + c * (BRICK_W + BRICK_GAP); }
int brickY(int r) { return BRICK_Y0 + r * (BRICK_H + BRICK_GAP); }

// The wall for a level: a few hand-made patterns, then random ones.
void buildWall() {
  bricksLeft = 0;
  randomSeed(level * 7919 + 17);  // the same level always looks the same
  for (int c = 0; c < BCOLS; c++)
    for (int r = 0; r < BROWS; r++) {
      uint8_t h = 1;
      switch (level) {
        case 1: h = 1; break;
        case 2: h = (c + r) % 2 ? 2 : 1; break;                                   // checker of tougher bricks
        case 3: h = abs(r - BROWS / 2) + abs(c - BCOLS / 2) <= 4 ? (c == BCOLS / 2 ? 3 : 1 + (c % 2)) : 0; break;  // a diamond
        case 4: h = c == 0 ? 3 : r % 3 == 1 ? 0 : 1 + c % 2; break;               // stripes behind a steel wall
        default: h = random(100) < 78 ? 1 + random(min(3, 1 + level / 3)) : 0; break;
      }
      hp[c][r] = h;
      if (h) bricksLeft++;
    }
  randomSeed(esp_random());
}

void serve(uint32_t now) {
  state = SERVING;
  stateMs = now;
  ballSpeed = min(MAX_SPEED, 150.0f + 15.0f * (level - 1));
}

void startGame(uint32_t now) {
  level = 1;
  lives = 3;
  score = 0;
  buildWall();
  padY = (TOP + BOTTOM) / 2.0f;
  for (auto &b : bits) b.life = 0;
  serve(now);
  Serial.println("[screen] Brickfall: new game");
}

void endGame(uint32_t now) {
  state = GAME_OVER;
  stateMs = now;
  bool record = score > best;
  if (record) {
    best = score;
    saveBest();
  }
  Serial.printf("[screen] Brickfall: game over at level %d, score %d%s\n", level, score, record ? " (new best!)" : "");
}

void burst(int c, int r) {
  int made = 0;
  for (auto &b : bits) {
    if (b.life || made >= 6) continue;
    b.x = brickX(c) + random(BRICK_W);
    b.y = brickY(r) + random(BRICK_H);
    b.vx = random(-80, 81);
    b.vy = random(-80, 81);
    b.c = COL_COLORS[c % 7];
    b.life = 12 + random(8);
    made++;
  }
}

// Moves the ball a short way (a few pixels), bouncing off walls, bricks and the paddle.
void moveBallStep(float dx, float dy, uint32_t now) {
  float px = ballX, py = ballY;
  ballX += dx;
  ballY += dy;
  if (ballY < TOP + BALL_R) ballY = TOP + BALL_R, ballVY = fabsf(ballVY);
  if (ballY > BOTTOM - BALL_R) ballY = BOTTOM - BALL_R, ballVY = -fabsf(ballVY);
  if (ballX < LEFT + BALL_R) ballX = LEFT + BALL_R, ballVX = fabsf(ballVX);
  // Bricks: the first one touched; bounce off the side it was hit from.
  for (int c = 0; c < BCOLS; c++)
    for (int r = 0; r < BROWS; r++) {
      if (!hp[c][r]) continue;
      int x0 = brickX(c), y0 = brickY(r);
      if (ballX + BALL_R < x0 || ballX - BALL_R > x0 + BRICK_W || ballY + BALL_R < y0 || ballY - BALL_R > y0 + BRICK_H) continue;
      bool fromSide = px + BALL_R < x0 || px - BALL_R > x0 + BRICK_W;
      if (fromSide) ballVX = -ballVX, ballX = px;
      else ballVY = -ballVY, ballY = py;
      hp[c][r]--;
      score += 10 * level;
      if (!hp[c][r]) {
        bricksLeft--;
        burst(c, r);
      }
      return;
    }
  // Your paddle: the angle depends on where it hits.
  if (ballVX > 0 && ballX + BALL_R >= PADDLE_X && px + BALL_R < PADDLE_X + 2 && fabsf(ballY - padY) <= PADDLE_H / 2 + BALL_R) {
    float k = constrain((ballY - padY) / (PADDLE_H / 2.0f), -1.0f, 1.0f);
    ballSpeed = min(MAX_SPEED, ballSpeed * 1.03f);
    ballVX = -ballSpeed * cosf(k * MAX_ANGLE);
    ballVY = ballSpeed * sinf(k * MAX_ANGLE);
    ballX = PADDLE_X - BALL_R - 1;
  }
}

void update(float dt, uint32_t now, const Input &in) {
  if (in.upperHeld && !in.lowerHeld) padY -= PADDLE_SPEED * dt;
  if (in.lowerHeld && !in.upperHeld) padY += PADDLE_SPEED * dt;
  padY = constrain(padY, TOP + PADDLE_H / 2.0f, BOTTOM - PADDLE_H / 2.0f);
  for (auto &b : bits)
    if (b.life) b.x += b.vx * dt, b.y += b.vy * dt, b.life--;
  if (state == SERVING) {  // the ball rides on the paddle until it's served
    ballX = PADDLE_X - BALL_R - 2;
    ballY = padY;
    if (now - stateMs >= SERVE_MS) {
      float a = (random(-30, 31)) * DEG_TO_RAD;
      ballVX = -ballSpeed * cosf(a);
      ballVY = ballSpeed * sinf(a);
      state = PLAYING;
    }
    return;
  }
  // In small steps, so a fast ball can't jump through a brick.
  float dx = ballVX * dt, dy = ballVY * dt;
  int steps = max(1, (int)ceilf(max(fabsf(dx), fabsf(dy)) / 3));
  for (int i = 0; i < steps && state == PLAYING; i++) {
    moveBallStep(ballVX * dt / steps, ballVY * dt / steps, now);
    if (!bricksLeft) {
      state = LEVEL_DONE;
      stateMs = now;
      if (lives < 5) lives++;
      Serial.printf("[screen] Brickfall: level %d cleared, score %d\n", level, score);
      return;
    }
  }
  if (ballX - BALL_R > SCREEN_W) {  // past you
    lives--;
    Serial.printf("[screen] Brickfall: missed, %d li%s left\n", lives, lives == 1 ? "fe" : "ves");
    if (lives <= 0) endGame(now);
    else serve(now);
  }
}

void drawCentered(const char *t, int y, int font, uint16_t c) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(TC_DATUM);
  frame.drawString(t, SCREEN_W / 2, y);
  frame.setTextDatum(TL_DATUM);
}

void draw(uint32_t now) {
  frame.fillSprite(C_BG);
  // The score bar: score, level and lives.
  frame.fillRect(0, 0, SCREEN_W, BAR_H, C_BAR);
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);
  frame.setTextColor(C_TEXT);
  char s[48];
  snprintf(s, sizeof s, "Brickfall  %d", score);
  frame.drawString(s, 4, 2);
  frame.setTextDatum(TR_DATUM);
  snprintf(s, sizeof s, "level %d  best %d", level, best);
  frame.drawString(s, SCREEN_W - 50, 2);
  frame.setTextDatum(TL_DATUM);
  for (int i = 0; i < lives; i++) frame.fillCircle(SCREEN_W - 40 + i * 8, 10, 3, C_PADDLE);
  // The back wall behind the bricks.
  frame.fillRect(sxRect(0, LEFT), TOP - 1, LEFT, BOTTOM - TOP + 2, C_WALL);
  // Bricks.
  for (int c = 0; c < BCOLS; c++)
    for (int r = 0; r < BROWS; r++) {
      if (!hp[c][r]) continue;
      int x = sxRect(brickX(c), BRICK_W), y = brickY(r);
      uint16_t col = hp[c][r] >= 3 ? C_STEEL : COL_COLORS[c % 7];
      if (hp[c][r] == 2) col = ((col >> 1) & 0x7BEF);  // a darker shade: two hits
      frame.fillRoundRect(x, y, BRICK_W, BRICK_H, 2, col);
      if (hp[c][r] >= 2) frame.drawRoundRect(x, y, BRICK_W, BRICK_H, 2, hp[c][r] >= 3 ? TFT_WHITE : COL_COLORS[c % 7]);
    }
  for (auto &b : bits)
    if (b.life) frame.fillRect(sx(b.x), (int)b.y, 2, 2, b.c);
  // Paddle and ball.
  frame.fillRoundRect(sxRect(PADDLE_X, PADDLE_W), (int)padY - PADDLE_H / 2, PADDLE_W, PADDLE_H, 2, C_PADDLE);
  if (state == SERVING || state == PLAYING) frame.fillCircle(sx(ballX), (int)ballY, BALL_R, C_BALL);
  // The still screens.
  if (state == TITLE || state == GAME_OVER || state == PAUSED || state == LEVEL_DONE) {
    frame.fillRoundRect(60, 40, SCREEN_W - 120, 104, 8, C_BAR);
    frame.drawRoundRect(60, 40, SCREEN_W - 120, 104, 8, C_WALL);
    bool blink = (now / 500) % 2;
    if (state == TITLE) {
      drawCentered("Brickfall", 48, 4, C_GOLD);
      drawCentered("hold top / bottom: paddle up / down", 80, 2, C_TEXT);
      snprintf(s, sizeof s, "best %d   hold both 1 s: quit", best);
      drawCentered(s, 98, 2, C_DIM);
      if (blink) drawCentered("press a button to start", 120, 2, C_GOLD);
    } else if (state == LEVEL_DONE) {
      snprintf(s, sizeof s, "Level %d cleared!", level);
      drawCentered(s, 52, 4, C_GOLD);
      snprintf(s, sizeof s, "score %d, %d li%s", score, lives, lives == 1 ? "fe" : "ves");
      drawCentered(s, 88, 2, C_TEXT);
      if (blink) drawCentered("press a button: next level", 116, 2, C_GOLD);
    } else if (state == GAME_OVER) {
      drawCentered(score >= best && score ? "New best!" : "Game over", 50, 4, score >= best && score ? C_GOLD : C_TEXT);
      snprintf(s, sizeof s, "score %d, level %d", score, level);
      drawCentered(s, 84, 2, C_TEXT);
      snprintf(s, sizeof s, "best %d", best);
      drawCentered(s, 100, 2, C_DIM);
      if (blink) drawCentered("press a button", 122, 2, C_GOLD);
    } else {
      drawCentered("Paused", 50, 4, C_TEXT);
      snprintf(s, sizeof s, "level %d, score %d", level, score);
      drawCentered(s, 84, 2, C_TEXT);
      drawCentered("bottom button: new game", 102, 2, C_DIM);
      if (blink) drawCentered("top button: carry on", 122, 2, C_GOLD);
    }
  }
  pushFrame();
}

void enter() {
  loadBest();
  flipped = settings.flip;
  if (state == SERVING || state == PLAYING) state = PAUSED;
  lastMs = millis();
  lastDrawMs = 0;
  Serial.printf("[screen] Brickfall (best %d)\n", best);
}

void leave() {
  if (state == SERVING || state == PLAYING) state = PAUSED;
}

void tick(uint32_t now, const Input &in) {
  uint32_t elapsed = min<uint32_t>(now - lastMs, 50);  // after a hiccup nothing jumps far
  float dt = elapsed / 1000.0f;
  lastMs = now;
  bool pressed = in.upperShort || in.lowerShort;
  switch (state) {
    case TITLE:
      if (pressed) startGame(now);
      break;
    case SERVING:
    case PLAYING:
      update(dt, now, in);
      break;
    case LEVEL_DONE:
      if (pressed && now - stateMs >= 800) {
        level++;
        buildWall();
        serve(now);
      }
      break;
    case GAME_OVER:
      if (pressed && now - stateMs >= 1000) startGame(now);
      break;
    case PAUSED:
      if (in.upperShort) serve(now);  // carry on: the ball is served again
      else if (in.lowerShort) startGame(now);
      break;
  }
  bool moving = state == SERVING || state == PLAYING;
  if (now - lastDrawMs < (moving ? 30u : 100u)) return;  // ~30 frames a second while playing
  lastDrawMs = now;
  draw(now);
}

}  // namespace

const Page bricksPage = {"Brickfall", enter, leave, tick, PAGE_GAME};
