// Build race: bet on one of your Claude Code sessions on the PC (needs the
// PC companion). Pick a session that is working, pick a time limit, then bet
// whether it finishes its turn within it. A countdown runs while the session's
// folder and current step are shown. "Finished" means the turn ended (done,
// idle or closed); a session stuck waiting for your answer is not finished.
// The race runs in real time: leaving the page doesn't pause it, and when you
// come back the result is worked out from when the session really finished.
// If the companion goes quiet for 15 s during a race, the bet is called off.
//   step 1 - lower button: change the time limit (1, 2, 5, 10 min)
//            hold lower: next working session    upper button: on to the bet
//   step 2 - upper button: "it finishes in time"  lower button: "it won't"
//            hold lower: back to step 1
//   after a result: press a button for another bet
//   hold both buttons for 1 s: back to the Claude page (it opens from there:
//     hold the lower button on Claude's workshop; PAGE_EXIT_BACK)
// A won bet gives Sprig a small treat and some garden seeds (more on a streak).
// Saved in flash (Preferences "games"): "brace_wins" bets won, "brace_bets"
// bets made, "brace_streak" current winning streak, "brace_best" best streak.

#include <Preferences.h>
#include "games.h"
#include "display.h"
#include "hostlink.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_BG = rgb(14, 16, 26), C_BAR = rgb(28, 30, 52), C_TEXT = rgb(220, 222, 235), C_DIM = rgb(115, 118, 140);
constexpr uint16_t C_GOLD = rgb(255, 205, 70), C_YES = rgb(110, 220, 130), C_NO = rgb(255, 120, 100), C_WAIT = rgb(255, 170, 60);
constexpr uint16_t C_TRACK = rgb(40, 44, 70);

constexpr uint8_t LIMITS[] = {1, 2, 5, 10};  // minutes
constexpr uint32_t LINK_GRACE_MS = 15000;

enum State : uint8_t { TITLE, PICK, BET, RACING, GAME_OVER };
enum Outcome : uint8_t { OUT_NONE, OUT_WIN, OUT_LOSE, OUT_VOID };
State state = TITLE;
uint32_t stateMs = 0, lastDrawMs = 0;
uint8_t limitIdx = 1;
// The session being raced (copied: the live list reshuffles).
char sid[7] = "", dir[25] = "";
uint32_t raceStartMs = 0, deadlineMs = 0, turnStartMs = 0, lostSinceMs = 0, finishedAfterMs = 0;
bool betInTime = true, finished = false;
Outcome outcome = OUT_NONE;
int wins = 0, bets = 0, streak = 0, bestStreak = 0, seedsWon = 0;

void loadRecords() {
  Preferences p;
  p.begin("games", true);
  wins = p.getUInt("brace_wins", 0);
  bets = p.getUInt("brace_bets", 0);
  streak = p.getUInt("brace_streak", 0);
  bestStreak = p.getUInt("brace_best", 0);
  p.end();
}
void saveRecords() {
  Preferences p;
  p.begin("games", false);
  p.putUInt("brace_wins", wins);
  p.putUInt("brace_bets", bets);
  p.putUInt("brace_streak", streak);
  p.putUInt("brace_best", bestStreak);
  p.end();
}

// The working sessions, in the companion's display order. Returns how many.
int busyList(uint32_t now, const ClaudeSession **out) {
  const ClaudeSession *all[CLAUDE_SESSIONS];
  int n = claudeSessionList(now, all), k = 0;
  for (int i = 0; i < n; i++)
    if (all[i]->state == CLAUDE_BUSY) out[k++] = all[i];
  return k;
}

const ClaudeSession *findSession(const char *id) {
  if (!id[0]) return nullptr;
  for (const auto &s : claudeView().sessions)
    if (!strcmp(s.sid, id)) return &s;
  return nullptr;
}

void choose(const ClaudeSession *s) {
  if (!s) {
    sid[0] = dir[0] = 0;
    return;
  }
  strlcpy(sid, s->sid, sizeof sid);
  printableCopy(dir, sizeof dir, s->dir[0] ? s->dir : "(no folder)");
}

// Keeps the chosen session if it's still working, otherwise takes the first working one.
const ClaudeSession *currentPick(uint32_t now) {
  const ClaudeSession *busy[CLAUDE_SESSIONS];
  int n = busyList(now, busy);
  for (int i = 0; i < n; i++)
    if (!strcmp(busy[i]->sid, sid)) return busy[i];
  choose(n ? busy[0] : nullptr);
  return n ? busy[0] : nullptr;
}

