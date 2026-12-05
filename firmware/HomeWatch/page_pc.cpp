// PC dashboard: live CPU, GPU, memory, network and disk of the computer the
// board is plugged into, sent once a second by the HomeWatch companion.
// Temperatures: the GPU's (NVIDIA cards, via nvidia-smi), and the "case"
// temperature: Windows' thermal zones, which ordinary programs can read
// (a sensor in the case, slower and cooler than the CPU itself; the CPU's
// own temperature needs a driver with admin rights). The CPU tile shows its
// speed now, or "slowed by heat" when the zones hold it back.
//
// Pages 2 and on: PC health, from the companion's check every 10 minutes:
// free space on each drive, each disk's own health verdict, the laptop
// battery's wear, a restart Windows is waiting for, days since the last
// restart. Whole findings only on each page.
//
// Last page: the PC's programs, grouped by name like Task Manager, with their
// CPU and memory (Task Manager's "Memory" column), the busiest first or the
// biggest first. From the companion's "@procs" lines every 3 s.
//   lower tap: next page (the header shows "pg 1/3")
//   lower hold (process list): sort by CPU / by RAM

#include "pages.h"
#include "display.h"
#include "hostlink.h"
#include "report.h"
#include "settings.h"  // temperature unit

namespace {

uint32_t lastDrawMs = 0, lastDataSeen = 0;
bool announced = false;

// ---- PC health pages ----
constexpr int MAX_PAGES = 16;
int pg = 0;  // 0 live stats, 1.. health pages
Report health;
uint32_t healthSeen = 0, healthBuiltMs = 0;
int healthStart[MAX_PAGES], healthPages = 1;

// ---- the process list (the last page) ----
bool procsView = false;   // showing it (kept apart from pg: the health page count changes)
bool procsByMem = false;  // sorted by memory instead of CPU
uint32_t procsSeen = 0;
bool procsAnnounced = false;

int pageCount() { return healthPages + 2; }  // live stats, health pages, processes

void buildHealth(uint32_t now) {
  const ActiveFindings &f = activeFindings("health");
  bool changed = f.updatedMs != healthSeen;
  if (healthBuiltMs && !changed && now - healthBuiltMs < 5000) return;
  healthSeen = f.updatedMs;
  healthBuiltMs = now ? now : 1;
  reportClear(health);
  if (strcmp(f.state, "done"))
    reportAdd(health, MARK_INFO, "%s",
              hostLinkAlive(now) ? "PC health: waiting for the first check (it runs every 10 minutes)..."
                                 : "No data from the PC: is the HomeWatch companion running?");
  for (int i = 0; i < f.count; i++) reportAdd(health, (Mark)constrain(f.mark[i], 1, 4), "%s", f.line[i]);
  healthPages = 0;
  for (int at = 0; at < health.count && healthPages < MAX_PAGES; at = reportPageEnd(health, at)) healthStart[healthPages++] = at;
  if (!healthPages) healthStart[healthPages++] = 0;
  if (pg > healthPages) pg = healthPages;
  if (changed) reportLog(health, "PC health");
}

void drawHealth() {
  char right[32];
  uint16_t color = TFT_GREEN;
  char page[12];
  snprintf(page, sizeof page, "pg %d/%d", pg + 1, pageCount());
  if (health.bad) snprintf(right, sizeof right, "%d problem%s  %s", health.bad, health.bad == 1 ? "" : "s", page), color = TFT_RED;
  else if (health.warn) snprintf(right, sizeof right, "%d to look at  %s", health.warn, page), color = TFT_ORANGE;
  else snprintf(right, sizeof right, "%s%s", activeFindings("health").count ? "all good  " : "", page);
  health.first = healthStart[pg - 1];
  reportDraw(health, "PC health", right, color, nullptr, "next page");
}

inline uint16_t rgb565(int r, int g, int b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
uint16_t loadColour(float pct) {  // green, then yellow, then red as it gets busy
  if (isnan(pct)) return TFT_DARKGREY;
  return pct < 50 ? TFT_GREENYELLOW : pct < 80 ? TFT_YELLOW : TFT_ORANGE;
}

void fmtRate(char *out, size_t n, float kbps) {
  if (isnan(kbps)) snprintf(out, n, "-");
  else if (kbps >= 1024) snprintf(out, n, "%.1f MB/s", kbps / 1024);
  else snprintf(out, n, "%.0f KB/s", kbps);
}

void tile(int x, int w, const char *label, float pct, const char *extra, const float *hist, int n,
          uint16_t extraColor = TFT_DARKGREY) {
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);
  frame.setTextColor(TFT_LIGHTGREY);
  frame.drawString(label, x + 2, 20);
  char v[12];
  if (isnan(pct)) snprintf(v, sizeof v, "--");
  else snprintf(v, sizeof v, "%.0f%%", pct);
  frame.setTextFont(4);
  frame.setTextColor(loadColour(pct));
  frame.drawString(v, x + 2, 34);
  if (extra && *extra) {  // right-aligned to the tile's edge, clipped short of the label
    frame.setTextFont(2);
    frame.setTextColor(extraColor);
    frame.setTextDatum(TR_DATUM);
    drawClipped(extra, x + w - 4, 22, w - 70);
    frame.setTextDatum(TL_DATUM);
  }
  drawGraph(x + 70, 38, w - 74, 24, hist, n, 0, 100, loadColour(pct));
}

void bar(int y, const char *label, float used, float total, uint16_t c) {
  frame.setTextFont(2);
  frame.setTextColor(TFT_LIGHTGREY);
  char t[40];
  if (isnan(used)) snprintf(t, sizeof t, "%s  --", label);
  else if (isnan(total) || total <= 0) snprintf(t, sizeof t, "%s  %.1f GB", label, used);
  else snprintf(t, sizeof t, "%s  %.1f / %.1f GB", label, used, total);
  frame.drawString(t, 4, y);
  int bx = 160, bw = SCREEN_W - bx - 6;
  frame.drawRect(bx, y + 3, bw, 10, 0x4208);
  if (!isnan(used) && total > 0) frame.fillRect(bx + 1, y + 4, (int)((bw - 2) * constrain(used / total, 0.0f, 1.0f)), 8, c);
}

void draw(uint32_t now) {
  const HostStats &s = hostStats();
  bool live = hostLinkAlive(now);
  frame.fillSprite(TFT_BLACK);
  char title[40], right[24];
  snprintf(title, sizeof title, "PC  %s", s.host[0] ? s.host : "");
  snprintf(right, sizeof right, "%spg 1/%d", live ? "live  " : s.valid ? "no data  " : "", pageCount());
  drawHeader(title, right, live ? TFT_GREENYELLOW : TFT_DARKGREY);
  if (!s.valid) {
    frame.setTextFont(2);
    frame.setTextColor(TFT_LIGHTGREY);
    frame.drawString("No data from the computer yet.", 8, 46);
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString("Run the HomeWatch companion on it", 8, 70);
    frame.drawString("(companion\\install-companion.ps1, once per PC).", 8, 86);
    pushFrame();
    return;
  }
  static float hc[HOST_HISTORY], hg[HOST_HISTORY], hm[HOST_HISTORY];
  int n = hostHistory(hc, hg, hm, HOST_HISTORY);
  char extra[32] = "";
  uint16_t extraColor = TFT_DARKGREY;
  bool slowed = s.heatLimit > 0 && s.heatLimit < 100;
  if (slowed) snprintf(extra, sizeof extra, "HOT: %d%%", s.heatLimit), extraColor = TFT_ORANGE;
  else if (!isnan(s.ghz)) snprintf(extra, sizeof extra, "%.1f GHz", s.ghz);
  else if (s.cores) snprintf(extra, sizeof extra, "%d cores", s.cores);
  tile(0, 160, "CPU", s.cpu, extra, hc, n, extraColor);
  extra[0] = 0;
  if (!isnan(s.gtemp)) snprintf(extra, sizeof extra, "%.0f %c", shownTemp(s.gtemp), tempUnit());
  else if (s.gname[0]) snprintf(extra, sizeof extra, "%s", s.gname);
  tile(160, 160, "GPU", s.gpu, extra, hg, n);
  bar(68, "RAM", s.memUsed, s.memTotal, TFT_SKYBLUE);
  bar(86, "VRAM", s.vramUsed, s.vramTotal, TFT_VIOLET);

  frame.setTextFont(2);
  frame.setTextColor(TFT_LIGHTGREY);
  char down[16], up[16], line[96], upt[16];
  fmtRate(down, sizeof down, s.netDown);
  fmtRate(up, sizeof up, s.netUp);
  fmtDuration(upt, sizeof upt, s.uptimeS);
  snprintf(line, sizeof line, "Net down %s  up %s  Disk %s%%", down, up, isnan(s.disk) ? "-" : String((int)s.disk).c_str());
  drawClipped(line, 4, 106, SCREEN_W - 8);
  char temp[24] = "";
  if (!isnan(s.caseTemp)) snprintf(temp, sizeof temp, "Case %.0f %c   ", shownTemp(s.caseTemp), tempUnit());
  if (s.batPct >= 0) snprintf(line, sizeof line, "Battery %d%%%s   %sUp %s", s.batPct, s.charging ? " charging" : "", temp, upt);
  else snprintf(line, sizeof line, "%sUp %s", temp, upt);
  frame.setTextColor(slowed ? TFT_ORANGE : TFT_LIGHTGREY);
  drawClipped(line, 4, 122, SCREEN_W - 8);
  frame.setTextColor(TFT_LIGHTGREY);
  char top[96] = "Busiest:";
  for (int i = 0; i < s.topCount; i++) {
    char one[32];
    snprintf(one, sizeof one, "  %s %.0f%%", s.topName[i], s.topCpu[i]);
    strlcat(top, one, sizeof top);
  }
  frame.setTextColor(TFT_DARKGREY);
  drawClipped(top, 4, 140, SCREEN_W - 8);
  if (!live) {  // keep the last numbers, dimmed by a note
    frame.setTextColor(TFT_ORANGE);
    char d[16];
    fmtDuration(d, sizeof d, (now - s.receivedMs) / 1000);
    snprintf(line, sizeof line, "no data for %s: is the companion running?", d);
    drawClipped(line, 4, 154, SCREEN_W - 8);
  }
  pushFrame();
}

// ---- the process list ----
void fmtMem(char *out, size_t n, uint32_t mb) {
  if (mb >= 1024) snprintf(out, n, "%.1f GB", mb / 1024.0f);
  else snprintf(out, n, "%lu MB", (unsigned long)mb);
}

void fmtCpu(char *out, size_t n, float pct) {  // "0", "3.2%", "14%"
  if (pct < 0.05f) snprintf(out, n, "0");
  else if (pct < 9.95f) snprintf(out, n, "%.1f%%", pct);
  else snprintf(out, n, "%.0f%%", pct);
}

void drawProcs(uint32_t now) {
  const ProcList &p = hostProcs(procsByMem);
  bool live = hostLinkAlive(now);
  bool fresh = live && p.receivedMs && now - p.receivedMs < 10000;
  frame.fillSprite(TFT_BLACK);
  char right[32], page[12];
  snprintf(page, sizeof page, "pg %d/%d", pageCount(), pageCount());
  if (p.receivedMs) snprintf(right, sizeof right, "%d running  %s", p.total, page);
  else snprintf(right, sizeof right, "%s", page);
  drawHeader(procsByMem ? "Processes by RAM" : "Processes by CPU", right, fresh ? TFT_GREENYELLOW : TFT_DARKGREY);

  frame.setTextDatum(TL_DATUM);
  if (!p.count) {
    frame.setTextFont(2);
    frame.setTextColor(TFT_LIGHTGREY);
    if (!live) {
      frame.drawString("No data from the computer.", 8, 46);
      frame.setTextColor(TFT_DARKGREY);
      frame.drawString("Is the HomeWatch companion running?", 8, 70);
    } else {
      frame.drawString("Waiting for the process list...", 8, 46);
      frame.setTextColor(TFT_DARKGREY);
      frame.drawString("It comes every 3 seconds. If it never does,", 8, 70);
      frame.drawString("update the companion: run", 8, 86);
      frame.drawString("companion\\install-companion.ps1 again.", 8, 102);
    }
    drawHints(nullptr, procsByMem ? "next, hold: by CPU" : "next, hold: by RAM");
    pushFrame();
    return;
  }

  // Column labels; the one the list is sorted by in white.
  const int cpuRight = 236, memRight = SCREEN_W - 6;
  frame.setTextFont(1);
  frame.setTextColor(TFT_DARKGREY);
  frame.drawString("Program (processes)", 4, 21);
  frame.setTextDatum(TR_DATUM);
  frame.setTextColor(procsByMem ? TFT_DARKGREY : TFT_WHITE);
  frame.drawString("CPU", cpuRight, 21);
  frame.setTextColor(procsByMem ? TFT_WHITE : TFT_DARKGREY);
  frame.drawString("RAM", memRight, 21);

  frame.setTextFont(2);
  for (int i = 0; i < p.count; i++) {
    int y = 30 + i * 15;
    char name[32], cpu[12], mem[12];
    if (p.procs[i] > 1) snprintf(name, sizeof name, "%s (%u)", p.name[i], (unsigned)p.procs[i]);
    else snprintf(name, sizeof name, "%s", p.name[i]);
    fmtCpu(cpu, sizeof cpu, p.cpu[i]);
    fmtMem(mem, sizeof mem, p.mb[i]);
    frame.setTextDatum(TL_DATUM);
    frame.setTextColor(fresh ? TFT_LIGHTGREY : TFT_DARKGREY);
    drawClipped(name, 4, y, cpuRight - 50);
    frame.setTextDatum(TR_DATUM);
    frame.setTextColor(!fresh ? TFT_DARKGREY : p.cpu[i] < 0.05f ? TFT_DARKGREY : loadColour(p.cpu[i]));
    frame.drawString(cpu, cpuRight, y);
    frame.setTextColor(fresh ? TFT_SKYBLUE : TFT_DARKGREY);
    frame.drawString(mem, memRight, y);
  }
  frame.setTextDatum(TL_DATUM);

  if (!live) {  // keep the last list, dimmed, with a note where the hints go
    char d[16], line[64];
    fmtDuration(d, sizeof d, (now - p.receivedMs) / 1000);
    snprintf(line, sizeof line, "no data for %s: is the companion running?", d);
    frame.setTextColor(TFT_ORANGE);
    drawClipped(line, 4, SCREEN_H - 16, SCREEN_W - 8);
  } else {
    drawHints(nullptr, procsByMem ? "next, hold: by CPU" : "next, hold: by RAM");
  }
  pushFrame();
}

void enter() {
  lastDrawMs = 0;
  announced = false;
  pg = 0;
  procsView = false;
  healthBuiltMs = 0;
  Serial.println("[screen] PC dashboard");
}

void tick(uint32_t now, const Input &in) {
  const HostStats &s = hostStats();
  buildHealth(now);
  if (in.lowerShort) {  // live stats -> health pages -> processes -> live stats
    if (procsView) procsView = false, pg = 0;
    else if (pg == healthPages) procsView = true;
    else pg++;
    lastDrawMs = 0;
    if (procsView) procsAnnounced = false;
    Serial.printf("[ui] PC dashboard: page %d/%d%s\n", procsView ? pageCount() : pg + 1, pageCount(),
                  procsView ? (procsByMem ? " (processes by RAM)" : " (processes by CPU)") : "");
  }
  if (procsView) {
    if (in.lowerLong) {
      procsByMem = !procsByMem;
      lastDrawMs = 0;
      procsAnnounced = false;
      Serial.printf("[ui] PC dashboard: processes by %s\n", procsByMem ? "RAM" : "CPU");
    }
    const ProcList &p = hostProcs(procsByMem);
    if (p.count && !procsAnnounced) {
      procsAnnounced = true;
      Serial.printf("[screen] PC processes by %s: %d running; top:", procsByMem ? "RAM" : "CPU", p.total);
      for (int i = 0; i < p.count && i < 3; i++)
        Serial.printf(" %s(%u) %.1f%% %lu MB;", p.name[i], (unsigned)p.procs[i], p.cpu[i], (unsigned long)p.mb[i]);
      Serial.println();
    }
    if (p.receivedMs != procsSeen || now - lastDrawMs >= 1000) {
      procsSeen = p.receivedMs;
      lastDrawMs = now;
      drawProcs(now);
    }
    return;
  }
  if (pg > 0) {
    if (now - lastDrawMs >= 1000 || healthBuiltMs == now) {
      lastDrawMs = now;
      drawHealth();
    }
    return;
  }
  if (s.receivedMs != lastDataSeen || now - lastDrawMs >= 500) {
    if (s.valid && !announced) {
      announced = true;
      Serial.printf("[screen] PC dashboard: %s, CPU %.0f%% at %.1f GHz, RAM %.1f/%.1f GB, GPU %.0f%%, case %.0f %c, "
                    "heat limit %d%%, GPU temp %.0f %c\n",
                    s.host, s.cpu, s.ghz, s.memUsed, s.memTotal, s.gpu, shownTemp(s.caseTemp), tempUnit(), s.heatLimit,
                    shownTemp(s.gtemp), tempUnit());
    }
    lastDataSeen = s.receivedMs;
    lastDrawMs = now;
    draw(now);
  }
}

}  // namespace

const Page pcPage = {"PC dashboard", enter, [] {}, tick, PAGE_MAIN};
