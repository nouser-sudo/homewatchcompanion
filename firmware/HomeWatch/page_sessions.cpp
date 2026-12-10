// Claude (the main page): every Claude Code session on the computer at a
// glance, one row each: status, title, how long in that state, and what it's
// doing. Sessions waiting for you come first, then working ones, then the rest.
// With only one session listed, it shows that one in full (the detail view).
//   lower button tap: highlight the next session; after the last one, Claude's
//                     workshop; tap again: back to the first session
//   lower button hold: open the highlighted one (page_claude.cpp, the detail;
//                      its upper button comes back here)
//
// Claude's workshop: every 2 tool steps Claude takes, in any of your sessions,
// add a piece to the current build (a robot, a boat, a castle, a rocket; 10
// pieces each); a session finishing its turn completes the build with a little
// celebration, and the next one starts. Steps are counted while this page is
// showing (and caught up from each session's step count when it comes back).
// Kept in flash (Preferences "workshop", key "state": builds << 8 | steps),
// saved at most every 3 minutes and when leaving the page.

#include "pages.h"
#include "display.h"
#include "hostlink.h"
#include "games.h"  // buildRacePage: the betting game opens from the workshop
#include <Preferences.h>

// Tool steps counted since the board started (Root Delve turns them into scrolls).
static uint32_t claudeStepsTotal = 0;

