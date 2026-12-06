// The home menu: the sections, collapsed. Opening one shows its apps right
// under it (one section open at a time).
//   lower button: next   hold lower: previous (keep holding: on up)
//   upper: open the section or app   hold upper: close the section, or back

#include "pages.h"
#include "display.h"
#include "settings.h"
#include "security_pages.h"  // secLogPage, secLogLeftAway
#include "seclog.h"          // secLogUnread: the badge on Security

namespace {

constexpr int MAX_SECTIONS = 12;
struct Section {
  const char *name;
  int first, count;  // its apps in APPS[]
};
Section sections[MAX_SECTIONS];
int sectionCount = 0;
int openSec = -1;  // the open section, -1: all collapsed

// What's on the list now: section headings, and the open section's apps.
struct Row {
  int sec;  // its section
  int app;  // index in APPS[], -1 for the heading
};
Row rows[MAX_SECTIONS + 64];
int rowCount = 0, sel = 0, top = 0;
constexpr int VISIBLE = 8;
bool dirty = true;
uint32_t lastDrawMs = 0;

void buildSections() {
  sectionCount = 0;
  for (int i = 0; i < APP_COUNT; i++) {
    if (sectionCount && !strcmp(sections[sectionCount - 1].name, APPS[i].section)) {
      sections[sectionCount - 1].count++;
      continue;
    }
    if (sectionCount == MAX_SECTIONS) break;
    sections[sectionCount++] = {APPS[i].section, i, 1};
  }
}

void buildRows() {
  rowCount = 0;
  for (int s = 0; s < sectionCount; s++) {
    rows[rowCount++] = {s, -1};
    if (s == openSec)
      for (int k = 0; k < sections[s].count && rowCount < (int)(sizeof rows / sizeof rows[0]); k++)
        rows[rowCount++] = {s, sections[s].first + k};
  }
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
  const char *name = r.app < 0 ? sections[r.sec].name : nullptr;
  return (name && !strcmp(name, "Security")) || (r.app >= 0 && APPS[r.app].page == &secLogPage);
}

const char *rowText(const Row &r) { return r.app < 0 ? sections[r.sec].name : APPS[r.app].page->name; }

void keepInView() {
  if (sel < top) top = sel;
  if (sel >= top + VISIBLE) top = sel - VISIBLE + 1;
  // An open section's heading stays in view while its apps fit under it.
  if (rows[sel].app >= 0) {
    int head = sel;
    while (head > 0 && rows[head].app >= 0) head--;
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

// Opens section s (closing any other). Its heading stays picked and the list
// doesn't scroll: the apps show under it, and Down walks into them.
void openSection(int s) {
  int wasTop = top;
  openSec = s;
  buildRows();
  sel = s;  // the sections above are collapsed: row s is its heading
  top = wasTop;
  keepInView();
  Serial.printf("[screen] Menu: opened %s (%d)\n", sections[s].name, sections[s].count);
  move(0);
}

void closeSection() {
  int s = openSec;
  openSec = -1;
  buildRows();
  sel = s;  // with all collapsed, row s is section s's heading
  top = 0;
  keepInView();
  Serial.printf("[screen] Menu: closed %s\n", sections[s].name);
  move(0);
}

void draw() {
  frame.fillSprite(TFT_BLACK);
  char right[24], dur[16];
  fmtDuration(dur, sizeof dur, totalRuntimeS());
  snprintf(right, sizeof right, "on %s", dur);
  drawHeader(openSec >= 0 ? sections[openSec].name : "Menu", right, TFT_LIGHTGREY);
  frame.setTextFont(2);
  int unread = secLogUnread(true);
  for (int i = 0; i < VISIBLE && top + i < rowCount; i++) {
    const Row &r = rows[top + i];
    int y = 20 + i * 16;
    bool on = top + i == sel;
    if (r.app < 0) {
      bool open = r.sec == openSec;
      if (on) frame.fillRoundRect(2, y, SCREEN_W - 4, 16, 3, 0x1A5F);
      // An arrow: right when closed, down when open.
      uint16_t ac = on ? TFT_WHITE : TFT_SKYBLUE;
      if (open) frame.fillTriangle(8, y + 5, 16, y + 5, 12, y + 11, ac);
      else frame.fillTriangle(9, y + 4, 9, y + 12, 15, y + 8, ac);
      frame.setTextColor(on ? TFT_WHITE : TFT_SKYBLUE);
      frame.drawString(sections[r.sec].name, 22, y);
      char n[8];
      snprintf(n, sizeof n, "%d", sections[r.sec].count);
      if (unread && hasBadge(r)) {
        drawBadge(unread, SCREEN_W - 8, y);
        continue;
      }
      frame.setTextColor(on ? TFT_LIGHTGREY : TFT_DARKGREY);
      frame.setTextDatum(TR_DATUM);
      frame.drawString(n, SCREEN_W - 10, y);
      frame.setTextDatum(TL_DATUM);
      continue;
    }
    if (on) {
      frame.fillRoundRect(26, y, SCREEN_W - 40, 16, 3, 0x1A5F);
      frame.setTextColor(TFT_WHITE);
    } else {
      frame.setTextColor(TFT_LIGHTGREY);
    }
    frame.drawString(APPS[r.app].page->name, 34, y);
    if (unread && hasBadge(r)) drawBadge(unread, SCREEN_W - 16, y);
  }
  if (rowCount > VISIBLE) {  // scrollbar on the right edge
    int trackH = SCREEN_H - 20 - 16;
    int barH = max(8, trackH * VISIBLE / rowCount);
    int barY = 20 + (trackH - barH) * top / max(1, rowCount - VISIBLE);
    frame.fillRect(SCREEN_W - 2, 20, 2, trackH, 0x2104);
    frame.fillRect(SCREEN_W - 2, barY, 2, barH, TFT_DARKGREY);
  }
  bool heading = rows[sel].app < 0;
  drawHints(heading ? (rows[sel].sec == openSec ? "close" : "open") : "open", "next");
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
  openSec = -1;
  buildRows();
  sel = fromSec >= 0 ? fromSec : 0;  // collapsed, row s is section s
  top = 0;
  move(0);
  dirty = true;
}

void leave() {}

void tick(uint32_t now, const Input &in) {
  if (in.lowerShort) move(+1);
  if (in.lowerLong || in.lowerRepeat) move(-1);  // keep holding: on up, one at a time
  if (in.upperLong) {
    if (openSec >= 0) closeSection();
    else {
      goBack();
      return;
    }
  }
  if (in.upperShort) {
    const Row &r = rows[sel];
    if (r.app >= 0) {
      openPage(APPS[r.app].page);
      return;
    }
    if (r.sec == openSec) closeSection();
    else openSection(r.sec);
  }
  if (dirty || now - lastDrawMs > 1000) {
    draw();
    dirty = false;
    lastDrawMs = now;
  }
}

}  // namespace

const Page menuPage = {"Menu", enter, leave, tick, 0};
