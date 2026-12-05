// Rally Bot: a paddle-and-ball duel against the board.
//
//   Your paddle is on the side with the buttons: the right edge normally, the
//   left edge when the screen is flipped (Settings > Screen flip).
//     hold upper button: paddle up        hold lower button: paddle down
//     hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
//
// The board plays the far paddle. It moves a bit slower than you and only
// looks at the ball every BOT_REACT_MS, so it can be beaten, especially once
// the ball has sped up (it gets a little faster on every paddle hit).
// First to 7 points wins. Your total wins and losses are kept in flash
// (Preferences namespace "games").
//
// Two ideas used all through this file:
//  * Game coordinates. The game logic always pretends YOUR paddle is on the
//    right. Only when drawing is x mirrored (screenX / screenRectX) if the
//    screen is flipped. So there is only one version of the logic.
//  * Time-based movement. Speeds are in pixels per second, and every frame
//    moves things by speed * dt (dt = seconds since the last frame). The game
//    then runs at the same speed whatever the frame rate is.

#include <Preferences.h>
#include "games.h"
#include "display.h"
#include "settings.h"

namespace {

// ---- colours ---------------------------------------------------------------------
// The screen uses RGB565: 16-bit colours with 5 bits of red, 6 of green, 5 of blue.
constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
constexpr uint16_t C_BG = rgb(8, 12, 30);        // deep navy court
constexpr uint16_t C_BAR = rgb(18, 24, 52);      // score bar
constexpr uint16_t C_WALL = rgb(60, 80, 140);
constexpr uint16_t C_MARK = rgb(30, 40, 76);     // centre ring
constexpr uint16_t C_YOU = rgb(70, 220, 255);    // your paddle: cyan
constexpr uint16_t C_YOU_DIM = rgb(18, 56, 76);
constexpr uint16_t C_BOT = rgb(255, 110, 200);   // the board's paddle: pink
constexpr uint16_t C_BOT_DIM = rgb(76, 28, 62);
constexpr uint16_t C_BALL = rgb(255, 190, 60);   // amber ball...
constexpr uint16_t C_BALL_CORE = rgb(255, 245, 200);
constexpr uint16_t C_TRAIL_NEAR = rgb(150, 100, 30);  // ...with a fading trail
constexpr uint16_t C_TRAIL_FAR = rgb(80, 55, 20);
constexpr uint16_t C_TEXT = rgb(200, 205, 220);
constexpr uint16_t C_DIM = rgb(110, 115, 140);

// ---- the court (game coordinates: your paddle on the right) ----------------------
constexpr int BAR_H = 20;                // score bar at the top
constexpr int TOP = 22;                  // the ball stays between TOP and BOTTOM;
constexpr int BOTTOM = 167;              // the walls are drawn just outside
constexpr int MID_Y = (TOP + BOTTOM) / 2;
constexpr int PADDLE_W = 6, PADDLE_H = 32;
constexpr int YOU_X = 300;               // left edge of your paddle
constexpr int BOT_X = 14;                // left edge of the board's paddle
constexpr int BALL_R = 4;                // ball radius
constexpr int WIN_POINTS = 7;

// ---- tuning: change these to make it easier or harder -----------------------------
constexpr float YOU_SPEED = 220;         // your paddle, pixels per second
constexpr float BOT_SPEED = 140;         // the board's paddle is slower...
constexpr uint32_t BOT_REACT_MS = 120;   // ...and only looks at the ball this often
constexpr int BOT_MAX_AIM_ERROR = 12;    // pixels; it doesn't always meet the ball dead centre
constexpr float SERVE_SPEED = 170;       // ball speed at the start of each point
constexpr float SPEED_UP = 1.07f;        // ball speed is multiplied by this on every hit
constexpr float MAX_SPEED = 400;
constexpr float MAX_ANGLE = 55 * DEG_TO_RAD;  // how steeply the ball leaves a paddle's very end
constexpr uint32_t SERVE_DELAY_MS = 900;      // pause before each serve
constexpr uint32_t REPLAY_LOCK_MS = 1000;     // ignore buttons this long after game over
constexpr int TRAIL = 6;                      // ball positions remembered for the trail

// ---- game state ----------------------------------------------------------------------
enum State : uint8_t {
  TITLE,      // title screen, waiting for a button
  SERVING,    // ball waiting in the middle before a serve
  PLAYING,    // ball in play
  GAME_OVER,  // someone reached 7
  PAUSED,     // we left the page mid-match (menu, or the screen went to sleep)
};
State state = TITLE;
uint32_t stateMs = 0;     // when the current state started
uint32_t lastMs = 0;      // time of the previous frame
uint32_t lastDrawMs = 0;
bool flipped = false;     // screen flipped: your paddle is drawn on the left

float youY = MID_Y, botY = MID_Y;  // paddle centres
float ballX = 0, ballY = 0;        // ball centre
float ballVX = 0, ballVY = 0;      // ball velocity, pixels per second
float ballSpeed = SERVE_SPEED;
int serveDir = -1;                 // where the next serve goes: +1 toward you, -1 toward the board
int youScore = 0, botScore = 0;
int rallyHits = 0;                 // paddle hits in the current point

float botTargetY = MID_Y;          // where the board is heading
uint32_t botLookMs = 0;            // when it last looked at the ball
int botAimError = 0;               // its aiming mistake for the current return

float trailX[TRAIL], trailY[TRAIL];  // [0] = most recent
int trailCount = 0;

uint32_t recordWon = 0, recordLost = 0;  // saved in flash

// ---- saving the record -----------------------------------------------------------------

void loadRecord() {
  Preferences prefs;
  prefs.begin("games", false);
  recordWon = prefs.getUInt("rally_won", 0);
  recordLost = prefs.getUInt("rally_lost", 0);
  prefs.end();
}

void saveRecord() {  // once per finished match, so flash wear is no concern
  Preferences prefs;
  prefs.begin("games", false);
  prefs.putUInt("rally_won", recordWon);
  prefs.putUInt("rally_lost", recordLost);
  prefs.end();
}

// ---- helpers -------------------------------------------------------------------------

// Screen x for a game x (mirrored when the screen is flipped).
int screenX(float gameX) { return flipped ? SCREEN_W - 1 - (int)gameX : (int)gameX; }
// Screen x of the left edge of a rectangle that is w wide and starts at gameX.
int screenRectX(int gameX, int w) { return flipped ? SCREEN_W - gameX - w : gameX; }

float clampPaddle(float y) { return constrain(y, TOP + PADDLE_H / 2.0f, BOTTOM - PADDLE_H / 2.0f); }

int randomAimError() { return random(-BOT_MAX_AIM_ERROR, BOT_MAX_AIM_ERROR + 1); }

// ---- the game --------------------------------------------------------------------------

// Put the ball in the middle and wait SERVE_DELAY_MS before it moves.
void serve(uint32_t now) {
  ballX = SCREEN_W / 2.0f;
  ballY = MID_Y;
  ballVX = ballVY = 0;
  ballSpeed = SERVE_SPEED;
  trailCount = 0;
  rallyHits = 0;
  botAimError = randomAimError();
  state = SERVING;
  stateMs = now;
}

void launchBall(uint32_t now) {
  float angle = random(-30, 31) * DEG_TO_RAD;  // a random angle, up to 30 degrees up or down
  ballVX = serveDir * ballSpeed * cosf(angle);
  ballVY = ballSpeed * sinf(angle);
  state = PLAYING;
  stateMs = now;
}

void startMatch(uint32_t now) {
  youScore = botScore = 0;
  youY = botY = MID_Y;
  serveDir = -1;  // the first serve goes to the board, so you have a moment to get ready
  serve(now);
  Serial.printf("[screen] Rally Bot: match start, first to %d\n", WIN_POINTS);
}

void pointScored(bool byYou, uint32_t now) {
  if (byYou) youScore++;
  else botScore++;
  Serial.printf("[screen] Rally Bot: %s scores after %d hits: you %d - %d board\n", byYou ? "you" : "the board",
                rallyHits, youScore, botScore);
  if (youScore >= WIN_POINTS || botScore >= WIN_POINTS) {
    bool youWon = youScore > botScore;
    if (youWon) recordWon++;
    else recordLost++;
    saveRecord();
    state = GAME_OVER;
    stateMs = now;
    Serial.printf("[screen] Rally Bot: game over, %s %d-%d (record: %lu won, %lu lost)\n",
                  youWon ? "you win" : "the board wins", youScore, botScore, (unsigned long)recordWon,
                  (unsigned long)recordLost);
    return;
  }
  serveDir = byYou ? -1 : +1;  // the next serve goes toward whoever lost the point
  serve(now);
}

// The ball hit a paddle centred at paddleY. dir = where it goes now (+1 toward you).
void bounceOffPaddle(float paddleY, int dir) {
  // Where on the paddle did it land? -1 = top end, 0 = middle, +1 = bottom end.
  float where = constrain((ballY - paddleY) / (PADDLE_H / 2.0f + BALL_R), -1.0f, 1.0f);
  float angle = where * MAX_ANGLE;  // the further from the middle, the steeper it leaves
  ballSpeed = fminf(ballSpeed * SPEED_UP, MAX_SPEED);
  ballVX = dir * ballSpeed * cosf(angle);
  ballVY = ballSpeed * sinf(angle);
  rallyHits++;
}

void moveBall(float dt, uint32_t now) {
  // Move in small steps (at most 2 pixels) so a fast ball can't jump through a paddle.
  int steps = (int)ceilf(ballSpeed * dt / 2.0f);
  if (steps < 1) steps = 1;
  float stepDt = dt / steps;
  for (int i = 0; i < steps; i++) {
    ballX += ballVX * stepDt;
    ballY += ballVY * stepDt;

    // Top and bottom walls: bounce.
    if (ballY < TOP + BALL_R) {
      ballY = TOP + BALL_R;
      ballVY = fabsf(ballVY);
    } else if (ballY > BOTTOM - BALL_R) {
      ballY = BOTTOM - BALL_R;
      ballVY = -fabsf(ballVY);
    }

    // Your paddle (only when the ball is coming your way).
    bool touchesYouX = ballX + BALL_R >= YOU_X && ballX - BALL_R <= YOU_X + PADDLE_W;
    if (ballVX > 0 && touchesYouX && fabsf(ballY - youY) <= PADDLE_H / 2 + BALL_R) {
      ballX = YOU_X - BALL_R;
      bounceOffPaddle(youY, -1);
      botAimError = randomAimError();  // the board aims a little differently every time
    }

    // The board's paddle.
    bool touchesBotX = ballX - BALL_R <= BOT_X + PADDLE_W && ballX + BALL_R >= BOT_X;
    if (ballVX < 0 && touchesBotX && fabsf(ballY - botY) <= PADDLE_H / 2 + BALL_R) {
      ballX = BOT_X + PADDLE_W + BALL_R;
      bounceOffPaddle(botY, +1);
    }

    // Out past a paddle: a point.
    if (ballX < -BALL_R) {
      pointScored(true, now);
      return;
    }
    if (ballX > SCREEN_W + BALL_R) {
      pointScored(false, now);
      return;
    }
  }

  // Remember where the ball was, for the trail: shift the old positions along.
  for (int i = TRAIL - 1; i > 0; i--) {
    trailX[i] = trailX[i - 1];
    trailY[i] = trailY[i - 1];
  }
  trailX[0] = ballX;
  trailY[0] = ballY;
  if (trailCount < TRAIL) trailCount++;
}

void moveYou(float dt, const Input &in) {
  if (in.upperHeld && !in.lowerHeld) youY -= YOU_SPEED * dt;
  if (in.lowerHeld && !in.upperHeld) youY += YOU_SPEED * dt;
  youY = clampPaddle(youY);
}

// The board's player. It looks at the ball only every BOT_REACT_MS (so it is
// always a little late), aims with a small random error, and can't move faster
// than BOT_SPEED. When the ball is going away from it, it drifts back to the middle.
void moveBot(float dt, uint32_t now) {
  if (now - botLookMs >= BOT_REACT_MS) {
    botLookMs = now;
    if (state == PLAYING && ballVX < 0) botTargetY = ballY + botAimError;
    else botTargetY = MID_Y;
  }
  float diff = botTargetY - botY;
  float maxStep = BOT_SPEED * dt;
  if (fabsf(diff) > 2) botY += constrain(diff, -maxStep, maxStep);
  botY = clampPaddle(botY);
}

// ---- drawing -----------------------------------------------------------------------------

void drawCentered(const char *s, int y, int font, uint16_t color) {
  frame.setTextFont(font);
  frame.setTextColor(color);
  frame.setTextDatum(MC_DATUM);  // (x, y) is the middle of the text
  frame.drawString(s, SCREEN_W / 2, y);
  frame.setTextDatum(TL_DATUM);
}

void drawPaddle(int gameX, float centerY, uint16_t color) {
  int x = screenRectX(gameX, PADDLE_W), y = (int)centerY - PADDLE_H / 2;
  frame.fillRoundRect(x, y, PADDLE_W, PADDLE_H, 3, color);
  frame.drawFastVLine(x + PADDLE_W / 2, y + 5, PADDLE_H - 10, C_BG);  // a dark groove down the middle
}

void drawBall() {
  // The trail: older positions are smaller and dimmer. Drawn oldest first.
  for (int i = trailCount - 1; i >= 1; i--) {
    int r = max(1, BALL_R - 1 - i * 3 / TRAIL);
    frame.fillCircle(screenX(trailX[i]), (int)trailY[i], r, i < TRAIL / 2 ? C_TRAIL_NEAR : C_TRAIL_FAR);
  }
  frame.fillCircle(screenX(ballX), (int)ballY, BALL_R, C_BALL);
  frame.fillCircle(screenX(ballX), (int)ballY, 1, C_BALL_CORE);
}

void drawScoreBar() {
  frame.fillRect(0, 0, SCREEN_W, BAR_H, C_BAR);
  char buf[16];
  frame.setTextFont(2);
  frame.setTextDatum(MC_DATUM);
  // Each score sits on its own player's side.
  snprintf(buf, sizeof buf, "you  %d", youScore);
  frame.setTextColor(C_YOU);
  frame.drawString(buf, screenX(250), BAR_H / 2);
  snprintf(buf, sizeof buf, "board  %d", botScore);
  frame.setTextColor(C_BOT);
  frame.drawString(buf, screenX(70), BAR_H / 2);
  frame.setTextColor(C_DIM);
  frame.drawString("first to 7", SCREEN_W / 2, BAR_H / 2);
  frame.setTextDatum(TL_DATUM);
}

void drawGame(uint32_t now) {
  frame.fillSprite(C_BG);
  drawScoreBar();
  frame.fillRect(0, TOP - 2, SCREEN_W, 2, C_WALL);     // top wall
  frame.fillRect(0, BOTTOM + 1, SCREEN_W, 2, C_WALL);  // bottom wall
  frame.drawCircle(SCREEN_W / 2, MID_Y, 26, C_MARK);   // centre ring
  frame.drawCircle(SCREEN_W / 2, MID_Y, 25, C_MARK);
  // A faint line in front of each paddle, in that paddle's colour.
  frame.drawFastVLine(screenX(YOU_X - 6), TOP, BOTTOM - TOP + 1, C_YOU_DIM);
  frame.drawFastVLine(screenX(BOT_X + PADDLE_W + 5), TOP, BOTTOM - TOP + 1, C_BOT_DIM);
  drawPaddle(BOT_X, botY, C_BOT);
  drawPaddle(YOU_X, youY, C_YOU);
  // While waiting to serve, the ball blinks in the middle.
  if (state == PLAYING || (now / 150) % 2 == 0) drawBall();
}

void drawRecordLine(int y) {
  char buf[48];
  snprintf(buf, sizeof buf, "Your record: %lu won, %lu lost", (unsigned long)recordWon, (unsigned long)recordLost);
  drawCentered(buf, y, 2, C_DIM);
}

void drawTitle(uint32_t now) {
  frame.fillSprite(C_BG);
  // Show which paddle is yours: it is next to the buttons.
  drawPaddle(YOU_X, MID_Y, C_YOU);
  drawPaddle(BOT_X, MID_Y, C_BOT);
  frame.setTextFont(1);
  frame.setTextDatum(MC_DATUM);
  frame.setTextColor(C_YOU);
  frame.drawString("you", screenX(YOU_X + PADDLE_W / 2), MID_Y + PADDLE_H / 2 + 8);
  frame.setTextColor(C_BOT);
  frame.drawString("board", screenX(BOT_X + PADDLE_W / 2), MID_Y + PADDLE_H / 2 + 8);
  frame.setTextDatum(TL_DATUM);

  drawCentered("Rally Bot", 22, 4, C_BALL);
  drawCentered("You against the board. First to 7 wins.", 52, 2, C_TEXT);
  drawCentered("hold upper: up     hold lower: down", 72, 2, C_TEXT);
  drawRecordLine(96);
  if ((now / 500) % 2 == 0) drawCentered("press a button to start", 126, 2, TFT_WHITE);
  drawCentered("hold both buttons to quit", 152, 2, C_DIM);
}

void drawGameOver(uint32_t now) {
  frame.fillSprite(C_BG);
  bool youWon = youScore > botScore;
  drawCentered(youWon ? "You win!" : "The board wins", 26, 4, youWon ? C_YOU : C_BOT);
  char buf[32];
  snprintf(buf, sizeof buf, "you %d - %d board", youScore, botScore);
  drawCentered(buf, 60, 4, C_TEXT);
  drawRecordLine(92);
  if (now - stateMs >= REPLAY_LOCK_MS && (now / 500) % 2 == 0)
    drawCentered("press a button to play again", 126, 2, TFT_WHITE);
  drawCentered("hold both buttons to quit", 152, 2, C_DIM);
}

void drawPaused() {
  frame.fillSprite(C_BG);
  drawCentered("Paused", 30, 4, C_BALL);
  char buf[32];
  snprintf(buf, sizeof buf, "you %d - %d board", youScore, botScore);
  drawCentered(buf, 64, 2, C_TEXT);
  drawCentered("upper: carry on     lower: new match", 98, 2, TFT_WHITE);
  drawCentered("hold both buttons to quit", 152, 2, C_DIM);
}

// ---- the page --------------------------------------------------------------------------

void enter() {
  flipped = settings.flip;
  lastMs = millis();
  lastDrawMs = 0;
  loadRecord();
  if (state == PAUSED) {
    Serial.printf("[screen] Rally Bot: paused at you %d - %d board (upper: carry on, lower: new match)\n", youScore,
                  botScore);
  } else {
    state = TITLE;
    stateMs = lastMs;
    Serial.printf("[screen] Rally Bot: title, record %lu won %lu lost (press a button to start)\n",
                  (unsigned long)recordWon, (unsigned long)recordLost);
  }
}

// Called when we go to the menu, and also when the screen goes to sleep: a
// match in progress is paused, not lost.
void leave() {
  if (state == SERVING || state == PLAYING) {
    state = PAUSED;
    Serial.printf("[screen] Rally Bot: paused at you %d - %d board\n", youScore, botScore);
  }
}

void tick(uint32_t now, const Input &in) {
  // Seconds since the last frame. Capped, so after a hiccup nothing jumps far.
  uint32_t elapsed = now - lastMs;
  if (elapsed > 50) elapsed = 50;
  float dt = elapsed / 1000.0f;
  lastMs = now;
  // "Press a button" means a short press (released within 0.7 s). Holding both
  // to quit never makes one, so quitting can't start a new match by accident.
  bool pressed = in.upperShort || in.lowerShort;

  switch (state) {
    case TITLE:
      if (pressed) startMatch(now);
      break;
    case SERVING:
    case PLAYING:
      moveYou(dt, in);
      moveBot(dt, now);
      if (state == SERVING && now - stateMs >= SERVE_DELAY_MS) launchBall(now);
      else if (state == PLAYING) moveBall(dt, now);
      break;
    case GAME_OVER:
      if (pressed && now - stateMs >= REPLAY_LOCK_MS) startMatch(now);
      break;
    case PAUSED:
      if (in.upperShort) {
        serve(now);  // carry on: same score, the current point is served again
        Serial.printf("[screen] Rally Bot: carry on at you %d - %d board\n", youScore, botScore);
      } else if (in.lowerShort) {
        startMatch(now);
      }
      break;
  }

  if (state == SERVING || state == PLAYING) {
    drawGame(now);  // every loop while playing: about 30 frames a second
  } else if (now - lastDrawMs >= 100) {
    // The still screens only need ~10 frames a second (for the blinking prompt).
    if (state == TITLE) drawTitle(now);
    else if (state == GAME_OVER) drawGameOver(now);
    else drawPaused();
  } else {
    return;
  }
  lastDrawMs = now;
  pushFrame();
}

}  // namespace

const Page paddlePage = {"Rally Bot", enter, leave, tick, PAGE_GAME};
