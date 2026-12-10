// PC dashboard: live CPU, GPU, memory, network and disk of the computer the
// board is plugged into, sent once a second by the HomeWatch companion.
// Temperatures: the GPU's (NVIDIA cards, via nvidia-smi), and the "case"
// temperature: Windows' thermal zones, which ordinary programs can read
// (a sensor in the case, slower and cooler than the CPU itself; the CPU's
// own temperature needs a driver with admin rights). The CPU tile shows its
// speed now, or "slowed by heat" when the zones hold it back.
//
// The pages, in order (the owner, 2026-12-07): the live stats, the processes,
// Internet health, Data use and Network info (the same pages the Tools section
// had), the PC health pages, the desk plant. The live page shows a small plant
// that grows with the desk plant.
//
// PC health, from the companion's check every 10 minutes:
// free space on each drive, each disk's own health verdict, the laptop
// battery's wear, a restart Windows is waiting for, days since the last
// restart. Whole findings only on each page.
//
// Last: the desk plant, a potted plant that grows while the PC is busy
// (its CPU use adds up, counted while this dashboard is showing) and rests
// while it's idle; it droops and browns when the PC runs hot for a long while
// (the case temperature, or heat slowing the CPU) and recovers when it cools.
// Its growth is kept in flash (Preferences "pcplant", key "growth": busy
// seconds), saved at most every 10 minutes and when leaving it.
//
// Page 2: the PC's programs, grouped by name like Task Manager, with their
// CPU and memory (Task Manager's "Memory" column), the busiest first or the
// biggest first. From the companion's "@procs" lines every 3 s.
//   lower tap: next page (the header shows "pg 1/4"); on Network info it
//              scrolls first, and goes on from its last screen
//   lower hold (process list): sort by CPU / by RAM
//   lower hold (Internet health): its graph: internet / router
//   lower hold (Data use): this network is / isn't a hotspot
//   lower hold (Network info): back up a line

#include "pages.h"
#include "display.h"
#include "hostlink.h"
#include "report.h"
#include "settings.h"  // temperature unit
#include "tools.h"     // inetPage, dataPage
#include <Preferences.h>

