// Duel: a match for two players sharing the board, one button each (upper
// button = the TOP player, lower button = the BOTTOM player). Best of 5: the
// first to win 3 rounds takes the match. Each round is one of three quick
// challenges, picked at random (never the same twice in a row):
//   Green light - a lamp glows red, then turns green: first to press wins.
//                 Pressing before green (a yellow flicker is a trick!) loses the round.
//   Mash        - press your button as many times as you can in 3 seconds.
//   Two seconds - after GO, press once when you think 2.00 s have passed; the
//                 clock hides after the first second. Nearest wins.
// A drawn round doesn't count and another is played.
//   title / after a match: press a button to start
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// Matches won by each side in flash (Preferences "games", keys "duel_top", "duel_bot").

#include <Preferences.h>
#include "games.h"
#include "display.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_BG = rgb(16, 14, 22), C_TEXT = rgb(225, 220, 232), C_DIM = rgb(115, 108, 130), C_GOLD = rgb(255, 215, 90);
constexpr uint16_t C_TOP = rgb(250, 150, 60), C_BOT = rgb(120, 140, 255);  // amber and periwinkle
constexpr uint16_t C_TOP_DK = rgb(60, 34, 16), C_BOT_DK = rgb(26, 30, 66);
constexpr uint16_t C_RED = rgb(220, 50, 50), C_YEL = rgb(250, 220, 50), C_GRN = rgb(60, 230, 90);

constexpr int WIN_ROUNDS = 3, BAND = 38;  // player bands at the top and bottom
constexpr uint32_t MASH_MS = 3000, CLOCK_TARGET = 2000, CLOCK_SHOWN = 1000, CLOCK_MAX = 4000;

enum State : uint8_t { TITLE, INTRO, PLAYING, ROUND_OVER, GAME_OVER, PAUSED };
enum Challenge : uint8_t { CH_LIGHT, CH_MASH, CH_CLOCK, CH_COUNT };
const char *const CH_NAME[] = {"Green light", "Mash!", "Two seconds"};
const char *const CH_HOW[] = {"press when the lamp turns GREEN", "press as fast as you can for 3 s", "press once at exactly 2.00 s"};

State state = TITLE;
Challenge ch = CH_LIGHT;
uint32_t stateMs = 0, lastDrawMs = 0;
uint32_t goMs = 0, decoyMs = 0;  // when it starts counting (green / GO); a trick flicker (0 = none)
uint32_t tTop = 0, tBot = 0;     // press times after goMs (+1 so 0 means "not yet")
int mashTop = 0, mashBot = 0;
int winsTop = 0, winsBot = 0, roundNo = 0, roundWinner = 0;  // winner: 0 draw, 1 top, 2 bottom
int matchesTop = 0, matchesBot = 0;
char result[48] = "", infoTop[24] = "", infoBot[24] = "";
uint32_t flashMs = 0;
State pausedFrom = TITLE;  // what was going on when the page was left
bool upWas = true, lowWas = true;

void loadRecords() {
  Preferences p;
  p.begin("games", true);
  matchesTop = p.getUInt("duel_top", 0);
  matchesBot = p.getUInt("duel_bot", 0);
  p.end();
}
void saveRecords() {
  Preferences p;
  p.begin("games", false);
  p.putUInt("duel_top", matchesTop);
  p.putUInt("duel_bot", matchesBot);
  p.end();
}

void setState(State s, uint32_t now) {
  state = s;
  stateMs = now;
  lastDrawMs = 0;
}

void newRound(uint32_t now, bool sameChallenge) {
  if (!sameChallenge) {
    Challenge c;
    do c = (Challenge)random(CH_COUNT);
    while (roundNo > 0 && c == ch);
    ch = c;
  }
  roundNo++;
  tTop = tBot = 0;
  mashTop = mashBot = 0;
  infoTop[0] = infoBot[0] = 0;
  setState(INTRO, now);
  Serial.printf("[screen] Duel: round %d, %s\n", roundNo, CH_NAME[ch]);
}