void nextSession(uint32_t now) {
  const ClaudeSession *busy[CLAUDE_SESSIONS];
  int n = busyList(now, busy);
  if (n < 2) return;
  int at = 0;
  for (int i = 0; i < n; i++)
    if (!strcmp(busy[i]->sid, sid)) at = i;
  choose(busy[(at + 1) % n]);
}

void setState(State s, uint32_t now) {
  state = s;
  stateMs = now;
  lastDrawMs = 0;
}

void startRace(uint32_t now, bool inTime) {
  const ClaudeSession *s = currentPick(now);
  if (!s) {
    setState(PICK, now);
    return;
  }
  betInTime = inTime;
  raceStartMs = now;
  deadlineMs = now + LIMITS[limitIdx] * 60000UL;
  turnStartMs = s->turnStartMs;
  lostSinceMs = 0;
  finished = false;
  outcome = OUT_NONE;
  setState(RACING, now);
  Serial.printf("[screen] Build race: bet that %s %s within %d min\n", dir, inTime ? "finishes" : "does not finish", LIMITS[limitIdx]);
}

void resolve(uint32_t now, Outcome o) {
  outcome = o;
  seedsWon = 0;
  if (o == OUT_WIN) {
    bets++, wins++, streak++;
    if (streak > bestStreak) bestStreak = streak;
    seedsWon = min(5, streak);
    petTreat(4, 6 + min(streak, 5));
    gardenAddSeeds(seedsWon);
  } else if (o == OUT_LOSE) {
    bets++;
    streak = 0;
  }
  if (o != OUT_VOID) saveRecords();
  setState(GAME_OVER, now);
  static const char *const names[] = {"", "won", "lost", "called off"};
  Serial.printf("[screen] Build race: bet %s (%s %s), %d of %d won, streak %d\n", names[o], dir,
                finished ? "finished" : "still working", wins, bets, streak);
}

// Has the raced turn ended, and when (board millis)?
bool turnEnded(const ClaudeSession *s, uint32_t now, uint32_t &at) {
  if (!s) {  // the session is gone from the list: it closed
    at = now;
    return true;
  }
  if (s->turnStartMs != turnStartMs) {  // a new turn began, so the raced one ended before it
    at = s->turnStartMs;
    return true;
  }
  if (s->state == CLAUDE_DONE || s->state == CLAUDE_IDLE || s->state == CLAUDE_ENDED) {
    at = s->stateSinceMs;
    return true;
  }
  return false;
}

void race(uint32_t now) {
  if (!hostLinkAlive(now)) {  // no news: don't judge on stale data
    if (!lostSinceMs) lostSinceMs = now;
    if (now - lostSinceMs >= LINK_GRACE_MS) resolve(now, OUT_VOID);
    return;
  }
  lostSinceMs = 0;
  uint32_t at = 0;
  if (turnEnded(findSession(sid), now, at)) {
    if (claudeAfter(raceStartMs, at)) at = raceStartMs;  // ended just as we bet
    finished = !claudeAfter(at, deadlineMs);
    finishedAfterMs = at - raceStartMs;
    if (finished) resolve(now, betInTime ? OUT_WIN : OUT_LOSE);
    else resolve(now, betInTime ? OUT_LOSE : OUT_WIN);
  } else if ((int32_t)(now - deadlineMs) >= 0) {
    finished = false;
    resolve(now, betInTime ? OUT_LOSE : OUT_WIN);
  }
}

void text(const char *t, int x, int y, int font, uint16_t c, uint8_t datum = TC_DATUM) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(datum);
  frame.drawString(t, x, y);
  frame.setTextDatum(TL_DATUM);
}

void clipped(const char *t, int x, int y, int font, uint16_t c, int maxW) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(TL_DATUM);
  drawClipped(t, x, y, maxW);
}

void header() {
  frame.fillRect(0, 0, SCREEN_W, 20, C_BAR);
  char s[40];
  snprintf(s, sizeof s, "Build race   %d/%d won", wins, bets);
  text(s, 4, 2, 2, C_TEXT, TL_DATUM);
  snprintf(s, sizeof s, "streak %d  best %d", streak, bestStreak);
  text(s, SCREEN_W - 4, 2, 2, C_GOLD, TR_DATUM);
}