namespace {

uint32_t lastDrawMs = 0, lastDataSeen = 0;
bool announced = false;

// ---- PC health pages ----
constexpr int MAX_PAGES = 16;
int pg = 0;  // 0 live stats, 1.. health pages
Report health;
uint32_t healthSeen = 0, healthBuiltMs = 0;
int healthStart[MAX_PAGES], healthPages = 1;

// ---- the process list (next to last) ----
bool procsView = false;   // showing it (kept apart from pg: the health page count changes)
bool procsByMem = false;  // sorted by memory instead of CPU
uint32_t procsSeen = 0;
bool procsAnnounced = false;

// ---- the desk plant (the last page) ----
bool plantView = false;
uint32_t plantLastMs = 0;   // when the last sample was counted
uint32_t plantTickMs = 0, plantAwayMs = 0;  // last tick of this page; time spent on other pages since
uint32_t plantSaveMs = 0;   // when it was last saved
uint32_t plantDrawSeen = 0;
uint32_t plantSampleSeen = 0;
float plantGrowth = 0;      // busy seconds: each second adds the CPU's use / 100
uint32_t plantSaved = 0;    // what flash holds
bool plantLoaded = false;
float plantCpuAvg = 0;      // smoothed CPU use, for the caption
int plantHeat = 0;          // heat stress, seconds: +1 a second while hot, -2 while cool
uint32_t plantHotRunS = 0;  // how long it's been hot without a break
float plantHotTemp = NAN;   // the case temperature then

// Stage k from this many busy minutes on: seed, sprout, 2 leaves ... full bloom.
const uint16_t PLANT_STAGE_MIN[] = {0, 1, 3, 7, 15, 30, 50, 80, 120};
constexpr int PLANT_STAGES = sizeof PLANT_STAGE_MIN / sizeof PLANT_STAGE_MIN[0];
const char *const PLANT_STAGE_NAME[PLANT_STAGES] = {"seed", "sprout", "seedling", "young plant", "leafy plant",
                                                     "budding", "first flower", "flowering", "full bloom"};
constexpr float PLANT_MAX = 200 * 60;  // stop counting a bit past full bloom
constexpr int HEAT_DROOP = 600;        // 10 minutes hot: droops
constexpr int HEAT_BROWN = 1200;       // 20 minutes: browns at the edges
constexpr int HEAT_MAX = 2400;

float hc[HOST_HISTORY], hg[HOST_HISTORY], hm[HOST_HISTORY];  // the live page's graphs (and the plant's catch-up)

// After the desk plant: other pages shown inside the dashboard, in this order.
enum Extra { EX_NONE, EX_INET, EX_DATA, EX_NET, EX_COUNT };
int extra = EX_NONE, startExtra = EX_NONE;
char mainLabel[12];  // the header's main-page label ("4/6"); an extra page shows "pg 5/7" there instead
const Page *extraPage(int e) { return e == EX_INET ? &inetPage : e == EX_DATA ? &dataPage : &netInfoPage; }

// live stats, processes, the three extras, health pages, desk plant
int pageCount() { return healthPages + 6; }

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
  snprintf(page, sizeof page, "pg %d/%d", 5 + pg, pageCount());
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

void drawMiniPlant(int cx, int soil, bool asleep);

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
    drawMiniPlant(SCREEN_W - 12, SCREEN_H - 9, true);
    pushFrame();
    return;
  }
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
  drawClipped(top, 4, 140, SCREEN_W - 30);  // the little plant sits in the corner
  if (!live) {  // keep the last numbers, dimmed by a note
    frame.setTextColor(TFT_ORANGE);
    char d[16];
    fmtDuration(d, sizeof d, (now - s.receivedMs) / 1000);
    snprintf(line, sizeof line, "no data for %s: is the companion running?", d);
    drawClipped(line, 4, 154, SCREEN_W - 30);
  }
  drawMiniPlant(SCREEN_W - 12, SCREEN_H - 9, !live);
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
  snprintf(page, sizeof page, "pg 2/%d", pageCount());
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

// ---- the desk plant ----
void plantLoad() {
  if (plantLoaded) return;
  plantLoaded = true;
  Preferences p;
  p.begin("pcplant", true);
  plantSaved = p.getUInt("growth", 0);
  p.end();
  plantGrowth = min((float)plantSaved, PLANT_MAX);
  plantSaveMs = millis();
}

// Saved when it changed, at most every 10 minutes (force: now, e.g. leaving the page).
void plantSave(uint32_t now, bool force) {
  if (!plantLoaded) return;
  uint32_t g = (uint32_t)plantGrowth;
  if (g == plantSaved || (!force && now - plantSaveMs < 600000)) return;
  Preferences p;
  p.begin("pcplant", false);
  p.putUInt("growth", g);
  p.end();
  plantSaved = g;
  plantSaveMs = now;
  Serial.printf("[plant] saved %lu busy seconds\n", (unsigned long)g);
}

