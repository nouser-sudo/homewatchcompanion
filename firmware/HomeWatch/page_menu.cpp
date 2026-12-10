// The home menu: the sections, collapsed. Opening one shows its apps right
// under it (one section open at a time). A section can hold sub-groups (Games:
// Sprig, Idle, Radio...): a group opens the same way, inside its section.
//   lower button: next   hold lower: previous (keep holding: on up)
//   upper: open the section, group or app   hold upper: close the group, then
//   the section, or back
//   hold both for 1 s: flip the screen (USB-C on the left / right), as in Settings

#include "pages.h"
#include "display.h"
#include "settings.h"
#include "security_pages.h"  // secLogPage, secLogLeftAway
#include "seclog.h"          // secLogUnread: the badge on Security

namespace {

constexpr int MAX_SECTIONS = 12, MAX_GROUPS = 16;
struct Section {
  const char *name;
  int first, count;  // its apps in APPS[]
};
struct Group {
  const char *name;
  int sec, first, count;  // its section; its apps in APPS[]
};
Section sections[MAX_SECTIONS];
Group groups[MAX_GROUPS];
int sectionCount = 0, groupCount = 0;
int openSec = -1, openGrp = -1;  // what's open, -1: nothing

// What's on the list now: section headings, the open section's groups and
// apps, and the open group's apps.
enum RowKind : uint8_t { ROW_SECTION, ROW_GROUP, ROW_APP };
struct Row {
  RowKind kind;
  int8_t sec, grp;  // its section; its group (-1: none)
  int16_t app;      // index in APPS[] (ROW_APP)
};
Row rows[MAX_SECTIONS + MAX_GROUPS + 64];
int rowCount = 0, sel = 0, top = 0;
constexpr int VISIBLE = 8;
bool dirty = true;
bool bothLock = false, flippedThisHold = false;  // both buttons held: the other actions wait until both are let go
uint32_t lastDrawMs = 0;

int groupOf(int app) {
  for (int g = 0; g < groupCount; g++)
    if (app >= groups[g].first && app < groups[g].first + groups[g].count) return g;
  return -1;
}

void buildSections() {
  sectionCount = groupCount = 0;
  for (int i = 0; i < APP_COUNT; i++) {
    if (sectionCount && !strcmp(sections[sectionCount - 1].name, APPS[i].section)) {
      sections[sectionCount - 1].count++;
    } else {
      if (sectionCount == MAX_SECTIONS) break;
      sections[sectionCount++] = {APPS[i].section, i, 1};
    }
    const char *g = APPS[i].group;
    if (!g) continue;
    Group *last = groupCount ? &groups[groupCount - 1] : nullptr;
    if (last && last->sec == sectionCount - 1 && last->first + last->count == i && !strcmp(last->name, g)) last->count++;
    else if (groupCount < MAX_GROUPS) groups[groupCount++] = {g, sectionCount - 1, i, 1};
  }
}

void buildRows() {
  rowCount = 0;
  const int cap = (int)(sizeof rows / sizeof rows[0]);
  for (int s = 0; s < sectionCount && rowCount < cap; s++) {
    rows[rowCount++] = {ROW_SECTION, (int8_t)s, -1, -1};
    if (s != openSec) continue;
    for (int k = 0; k < sections[s].count && rowCount < cap; k++) {
      int a = sections[s].first + k;
      int g = groupOf(a);
      if (g < 0) {
        rows[rowCount++] = {ROW_APP, (int8_t)s, -1, (int16_t)a};
        continue;
      }
      if (a == groups[g].first) rows[rowCount++] = {ROW_GROUP, (int8_t)s, (int8_t)g, -1};
      if (g == openGrp && rowCount < cap) rows[rowCount++] = {ROW_APP, (int8_t)s, (int8_t)g, (int16_t)a};
    }
  }
}

const char *rowText(const Row &r) {
  return r.kind == ROW_SECTION ? sections[r.sec].name : r.kind == ROW_GROUP ? groups[r.grp].name : APPS[r.app].page->name;
}

int findRow(RowKind kind, int idx) {  // a heading's row: idx is its section or group
  for (int i = 0; i < rowCount; i++)
    if (rows[i].kind == kind && (kind == ROW_SECTION ? rows[i].sec : rows[i].grp) == idx) return i;
  return 0;
}

void keepInView() {
  if (sel < top) top = sel;
  if (sel >= top + VISIBLE) top = sel - VISIBLE + 1;
  // An open heading stays in view while its apps fit under it.
  if (rows[sel].kind == ROW_APP) {
    int head = sel;
    while (head > 0 && rows[head].kind == ROW_APP) head--;
    if (sel - head < VISIBLE && head < top) top = head;
  }
  if (top > rowCount - VISIBLE) top = max(0, rowCount - VISIBLE);
}

void move(int dir) {
  if (rowCount) sel = (sel + dir + rowCount) % rowCount;  // wraps, as every list does
  keepInView();
  Serial.printf("[screen] Menu: > %s\n", rowText(rows[sel]));
  dirty = true;
}

// Opening a section or group keeps its heading picked and doesn't scroll: the
// apps show under it, and Down walks into them.
void openSection(int s) {
  int wasTop = top;
  openSec = s;
  openGrp = -1;
  buildRows();
  sel = findRow(ROW_SECTION, s);
  top = wasTop;
  keepInView();
  Serial.printf("[screen] Menu: opened %s (%d)\n", sections[s].name, sections[s].count);
  move(0);
}

void closeSection() {
  int s = openSec;
  openSec = openGrp = -1;
  buildRows();
  sel = s;  // with all collapsed, row s is section s's heading
  top = 0;
  keepInView();
  Serial.printf("[screen] Menu: closed %s\n", sections[s].name);
  move(0);
}

void openGroup(int g) {
  int wasTop = top;
  openGrp = g;
  buildRows();
  sel = findRow(ROW_GROUP, g);
  top = wasTop;
  keepInView();
  Serial.printf("[screen] Menu: opened %s (%d)\n", groups[g].name, groups[g].count);
  move(0);
}

void closeGroup() {
  int g = openGrp;
  int wasTop = top;
  openGrp = -1;
  buildRows();
  sel = findRow(ROW_GROUP, g);
  top = wasTop;
  keepInView();
  Serial.printf("[screen] Menu: closed %s\n", groups[g].name);
  move(0);
}

// A red badge with the number of Security log warnings and problems not seen
// yet; opening the Security log clears it. Right-aligned at x.
void drawBadge(int unread, int x, int y) {
  char n[8];
  snprintf(n, sizeof n, unread > 99 ? "99+" : "%d", unread);
  int w = max(16, frame.textWidth(n) + 8);
  frame.fillRoundRect(x - w, y + 1, w, 14, 7, TFT_RED);
  frame.setTextColor(TFT_WHITE);
  frame.setTextDatum(TC_DATUM);
  frame.drawString(n, x - w / 2, y);
  frame.setTextDatum(TL_DATUM);
}

bool hasBadge(const Row &r) {
  return (r.kind == ROW_SECTION && !strcmp(sections[r.sec].name, "Security")) ||
         (r.kind == ROW_APP && APPS[r.app].page == &secLogPage);
}

// A heading: an arrow (right when closed, down when open), the name, and its
// app count on the right. x is where the arrow goes.
void drawHeading(const Row &r, int x, int y, bool on, bool open, int count, int unread) {
  uint16_t ac = on ? TFT_WHITE : TFT_SKYBLUE;
  if (open) frame.fillTriangle(x, y + 5, x + 8, y + 5, x + 4, y + 11, ac);
  else frame.fillTriangle(x + 1, y + 4, x + 1, y + 12, x + 7, y + 8, ac);
  frame.setTextColor(on ? TFT_WHITE : TFT_SKYBLUE);
  frame.drawString(rowText(r), x + 14, y);
  if (unread && hasBadge(r)) {
    drawBadge(unread, SCREEN_W - 8, y);
    return;
  }
  char n[8];
  snprintf(n, sizeof n, "%d", count);
  frame.setTextColor(on ? TFT_LIGHTGREY : TFT_DARKGREY);
  frame.setTextDatum(TR_DATUM);
  frame.drawString(n, SCREEN_W - 10, y);
  frame.setTextDatum(TL_DATUM);
}

void draw() {
  frame.fillSprite(TFT_BLACK);
  char right[24], dur[16];
  fmtDuration(dur, sizeof dur, totalRuntimeS());
  snprintf(right, sizeof right, "on %s", dur);
  drawHeader(openGrp >= 0 ? groups[openGrp].name : openSec >= 0 ? sections[openSec].name : "Menu", right, TFT_LIGHTGREY);
  frame.setTextFont(2);
  int unread = secLogUnread(true);
  for (int i = 0; i < VISIBLE && top + i < rowCount; i++) {
    const Row &r = rows[top + i];
    int y = 20 + i * 16;
    bool on = top + i == sel;
    if (r.kind == ROW_SECTION) {
      if (on) frame.fillRoundRect(2, y, SCREEN_W - 4, 16, 3, 0x1A5F);
      drawHeading(r, 8, y, on, r.sec == openSec, sections[r.sec].count, unread);
      continue;
    }
    if (r.kind == ROW_GROUP) {
      if (on) frame.fillRoundRect(16, y, SCREEN_W - 26, 16, 3, 0x1A5F);
      drawHeading(r, 22, y, on, r.grp == openGrp, groups[r.grp].count, unread);
      continue;
    }
    int x = r.grp >= 0 ? 48 : 34;  // a group's apps sit one step further in
    if (on) {
      frame.fillRoundRect(x - 8, y, SCREEN_W - x - 6, 16, 3, 0x1A5F);
      frame.setTextColor(TFT_WHITE);
    } else {
      frame.setTextColor(TFT_LIGHTGREY);
    }
    frame.drawString(APPS[r.app].page->name, x, y);
    if (unread && hasBadge(r)) drawBadge(unread, SCREEN_W - 16, y);
  }
  if (rowCount > VISIBLE) {  // scrollbar on the right edge
    int trackH = SCREEN_H - 20 - 16;
    int barH = max(8, trackH * VISIBLE / rowCount);
    int barY = 20 + (trackH - barH) * top / max(1, rowCount - VISIBLE);
    frame.fillRect(SCREEN_W - 2, 20, 2, trackH, 0x2104);
    frame.fillRect(SCREEN_W - 2, barY, 2, barH, TFT_DARKGREY);
  }
  const Row &s = rows[sel];
  bool openHead = (s.kind == ROW_SECTION && s.sec == openSec) || (s.kind == ROW_GROUP && s.grp == openGrp);
  drawHints(openHead ? "close" : "open", "next");
  pushFrame();
}

void enter() {
  buildSections();
  // The section of the page we came from is picked. After the "While you
  // were away" notice (the start-up one included): the first section.
  const Page *from = previousPage();
  if (from == &secLogPage && secLogLeftAway()) from = nullptr;
  int fromApp = -1;
  for (int i = 0; i < APP_COUNT && fromApp < 0; i++)
    if (from && APPS[i].page == from) fromApp = i;
  int fromSec = -1;
  for (int s = 0; s < sectionCount && fromApp >= 0; s++)
    if (fromApp >= sections[s].first && fromApp < sections[s].first + sections[s].count) fromSec = s;
  // Always collapsed; the section of the page you came from is picked.
  openSec = openGrp = -1;
  buildRows();
  sel = fromSec >= 0 ? fromSec : 0;  // collapsed, row s is section s
  top = 0;
  move(0);
  dirty = true;
}

void leave() {}

void tick(uint32_t now, const Input &in) {
  // Hold both for 1 s: flip the screen (the owner, 2026-12-07). Once both are
  // down, nothing else happens until both are let go again.
  if (in.upperHeld && in.lowerHeld) {
    bothLock = true;
    if (!flippedThisHold && in.bothHeldMs >= BOTH_HELD_EXIT_MS) {
      flippedThisHold = true;
      settings.flip = !settings.flip;
      applyRotation();
      settingsSave();
      dirty = true;
      Serial.printf("[ui] Menu: screen flipped (USB-C on the %s)\n", settings.flip ? "left" : "right");
    }
  }
  if (bothLock) {
    if (!in.upperHeld && !in.lowerHeld) bothLock = flippedThisHold = false;
    if (dirty || now - lastDrawMs > 1000) {
      draw();
      dirty = false;
      lastDrawMs = now;
    }
    return;
  }
  if (in.lowerShort) move(+1);
  if (in.lowerLong || in.lowerRepeat) move(-1);  // keep holding: on up, one at a time
  if (in.upperLong) {
    if (openGrp >= 0) closeGroup();
    else if (openSec >= 0) closeSection();
    else {
      goBack();
      return;
    }
  }
  if (in.upperShort) {
    const Row &r = rows[sel];
    if (r.kind == ROW_APP) {
      openPage(APPS[r.app].page);
      return;
    }
    if (r.kind == ROW_GROUP) {
      if (r.grp == openGrp) closeGroup();
      else openGroup(r.grp);
    } else if (r.sec == openSec) {
      closeSection();
    } else {
      openSection(r.sec);
    }
  }
  if (dirty || now - lastDrawMs > 1000) {
    draw();
    dirty = false;
    lastDrawMs = now;
  }
}

}  // namespace

const Page menuPage = {"Menu", enter, leave, tick, 0};