namespace {

uint32_t lastDrawMs = 0, lastChanges = 0;
char selSid[7] = "";      // the highlighted session
char lastLogged[160] = "";
int scrollTop = 0;
constexpr int ROW_H = 33, ROW_Y = 21, VISIBLE = 4;

inline uint16_t rgb565(int r, int g, int b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
const uint16_t CLAUDE_ORANGE = rgb565(217, 119, 87);

// ---- Claude's workshop ----
bool shopView = false;
uint32_t shopBuilt = 0;      // builds finished so far
int shopSteps = 0;           // tool steps into the current build
uint32_t shopSaved = 0xFFFFFFFF, shopSaveMs = 0;
bool shopLoaded = false;
uint32_t shopPieceMs = 0;    // when the last piece went on (sparks)
uint32_t shopPartyUntil = 0; // celebrating the build just finished until then
uint8_t shopPartyKind = 0;   // which one
uint32_t shopSeenChanges = 0xFFFFFFFF;
constexpr int SHOP_PIECES = 10, STEPS_PER_PIECE = 2, SHOP_STEPS = SHOP_PIECES * STEPS_PER_PIECE;

// What we last saw of each session, to count its new steps and notice it finishing.
struct ShopSeen {
  char sid[7];
  uint32_t turnStartMs;
  int16_t tools;
  ClaudeState state;
};
ShopSeen shopSeen[CLAUDE_SESSIONS];
int shopSeenCount = 0;

// The builds, as coloured blocks on a 30x24 grid (4 pixels each), each block
// going on at its piece number (1..10).
enum ShopColour : uint8_t { C_GREY, C_STEEL, C_DARK, C_BLUE, C_RED, C_GREEN, C_YELLOW, C_WHITE, C_SKY, C_BROWN,
                            C_WOOD, C_CREAM, C_STONE, C_STONE_L, C_STONE_D, C_ORANGE };
const uint16_t SHOP_RGB[] = {rgb565(150, 150, 150), rgb565(110, 130, 150), rgb565(40, 40, 50),  rgb565(60, 110, 200),
                             rgb565(210, 50, 50),   rgb565(60, 200, 80),   rgb565(250, 210, 60), rgb565(235, 235, 235),
                             rgb565(120, 200, 250), rgb565(150, 90, 45),   rgb565(100, 60, 30),  rgb565(245, 235, 200),
                             rgb565(130, 130, 125), rgb565(170, 170, 160), rgb565(90, 90, 85),   rgb565(250, 140, 30)};
struct Block {
  uint8_t piece, x, y, w, h, col;
};
const Block ROBOT[] = {
    {1, 9, 22, 5, 2, C_GREY},   {1, 16, 22, 5, 2, C_GREY},   {2, 10, 17, 3, 5, C_STEEL},  {2, 17, 17, 3, 5, C_STEEL},
    {3, 8, 10, 14, 7, C_BLUE},  {4, 11, 12, 8, 3, C_DARK},   {4, 12, 13, 2, 1, C_RED},    {4, 15, 13, 2, 1, C_GREEN},
    {5, 5, 10, 3, 6, C_STEEL},  {5, 22, 10, 3, 6, C_STEEL},  {6, 4, 16, 4, 2, C_GREY},    {6, 22, 16, 4, 2, C_GREY},
    {7, 13, 9, 4, 1, C_GREY},   {8, 10, 3, 10, 6, C_BLUE},   {9, 12, 5, 2, 2, C_YELLOW},  {9, 16, 5, 2, 2, C_YELLOW},
    {9, 13, 7, 4, 1, C_DARK},   {10, 14, 1, 2, 2, C_GREY},   {10, 14, 0, 2, 1, C_RED},
};
const Block BOAT[] = {
    {1, 7, 18, 16, 2, C_BROWN}, {2, 4, 15, 22, 3, C_BROWN}, {3, 4, 15, 22, 1, C_WHITE},  {4, 15, 11, 8, 4, C_WHITE},
    {5, 16, 12, 2, 2, C_SKY},   {5, 20, 12, 2, 2, C_SKY},   {6, 11, 2, 1, 13, C_WOOD},   {7, 5, 10, 6, 4, C_CREAM},
    {8, 7, 6, 4, 4, C_CREAM},   {8, 9, 3, 2, 3, C_CREAM},   {9, 12, 2, 4, 2, C_RED},     {10, 0, 20, 30, 2, C_BLUE},
    {10, 2, 22, 6, 1, C_SKY},   {10, 14, 22, 8, 1, C_SKY},
};
const Block CASTLE[] = {
    {1, 2, 21, 26, 3, C_STONE_D}, {2, 7, 13, 16, 8, C_STONE},   {3, 2, 8, 6, 13, C_STONE_L},  {4, 22, 8, 6, 13, C_STONE_L},
    {5, 13, 16, 4, 5, C_WOOD},    {5, 14, 15, 2, 1, C_WOOD},    {6, 7, 11, 2, 2, C_STONE},    {6, 11, 11, 2, 2, C_STONE},
    {6, 15, 11, 2, 2, C_STONE},   {6, 19, 11, 2, 2, C_STONE},   {7, 2, 6, 2, 2, C_STONE_L},   {7, 6, 6, 2, 2, C_STONE_L},
    {7, 22, 6, 2, 2, C_STONE_L},  {7, 26, 6, 2, 2, C_STONE_L},  {8, 4, 11, 2, 3, C_DARK},     {8, 24, 11, 2, 3, C_DARK},
    {8, 10, 15, 2, 2, C_DARK},    {8, 18, 15, 2, 2, C_DARK},    {9, 12, 4, 6, 7, C_STONE_L},  {9, 14, 6, 2, 2, C_DARK},
    {10, 4, 2, 1, 4, C_WOOD},     {10, 5, 2, 3, 2, C_RED},      {10, 24, 2, 1, 4, C_WOOD},    {10, 25, 2, 3, 2, C_RED},
    {10, 14, 0, 1, 4, C_WOOD},    {10, 15, 0, 3, 2, C_YELLOW},
};
const Block ROCKET[] = {
    {1, 6, 22, 18, 2, C_STONE_D}, {1, 8, 20, 2, 2, C_GREY},   {1, 20, 20, 2, 2, C_GREY},  {2, 12, 15, 6, 5, C_WHITE},
    {3, 12, 10, 6, 5, C_WHITE},   {4, 12, 6, 6, 4, C_WHITE},  {5, 13, 4, 4, 2, C_RED},    {5, 14, 2, 2, 2, C_RED},
    {6, 14, 8, 2, 2, C_SKY},      {7, 9, 16, 3, 4, C_RED},    {7, 10, 14, 2, 2, C_RED},   {8, 18, 16, 3, 4, C_RED},
    {8, 18, 14, 2, 2, C_RED},     {9, 12, 12, 6, 1, C_BLUE},  {9, 12, 17, 6, 1, C_BLUE},  {10, 13, 20, 4, 2, C_ORANGE},
    {10, 14, 22, 2, 1, C_YELLOW},
};
struct Build {
  const char *name;
  const Block *blocks;
  uint8_t count;
};
const Build BUILDS[] = {{"robot", ROBOT, sizeof ROBOT / sizeof ROBOT[0]},
                        {"boat", BOAT, sizeof BOAT / sizeof BOAT[0]},
                        {"castle", CASTLE, sizeof CASTLE / sizeof CASTLE[0]},
                        {"rocket", ROCKET, sizeof ROCKET / sizeof ROCKET[0]}};
constexpr int BUILD_KINDS = sizeof BUILDS / sizeof BUILDS[0];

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
    drawHints(nullptr, "workshop");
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
  drawHints(nullptr, sel == n - 1 ? "workshop, hold: open" : "next, hold: open");
  pushFrame();
}

// ---- Claude's workshop ----
void shopLoad() {
  if (shopLoaded) return;
  shopLoaded = true;
  Preferences p;
  p.begin("workshop", true);
  shopSaved = p.getUInt("state", 0);
  p.end();
  shopBuilt = shopSaved >> 8;
  shopSteps = constrain((int)(shopSaved & 0xFF), 0, SHOP_STEPS - 1);
  shopSaveMs = millis();
}

// Saved when it changed, at most every 3 minutes (force: now, e.g. leaving the page).
void shopSave(uint32_t now, bool force) {
  if (!shopLoaded) return;
  uint32_t value = (shopBuilt << 8) | (uint32_t)shopSteps;
  if (value == shopSaved || (!force && now - shopSaveMs < 180000)) return;
  Preferences p;
  p.begin("workshop", false);
  p.putUInt("state", value);
  p.end();
  shopSaved = value;
  shopSaveMs = now;
  Serial.printf("[workshop] saved: %lu built, %d steps into the next\n", (unsigned long)shopBuilt, shopSteps);
}

void shopComplete(uint32_t now, const char *why) {
  shopPartyKind = shopBuilt % BUILD_KINDS;
  shopBuilt++;
  shopPartyUntil = now + 4000;
  Serial.printf("[workshop] finished the %s (%s), built so far %lu\n", BUILDS[shopPartyKind].name, why,
                (unsigned long)shopBuilt);
}

// New tool steps in any session add to the build; a session finishing completes it.
void shopTrack(uint32_t now) {
  const ClaudeView &v = claudeView();
  if (v.changes == shopSeenChanges) return;
  shopSeenChanges = v.changes;
  shopLoad();
  ShopSeen next[CLAUDE_SESSIONS];
  int nn = 0, added = 0;
  bool finished = false;
  for (const ClaudeSession &s : v.sessions) {
    if (!s.sid[0] || nn >= CLAUDE_SESSIONS) continue;
    const ShopSeen *old = nullptr;
    for (int i = 0; i < shopSeenCount; i++)
      if (!strcmp(shopSeen[i].sid, s.sid)) old = &shopSeen[i];
    if (old && old->turnStartMs == s.turnStartMs) added += max(0, s.toolsThisTurn - old->tools);
    else if (old || s.state == CLAUDE_BUSY || s.state == CLAUDE_WAITING) added += s.toolsThisTurn;  // a new turn
    if (old && old->state != CLAUDE_DONE && s.state == CLAUDE_DONE) finished = true;
    ShopSeen &e = next[nn++];
    strlcpy(e.sid, s.sid, sizeof e.sid);
    e.turnStartMs = s.turnStartMs;
    e.tools = (int16_t)min(s.toolsThisTurn, 32000);
    e.state = s.state;
  }
  memcpy(shopSeen, next, sizeof(ShopSeen) * nn);
  shopSeenCount = nn;
  if (added > 0) {
    int pieceBefore = shopSteps / STEPS_PER_PIECE;
    shopSteps += min(added, 1000);
    claudeStepsTotal += (uint32_t)min(added, 1000);
    while (shopSteps >= SHOP_STEPS) {
      shopSteps -= SHOP_STEPS;
      shopComplete(now, "every piece on");
    }
    if (shopSteps / STEPS_PER_PIECE != pieceBefore) shopPieceMs = now;
  }
  if (finished && shopSteps > 0) {
    shopSteps = 0;
    shopComplete(now, "a session finished");
  }
}

uint16_t shopDim(uint16_t c, bool dark) {
  if (!dark) return c;
  return ((((c >> 11) & 31) / 4) << 11) | ((((c >> 5) & 63) / 4) << 5) | ((c & 31) / 4);
}

void drawShop(uint32_t now) {
  shopLoad();
  bool live = hostLinkAlive(now);
  bool party = live && claudeAfter(shopPartyUntil, now);
  int kind = party ? shopPartyKind : shopBuilt % BUILD_KINDS;
  int pieces = party ? SHOP_PIECES : shopSteps / STEPS_PER_PIECE;
  const Build &b = BUILDS[kind];
  frame.fillSprite(TFT_BLACK);
  char right[28];
  snprintf(right, sizeof right, "built so far: %lu", (unsigned long)shopBuilt);
  drawHeader("Claude's workshop", right, live ? CLAUDE_ORANGE : TFT_DARKGREY);

  // The workbench and the build on it (30x24 grid of 4-pixel blocks).
  const int ox = 14, oy = 26, U = 4;
  uint16_t wood = shopDim(rgb565(120, 75, 40), !live);
  frame.fillRect(ox - 8, oy + 24 * U, 30 * U + 16, 4, wood);
  frame.fillRect(ox - 2, oy + 24 * U + 4, 4, 22, wood);
  frame.fillRect(ox + 30 * U - 2, oy + 24 * U + 4, 4, 22, wood);
  for (int i = 0; i < b.count; i++) {
    const Block &k = b.blocks[i];
    if (k.piece <= pieces)
      frame.fillRect(ox + k.x * U, oy + k.y * U, k.w * U, k.h * U, shopDim(SHOP_RGB[k.col], !live));
    else if (k.piece == pieces + 1 && live)  // the next piece, pencilled in
      frame.drawRect(ox + k.x * U, oy + k.y * U, k.w * U, k.h * U, rgb565(50, 50, 60));
  }
  if (live && !party && pieces > 0 && now - shopPieceMs < 1500) {  // sparks round the newest piece
    for (int i = 0; i < b.count; i++) {
      const Block &k = b.blocks[i];
      if (k.piece != pieces) continue;
      int x0 = ox + k.x * U - 3, y0 = oy + k.y * U - 3, x1 = ox + (k.x + k.w) * U + 1, y1 = oy + (k.y + k.h) * U + 1;
      uint16_t c = (now / 120) % 2 ? TFT_YELLOW : TFT_WHITE;
      frame.fillRect(x0, y0, 2, 2, c);
      frame.fillRect(x1, y0, 2, 2, c);
      frame.fillRect(x0, y1, 2, 2, c);
      frame.fillRect(x1, y1, 2, 2, c);
    }
  }
  if (party) {  // confetti falling over everything
    static const uint16_t CONFETTI[] = {TFT_YELLOW, TFT_RED, TFT_GREENYELLOW, TFT_SKYBLUE, TFT_MAGENTA, TFT_ORANGE};
    for (int i = 0; i < 28; i++) {
      int x = (i * 53 + 17) % (SCREEN_W - 4);
      int y = 20 + (int)((i * 37 + now / 12 * (1 + i % 3)) % (SCREEN_H - 24));
      frame.fillRect(x, y, 3, 3, CONFETTI[i % 6]);
    }
  }

  // What's going on, on the right.
  const int tx = 150, tw = SCREEN_W - tx - 4;
  char line[48];
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);
  if (!live) {
    frame.setTextColor(TFT_DARKGREY);
    drawClipped("The workshop is dark.", tx, 30, tw);
    frame.setTextColor(TFT_LIGHTGREY);
    drawClipped("No data from the PC", tx, 48, tw);
    frame.setTextColor(TFT_DARKGREY);
    snprintf(line, sizeof line, "a %s waits, %d/%d", b.name, pieces, SHOP_PIECES);
    drawClipped(line, tx, 76, tw);
  } else if (party) {
    frame.setTextColor(TFT_YELLOW);
    snprintf(line, sizeof line, "Finished the %s!", b.name);
    drawClipped(line, tx, 30, tw);
    frame.setTextColor(TFT_LIGHTGREY);
    snprintf(line, sizeof line, "Next: a %s", BUILDS[shopBuilt % BUILD_KINDS].name);
    drawClipped(line, tx, 50, tw);
  } else {
    frame.setTextColor(TFT_WHITE);
    snprintf(line, sizeof line, "Building a %s", b.name);
    drawClipped(line, tx, 30, tw);
    frame.setTextColor(TFT_LIGHTGREY);
    snprintf(line, sizeof line, "piece %d of %d", pieces, SHOP_PIECES);
    drawClipped(line, tx, 48, tw);
    int bw = tw - 4;
    frame.drawRect(tx, 68, bw, 8, 0x4208);
    frame.fillRect(tx + 1, 69, (bw - 2) * shopSteps / SHOP_STEPS, 6, CLAUDE_ORANGE);
    int more = STEPS_PER_PIECE - shopSteps % STEPS_PER_PIECE;
    frame.setTextColor(TFT_DARKGREY);
    snprintf(line, sizeof line, "%d more step%s: next piece", more, more == 1 ? "" : "s");
    drawClipped(line, tx, 80, tw);
  }
  frame.setTextColor(rgb565(90, 90, 90));
  drawClipped("Tool steps add pieces;", tx, 108, tw);
  drawClipped("a done turn finishes it.", tx, 124, tw);
  drawHints(nullptr, "list, hold: Build race");
  pushFrame();
}