// Each new sample from the PC (once a second): CPU use adds growth, heat adds stress.
void plantSample(uint32_t now) {
  uint32_t awayMs = plantTickMs ? now - plantTickMs : 0;  // this dashboard wasn't showing for that long
  plantTickMs = now;
  if (awayMs > 3000) plantAwayMs += awayMs;
  const HostStats &s = hostStats();
  if (!s.valid || s.receivedMs == plantSampleSeen || !hostLinkAlive(now)) return;
  plantSampleSeen = s.receivedMs;
  plantLoad();
  if (plantLastMs && plantAwayMs) {  // back from another page: the last 2 minutes are still in the history
    int n = hostHistory(hc, hg, hm, HOST_HISTORY);
    int gap = min((int)(min(plantAwayMs, now - plantLastMs) / 1000) - 1, n - 1);  // the newest is counted below
    for (int i = n - 1 - gap; i >= 0 && i < n - 1; i++)
      if (!isnan(hc[i])) plantGrowth += hc[i] / 100;
  }
  plantAwayMs = 0;
  plantLastMs = now;
  if (!isnan(s.cpu)) {
    plantGrowth += s.cpu / 100;
    plantCpuAvg += (s.cpu - plantCpuAvg) * 0.1f;
  }
  plantGrowth = min(plantGrowth, PLANT_MAX);
  bool hot = (!isnan(s.caseTemp) && s.caseTemp >= 80) || (s.heatLimit > 0 && s.heatLimit < 100);
  if (hot) {
    plantHeat = min(HEAT_MAX, plantHeat + 1);
    plantHotRunS++;
    plantHotTemp = s.caseTemp;
  } else {
    plantHeat = max(0, plantHeat - 2);
    plantHotRunS = 0;
  }
  plantSave(now, false);
}

int plantStage() {
  float m = plantGrowth / 60;
  int k = 0;
  while (k + 1 < PLANT_STAGES && m >= PLANT_STAGE_MIN[k + 1]) k++;
  return k;
}

uint16_t mix565(uint16_t a, uint16_t b, float t) {  // a to b, t 0..1
  int ar = (a >> 11) & 31, ag = (a >> 5) & 63, ab = a & 31;
  int br = (b >> 11) & 31, bg = (b >> 5) & 63, bb = b & 31;
  return ((int)(ar + (br - ar) * t) << 11) | ((int)(ag + (bg - ag) * t) << 5) | (int)(ab + (bb - ab) * t);
}

// The plant is drawn on a grid of 2x2 pixels: x across from the stem's foot,
// y up from the soil (0 = just above it).
constexpr int PLANT_X = 70, PLANT_SOIL = 126;
float plantDim = 1;  // 0.45 while asleep
void plantPx(int gx, int gy, uint16_t c) {
  if (plantDim < 1) c = mix565(TFT_BLACK, c, plantDim);
  frame.fillRect(PLANT_X + gx * 2, PLANT_SOIL - (gy + 1) * 2, 2, 2, c);
}

// A leaf at the stem point (x, y), to the right (dir 1) or left (-1); drooping ones hang down.
void plantLeaf(int x, int y, int dir, bool droop, uint16_t c, uint16_t tip) {
  static const char *const UP[3] = {"..##", ".###", "##.."};    // top row first
  static const char *const DOWN[3] = {"##..", ".###", "..##"};
  const char *const *rows = droop ? DOWN : UP;
  for (int r = 0; r < 3; r++)
    for (int cx = 0; cx < 4; cx++) {
      if (rows[r][cx] != '#') continue;
      int gy = droop ? y - r : y + 2 - r;
      int gx = dir > 0 ? x + 1 + cx : x - 1 - cx;
      plantPx(gx, gy, cx == 3 ? tip : c);
    }
}

void plantFlower(int x, int y, uint16_t petal) {  // centred on (x, y)
  static const char *const F[5] = {"..P..", ".PPP.", "PPCPP", ".PPP.", "..P.."};
  for (int r = 0; r < 5; r++)
    for (int c = 0; c < 5; c++)
      if (F[r][c] != '.') plantPx(x - 2 + c, y + 2 - r, F[r][c] == 'C' ? TFT_YELLOW : petal);
}

