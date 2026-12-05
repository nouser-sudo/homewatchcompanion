// Security log (menu "Security"): what happened, newest first, kept in the
// board's flash so it survives restarts and being unplugged (seclog.h).
// Entries you haven't seen before are marked NEW. The page opens by itself as
// "While you were away" when the screen comes back on after a while (or the
// board starts) and there are warnings or problems you haven't seen.
//   lower tap: scroll        hold: only warnings and problems / everything

#include "security_pages.h"
#include "display.h"
#include "report.h"
#include "seclog.h"

namespace {

Report rep;
bool away = false, importantOnly = false;
uint32_t lastChanges = 0xFFFFFFFF, newAfter = 0;  // entries numbered above newAfter show as NEW
int newCount = 0;

void build() {
  int first = rep.first;
  reportClear(rep);
  int total = secLogCount();
  SecLogEntry e;
  newCount = 0;
  int bad = 0, warn = 0;
  for (int k = 0; k < total && secLogGet(k, e) && e.seq > newAfter; k++) {
    newCount++;
    bad += e.mark == MARK_BAD;
    warn += e.mark == MARK_WARN;
  }
  if (away)
    reportAdd(rep, MARK_INFO, "While you were away: %d new (%d problem%s, %d warning%s). Newest first:", newCount, bad,
              bad == 1 ? "" : "s", warn, warn == 1 ? "" : "s");
  if (secLogStatus()[0]) reportAdd(rep, MARK_INFO, "Flash: %s", secLogStatus());
  if (!total)
    reportAdd(rep, MARK_OK,
              "Nothing logged yet. New devices, router or DNS changes, internet outages, what appears on the PC, deauth "
              "floods, trackers, evil twins and hidden cameras will show up here.");
  int shown = 0;
  for (int k = 0; k < total && secLogGet(k, e); k++) {
    if (importantOnly && e.mark != MARK_WARN && e.mark != MARK_BAD) continue;
    if (rep.count >= REPORT_LINES - 4) {
      reportAdd(rep, MARK_INFO, "%d older entr%s not shown.", total - k, total - k == 1 ? "y" : "ies");
      break;
    }
    char when[24];
    secLogWhen(e, when, sizeof when);
    reportAdd(rep, (Mark)constrain(e.mark, 1, 4), "%s%s  %s", e.seq > newAfter ? "NEW " : "", when, e.text);
    shown++;
  }
  if (total && !shown) reportAdd(rep, MARK_OK, "No warnings or problems logged. Hold the lower button to see everything.");
  rep.first = first;
}

void draw() {
  char right[24];
  uint16_t color = TFT_LIGHTGREY;
  if (newCount) snprintf(right, sizeof right, "%d new", newCount), color = TFT_ORANGE;
  else snprintf(right, sizeof right, "%d logged%s", secLogCount(), importantOnly ? ", filtered" : "");
  reportDraw(rep, away ? "While you were away" : "Security log", right, color, nullptr,
             rep.count > 8 ? (importantOnly ? "scroll, hold: all" : "scroll, hold: filter")
                           : (importantOnly ? "hold: show all" : "hold: only alerts"));
}

bool leftAway = false;  // the "While you were away" view was just closed: the menu then starts at its top

void enter() {
  leftAway = false;  // also on waking the screen: only closing the notice counts
  // What's NEW on this visit: entries you hadn't seen before opening it.
  SecLogEntry e;
  newAfter = secLogGet(0, e) ? e.seq - min<uint32_t>(e.seq, secLogUnread(false)) : 0;
  rep.first = 0;
  lastChanges = 0xFFFFFFFF;
  Serial.printf("[screen] Security log%s: %d entries, %d new\n", away ? " (while you were away)" : "", secLogCount(),
                secLogUnread(false));
}

void leave() {
  leftAway = away;
  away = false;
}

void tick(uint32_t, const Input &in) {
  bool dirty = false;
  if (in.lowerShort && reportScroll(rep)) dirty = true;
  if (in.lowerLong) {
    importantOnly = !importantOnly;
    rep.first = 0;
    lastChanges = 0xFFFFFFFF;
  }
  if (secLogChanges() != lastChanges) {
    secLogMarkRead();  // on screen = seen (it still says NEW on this visit)
    lastChanges = secLogChanges();
    build();
    dirty = true;
  }
  if (dirty) draw();
}

}  // namespace

const Page secLogPage = {"Security log", enter, leave, tick, 0};

bool secLogLeftAway() {
  bool r = leftAway;
  leftAway = false;
  return r;
}

void secLogOpenAway() {
  away = true;
  if (currentPage() == &secLogPage) {
    lastChanges = 0xFFFFFFFF;  // rebuild with the summary
    return;
  }
  alertOpen(&secLogPage);
}
