// Claude session detail: what one Claude Code session on the computer the
// board is plugged into is doing, from the hooks the companion installer adds.
// Shows only tool names and short labels (a file name, a command's
// description), never prompts, file contents or full commands.
//
// Opened from the Claude overview (page_sessions.cpp), or by a permission
// request, which opens the session that asked.
//   upper button tap: back to the overview      hold: home menu
//   lower button tap: next session (in the overview's order)
//               hold: bring this session's window to the front on the PC
//                     (Windows Terminal, VS Code, the Claude app...; only
//                     sessions on the PC the board is plugged into)
// A bar at the bottom says when another session is waiting for you. When the
// session drops off the list, the page goes back to the overview by itself.

#include "pages.h"
#include "display.h"
#include "hostlink.h"

namespace {

uint32_t lastDrawMs = 0, lastChanges = 0;
char pinned[7] = "";     // the session to show; "" = pick one (waiting, else latest)
char shownSid[7] = "";   // the session drawn last
char lastShown[64] = ""; // what the serial log last said we show
uint32_t focusAskedMs = 0;  // when you last asked for the window to come forward (0 = not lately)

inline uint16_t rgb565(int r, int g, int b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }

void ago(char *out, size_t n, uint32_t now, uint32_t at) {
  if (!at || claudeAfter(at, now)) snprintf(out, n, "now");
  else fmtDuration(out, n, (now - at) / 1000);  // also right for times from before the board booted
}

// The listed sessions in the overview's order.
struct Listing {
  const ClaudeSession *s[CLAUDE_SESSIONS];
  int n = 0;
};

Listing listSessions(uint32_t now) {
  Listing l;
  l.n = claudeSessionList(now, l.s);
  return l;
}

int indexOf(const Listing &l, const char *sid) {
  for (int i = 0; i < l.n; i++)
    if (!strcmp(l.s[i]->sid, sid)) return i;
  return -1;
}

// No session given: the one that most recently started waiting for you, else
// the most recently active one. With nothing listed, the last session seen.
const ClaudeSession *autoPick(const Listing &l) {
  const ClaudeSession *best = nullptr;
  for (int i = 0; i < l.n; i++)
    if (l.s[i]->state == CLAUDE_WAITING && (!best || claudeAfter(l.s[i]->stateSinceMs, best->stateSinceMs)))
      best = l.s[i];
  if (best) return best;
  for (int i = 0; i < l.n; i++)
    if (!best || claudeAfter(l.s[i]->lastEventMs, best->lastEventMs)) best = l.s[i];
  if (best) return best;
  for (const auto &s : claudeView().sessions)
    if (s.state != CLAUDE_NONE && (!best || claudeAfter(s.lastEventMs, best->lastEventMs))) best = &s;
  return best;
}

const ClaudeSession *shownSession(const Listing &l) {
  int i = pinned[0] ? indexOf(l, pinned) : -1;
  return i >= 0 ? l.s[i] : autoPick(l);
}

const char *stateWord(ClaudeState st) {
  switch (st) {
    case CLAUDE_BUSY: return "Working";
    case CLAUDE_WAITING: return "Waiting for you";
    case CLAUDE_DONE: return "Done";
    case CLAUDE_ENDED: return "Session ended";
    default: return "Idle";
  }
}

// standalone: drawn as the main Claude page itself (only one session is
// listed, so the overview shows it in full): no "back" / "next" hints.
void draw(uint32_t now, bool standalone = false) {
  const HostStats &h = hostStats();
  bool live = hostLinkAlive(now);
  Listing l = listSessions(now);
  const ClaudeSession *c = standalone && l.n ? l.s[0] : shownSession(l);
  int at = c ? indexOf(l, c->sid) : -1;
  if (!standalone) strlcpy(shownSid, c ? c->sid : "", sizeof shownSid);

  // Other listed sessions waiting for you.
  int othersWaiting = 0;
  const ClaudeSession *firstWaiting = nullptr;
  for (int i = 0; i < l.n; i++)
    if (l.s[i] != c && l.s[i]->state == CLAUDE_WAITING) {
      if (!othersWaiting++) firstWaiting = l.s[i];
    }

  // The session's title (as in the Claude app's sidebar) heads the page.
  const char *name = c ? claudeTitle(c->sid) : "";
  char shown[64];
  snprintf(shown, sizeof shown, "%s %d/%d %s +%d %.12s", c ? c->sid : "-", at + 1, l.n, c ? stateWord(c->state) : "-",
           othersWaiting, name);
  if (strcmp(shown, lastShown)) {
    strlcpy(lastShown, shown, sizeof lastShown);
    Serial.printf("[screen] Claude: showing \"%s\" (%s in %s%s%s), %s (%d of %d); %d other%s waiting\n", name,
                  c ? c->sid : "-", c && c->dir[0] ? c->dir : "?", c && c->pc[0] ? " on " : "", c ? c->pc : "",
                  c ? stateWord(c->state) : "nothing", at + 1, l.n, othersWaiting, othersWaiting == 1 ? "" : "s");
  }

  frame.fillSprite(TFT_BLACK);
  char title[56], right[24] = "";
  if (name[0]) snprintf(title, sizeof title, "%s", name);
  else snprintf(title, sizeof title, "Claude  %s", h.host);
  if (at >= 0 && l.n > 1) snprintf(right, sizeof right, "%d/%d", at + 1, l.n);
  drawHeader(title, right, rgb565(217, 119, 87));

  if (!c) {
    frame.setTextFont(2);
    frame.setTextColor(TFT_LIGHTGREY);
    frame.drawString(live ? "No Claude Code activity yet." : "No data from the computer.", 8, 46);
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString("Needs the HomeWatch companion and its hooks", 8, 70);
    frame.drawString("(companion\\install-companion.ps1, once per PC).", 8, 86);
    drawHints("back", nullptr);
    pushFrame();
    return;
  }

  // The big status line.
  uint16_t bg, fg = TFT_BLACK;
  switch (c->state) {
    case CLAUDE_BUSY: bg = TFT_GREENYELLOW; break;
    case CLAUDE_WAITING: bg = (now / 500) % 2 ? TFT_ORANGE : rgb565(150, 70, 0); break;
    case CLAUDE_DONE: bg = TFT_SKYBLUE; break;
    default: bg = TFT_DARKGREY; break;
  }
  frame.fillRoundRect(4, 21, SCREEN_W - 8, 30, 6, bg);
  frame.setTextFont(4);
  frame.setTextColor(fg);
  frame.setTextDatum(ML_DATUM);
  char big[40];
  if (c->state == CLAUDE_BUSY) snprintf(big, sizeof big, "%s%s", stateWord(c->state), &"..."[3 - (now / 400) % 4]);
  else snprintf(big, sizeof big, "%s", stateWord(c->state));
  frame.drawString(big, 12, 37);
  frame.setTextFont(2);
  frame.setTextDatum(MR_DATUM);
  char since[16];
  ago(since, sizeof since, now, c->stateSinceMs);
  frame.drawString(since, SCREEN_W - 12, 37);
  frame.setTextDatum(TL_DATUM);

  // What it's on right now, and how this turn is going.
  char line[96];
  if (c->nowTool[0] && (c->state == CLAUDE_BUSY || c->state == CLAUDE_WAITING)) {
    frame.setTextColor(rgb565(217, 119, 87));
    frame.drawString(c->nowTool, 6, 56);
    int w = frame.textWidth(c->nowTool) + 12;
    frame.setTextColor(TFT_WHITE);
    drawClipped(c->nowWhat, 6 + w, 56, SCREEN_W - 12 - w);
  }
  // Two untitled sessions in the same folder: tell them apart by their id.
  bool sameDir = false;
  for (int i = 0; i < l.n && !name[0]; i++)
    if (l.s[i] != c && !strcmp(l.s[i]->dir, c->dir)) sameDir = true;
  char where[56];
  snprintf(where, sizeof where, sameDir ? "%s #%s" : "%s", c->dir[0] ? c->dir : "?", c->sid);
  if (c->pc[0]) {  // on another PC
    strlcat(where, " on ", sizeof where);
    strlcat(where, c->pc, sizeof where);
  }
  char turn[16];
  ago(turn, sizeof turn, now, c->turnStartMs);
  snprintf(line, sizeof line, "in %s   this turn: %s, %d step%s", where, c->turnStartMs ? turn : "-", c->toolsThisTurn,
           c->toolsThisTurn == 1 ? "" : "s");
  uint64_t tin, tout;
  if (!c->pc[0] && claudeUsage(c->sid, tin, tout)) {  // tokens this session used today (from the companion)
    char tok[12], more[24];
    fmtTokens(tok, sizeof tok, tin + tout);
    snprintf(more, sizeof more, ", today %s tokens", tok);
    strlcat(line, more, sizeof line);
  }
  frame.setTextColor(TFT_DARKGREY);
  drawClipped(line, 6, 73, SCREEN_W - 12);

  // Recent steps of this session, newest first; the bottom line is for the
  // button hints, or a warning.
  frame.drawFastHLine(4, 90, SCREEN_W - 8, 0x2945);
  for (int i = 0; i < c->recentCount && i < 3; i++) {
    const ClaudeEvent &e = c->recent[i];
    int y = 93 + i * 16;
    char a[12];
    ago(a, sizeof a, now, e.atMs);
    frame.setTextColor(TFT_DARKGREY);
    frame.setTextDatum(TR_DATUM);
    frame.drawString(a, 52, y);
    frame.setTextDatum(TL_DATUM);
    const char *label = !strcmp(e.ev, "tool") ? e.tool
                        : !strcmp(e.ev, "wait") ? "waiting"
                        : !strcmp(e.ev, "busy") ? "new turn"
                        : !strcmp(e.ev, "done") ? "done"
                        : !strcmp(e.ev, "idle") ? "idle"
                        : !strcmp(e.ev, "start") ? "started"
                        : !strcmp(e.ev, "end") ? "ended" : e.ev;
    frame.setTextColor(!strcmp(e.ev, "wait") ? TFT_ORANGE : rgb565(217, 119, 87));
    frame.drawString(label, 60, y);
    frame.setTextColor(TFT_LIGHTGREY);
    drawClipped(e.what, 132, y, SCREEN_W - 136);
  }
  const ActiveFindings &fo = activeFindings("focus");
  if (focusAskedMs && now - focusAskedMs < 4000) {
    // The answer to "bring it to the front" (hold the lower button).
    bool bad = !strcmp(fo.state, "error");
    frame.fillRect(0, SCREEN_H - 18, SCREEN_W, 18, bad ? rgb565(150, 70, 0) : rgb565(40, 90, 40));
    frame.setTextColor(TFT_WHITE);
    snprintf(line, sizeof line, "%s", !strcmp(fo.state, "asked") ? "Bringing its window to the front..." : fo.text);
    drawClipped(line, 4, SCREEN_H - 17, SCREEN_W - 8);
  } else if (!live) {
    frame.setTextColor(TFT_ORANGE);
    frame.drawString("no data from the computer: is the companion running?", 4, SCREEN_H - 16);
  } else if (othersWaiting) {
    // Another session needs you: say which (the lower button gets there).
    frame.fillRect(0, SCREEN_H - 18, SCREEN_W, 18, (now / 500) % 2 ? TFT_ORANGE : rgb565(150, 70, 0));
    frame.setTextColor(TFT_BLACK);
    const char *who = claudeTitle(firstWaiting->sid);
    if (!who[0]) who = firstWaiting->dir;
    if (othersWaiting > 1) snprintf(line, sizeof line, "Also waiting: %s +%d", who, othersWaiting - 1);
    else snprintf(line, sizeof line, "Also waiting: %s", who);
    drawClipped(line, 4, SCREEN_H - 17, SCREEN_W - 8);
  } else if (!standalone) {
    bool here = !c->pc[0];  // only this PC's sessions can be brought forward
    drawHints("back", l.n > 1 ? (here ? "next, hold: show on PC" : "next") : (here ? "hold: show on PC" : nullptr));
  }
  pushFrame();
}

// Lower tap: the next session in the overview's order, round and round.
void cycle(uint32_t now) {
  Listing l = listSessions(now);
  if (l.n <= 1) {
    Serial.println("[ui] Claude: only one session, nothing to switch to");
    return;
  }
  int i = indexOf(l, shownSid);  // -1 if not listed: start at the top
  strlcpy(pinned, l.s[(i + 1) % l.n]->sid, sizeof pinned);
  Serial.printf("[ui] Claude: session %s\n", pinned);
}

void back() {
  Serial.println("[ui] Claude: back to the overview");
  sessionsPageHighlight(shownSid);
  openPage(&sessionsPage);
}

void enter() {
  lastDrawMs = 0;
  lastShown[0] = 0;
  Serial.println("[screen] Claude session");
}

void tick(uint32_t now, const Input &in) {
  if (in.upperShort) {
    back();
    return;
  }
  if (pinned[0] && indexOf(listSessions(now), pinned) < 0) {  // ended a minute ago, or quiet for 10
    Serial.printf("[ui] Claude: session %s is no longer active\n", pinned);
    pinned[0] = 0;
    back();
    return;
  }
  const ClaudeView &v = claudeView();
  bool redraw = v.changes != lastChanges || now - lastDrawMs >= 250;
  if (in.lowerShort) {
    cycle(now);
    redraw = true;
  }
  if (in.lowerLong && shownSid[0]) {
    // Bring this session's window to the front on the PC (the companion finds it).
    const ClaudeSession *c = nullptr;
    for (const auto &s : v.sessions)
      if (!strcmp(s.sid, shownSid)) c = &s;
    if (c && !c->pc[0]) {
      requestFocus(shownSid);
      focusAskedMs = now ? now : 1;
      Serial.printf("[ui] Claude: bring session %s to the front on the PC\n", shownSid);
    } else if (c) {
      Serial.printf("[ui] Claude: session %s is on %s, not this PC\n", shownSid, c->pc);
    }
    redraw = true;
  }
  if (redraw) {
    lastChanges = v.changes;
    lastDrawMs = now;
    draw(now);
  }
}

}  // namespace

void claudePageFollow(const char *sid) { strlcpy(pinned, sid ? sid : "", sizeof pinned); }

void claudeDrawSingle(uint32_t now) { draw(now, true); }

const Page claudePage = {"Claude session", enter, [] {}, tick, 0};