void drawPlantArt(uint32_t now, int stage, bool asleep, bool growing) {
  plantDim = asleep ? 0.45f : 1;
  float droop = constrain((plantHeat - HEAT_DROOP / 2) / (float)(HEAT_BROWN - HEAT_DROOP / 2), 0.0f, 1.0f);
  float brown = constrain((plantHeat - HEAT_BROWN) / (float)(HEAT_MAX - HEAT_BROWN), 0.0f, 0.7f);
  const uint16_t green = rgb565(80, 180, 60), stemC = rgb565(50, 130, 45), dry = rgb565(150, 105, 40);
  uint16_t leafC = mix565(green, dry, brown), tipC = mix565(green, dry, min(1.0f, brown * 1.6f));
  uint16_t stemCol = mix565(stemC, dry, brown * 0.7f);
  uint16_t petal = mix565(rgb565(240, 110, 170), dry, brown);

  // The pot: rim, body, soil.
  uint16_t clay = rgb565(190, 95, 55), clayDark = rgb565(140, 65, 35);
  if (asleep) clay = mix565(TFT_BLACK, clay, 0.45f), clayDark = mix565(TFT_BLACK, clayDark, 0.45f);
  frame.fillRect(PLANT_X - 30, PLANT_SOIL, 62, 7, clay);
  frame.fillRect(PLANT_X - 30, PLANT_SOIL + 6, 62, 1, clayDark);
  for (int y = 0; y < 26; y += 2) {
    int half = 26 - y * 6 / 26;
    frame.fillRect(PLANT_X + 1 - half, PLANT_SOIL + 7 + y, half * 2, 2, clay);
  }
  frame.fillRect(PLANT_X - 18, PLANT_SOIL + 12, 4, 14, clayDark);  // a shadow down one side
  frame.fillRect(PLANT_X - 28, PLANT_SOIL - 2, 58, 2, mix565(TFT_BLACK, rgb565(90, 55, 30), plantDim));

  if (stage == 0) {  // just a seed in the soil
    plantPx(0, 0, rgb565(120, 80, 40));
    plantPx(1, 0, rgb565(120, 80, 40));
  } else {
    static const uint8_t HEIGHT[PLANT_STAGES] = {0, 4, 8, 12, 16, 20, 24, 27, 30};
    static const uint8_t PAIRS[PLANT_STAGES] = {0, 0, 1, 2, 2, 3, 3, 4, 4};
    int h = HEIGHT[stage];
    int sway = growing && !asleep && (now / 700) % 2 ? 1 : 0;
    auto offsetAt = [&](int y) {  // how far the stem leans at height y
      float t = (float)y / h;
      return (int)lroundf(droop * h * 0.6f * t * t + sway * t);
    };
    for (int y = 0; y < h; y++) plantPx(offsetAt(y), y, stemCol);
    bool hanging = droop > 0.5f;
    for (int i = 0; i < PAIRS[stage]; i++) {
      int y = 3 + i * 6;
      if (y >= h - 2) break;
      int x = offsetAt(y);
      plantLeaf(x, y, 1, hanging, leafC, tipC);
      plantLeaf(x, y + 2, -1, hanging, leafC, tipC);
      if ((stage == 7 && i == 1) || (stage == 8 && i >= 1))  // flowers at the leaf tips
        plantFlower(x + (i % 2 ? -6 : 6), y + (hanging ? -2 : 4), petal);
    }
    int topX = offsetAt(h - 1), topY = h - 1;
    if (stage <= 4) {  // two small leaves at the tip
      plantPx(topX - 1, topY + 1, leafC);
      plantPx(topX + 1, topY + 1, leafC);
      plantPx(topX - 2, topY + 2, tipC);
      plantPx(topX + 2, topY + 2, tipC);
    } else if (stage == 5) {  // a bud
      plantPx(topX, topY + 1, leafC);
      plantPx(topX, topY + 2, petal);
      plantPx(topX + 1, topY + 2, petal);
      plantPx(topX, topY + 3, petal);
    } else {
      plantFlower(topX, topY + 3, petal);
    }
  }
  if (asleep) {  // z z z
    frame.setTextFont(2);
    frame.setTextDatum(TL_DATUM);
    frame.setTextColor(TFT_DARKGREY);
    int bob = (now / 800) % 2;
    frame.drawString("z", PLANT_X + 22, 70 - bob);
    frame.drawString("Z", PLANT_X + 32, 56 + bob);
  }
}