void newMatch(uint32_t now) {
  winsTop = winsBot = roundNo = 0;
  Serial.println("[screen] Duel: new match");
  newRound(now, false);
}

void startPlaying(uint32_t now) {
  setState(PLAYING, now);
  if (ch == CH_LIGHT) {
    goMs = now + 1500 + random(3500);
    decoyMs = random(100) < 45 ? now + 700 + random(goMs - now - 1200) : 0;  // sometimes a trick
  } else {
    goMs = now + 1500;  // "ready... set..." then GO
    decoyMs = 0;
  }
}

void endRound(uint32_t now, int winner) {
  roundWinner = winner;
  if (winner == 1) winsTop++;
  if (winner == 2) winsBot++;
  flashMs = now;
  bool over = winsTop >= WIN_ROUNDS || winsBot >= WIN_ROUNDS;
  if (over) {
    if (winsTop > winsBot) matchesTop++;
    else matchesBot++;
    saveRecords();
    gardenAddSeeds(min(5, 1 + roundNo / 2));  // longer, closer matches give a few more
    setState(GAME_OVER, now);
    Serial.printf("[screen] Duel: %s wins the match %d-%d (matches %d-%d)\n", winsTop > winsBot ? "top" : "bottom",
                  winsTop, winsBot, matchesTop, matchesBot);
  } else {
    setState(ROUND_OVER, now);
    Serial.printf("[screen] Duel: round %d %s (%s), %d-%d\n", roundNo, winner ? (winner == 1 ? "to top" : "to bottom") : "drawn",
                  result, winsTop, winsBot);
  }
}

void fmtSecs(char *out, size_t n, uint32_t ms) { snprintf(out, n, "%lu.%02lu s", (unsigned long)(ms / 1000), (unsigned long)(ms % 1000 / 10)); }

void playLight(uint32_t now, bool upDown, bool lowDown) {
  bool lit = (int32_t)(now - goMs) >= 0;
  if (!lit) {
    if (upDown || lowDown) {  // too early
      int loser = upDown && lowDown ? 0 : upDown ? 1 : 2;
      if (!loser) snprintf(result, sizeof result, "Both jumped the gun!");
      else snprintf(result, sizeof result, "%s pressed too early!", loser == 1 ? "TOP" : "BOTTOM");
      snprintf(loser == 2 ? infoBot : infoTop, 24, "too early");
      if (!loser) snprintf(infoBot, 24, "too early");
      endRound(now, loser ? 3 - loser : 0);
    }
    return;
  }
  uint32_t t = now - goMs + 1;
  if (upDown && !tTop) tTop = t;
  if (lowDown && !tBot) tBot = t;
  uint32_t first = tTop && tBot ? min(tTop, tBot) : tTop ? tTop : tBot;
  bool settle = (tTop && tBot) || (first && t - first > 1000) || t > 3000;  // give the slower one a moment to show their time
  if (!settle) return;
  if (tTop) snprintf(infoTop, sizeof infoTop, "%lu ms", (unsigned long)(tTop - 1));
  if (tBot) snprintf(infoBot, sizeof infoBot, "%lu ms", (unsigned long)(tBot - 1));
  if (!first) {
    snprintf(result, sizeof result, "Nobody pressed!");
    endRound(now, 0);
    return;
  }
  int w = tTop && (!tBot || tTop < tBot) ? 1 : tBot && (!tTop || tBot < tTop) ? 2 : 0;
  if (w) snprintf(result, sizeof result, "%s was quicker", w == 1 ? "TOP" : "BOTTOM");
  else snprintf(result, sizeof result, "Dead heat!");
  endRound(now, w);
}