// Folder name, then what it's doing now.
void sessionLines(const ClaudeSession *s, int y, uint32_t now) {
  clipped(dir, 10, y, 4, C_TEXT, SCREEN_W - 20);
  char s2[64];
  if (!s) snprintf(s2, sizeof s2, "(gone from the list)");
  else if (s->state == CLAUDE_WAITING) snprintf(s2, sizeof s2, "waiting for your answer");
  else if (s->nowTool[0]) snprintf(s2, sizeof s2, "%s %s", s->nowTool, s->nowWhat);
  else snprintf(s2, sizeof s2, "thinking...");
  char p[64];
  printableCopy(p, sizeof p, s2);
  clipped(p, 10, y + 28, 2, s && s->state == CLAUDE_WAITING ? C_WAIT : C_DIM, SCREEN_W - 20);
}

// Shown instead of the session when there's nothing to bet on.
bool drawNothing(uint32_t now) {
  bool link = hostLinkAlive(now);
  const ClaudeSession *s = link ? currentPick(now) : nullptr;
  if (s) return false;
  text(link ? "No session is working" : "PC companion not connected", SCREEN_W / 2, 50, 4, C_WAIT);
  text(link ? "start something in Claude Code on the PC;" : "plug the board into the PC and start", SCREEN_W / 2, 88, 2, C_DIM);
  text(link ? "the race opens as soon as one is busy" : "the HomeWatch companion there", SCREEN_W / 2, 106, 2, C_DIM);
  if ((now / 1000) % 2) text("waiting...", SCREEN_W / 2, 134, 2, C_TEXT);
  return true;
}

void drawLimits(int y) {
  int w = 60, gap = 12, x = (SCREEN_W - (4 * w + 3 * gap)) / 2;
  for (int i = 0; i < 4; i++) {
    bool on = i == limitIdx;
    frame.fillRoundRect(x, y, w, 26, 6, on ? C_GOLD : C_TRACK);
    char s[8];
    snprintf(s, sizeof s, "%d min", LIMITS[i]);
    text(s, x + w / 2, y + 5, 2, on ? C_BG : C_TEXT);
    x += w + gap;
  }
}

