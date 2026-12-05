#pragma once
// A scrolling list of findings for the security pages: each finding gets a
// coloured dot (green ok, orange warning, red problem, grey note) and its text
// wraps over as many lines as it needs.

#include <Arduino.h>

enum Mark : uint8_t { MARK_NONE, MARK_OK, MARK_WARN, MARK_BAD, MARK_INFO };

constexpr int REPORT_LINES = 96;  // PC security with all its extras needs ~60
struct Report {
  char (*text)[60] = nullptr;  // REPORT_LINES lines, allocated in PSRAM on first use
  Mark *mark = nullptr;        // MARK_NONE on a finding's continuation lines
  int count = 0, first = 0;
  int bad = 0, warn = 0;       // how many findings of each kind
};

void reportClear(Report &r);
void reportAdd(Report &r, Mark m, const char *fmt, ...);
// One page of up to 8 lines under the header, with button hints at the
// bottom. A page holds whole findings only: it stops before a finding that
// doesn't fit on it in full, so no sentence is ever split across two pages.
void reportDraw(Report &r, const char *title, const char *right, uint16_t headerColor, const char *upperHint,
                const char *lowerHint);
// The first line of the next page when a page starts at line `first` (a
// finding longer than a page gets a page of its own).
int reportPageEnd(const Report &r, int first);
// Next page (back to the top after the last); false if it all fits on one screen.
bool reportScroll(Report &r);
void reportLog(const Report &r, const char *page);  // the whole list to serial