void playMash(uint32_t now, bool upDown, bool lowDown) {
  if ((int32_t)(now - goMs) < 0) return;  // presses before GO don't count
  if (now - goMs < MASH_MS) {
    if (upDown) mashTop++;
    if (lowDown) mashBot++;
    return;
  }
  snprintf(infoTop, sizeof infoTop, "%d presses", mashTop);
  snprintf(infoBot, sizeof infoBot, "%d presses", mashBot);
  int w = mashTop > mashBot ? 1 : mashBot > mashTop ? 2 : 0;
  if (w) snprintf(result, sizeof result, "%d to %d!", max(mashTop, mashBot), min(mashTop, mashBot));
  else snprintf(result, sizeof result, "A tie at %d each", mashTop);
  endRound(now, w);
}

void playClock(uint32_t now, bool upDown, bool lowDown) {
  if ((int32_t)(now - goMs) < 0) return;
  uint32_t t = now - goMs + 1;
  if (upDown && !tTop) tTop = t;
  if (lowDown && !tBot) tBot = t;
  if (!(tTop && tBot) && t < CLOCK_MAX) return;
  auto off = [](uint32_t p) -> uint32_t {
    if (!p) return 1000000;  // never pressed
    uint32_t ms = p - 1;
    return ms > CLOCK_TARGET ? ms - CLOCK_TARGET : CLOCK_TARGET - ms;
  };
  if (tTop) fmtSecs(infoTop, sizeof infoTop, tTop - 1);
  else snprintf(infoTop, sizeof infoTop, "no press");
  if (tBot) fmtSecs(infoBot, sizeof infoBot, tBot - 1);
  else snprintf(infoBot, sizeof infoBot, "no press");
  uint32_t a = off(tTop), b = off(tBot);
  int w = a < b ? 1 : b < a ? 2 : 0;
  if (w) snprintf(result, sizeof result, "%s was %lu ms off", w == 1 ? "TOP" : "BOTTOM", (unsigned long)min(a, b));
  else snprintf(result, sizeof result, "%s", a >= 1000000 ? "Nobody pressed!" : "Exactly as close!");
  endRound(now, w);
}

void text(const char *t, int x, int y, int font, uint16_t c, uint8_t datum = TC_DATUM) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(datum);
  frame.drawString(t, x, y);
  frame.setTextDatum(TL_DATUM);
}

// One player's band: name, round pips, and what they did this round.
void band(bool top, uint32_t now) {
  int y = top ? 0 : SCREEN_H - BAND;
  uint16_t c = top ? C_TOP : C_BOT, dk = top ? C_TOP_DK : C_BOT_DK;
  bool won = (state == ROUND_OVER || state == GAME_OVER) && roundWinner == (top ? 1 : 2);
  frame.fillRect(0, y, SCREEN_W, BAND, won && (now - flashMs) / 200 % 2 == 0 ? c : dk);
  uint16_t tc = won && (now - flashMs) / 200 % 2 == 0 ? C_BG : c;
  text(top ? "TOP" : "BOTTOM", 8, y + 6, 4, tc, TL_DATUM);
  int wins = top ? winsTop : winsBot;
  for (int i = 0; i < WIN_ROUNDS; i++) {
    int px = 120 + i * 18, py = y + BAND / 2;
    if (i < wins) frame.fillCircle(px, py, 6, tc);
    else frame.drawCircle(px, py, 6, tc);
  }
  const char *info = top ? infoTop : infoBot;
  char s[24];
  if (state == PLAYING && ch == CH_MASH && (int32_t)(now - goMs) >= 0) {
    int n = top ? mashTop : mashBot;
    int w = min(n, 40) * 120 / 40;
    frame.fillRect(SCREEN_W - 128, y + 10, 120, BAND - 20, C_BG);
    frame.fillRect(SCREEN_W - 128, y + 10, w, BAND - 20, c);
    snprintf(s, sizeof s, "%d", n);
    text(s, SCREEN_W - 136, y + 11, 2, tc, TR_DATUM);
  } else if (state == PLAYING && (ch == CH_CLOCK || ch == CH_LIGHT) && (top ? tTop : tBot)) {
    text(ch == CH_CLOCK ? "stopped" : "pressed!", SCREEN_W - 8, y + 11, 2, tc, TR_DATUM);
  } else if (info[0] && state != PLAYING) {
    text(info, SCREEN_W - 8, y + 11, 2, tc, TR_DATUM);
  }
}

