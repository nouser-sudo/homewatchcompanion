#include "report.h"
#include "display.h"

namespace {
constexpr int VISIBLE = 8, TOP = 20, LINE_H = 16, TEXT_X = 16;

uint16_t markColor(Mark m) {
  switch (m) {
    case MARK_OK: return TFT_GREEN;
    case MARK_WARN: return TFT_ORANGE;
    case MARK_BAD: return TFT_RED;
    default: return TFT_DARKGREY;
  }
}
}  // namespace

void reportClear(Report &r) {
  if (!r.text) {
    r.text = (char(*)[60])heap_caps_calloc(REPORT_LINES, 60, MALLOC_CAP_SPIRAM);
    r.mark = (Mark *)heap_caps_calloc(REPORT_LINES, sizeof(Mark), MALLOC_CAP_SPIRAM);
  }
  r.count = 0;
  r.bad = r.warn = 0;
}

void reportAdd(Report &r, Mark m, const char *fmt, ...) {
  if (!r.text || !r.mark) return;
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  if (m == MARK_BAD) r.bad++;
  if (m == MARK_WARN) r.warn++;
  frame.setTextFont(2);
  const char *p = buf;
  bool firstLine = true;
  while (*p && r.count < REPORT_LINES) {  // wrap at spaces to the screen width
    int n = strlen(p), fit = min(n, 59);
    char tmp[60];
    for (;;) {
      memcpy(tmp, p, fit);
      tmp[fit] = 0;
      if (frame.textWidth(tmp) <= SCREEN_W - TEXT_X - 6 || fit <= 1) break;
      int sp = fit - 1;
      while (sp > 0 && p[sp] != ' ') sp--;
      fit = sp > 0 ? sp : fit - 1;
    }
    strlcpy(r.text[r.count], tmp, 60);
    r.mark[r.count++] = firstLine ? m : MARK_NONE;
    firstLine = false;
    p += fit;
    while (*p == ' ') p++;
  }
}

int reportPageEnd(const Report &r, int first) {
  int end = first;
  while (end < r.count) {
    int len = 1;  // this finding's lines
    while (end + len < r.count && r.mark[end + len] == MARK_NONE) len++;
    if (end + len - first > VISIBLE && end > first) break;
    end += len;
    if (end - first >= VISIBLE) break;
  }
  return end;
}

void reportDraw(Report &r, const char *title, const char *right, uint16_t headerColor, const char *upperHint,
                const char *lowerHint) {
  if (r.first >= r.count) r.first = 0;
  while (r.first > 0 && r.mark[r.first] == MARK_NONE) r.first--;  // a rebuilt list: start at the finding's first line
  int last = min(reportPageEnd(r, r.first), r.first + VISIBLE);
  frame.fillSprite(TFT_BLACK);
  drawHeader(title, right, headerColor);
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);
  for (int i = 0; r.first + i < last && r.first + i < r.count; i++) {
    int k = r.first + i, y = TOP + i * LINE_H;
    // A continuation line takes the colour of the finding it belongs to.
    int head = k;
    while (head > 0 && r.mark[head] == MARK_NONE) head--;
    Mark m = r.mark[head];
    if (r.mark[k] != MARK_NONE && m != MARK_INFO) frame.fillCircle(7, y + 8, 4, markColor(m));
    if (r.mark[k] == MARK_INFO) frame.drawCircle(7, y + 8, 3, TFT_DARKGREY);
    frame.setTextColor(m == MARK_INFO ? TFT_LIGHTGREY : TFT_WHITE);
    frame.drawString(r.text[k], TEXT_X, y);
  }
  if (r.count > VISIBLE) {  // scrollbar
    int trackH = VISIBLE * LINE_H;
    int barH = max(8, trackH * VISIBLE / r.count);
    int barY = TOP + (trackH - barH) * r.first / max(1, r.count - VISIBLE);
    frame.fillRect(SCREEN_W - 2, TOP, 2, trackH, 0x2104);
    frame.fillRect(SCREEN_W - 2, barY, 2, barH, TFT_LIGHTGREY);
  }
  drawHints(upperHint, lowerHint);
  pushFrame();
}

bool reportScroll(Report &r) {
  if (r.count <= VISIBLE) return false;
  int end = reportPageEnd(r, r.first);
  r.first = end >= r.count ? 0 : end;
  return true;
}

void reportLog(const Report &r, const char *page) {
  static const char *TAG[] = {"   ", "ok ", "!  ", "!! ", "-  "};
  for (int i = 0; i < r.count; i++) Serial.printf("[screen] %s: %s%s\n", page, TAG[r.mark[i]], r.text[i]);
}
