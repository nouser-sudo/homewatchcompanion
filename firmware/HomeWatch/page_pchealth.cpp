// Two pages fed by the companion: Data use (menu "Tools") and Connections
// (menu "Security"). PC health is part of the PC dashboard (page_pc.cpp).
//
// Data use: how much the PC sent and received on the network it's on, today
// and this month, the last 7 days as bars, and the networks used most this
// month. On a hotspot (a phone's data plan) a warning comes once a day past
// Settings > Hotspot data warn (it also goes to the Security log).
//   lower hold: count this network as a hotspot / not (for one the companion
//               didn't recognise, or one it got wrong)
//

#include "pages.h"
#include "display.h"
#include "hostlink.h"
#include "report.h"
#include "settings.h"
#include "tools.h"
#include "security_pages.h"  // connsPage (declared there, so it is visible to apps.cpp)

namespace {

void fmtMb(char *out, size_t n, float mb) {
  if (mb < 1) snprintf(out, n, "%.0f KB", mb * 1024);
  else if (mb < 1024) snprintf(out, n, "%.0f MB", mb);
  else snprintf(out, n, "%.1f GB", mb / 1024);
}

// ---- Data use ------------------------------------------------------------------------

uint32_t dataDrawnMs = 0, dataSeen = 0, dataNoteUntil = 0;

void drawData(uint32_t now) {
  const DataUse &u = dataUse();
  frame.fillSprite(TFT_BLACK);
  drawHeader("Data use", u.valid ? u.net : "", u.hot ? TFT_ORANGE : TFT_SKYBLUE);
  frame.setTextDatum(TL_DATUM);
  if (!u.valid) {
    frame.setTextFont(2);
    frame.setTextColor(TFT_LIGHTGREY);
    frame.drawString(hostLinkAlive(now) ? "Waiting for the PC (up to 30 s)..." : "No data from the PC.", 8, 46);
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString("The companion counts what the PC sends and", 8, 70);
    frame.drawString("receives on each network.", 8, 86);
    pushFrame();
    return;
  }
  char a[16], b[16], line[80];
  fmtMb(a, sizeof a, u.todayMb);
  fmtMb(b, sizeof b, u.monthMb);
  frame.setTextFont(4);
  frame.setTextColor(TFT_WHITE);
  snprintf(line, sizeof line, "Today %s", a);
  frame.drawString(line, 6, 22);
  frame.setTextFont(2);
  frame.setTextColor(TFT_LIGHTGREY);
  frame.setTextDatum(TR_DATUM);
  snprintf(line, sizeof line, "month %s", b);
  frame.drawString(line, SCREEN_W - 6, 28);
  frame.setTextDatum(TL_DATUM);

  // Hotspot or not, and the day's warning.
  uint64_t warn = dataWarnBytes();
  if (u.hot) {
    const char *why = !strcmp(u.how, "you") ? "you marked it" : !strcmp(u.how, "metered") ? "Windows: metered"
                      : !strcmp(u.how, "iPhone") ? "an iPhone's address" : "its name";
    if (warn) {
      char w[12];
      fmtMb(w, sizeof w, warn / 1048576.0f);
      snprintf(line, sizeof line, "Hotspot (%s): warning at %s a day", why, w);
    } else {
      snprintf(line, sizeof line, "Hotspot (%s): no warning set", why);
    }
    frame.setTextColor(TFT_ORANGE);
  } else {
    snprintf(line, sizeof line, "Not a hotspot: no limit watched%s", !strcmp(u.how, "you") ? " (you said)" : "");
    frame.setTextColor(TFT_DARKGREY);
  }
  drawClipped(line, 6, 50, SCREEN_W - 12);
  if (u.hot && warn) {  // today against the warning
    float k = constrain(u.todayMb * 1048576.0f / (float)warn, 0.0f, 1.0f);
    frame.drawRect(6, 68, SCREEN_W - 12, 8, 0x4208);
    frame.fillRect(7, 69, (int)((SCREEN_W - 14) * k), 6, k >= 1 ? TFT_RED : k > 0.75f ? TFT_ORANGE : TFT_GREENYELLOW);
  }

  // The last 7 days as bars.
  float hi = 1;
  for (float v : u.week) hi = max(hi, v);
  const int bx = 8, by = 82, bh = 40, bw = 34, gap = 10;
  frame.setTextFont(1);
  for (int i = 0; i < 7; i++) {
    int h = (int)(bh * u.week[i] / hi);
    int x = bx + i * (bw + gap);
    frame.fillRect(x, by + bh - h, bw, max(h, 1), i == 6 ? (u.hot ? TFT_ORANGE : TFT_SKYBLUE) : 0x4A69);
    frame.setTextColor(TFT_DARKGREY);
    frame.setTextDatum(TC_DATUM);
    fmtMb(a, sizeof a, u.week[i]);
    frame.drawString(i == 6 ? "today" : a, x + bw / 2, by + bh + 3);
  }
  frame.setTextDatum(TL_DATUM);

  // The networks used most this month.
  frame.setTextFont(2);
  line[0] = 0;
  for (int i = 0; i < u.topCount; i++) {
    char one[40];
    fmtMb(a, sizeof a, u.topMb[i]);
    snprintf(one, sizeof one, "%s%s %s", i ? ", " : "Month: ", u.topName[i], a);
    strlcat(line, one, sizeof line);
  }
  frame.setTextColor(TFT_LIGHTGREY);
  drawClipped(line, 6, 136, SCREEN_W - 12);
  if ((int32_t)(dataNoteUntil - now) > 0) {
    frame.fillRoundRect(30, 60, SCREEN_W - 60, 36, 6, TFT_DARKGREY);
    frame.setTextColor(TFT_WHITE);
    frame.setTextDatum(MC_DATUM);
    frame.drawString(u.hot ? "Counts as a hotspot now" : "Not counted as a hotspot", SCREEN_W / 2, 78);
    frame.setTextDatum(TL_DATUM);
  }
  drawHints(nullptr, u.hot ? "hold: not a hotspot" : "hold: it's a hotspot");
  pushFrame();
}

void dataEnter() {
  dataDrawnMs = 0;
  const DataUse &u = dataUse();
  Serial.printf("[screen] Data use: %s, today %.0f MB, month %.0f MB%s\n", u.valid ? u.net : "no data", u.todayMb,
                u.monthMb, u.hot ? " (hotspot)" : "");
}

void dataTick(uint32_t now, const Input &in) {
  const DataUse &u = dataUse();
  if (in.lowerLong && u.valid) {
    requestHotspot(!u.hot);
    dataNoteUntil = now + 2500;
    Serial.printf("[ui] Data use: %s %s a hotspot\n", u.net, u.hot ? "is not" : "is");
  }
  if (u.receivedMs != dataSeen || now - dataDrawnMs >= 1000 || (int32_t)(dataNoteUntil - now) > -300) {
    dataSeen = u.receivedMs;
    dataDrawnMs = now;
    drawData(now);
  }
}

// ---- a page that shows the companion's findings: Connections -------------------

struct FindingsView {
  const char *tool, *title, *waiting;
  Report rep;
  uint32_t seen, builtMs;
};
FindingsView connsView = {"conns", "Connections", "Waiting for the first look (every 30 s)...", {}, 0, 0};

void viewEnter(FindingsView &v) {
  v.rep.first = 0;
  v.builtMs = 0;
  Serial.printf("[screen] %s\n", v.title);
}

void viewTick(FindingsView &v, uint32_t now, const Input &in) {
  bool dirty = in.lowerShort && reportScroll(v.rep);
  const ActiveFindings &f = activeFindings(v.tool);
  if (!v.builtMs || f.updatedMs != v.seen || now - v.builtMs >= 5000) {
    bool changed = f.updatedMs != v.seen;
    v.seen = f.updatedMs;
    v.builtMs = now ? now : 1;
    int first = v.rep.first;
    reportClear(v.rep);
    if (strcmp(f.state, "done"))
      reportAdd(v.rep, MARK_INFO, "%s", hostLinkAlive(now) ? v.waiting : "No data from the PC: is the HomeWatch companion running?");
    for (int i = 0; i < f.count; i++) reportAdd(v.rep, (Mark)constrain(f.mark[i], 1, 4), "%s", f.line[i]);
    v.rep.first = first;
    if (changed) reportLog(v.rep, v.title);
    dirty = true;
  }
  if (!dirty) return;
  char right[24];
  uint16_t color = TFT_GREEN;
  if (v.rep.bad) snprintf(right, sizeof right, "%d problem%s", v.rep.bad, v.rep.bad == 1 ? "" : "s"), color = TFT_RED;
  else if (v.rep.warn) snprintf(right, sizeof right, "%d to look at", v.rep.warn), color = TFT_ORANGE;
  else snprintf(right, sizeof right, "%s", f.count ? "all good" : "");
  reportDraw(v.rep, v.title, right, color, nullptr, v.rep.count > 8 ? "scroll" : nullptr);
}

}  // namespace

const Page dataPage = {"Data use", dataEnter, [] {}, dataTick, 0};
// Connections (menu "Security"): which programs on the PC talk to the internet,
// and what's new (a program online for the first time, a known one reaching a
// new site), from the companion's look every 30 s. Reading only.
const Page connsPage = {"Connections", [] { viewEnter(connsView); }, [] {},
                        [](uint32_t now, const Input &in) { viewTick(connsView, now, in); }, 0};