void draw(uint32_t now) {
  frame.fillSprite(C_BG);
  header();
  char s[64];
  bool blink = (now / 500) % 2;
  switch (state) {
    case TITLE:
      text("Build race", SCREEN_W / 2, 30, 4, C_GOLD);
      text("Bet on a Claude session on the PC:", SCREEN_W / 2, 62, 2, C_TEXT);
      text("will it finish its work before the time runs out?", SCREEN_W / 2, 80, 2, C_TEXT);
      text("lower: change time   upper: OK, then", SCREEN_W / 2, 104, 2, C_DIM);
      text("upper: it finishes   lower: it won't", SCREEN_W / 2, 122, 2, C_DIM);
      if (blink) text("press a button to start", SCREEN_W / 2, 146, 2, C_GOLD);
      break;
    case PICK:
    case BET: {
      if (drawNothing(now)) break;
      const ClaudeSession *cur = currentPick(now);
      const ClaudeSession *busy[CLAUDE_SESSIONS];
      int n = busyList(now, busy);
      snprintf(s, sizeof s, "working for %lus%s", (unsigned long)((now - cur->turnStartMs) / 1000), n > 1 ? "   (hold lower: next)" : "");
      if (state == BET) snprintf(s, sizeof s, "working for %lus", (unsigned long)((now - cur->turnStartMs) / 1000));
      text(s, 10, 26, 2, C_DIM, TL_DATUM);
      sessionLines(cur, 44, now);
      if (state == PICK) {
        text("How long will you give it?", SCREEN_W / 2, 94, 2, C_TEXT);
        drawLimits(114);
        drawHints("bet", "time");
      } else {
        snprintf(s, sizeof s, "Done within %d min?", LIMITS[limitIdx]);
        text(s, SCREEN_W / 2, 92, 4, C_GOLD);
        frame.fillRoundRect(16, 126, 136, 24, 6, C_YES);
        text("upper: in time", 84, 130, 2, C_BG);
        frame.fillRoundRect(168, 126, 136, 24, 6, C_NO);
        text("lower: it won't", 236, 130, 2, C_BG);
        text("hold lower: back", SCREEN_W / 2, 153, 2, C_DIM);
      }
      break;
    }
    case RACING: {
      const ClaudeSession *cur = findSession(sid);
      sessionLines(cur, 26, now);
      int32_t left = (int32_t)(deadlineMs - now);
      if (left < 0) left = 0;
      uint32_t secs = (left + 999) / 1000;
      snprintf(s, sizeof s, "%lu:%02lu", (unsigned long)(secs / 60), (unsigned long)(secs % 60));
      frame.setTextSize(2);
      text(s, SCREEN_W / 2, 74, 4, left < 10000 && blink ? C_NO : C_TEXT);
      frame.setTextSize(1);
      // The track: the clock's marker runs left to right; the session's dot bobs along beside it.
      uint32_t total = deadlineMs - raceStartMs;
      int tx = 14, tw = SCREEN_W - 28, ty = 134;
      frame.fillRoundRect(tx, ty, tw, 8, 4, C_TRACK);
      int px = tx + (int)((uint64_t)tw * (total - left) / total);
      frame.fillRoundRect(tx, ty, px - tx, 8, 4, betInTime ? C_YES : C_NO);
      frame.fillTriangle(px - 5, ty - 8, px + 5, ty - 8, px, ty - 1, C_GOLD);
      frame.fillCircle(px, ty + 4, 3 + (now / 150) % 3, C_TEXT);
      snprintf(s, sizeof s, "your bet: %s", betInTime ? "it finishes in time" : "it won't make it");
      text(s, SCREEN_W / 2, 150, 2, betInTime ? C_YES : C_NO);
      if (lostSinceMs) text("companion went quiet...", SCREEN_W / 2, 116, 2, C_WAIT);
      break;
    }
    case GAME_OVER: {
      frame.fillRoundRect(30, 28, SCREEN_W - 60, 130, 8, C_BAR);
      const char *big = outcome == OUT_WIN ? "You win!" : outcome == OUT_LOSE ? "Not this time" : "Bet called off";
      text(big, SCREEN_W / 2, 36, 4, outcome == OUT_WIN ? C_YES : outcome == OUT_LOSE ? C_NO : C_WAIT);
      if (outcome == OUT_VOID) snprintf(s, sizeof s, "lost touch with the PC companion");
      else if (finished) {
        char d[16];
        fmtDuration(d, sizeof d, finishedAfterMs / 1000);
        snprintf(s, sizeof s, "it finished after %s", d);
      } else snprintf(s, sizeof s, "still working after %d min", LIMITS[limitIdx]);
      text(s, SCREEN_W / 2, 70, 2, C_TEXT);
      clipped(dir, 44, 90, 2, C_DIM, SCREEN_W - 88);
      if (outcome == OUT_WIN) {
        snprintf(s, sizeof s, "Sprig gets a treat, +%d seed%s", seedsWon, seedsWon == 1 ? "" : "s");
        text(s, SCREEN_W / 2, 110, 2, C_GOLD);
      } else if (outcome == OUT_LOSE) text("streak reset", SCREEN_W / 2, 110, 2, C_DIM);
      if (blink && now - stateMs > 1000) text("press a button for another bet", SCREEN_W / 2, 134, 2, C_GOLD);
      break;
    }
  }
  pushFrame();
}

void enter() {
  loadRecords();
  lastDrawMs = 0;
  Serial.printf("[screen] Build race (%d of %d won, streak %d)\n", wins, bets, streak);
}

void leave() {}  // a race keeps running in real time

void tick(uint32_t now, const Input &in) {
  switch (state) {
    case TITLE:
      if (in.upperShort || in.lowerShort) setState(PICK, now), Serial.println("[screen] Build race: pick a session");
      break;
    case PICK:
      if (!hostLinkAlive(now) || !currentPick(now)) break;
      if (in.lowerShort) limitIdx = (limitIdx + 1) % 4, lastDrawMs = 0;
      else if (in.lowerLong) nextSession(now), lastDrawMs = 0;
      else if (in.upperShort) setState(BET, now);
      break;
    case BET:
      if (!hostLinkAlive(now) || !currentPick(now)) {
        setState(PICK, now);
        break;
      }
      if (in.upperShort) startRace(now, true);
      else if (in.lowerShort) startRace(now, false);
      else if (in.lowerLong) setState(PICK, now);
      break;
    case RACING:
      race(now);
      break;
    case GAME_OVER:
      if ((in.upperShort || in.lowerShort) && now - stateMs >= 1000) setState(PICK, now);
      break;
  }
  uint32_t every = state == RACING ? 100 : state == TITLE || state == GAME_OVER ? 250 : 1000;
  if (lastDrawMs && now - lastDrawMs < every) return;
  lastDrawMs = now ? now : 1;
  draw(now);
}

}  // namespace

const Page buildRacePage = {"Build race", enter, leave, tick, PAGE_GAME | PAGE_EXIT_BACK};
