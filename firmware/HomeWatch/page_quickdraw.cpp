// Quick draw: a reaction duel for two. One player has the top button, the
// other the bottom one. The screen says "Ready...", waits a random moment, then
// flashes DRAW! The first to press after that wins the round; pressing before
// it is a foul and the point goes to the other side. First to 5.
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)

#include "games.h"
#include "display.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_TOP = rgb(255, 120, 90), C_BOT = rgb(90, 180, 255), C_BG = rgb(14, 12, 20);
constexpr uint16_t C_TEXT = rgb(220, 215, 230), C_DIM = rgb(110, 105, 125), C_DRAW = rgb(255, 235, 120);
constexpr int WIN = 5;

enum State : uint8_t { TITLE, WAITING, DRAW, ROUND_OVER, MATCH_OVER };
State state = TITLE;
uint32_t stateMs = 0, drawAtMs = 0, lastDrawMs = 0;
int scoreTop = 0, scoreBot = 0;
int roundWinner = 0;   // 1 top, 2 bottom
bool foul = false;
uint32_t reactMs = 0, bestReact = 0;
bool upWas = true, lowWas = true;

void newRound(uint32_t now) {
  state = WAITING;
  stateMs = now;
  drawAtMs = now + 1500 + random(3500);  // somewhere between 1.5 and 5 s
}

void endRound(uint32_t now, int winner, bool wasFoul) {
  roundWinner = winner;
  foul = wasFoul;
  if (winner == 1) scoreTop++;
  else scoreBot++;
  if (!wasFoul) {
    reactMs = now - drawAtMs;
    if (!bestReact || reactMs < bestReact) bestReact = reactMs;
  }
  state = scoreTop >= WIN || scoreBot >= WIN ? MATCH_OVER : ROUND_OVER;
  stateMs = now;
  if (wasFoul) Serial.printf("[screen] Quick draw: %s scores (a foul by the other side), %d-%d\n", winner == 1 ? "top" : "bottom", scoreTop, scoreBot);
  else Serial.printf("[screen] Quick draw: %s wins in %lu ms, %d-%d\n", winner == 1 ? "top" : "bottom", (unsigned long)reactMs, scoreTop, scoreBot);
}

void text(const char *t, int x, int y, int font, uint16_t c, uint8_t datum = TC_DATUM) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(datum);
  frame.drawString(t, x, y);
  frame.setTextDatum(TL_DATUM);
}

void draw(uint32_t now) {
  bool flash = state == DRAW;
  frame.fillSprite(flash ? rgb(60, 50, 20) : C_BG);
  // The two halves: top player above, bottom player below.
  frame.fillRect(0, 0, SCREEN_W, 4, C_TOP);
  frame.fillRect(0, SCREEN_H - 4, SCREEN_W, 4, C_BOT);
  char s[48];
  snprintf(s, sizeof s, "TOP  %d", scoreTop);
  text(s, 8, 8, 4, C_TOP, TL_DATUM);
  snprintf(s, sizeof s, "BOTTOM  %d", scoreBot);
  text(s, 8, SCREEN_H - 32, 4, C_BOT, TL_DATUM);
  snprintf(s, sizeof s, "first to %d", WIN);
  text(s, SCREEN_W - 8, 12, 2, C_DIM, TR_DATUM);
  if (bestReact) {
    snprintf(s, sizeof s, "fastest %lu ms", (unsigned long)bestReact);
    text(s, SCREEN_W - 8, SCREEN_H - 24, 2, C_DIM, TR_DATUM);
  }
  int mid = SCREEN_H / 2 - 14;
  switch (state) {
    case TITLE:
      text("Quick draw", SCREEN_W / 2, mid - 14, 4, C_DRAW);
      text("one player per button: wait for DRAW!", SCREEN_W / 2, mid + 14, 2, C_TEXT);
      if ((now / 500) % 2) text("press a button to start", SCREEN_W / 2, mid + 32, 2, C_DIM);
      break;
    case WAITING:
      text("Ready...", SCREEN_W / 2, mid, 4, C_TEXT);
      break;
    case DRAW:
      frame.setTextSize(2);  // font 4 doubled (font 6 has digits only)
      text("DRAW!", SCREEN_W / 2, mid - 20, 4, C_DRAW);
      frame.setTextSize(1);
      break;
    case ROUND_OVER:
    case MATCH_OVER: {
      uint16_t c = roundWinner == 1 ? C_TOP : C_BOT;
      if (state == MATCH_OVER) snprintf(s, sizeof s, "%s wins the match!", roundWinner == 1 ? "TOP" : "BOTTOM");
      else if (foul) snprintf(s, sizeof s, "Too early! Point to %s", roundWinner == 1 ? "TOP" : "BOTTOM");
      else snprintf(s, sizeof s, "%s: %lu ms", roundWinner == 1 ? "TOP" : "BOTTOM", (unsigned long)reactMs);
      text(s, SCREEN_W / 2, mid, 4, c);
      if (state == MATCH_OVER && (now / 500) % 2 && now - stateMs > 1500) text("press to play again", SCREEN_W / 2, mid + 30, 2, C_DIM);
      break;
    }
  }
  pushFrame();
}

void enter() {
  upWas = lowWas = true;  // a press still held from the menu doesn't count
  if (state != TITLE && state != MATCH_OVER) state = TITLE, scoreTop = scoreBot = 0;
  lastDrawMs = 0;
  Serial.println("[screen] Quick draw");
}

void tick(uint32_t now, const Input &in) {
  bool upDown = in.upperHeld && !upWas, lowDown = in.lowerHeld && !lowWas;  // the moment a button goes down
  upWas = in.upperHeld;
  lowWas = in.lowerHeld;
  switch (state) {
    case TITLE:
      if (in.upperShort || in.lowerShort) {
        scoreTop = scoreBot = 0;
        newRound(now);
      }
      break;
    case WAITING:
      if (upDown && !lowDown) endRound(now, 2, true);  // too early: the other side scores
      else if (lowDown && !upDown) endRound(now, 1, true);
      else if ((int32_t)(now - drawAtMs) >= 0) {
        state = DRAW;
        stateMs = now;
      }
      break;
    case DRAW:
      if (upDown || lowDown) endRound(now, upDown ? 1 : 2, false);  // a tie goes to the top: rare
      break;
    case ROUND_OVER:
      if (now - stateMs >= 1800) newRound(now);
      break;
    case MATCH_OVER:
      if ((in.upperShort || in.lowerShort) && now - stateMs >= 1500) {
        scoreTop = scoreBot = 0;
        newRound(now);
      }
      break;
  }
  if (state == DRAW || state == WAITING || now - lastDrawMs >= 100) {
    if (now - lastDrawMs < 15) return;
    lastDrawMs = now;
    draw(now);
  }
}

}  // namespace

const Page quickDrawPage = {"Quick draw", enter, [] {}, tick, PAGE_GAME};