void draw(uint32_t now) {
  int mid = SCREEN_H / 2;
  uint16_t bg = C_BG;
  bool lightOn = state == PLAYING && ch == CH_LIGHT;
  bool green = lightOn && (int32_t)(now - goMs) >= 0;
  bool decoy = lightOn && decoyMs && !green && (int32_t)(now - decoyMs) >= 0 && now - decoyMs < 250;
  if (green) bg = rgb(14, 50, 22);
  frame.fillSprite(bg);
  band(true, now);
  band(false, now);
  char s[48];
  bool blink = (now / 500) % 2;
  switch (state) {
    case TITLE:
      text("Duel", SCREEN_W / 2, mid - 40, 4, C_GOLD);
      text("two players, one button each: best of 5", SCREEN_W / 2, mid - 12, 2, C_TEXT);
      text("upper = TOP player, lower = BOTTOM player", SCREEN_W / 2, mid + 4, 2, C_DIM);
      if (blink) text("press a button to start", SCREEN_W / 2, mid + 22, 2, C_GOLD);
      break;
    case INTRO:
      snprintf(s, sizeof s, "Round %d: %s", roundNo, CH_NAME[ch]);
      text(s, SCREEN_W / 2, mid - 30, 4, C_GOLD);
      text(CH_HOW[ch], SCREEN_W / 2, mid + 4, 2, C_TEXT);
      if (ch == CH_LIGHT) text("before green, you lose the round", SCREEN_W / 2, mid + 22, 2, C_DIM);
      if (ch == CH_CLOCK) text("the clock hides after 1 second", SCREEN_W / 2, mid + 22, 2, C_DIM);
      break;
    case PLAYING:
      if (ch == CH_LIGHT) {
        uint16_t lamp = green ? C_GRN : decoy ? C_YEL : C_RED;
        frame.fillCircle(SCREEN_W / 2, mid, 34, rgb(40, 38, 46));
        frame.fillCircle(SCREEN_W / 2, mid, 28, lamp);
        frame.fillCircle(SCREEN_W / 2 - 9, mid - 9, 6, rgb(255, 255, 255));
        text(green ? "GO!" : "wait...", 60, mid - 12, 4, green ? C_GRN : C_DIM);
        text(green ? "GO!" : "wait...", SCREEN_W - 60, mid - 12, 4, green ? C_GRN : C_DIM);
      } else {
        int32_t since = (int32_t)(now - goMs);
        if (since < 0) {
          text(since < -750 ? "Ready..." : "Set...", SCREEN_W / 2, mid - 12, 4, C_TEXT);
        } else if (ch == CH_MASH) {
          uint32_t left = since < (int32_t)MASH_MS ? MASH_MS - since : 0;
          snprintf(s, sizeof s, "%lu.%lu", (unsigned long)(left / 1000), (unsigned long)(left % 1000 / 100));
          frame.setTextSize(2);
          text(s, SCREEN_W / 2, mid - 26, 4, C_GOLD);
          frame.setTextSize(1);
          frame.fillRect(20, mid + 30, (SCREEN_W - 40) * left / MASH_MS, 4, C_GOLD);
        } else {  // the hiding clock
          uint32_t t = since;
          if (t < CLOCK_SHOWN) fmtSecs(s, sizeof s, t);
          else snprintf(s, sizeof s, "?.?? s");
          frame.setTextSize(2);
          text(s, SCREEN_W / 2, mid - 26, 4, t < CLOCK_SHOWN ? C_TEXT : C_DIM);
          frame.setTextSize(1);
          if (since < 300) text("GO!", SCREEN_W / 2, mid + 26, 2, C_GRN);
        }
      }
      break;
    case ROUND_OVER:
      text(roundWinner ? (roundWinner == 1 ? "TOP takes it" : "BOTTOM takes it") : "Draw: replay", SCREEN_W / 2, mid - 30, 4,
           roundWinner == 1 ? C_TOP : roundWinner == 2 ? C_BOT : C_TEXT);
      text(result, SCREEN_W / 2, mid + 2, 2, C_TEXT);
      snprintf(s, sizeof s, "%d - %d", winsTop, winsBot);
      text(s, SCREEN_W / 2, mid + 20, 2, C_DIM);
      break;
    case GAME_OVER:
      snprintf(s, sizeof s, "%s wins %d-%d!", winsTop > winsBot ? "TOP" : "BOTTOM", max(winsTop, winsBot), min(winsTop, winsBot));
      text(s, SCREEN_W / 2, mid - 34, 4, winsTop > winsBot ? C_TOP : C_BOT);
      text(result, SCREEN_W / 2, mid - 6, 2, C_TEXT);
      snprintf(s, sizeof s, "matches won: top %d, bottom %d", matchesTop, matchesBot);
      text(s, SCREEN_W / 2, mid + 10, 2, C_DIM);
      if (blink && now - stateMs > 1500) text("press a button for a rematch", SCREEN_W / 2, mid + 26, 2, C_GOLD);
      break;
    case PAUSED:
      text("Paused", SCREEN_W / 2, mid - 34, 4, C_TEXT);
      text("bottom button: new match", SCREEN_W / 2, mid - 4, 2, C_DIM);
      if (blink) text("top button: carry on", SCREEN_W / 2, mid + 14, 2, C_GOLD);
      break;
  }
  pushFrame();
}