void shopOpened(uint32_t now) {
  shopLoad();
  Serial.printf("[screen] Claude's workshop: building a %s, piece %d/%d, built so far %lu%s\n",
                BUILDS[shopBuilt % BUILD_KINDS].name, shopSteps / STEPS_PER_PIECE, SHOP_PIECES,
                (unsigned long)shopBuilt, hostLinkAlive(now) ? "" : ", no data (dark)");
}

void enter() {
  lastDrawMs = 0;
  lastLogged[0] = 0;
  shopView = previousPage() == &buildRacePage;  // back from Build race: the workshop it opened from
  Serial.println("[screen] Claude overview");
}

void leave() { shopSave(millis(), true); }

void tick(uint32_t now, const Input &in) {
  const ClaudeView &v = claudeView();
  shopTrack(now);
  shopSave(now, false);
  bool redraw = v.changes != lastChanges || now - lastDrawMs >= 250;
  if (in.lowerShort || in.lowerLong) {
    const ClaudeSession *list[CLAUDE_SESSIONS];
    int n = sortedSessions(now, list);
    int sel = selectedIndex(list, n);
    if (shopView) {  // the workshop: a tap goes back to the first session, a hold opens Build race
      if (in.lowerLong) {
        Serial.println("[ui] Sessions: Build race");
        openPage(&buildRacePage);
        return;
      }
      if (in.lowerShort) {
        shopView = false;
        if (n) strlcpy(selSid, list[0]->sid, sizeof selSid);
        Serial.println("[ui] Sessions: back to the list");
        redraw = true;
      }
    } else if (in.lowerShort && sel == n - 1) {  // past the last session (or none): the workshop
      shopView = true;
      Serial.println("[ui] Sessions: workshop");
      shopOpened(now);
      redraw = true;
    } else if (n && in.lowerShort) {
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
    if (shopView) drawShop(now);
    else draw(now);
  }
}

}  // namespace

void sessionsPageHighlight(const char *sid) { strlcpy(selSid, sid ? sid : "", sizeof selSid); }

const Page sessionsPage = {"Claude", enter, leave, tick, PAGE_MAIN};

// Claude's workshop counts every tool step, whatever page shows (runServices).
void claudeWorkshopService(uint32_t nowMs) { shopTrack(nowMs); }
uint32_t claudeToolSteps() { return claudeStepsTotal; }