// A little plant for the live page's corner: the desk plant's stage, 1 px a
// pixel. soil is the pot's top edge; about 24 px tall when in flower.
void drawMiniPlant(int cx, int soil, bool asleep) {
  plantLoad();
  int stage = plantStage();
  float dim = asleep ? 0.45f : 1;
  float brown = constrain((plantHeat - HEAT_BROWN) / (float)(HEAT_MAX - HEAT_BROWN), 0.0f, 0.7f);
  bool hanging = plantHeat > HEAT_DROOP;
  auto c = [&](uint16_t col) { return dim < 1 ? mix565(TFT_BLACK, col, dim) : col; };
  const uint16_t dry = rgb565(150, 105, 40);
  uint16_t leaf = c(mix565(rgb565(80, 180, 60), dry, brown)), stem = c(mix565(rgb565(50, 130, 45), dry, brown * 0.7f));
  uint16_t petal = c(mix565(rgb565(240, 110, 170), dry, brown)), clay = c(rgb565(190, 95, 55));
  frame.fillRect(cx - 6, soil, 13, 2, clay);  // the pot
  for (int y = 0; y < 6; y++) frame.fillRect(cx - 5 + y / 3, soil + 2 + y, 11 - (y / 3) * 2, 1, clay);
  if (stage == 0) {
    frame.fillRect(cx, soil - 1, 2, 1, c(rgb565(120, 80, 40)));
    return;
  }
  static const uint8_t H[PLANT_STAGES] = {0, 3, 5, 7, 9, 11, 13, 14, 15};
  static const uint8_t PAIRS[PLANT_STAGES] = {0, 0, 1, 1, 2, 2, 3, 3, 3};
  int h = H[stage], top = soil - h;
  frame.drawFastVLine(cx, top, h, stem);
  for (int i = 0; i < PAIRS[stage]; i++) {
    int y = soil - 3 - i * 4;
    if (y <= top + 1) break;
    int dy = hanging ? 1 : -1;  // leaf tips up, or hanging when it's been hot
    frame.drawPixel(cx + 1, y, leaf), frame.drawPixel(cx + 2, y, leaf), frame.drawPixel(cx + 3, y + dy, leaf);
    frame.drawPixel(cx - 1, y - 1, leaf), frame.drawPixel(cx - 2, y - 1, leaf), frame.drawPixel(cx - 3, y - 1 + dy, leaf);
    if (stage == 8 && i == 1) frame.fillRect(cx + 3, y - 2, 2, 2, petal);
  }
  if (stage <= 4) {
    frame.drawPixel(cx - 1, top, leaf), frame.drawPixel(cx + 1, top, leaf);
  } else if (stage == 5) {
    frame.fillRect(cx, top - 2, 1, 2, petal);
  } else {  // a flower: petals round a yellow middle
    frame.fillRect(cx - 1, top - 3, 3, 3, petal);
    frame.drawPixel(cx, top - 4, petal), frame.drawPixel(cx, top, petal);
    frame.drawPixel(cx - 2, top - 2, petal), frame.drawPixel(cx + 2, top - 2, petal);
    frame.drawPixel(cx, top - 2, c(TFT_YELLOW));
  }
}

