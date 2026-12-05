// The home menu: every app, grouped by section.
//   lower button: next   hold lower: previous   upper: open   hold upper: back

#include "pages.h"
#include "display.h"
#include "settings.h"
#include "security_pages.h"  // secLogPage, secLogLeftAway

namespace {

struct Row {
  const char *text;
  const Page *page;  // nullptr for a section heading
};
Row rows[64];
int rowCount = 0, sel = 0, top = 0;
constexpr int VISIBLE = 8;
bool dirty = true;
uint32_t lastDrawMs = 0;

void build() {
  rowCount = 0;
  const char *section = nullptr;
  for (int i = 0; i < APP_COUNT && rowCount < 63; i++) {
    if (!section || strcmp(section, APPS[i].section) != 0) {
      section = APPS[i].section;
      rows[rowCount++] = {section, nullptr};
    }
    rows[rowCount++] = {APPS[i].page->name, APPS[i].page};
  }
}

void move(int dir) {
  for (int k = 0; k < rowCount; k++) {
    sel = (sel + dir + rowCount) % rowCount;
    if (rows[sel].page) break;
  }
  if (sel < top) top = (sel > 0 && !rows[sel - 1].page) ? sel - 1 : sel;  // keep the heading in view
  if (sel >= top + VISIBLE) top = sel - VISIBLE + 1;
  Serial.printf("[screen] Menu: > %s\n", rows[sel].text);
  dirty = true;
}

void draw() {
  frame.fillSprite(TFT_BLACK);
  char right[24], dur[16];
  fmtDuration(dur, sizeof dur, totalRuntimeS());
  snprintf(right, sizeof right, "on %s", dur);
  drawHeader("Menu", right, TFT_LIGHTGREY);
  frame.setTextFont(2);
  for (int i = 0; i < VISIBLE && top + i < rowCount; i++) {
    const Row &r = rows[top + i];
    int y = 20 + i * 16;
    if (!r.page) {
      frame.setTextColor(TFT_SKYBLUE);
      frame.drawString(r.text, 6, y);
      frame.drawFastHLine(8 + frame.textWidth(r.text), y + 8, SCREEN_W - 20 - frame.textWidth(r.text), 0x2945);
      continue;
    }
    if (top + i == sel) {
      frame.fillRoundRect(14, y, SCREEN_W - 28, 16, 3, 0x1A5F);
      frame.setTextColor(TFT_WHITE);
    } else {
      frame.setTextColor(TFT_LIGHTGREY);
    }
    frame.drawString(r.text, 22, y);
  }
  drawHints("open", "next");
  pushFrame();
}

void enter() {
  build();
  // Start on the page we came from, or the first app. After the "While you were
  // away" notice (the start-up one included): at the top, the first app.
  const Page *from = previousPage();
  if (from == &secLogPage && secLogLeftAway()) from = nullptr;
  sel = -1;
  for (int i = 0; i < rowCount; i++)
    if (rows[i].page && (rows[i].page == from || sel < 0)) sel = i;
  top = 0;
  if (sel >= VISIBLE) top = sel - VISIBLE + 1;
  move(0);
  dirty = true;
}

void leave() {}

void tick(uint32_t now, const Input &in) {
  if (in.lowerShort) move(+1);
  if (in.lowerLong || in.lowerRepeat) move(-1);  // keep holding: on up, one at a time
  if (in.upperLong) {
    goBack();
    return;
  }
  if (in.upperShort && rows[sel].page) {
    openPage(rows[sel].page);
    return;
  }
  if (dirty || now - lastDrawMs > 1000) {
    draw();
    dirty = false;
    lastDrawMs = now;
  }
}

}  // namespace

const Page menuPage = {"Menu", enter, leave, tick, 0};
