// Claude (the main page): every Claude Code session on the computer at a
// glance, one row each: status, title, how long in that state, and what it's
// doing. Sessions waiting for you come first, then working ones, then the rest.
// With only one session listed, it shows that one in full (the detail view).
//   lower button tap: highlight the next session
//   lower button hold: open the highlighted one (page_claude.cpp, the detail;
//                      its upper button comes back here)

#include "pages.h"
#include "display.h"
#include "hostlink.h"

namespace {

uint32_t lastDrawMs = 0, lastChanges = 0;
char selSid[7] = "";      // the highlighted session
char lastLogged[160] = "";
int scrollTop = 0;
constexpr int ROW_H = 33, ROW_Y = 21, VISIBLE = 4;

inline uint16_t rgb565(int r, int g, int b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
const uint16_t CLAUDE_ORANGE = rgb565(217, 119, 87);

const char *word(ClaudeState st) {
  switch (st) {
    case CLAUDE_WAITING: return "Waiting";
    case CLAUDE_BUSY: return "Working";
    case CLAUDE_DONE: return "Done";
    case CLAUDE_ENDED: return "Ended";
    default: return "Idle";
  }
}

// The listed sessions, waiting first (the detail page uses the same order).
int sortedSessions(uint32_t now, const ClaudeSession **out) { return claudeSessionList(now, out); }

int selectedIndex(const ClaudeSession *const *list, int n) {
  for (int i = 0; i < n; i++)
    if (!strcmp(list[i]->sid, selSid)) return i;
  return n ? 0 : -1;
}

void drawRow(const ClaudeSession &s, int y, bool selected, uint32_t now) {
  const char *title = claudeTitle(s.sid);
  bool untitled = !title[0];
  if (untitled) title = s.dir[0] ? s.dir : s.sid;

  if (selected) frame.drawRoundRect(1, y - 2, SCREEN_W - 2, ROW_H, 5, TFT_DARKGREY);

  // Status chip.
  uint16_t bg;
  switch (s.state) {
    case CLAUDE_WAITING: bg = (now / 500) % 2 ? TFT_ORANGE : rgb565(150, 70, 0); break;
    case CLAUDE_BUSY: bg = TFT_GREENYELLOW; break;
    case CLAUDE_DONE: bg = TFT_SKYBLUE; break;
    default: bg = TFT_DARKGREY; break;
  }
  frame.fillRoundRect(5, y, 66, 16, 4, bg);
  frame.setTextFont(2);
  frame.setTextColor(TFT_BLACK);
  frame.setTextDatum(TC_DATUM);
  frame.drawString(word(s.state), 38, y);

  // How long in this state, on the right; the title gets the rest of the line.
  char since[16] = "now";
  if (s.stateSinceMs && !claudeAfter(s.stateSinceMs, now)) fmtDuration(since, sizeof since, (now - s.stateSinceMs) / 1000);
  frame.setTextDatum(TR_DATUM);
  frame.setTextColor(TFT_DARKGREY);
  frame.drawString(since, SCREEN_W - 6, y);
  int sinceW = frame.textWidth(since);
  frame.setTextDatum(TL_DATUM);
  frame.setTextColor(TFT_WHITE);
  drawClipped(title, 78, y, SCREEN_W - 6 - sinceW - 8 - 78);

  // Second line: what it's on (while working or waiting), and where.
  int y2 = y + 15;
  // Where: its folder, and which PC when it isn't this one.
  char where[48];
  snprintf(where, sizeof where, untitled ? "#%s" : "%s", untitled ? s.sid : s.dir);
  if (s.pc[0]) {
    char both[48];
    snprintf(both, sizeof both, "%s on %s", where, s.pc);
    if (frame.textWidth(both) <= 170) strlcpy(where, both, sizeof where);
    else snprintf(where, sizeof where, "on %s", s.pc);
  }
  frame.setTextDatum(TR_DATUM);
  frame.setTextColor(rgb565(90, 90, 90));
  frame.drawString(where, SCREEN_W - 6, y2);
  int whereW = frame.textWidth(where);
  frame.setTextDatum(TL_DATUM);
  int x = 78, maxX = SCREEN_W - 6 - whereW - 8;
  if ((s.state == CLAUDE_BUSY || s.state == CLAUDE_WAITING) && s.nowTool[0]) {
    frame.setTextColor(s.state == CLAUDE_WAITING ? TFT_ORANGE : CLAUDE_ORANGE);
    drawClipped(s.nowTool, x, y2, maxX - x);
    x += frame.textWidth(s.nowTool) + 8;
    if (x < maxX - 20) {
      frame.setTextColor(TFT_LIGHTGREY);
      drawClipped(s.nowWhat, x, y2, maxX - x);
    }
  } else if (s.toolsThisTurn) {
    char steps[32];
    snprintf(steps, sizeof steps, "%d step%s last turn", s.toolsThisTurn, s.toolsThisTurn == 1 ? "" : "s");
    frame.setTextColor(rgb565(90, 90, 90));
    drawClipped(steps, x, y2, maxX - x);
  }
}

void draw(uint32_t now) {
  const ClaudeSession *list[CLAUDE_SESSIONS];
  int n = sortedSessions(now, list);
  int sel = selectedIndex(list, n);
  if (sel >= 0) strlcpy(selSid, list[sel]->sid, sizeof selSid);
  if (sel < scrollTop) scrollTop = sel;
  if (sel >= scrollTop + VISIBLE) scrollTop = sel - VISIBLE + 1;
  scrollTop = constrain(scrollTop, 0, max(0, n - VISIBLE));

  // One log line whenever the list changes (not for the timers ticking).
  char log[160];
  int len = snprintf(log, sizeof log, "%d listed", n);
  for (int i = 0; i < n && len < (int)sizeof log - 1; i++)
    len += snprintf(log + len, sizeof log - len, "%s %s %s \"%.16s\"%s%s", i ? ";" : ":", list[i]->sid,
                    word(list[i]->state), claudeTitle(list[i]->sid), list[i]->pc[0] ? " on " : "", list[i]->pc);
  if (n) snprintf(log + min(len, (int)sizeof log - 1), sizeof log - min(len, (int)sizeof log - 1), "; selected %s", selSid);
  if (strcmp(log, lastLogged)) {
    strlcpy(lastLogged, log, sizeof lastLogged);
    Serial.printf("[screen] Sessions: %s\n", log);
  }

  // Just one session: show it in full here (the detail view), no list needed.
  if (n == 1) {
    claudeDrawSingle(now);
    return;
  }

  frame.fillSprite(TFT_BLACK);
  char title[40], right[32] = "";
  snprintf(title, sizeof title, "Claude  %s", hostStats().host);
  int pcs = 0;  // how many PCs the listed sessions are on
  for (int i = 0; i < n; i++) {
    bool seen = false;
    for (int j = 0; j < i; j++) seen |= !strcmp(list[i]->pc, list[j]->pc);
    pcs += !seen;
  }
  if (n && pcs > 1) snprintf(right, sizeof right, "%d active, %d PCs", n, pcs);
  else if (n) snprintf(right, sizeof right, "%d active", n);
  uint64_t tin, tout;
  if (n && claudeUsage("*", tin, tout)) {  // this PC's Claude work today, in tokens
    char tok[12], more[20];
    fmtTokens(tok, sizeof tok, tin + tout);
    snprintf(more, sizeof more, ", %s today", tok);
    strlcat(right, more, sizeof right);
  }
  drawHeader(title, right, CLAUDE_ORANGE);

  if (!n) {
    frame.setTextFont(2);
    frame.setTextDatum(TL_DATUM);
    frame.setTextColor(TFT_LIGHTGREY);
    frame.drawString(hostLinkAlive(now) ? "No Claude Code session active" : "No data from the computer.", 8, 46);
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString("in the last 10 minutes.", 8, 62);
    frame.drawString("Sessions show up here as soon as they do something.", 8, 86);
    pushFrame();
    return;
  }
  for (int i = scrollTop; i < n && i < scrollTop + VISIBLE; i++)
    drawRow(*list[i], ROW_Y + (i - scrollTop) * ROW_H, i == sel && n > 1, now);
  if (n > VISIBLE) {  // scrollbar on the right edge
    int trackH = VISIBLE * ROW_H - 4;
    int barH = max(8, trackH * VISIBLE / n);
    int barY = ROW_Y + (trackH - barH) * scrollTop / max(1, n - VISIBLE);
    frame.fillRect(SCREEN_W - 2, ROW_Y, 2, trackH, 0x2104);
    frame.fillRect(SCREEN_W - 2, barY, 2, barH, TFT_LIGHTGREY);
  }
  if (!hostLinkAlive(now)) {
    frame.setTextFont(2);
    frame.setTextColor(TFT_ORANGE);
    frame.drawString("no data from the computer", 4, SCREEN_H - 16);
  }
  drawHints(nullptr, n > 1 ? "next, hold: open" : "hold: open");
  pushFrame();
}

void enter() {
  lastDrawMs = 0;
  lastLogged[0] = 0;
  Serial.println("[screen] Claude overview");
}

void tick(uint32_t now, const Input &in) {
  const ClaudeView &v = claudeView();
  bool redraw = v.changes != lastChanges || now - lastDrawMs >= 250;
  if (in.lowerShort || in.lowerLong) {
    const ClaudeSession *list[CLAUDE_SESSIONS];
    int n = sortedSessions(now, list);
    int sel = selectedIndex(list, n);
    if (n && in.lowerShort) {
      sel = (sel + 1) % n;
      strlcpy(selSid, list[sel]->sid, sizeof selSid);
      Serial.printf("[ui] Sessions: highlight %s\n", selSid);
      redraw = true;
    } else if (n && in.lowerLong) {
      Serial.printf("[ui] Sessions: open %s\n", list[sel]->sid);
      claudePageFollow(list[sel]->sid);
      openPage(&claudePage);
      return;
    }
  }
  if (redraw) {
    lastChanges = v.changes;
    lastDrawMs = now;
    draw(now);
  }
}

}  // namespace

void sessionsPageHighlight(const char *sid) { strlcpy(selSid, sid ? sid : "", sizeof selSid); }

const Page sessionsPage = {"Claude", enter, [] {}, tick, PAGE_MAIN};