void drawPlant(uint32_t now) {
  plantLoad();
  const HostStats &s = hostStats();
  bool live = hostLinkAlive(now);
  int stage = plantStage();
  bool growing = live && plantCpuAvg >= 25;
  frame.fillSprite(TFT_BLACK);
  char right[24];
  snprintf(right, sizeof right, "pg %d/%d", pageCount(), pageCount());
  drawHeader("Desk plant", right, live ? TFT_GREENYELLOW : TFT_DARKGREY);
  drawPlantArt(now, stage, !live, growing);

  // Why it looks the way it does.
  const int tx = 150, tw = SCREEN_W - tx - 4;
  char line[48];
  uint16_t c;
  if (!live) snprintf(line, sizeof line, "asleep"), c = TFT_DARKGREY;
  else if (plantHeat >= HEAT_DROOP / 2 && plantHotRunS) {
    char d[16];
    fmtDuration(d, sizeof d, plantHotRunS - plantHotRunS % 60);
    if (!isnan(plantHotTemp))
      snprintf(line, sizeof line, "too hot: %.0f %c for %s", shownTemp(plantHotTemp), tempUnit(),
               plantHotRunS < 60 ? "a while" : d);
    else snprintf(line, sizeof line, "too hot: CPU held to %d%%", s.heatLimit);
    c = TFT_ORANGE;
  } else if (plantHeat >= HEAT_DROOP / 2) snprintf(line, sizeof line, "cooling off: perking up"), c = TFT_YELLOW;
  else if (growing) snprintf(line, sizeof line, "growing: the PC is busy"), c = TFT_GREENYELLOW;
  else snprintf(line, sizeof line, "resting: the PC is idle"), c = TFT_LIGHTGREY;
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);
  frame.setTextColor(c);
  drawClipped(line, tx, 26, tw);
  if (!live) {
    frame.setTextColor(TFT_LIGHTGREY);
    drawClipped("No data from the PC", tx, 42, tw);
  }

  // How grown, and how far to the next stage.
  frame.setTextColor(TFT_WHITE);
  snprintf(line, sizeof line, "%s (%d/%d)", PLANT_STAGE_NAME[stage], stage + 1, PLANT_STAGES);
  drawClipped(line, tx, 64, tw);
  int bw = tw - 4;
  frame.drawRect(tx, 84, bw, 8, 0x4208);
  frame.setTextColor(TFT_DARKGREY);
  if (stage + 1 < PLANT_STAGES) {
    float from = PLANT_STAGE_MIN[stage] * 60.0f, to = PLANT_STAGE_MIN[stage + 1] * 60.0f;
    float t = constrain((plantGrowth - from) / (to - from), 0.0f, 1.0f);
    frame.fillRect(tx + 1, 85, (int)((bw - 2) * t), 6, rgb565(80, 180, 60));
    int left = (int)ceilf((to - plantGrowth) / 60);
    snprintf(line, sizeof line, "next: %d busy min", max(1, left));
  } else {
    frame.fillRect(tx + 1, 85, bw - 2, 6, rgb565(240, 110, 170));
    snprintf(line, sizeof line, "fully grown");
  }
  drawClipped(line, tx, 96, tw);
  if (live) {
    char temp[16] = "";
    if (!isnan(s.caseTemp)) snprintf(temp, sizeof temp, "  case %.0f %c", shownTemp(s.caseTemp), tempUnit());
    snprintf(line, sizeof line, "CPU %.0f%%%s", isnan(s.cpu) ? 0.0f : s.cpu, temp);
    drawClipped(line, tx, 116, tw);
  }
  drawHints(nullptr, "next page");
  pushFrame();
}

void plantOpened(uint32_t now) {
  plantLoad();
  int st = plantStage();
  Serial.printf("[screen] PC desk plant: %s (%d/%d), %.1f busy min, CPU avg %.0f%%, heat %d s%s\n",
                PLANT_STAGE_NAME[st], st + 1, PLANT_STAGES, plantGrowth / 60, plantCpuAvg, plantHeat,
                hostLinkAlive(now) ? "" : ", no data (asleep)");
}

// The order (the owner, 2026-12-07): PC (live stats), processes, Internet health,
// Data use, Network info, the PC health pages, the desk plant.
int pageNo() {
  return plantView ? pageCount() : procsView ? 2 : extra ? 2 + extra : pg > 0 ? 5 + pg : 1;
}

void leaveExtra() {
  if (!extra) return;
  extraPage(extra)->leave();
  extra = EX_NONE;
  strlcpy(pageLabel, mainLabel, sizeof pageLabel);
}

void enterExtra(int e) {
  extra = e;
  snprintf(pageLabel, sizeof pageLabel, "pg %d/%d", pageNo(), pageCount());
  extraPage(e)->enter();
}