void enter() {
  loadRecords();
  upWas = lowWas = true;  // a press still held from the menu doesn't count
  if (state == INTRO || state == PLAYING || state == ROUND_OVER) pausedFrom = state, state = PAUSED;
  lastDrawMs = 0;
  Serial.printf("[screen] Duel (matches won: top %d, bottom %d)\n", matchesTop, matchesBot);
}

void leave() {
  if (state == INTRO || state == PLAYING || state == ROUND_OVER) pausedFrom = state, state = PAUSED;
}

void tick(uint32_t now, const Input &in) {
  bool upDown = in.upperHeld && !upWas, lowDown = in.lowerHeld && !lowWas;  // the moment a button goes down
  upWas = in.upperHeld;
  lowWas = in.lowerHeld;
  switch (state) {
    case TITLE:
      if (in.upperShort || in.lowerShort) newMatch(now);
      break;
    case INTRO:
      if (now - stateMs >= 2200) startPlaying(now);
      break;
    case PLAYING:
      if (ch == CH_LIGHT) playLight(now, upDown, lowDown);
      else if (ch == CH_MASH) playMash(now, upDown, lowDown);
      else playClock(now, upDown, lowDown);
      break;
    case ROUND_OVER:
      if (now - stateMs >= 2500) newRound(now, roundWinner == 0);  // a draw is replayed with the same challenge
      break;
    case GAME_OVER:
      if ((in.upperShort || in.lowerShort) && now - stateMs >= 1500) newMatch(now);
      break;
    case PAUSED:
      if (in.upperShort) {
        bool scored = pausedFrom == ROUND_OVER && roundWinner;
        if (!scored) roundNo--;  // the interrupted round starts over; a finished one moves on
        newRound(now, !scored);
      } else if (in.lowerShort) newMatch(now);
      break;
  }
  if (now - lastDrawMs < (state == PLAYING ? 33u : 100u)) return;
  lastDrawMs = now;
  draw(now);
}

}  // namespace

const Page duelPage = {"Duel", enter, leave, tick, PAGE_GAME};