void logPage() {
  Serial.printf("[ui] PC dashboard: page %d/%d%s%s%s\n", pageNo(), pageCount(),
                procsView   ? (procsByMem ? " (processes by RAM)" : " (processes by CPU)")
                : plantView ? " (desk plant)"
                : extra     ? " ("
                            : "",
                extra ? extraPage(extra)->name : "", extra ? ")" : "");
}

void enter() {
  lastDrawMs = 0;
  announced = false;
  pg = 0;
  procsView = false;
  plantView = false;
  healthBuiltMs = 0;
  extra = EX_NONE;
  strlcpy(mainLabel, pageLabel, sizeof mainLabel);
  Serial.println("[screen] PC dashboard");
  if (startExtra) enterExtra(startExtra);
  startExtra = EX_NONE;
}

// Straight to one of the extra pages (EX_NONE: the live stats).
void showExtra(int e, uint32_t now) {
  leaveExtra();
  if (plantView) plantSave(now, true);
  plantView = procsView = false;
  pg = 0;
  lastDrawMs = 0;
  if (e) enterExtra(e);
  logPage();
}

void nextPage(uint32_t now) {
  lastDrawMs = 0;
  if (plantView) {  // desk plant -> back to the live stats
    plantView = false;
    plantSave(now, true);
  } else if (procsView) {
    procsView = false;
    enterExtra(EX_INET);
  } else if (extra) {
    int e = extra + 1;
    leaveExtra();
    if (e < EX_COUNT) enterExtra(e);
    else pg = 1;  // after Network info: the PC health pages
  } else if (pg > 0 && pg < healthPages) {
    pg++;
  } else if (pg > 0) {
    pg = 0;
    plantView = true;
  } else {
    procsView = true;
    procsAnnounced = false;
  }
  logPage();
  if (plantView) plantOpened(now);
}

void tick(uint32_t now, const Input &in) {
  // Every page of the dashboard has the PC page's header colour (the owner, 2026-12-07).
  struct HeaderColour {
    HeaderColour(uint16_t c) { headerColorOverride = c; }
    ~HeaderColour() { headerColorOverride = -1; }
  } headerColour(hostLinkAlive(now) ? TFT_GREENYELLOW : TFT_DARKGREY);
  const HostStats &s = hostStats();
  buildHealth(now);
  plantSample(now);
  bool netScroll = extra == EX_NET && !netInfoAtEnd();  // Network info: a tap scrolls it until its last screen
  if (in.lowerShort && !netScroll) nextPage(now);
  if (extra) {
    Input x = in;  // the dashboard keeps the lower tap; its own action moves to the hold where it was a tap
    if (extra == EX_INET) x.lowerShort = in.lowerLong, x.lowerLong = false;
    else if (!netScroll) x.lowerShort = false;
    extraPage(extra)->tick(now, x);
    return;
  }
  if (plantView) {
    const HostStats &h = hostStats();
    if (h.receivedMs != plantDrawSeen || now - lastDrawMs >= 700) {
      plantDrawSeen = h.receivedMs;
      lastDrawMs = now;
      drawPlant(now);
    }
    return;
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

void leave() {
  plantSave(millis(), true);
  if (extra) extraPage(extra)->leave();
  strlcpy(pageLabel, mainLabel, sizeof pageLabel);
}

}  // namespace

const Page pcPage = {"PC dashboard", enter, leave, tick, PAGE_MAIN};

// The desk plant grows from every PC reading, whatever page shows (runServices).
void pcPlantService(uint32_t nowMs) { plantSample(nowMs); }

// The hotspot data warning opens Data use, now inside the dashboard.
bool pcShowingDataUse() { return currentPage() == &pcPage && extra == EX_DATA; }
void pcOpenDataUse() {
  if (currentPage() == &pcPage) {
    alertOpen(&pcPage);  // wakes the screen
    if (extra != EX_DATA) showExtra(EX_DATA, millis());
    return;
  }
  startExtra = EX_DATA;
  alertOpen(&pcPage);
  startExtra = EX_NONE;
}
