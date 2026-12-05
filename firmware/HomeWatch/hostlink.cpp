#include "hostlink.h"
#include <ArduinoJson.h>
#include <new>  // std::nothrow
#include "display.h"  // printableCopy
#include "pages.h"
#include "security_pages.h"  // pcSecPage
#include "settings.h"
#include "tools.h"  // clockSetFromPc
#include "seclog.h"
#include "games.h"  // petNotify
#include "pack.h"   // the setup pack upload
#include "backup.h"

extern const Page claudePage;

namespace {

HostStats stats;
ProcList procsByCpu, procsByMem;
ClaudeView claude;
PcNet net;
PcSecurity sec;
InetState inet;
DataUse data;
struct UsageRow {
  char sid[7];
  uint64_t in, out;
};
UsageRow usage[12];  // [0] = "*", today's total
int usageCount = 0;
LanScan *lanPtr = nullptr;  // ~7 KB: in PSRAM, made on first use (keeps internal RAM free)
LanScan &lanRef() {
  if (!lanPtr) {
    void *m = heap_caps_calloc(1, sizeof(LanScan), MALLOC_CAP_SPIRAM);
    lanPtr = m ? new (m) LanScan() : new LanScan();
  }
  return *lanPtr;
}
// Findings per check, ~5 KB each: allocated on first use (PSRAM).
const char *const FIND_TOOLS[] = {"upnp", "ports", "tls", "dns", "expose", "vpn", "guest", "pcx", "karma", "focus", "health", "restore", "conns", "lanx"};
constexpr int FIND_TOOL_COUNT = sizeof(FIND_TOOLS) / sizeof(FIND_TOOLS[0]);
ActiveFindings *finds[FIND_TOOL_COUNT] = {};
void copyStr(char *out, size_t n, JsonVariantConst v);

ActiveFindings *findingsFor(const char *tool) {
  ActiveFindings **slot = nullptr;
  for (int i = 0; i < FIND_TOOL_COUNT; i++)
    if (!strcmp(tool, FIND_TOOLS[i])) slot = &finds[i];
  if (!slot) return nullptr;
  if (!*slot) {  // ~5 KB: in PSRAM
    void *m = heap_caps_calloc(1, sizeof(ActiveFindings), MALLOC_CAP_SPIRAM);
    *slot = m ? new (m) ActiveFindings() : new (std::nothrow) ActiveFindings();
  }
  return *slot;
}

void handleFind(const char *kind, JsonDocument &d) {
  ActiveFindings *f = findingsFor(d["tool"] | "");
  if (!f) return;
  f->updatedMs = millis();
  if (!strcmp(kind, "status")) {
    copyStr(f->state, sizeof f->state, d["state"]);
    copyStr(f->text, sizeof f->text, d["text"]);
    Serial.printf("[%s] %s: %s\n", (const char *)(d["tool"] | ""), f->state, f->text);
  } else if (!strcmp(kind, "start")) {
    f->count = 0;
    copyStr(f->key, sizeof f->key, d["key"]);
    strlcpy(f->state, "receiving", sizeof f->state);
  } else if (!strcmp(kind, "item")) {
    int i = d["i"] | -1;
    if (i < 0 || i >= FIND_MAX) return;
    f->mark[i] = d["m"] | 4;
    copyStr(f->line[i], sizeof f->line[0], d["t"]);
    if (i >= f->count) f->count = i + 1;
  } else if (!strcmp(kind, "done")) {
    f->tookMs = d["ms"] | 0u;
    strlcpy(f->state, "done", sizeof f->state);
    Serial.printf("[%s] done: %d findings, %lu ms\n", (const char *)(d["tool"] | ""), f->count, (unsigned long)f->tookMs);
    for (int i = 0; i < f->count; i++) Serial.printf("[%s]   %d %s\n", (const char *)(d["tool"] | ""), f->mark[i], f->line[i]);
  }
}
uint32_t lastDataMs = 0;
float histCpu[HOST_HISTORY], histGpu[HOST_HISTORY], histMem[HOST_HISTORY];
int histHead = 0, histCount = 0;

// Titles arrive separately from events (and possibly before a session's
// first event), so they get their own small table.
struct SessionTitle {
  char sid[7];
  char title[49];
  uint32_t atMs;
} titles[16];

float numOr(JsonVariantConst v, float def = NAN) { return v.is<float>() ? v.as<float>() : def; }
void copyStr(char *out, size_t n, JsonVariantConst v) { printableCopy(out, n, v | ""); }

void handleSys(JsonDocument &d) {
  HostStats &s = stats;
  s.valid = true;
  s.receivedMs = millis();
  if (d["host"].is<const char *>()) copyStr(s.host, sizeof s.host, d["host"]);
  s.cpu = numOr(d["cpu"]);
  s.cores = d["cores"] | 0;
  s.ghz = numOr(d["ghz"]);
  s.caseTemp = numOr(d["tz"]);
  s.heatLimit = d["thr"].is<int>() ? d["thr"].as<int>() : -1;
  s.memUsed = numOr(d["mem"][0]);
  s.memTotal = numOr(d["mem"][1]);
  s.gpu = numOr(d["gpu"]);
  copyStr(s.gname, sizeof s.gname, d["gname"]);
  s.vramUsed = numOr(d["vram"][0]);
  s.vramTotal = numOr(d["vram"][1]);
  s.gtemp = numOr(d["gtemp"]);
  s.netDown = numOr(d["net"][0]);
  s.netUp = numOr(d["net"][1]);
  s.disk = numOr(d["disk"]);
  s.batPct = d["bat"][0].is<int>() ? d["bat"][0].as<int>() : -1;
  s.charging = (d["bat"][1] | 0) == 1;
  s.uptimeS = d["up"] | 0u;
  s.locked = (d["lock"] | 0) == 1;
  s.topCount = 0;
  for (JsonArrayConst t : d["top"].as<JsonArrayConst>()) {
    if (s.topCount >= 3) break;
    copyStr(s.topName[s.topCount], sizeof s.topName[0], t[0]);
    s.topCpu[s.topCount++] = numOr(t[1], 0);
  }
  histCpu[histHead] = s.cpu;
  histGpu[histHead] = s.gpu;
  histMem[histHead] = (s.memTotal > 0) ? 100 * s.memUsed / s.memTotal : NAN;
  histHead = (histHead + 1) % HOST_HISTORY;
  if (histCount < HOST_HISTORY) histCount++;
}

// @procs {"by":"cpu"|"mem","n":312,"l":[[name, cpu %, MB, processes], ...]}
void handleProcs(JsonDocument &d) {
  ProcList &p = strcmp(d["by"] | "", "mem") ? procsByCpu : procsByMem;
  p.receivedMs = millis();
  if (!p.receivedMs) p.receivedMs = 1;
  p.total = d["n"] | 0;
  p.count = 0;
  for (JsonArrayConst t : d["l"].as<JsonArrayConst>()) {
    if (p.count >= PROC_ROWS) break;
    copyStr(p.name[p.count], sizeof p.name[0], t[0]);
    p.cpu[p.count] = numOr(t[1], 0);
    p.mb[p.count] = t[2] | 0u;
    p.procs[p.count] = constrain(t[3] | 1, 1, 9999);
    p.count++;
  }
}

// The slot for this session id, or a new one: a free slot, else the one least
// worth keeping (not listed any more, not waiting for you, quietest).
ClaudeSession &sessionFor(const char *sid, uint32_t now) {
  ClaudeSession *pick = nullptr;
  auto keep = [now](const ClaudeSession &s) {
    return (claudeSessionActive(s, now) ? 2 : 0) + (s.state == CLAUDE_WAITING ? 1 : 0);
  };
  for (auto &s : claude.sessions) {
    if (!strcmp(s.sid, sid)) return s;
    if (pick && !pick->sid[0]) continue;  // already have a free slot
    if (!s.sid[0] || !pick || keep(s) < keep(*pick) ||
        (keep(s) == keep(*pick) && claudeAfter(pick->lastEventMs, s.lastEventMs)))
      pick = &s;
  }
  *pick = ClaudeSession{};
  strlcpy(pick->sid, sid, sizeof pick->sid);
  return *pick;
}

void handleClaude(JsonDocument &d) {
  uint32_t now = millis(), ago = d["ago"] | 0u;
  ClaudeEvent e;
  e.atMs = now - ago;  // wraps below zero for events from before the board booted (replayed history)
  copyStr(e.ev, sizeof e.ev, d["ev"]);
  copyStr(e.tool, sizeof e.tool, d["tool"]);
  copyStr(e.what, sizeof e.what, d["what"]);
  copyStr(e.sid, sizeof e.sid, d["sid"]);
  copyStr(e.dir, sizeof e.dir, d["dir"]);
  char pc[16];
  copyStr(pc, sizeof pc, d["pc"]);  // "" for this PC's sessions
  if (!e.sid[0]) strlcpy(e.sid, "-", sizeof e.sid);
  ClaudeSession &s = sessionFor(e.sid, now);

  // The companion replays its last few events whenever it reconnects: skip
  // the ones we already have (same step, within clock jitter).
  for (int i = 0; i < s.recentCount; i++) {
    const ClaudeEvent &r = s.recent[i];
    if ((int32_t)(r.atMs - e.atMs) < 1500 && (int32_t)(e.atMs - r.atMs) < 1500 && !strcmp(r.ev, e.ev) &&
        !strcmp(r.tool, e.tool) && !strcmp(r.what, e.what))
      return;
  }
  // Newest first in the recent list (replayed history can arrive out of order).
  int pos = 0;
  while (pos < s.recentCount && claudeAfter(s.recent[pos].atMs, e.atMs)) pos++;
  if (pos < CLAUDE_RECENT) {
    int last = min(s.recentCount, CLAUDE_RECENT - 1);
    for (int i = last; i > pos; i--) s.recent[i] = s.recent[i - 1];
    s.recent[pos] = e;
    if (s.recentCount < CLAUDE_RECENT) s.recentCount++;
  }
  claude.changes++;
  // Older than this session's state: history only. (A session's first event
  // always counts: lastEventMs is still 0 then, which may be "after" history.)
  if (s.state != CLAUDE_NONE && claudeAfter(s.lastEventMs, e.atMs)) return;
  s.lastEventMs = e.atMs;
  if (e.dir[0]) strlcpy(s.dir, e.dir, sizeof s.dir);
  strlcpy(s.pc, pc, sizeof s.pc);

  ClaudeState before = s.state;
  if (!strcmp(e.ev, "start")) s.state = CLAUDE_IDLE;
  else if (!strcmp(e.ev, "busy")) {
    s.state = CLAUDE_BUSY;
    s.turnStartMs = e.atMs;
    s.toolsThisTurn = 0;
    s.nowTool[0] = s.nowWhat[0] = 0;
  } else if (!strcmp(e.ev, "tool")) {
    if (s.state != CLAUDE_BUSY && s.state != CLAUDE_WAITING) s.turnStartMs = e.atMs;
    s.state = CLAUDE_BUSY;
    s.toolsThisTurn++;
    strlcpy(s.nowTool, e.tool, sizeof s.nowTool);
    strlcpy(s.nowWhat, e.what, sizeof s.nowWhat);
  } else if (!strcmp(e.ev, "wait")) {
    s.state = CLAUDE_WAITING;
    if (e.tool[0]) strlcpy(s.nowTool, e.tool, sizeof s.nowTool);
    if (e.what[0]) strlcpy(s.nowWhat, e.what, sizeof s.nowWhat);
  } else if (!strcmp(e.ev, "idle")) s.state = CLAUDE_IDLE;
  else if (!strcmp(e.ev, "done")) s.state = CLAUDE_DONE;
  else if (!strcmp(e.ev, "end")) s.state = CLAUDE_ENDED;
  if (s.state != before) s.stateSinceMs = e.atMs;
  if (s.state == CLAUDE_DONE && before != CLAUDE_DONE && ago < 10000) petNotify(PET_CLAUDE_DONE);  // Sprig cheers

  Serial.printf("[claude] %s %s %s (%lus ago, session %s in %s%s%s)\n", e.ev, e.tool, e.what, (unsigned long)(ago / 1000),
                e.sid, e.dir, pc[0] ? " on " : "", pc);
  // "Claude needs you": open the detail of the session that asked, unless a
  // game is running or a Claude page (overview or detail) is already up.
  if (!strcmp(e.ev, "wait") && ago < 5000 && settings.claudeAlert && currentPage() != &claudePage &&
      currentPage() != &sessionsPage && !(currentPage()->flags & PAGE_GAME)) {
    claudePageFollow(e.sid);
    alertOpen(&claudePage);
  }
}

void handleNet(JsonDocument &d) {
  net.valid = true;
  net.receivedMs = millis();
  copyStr(net.key, sizeof net.key, d["key"]);
  copyStr(net.ssid, sizeof net.ssid, d["ssid"]);
  copyStr(net.bssid, sizeof net.bssid, d["bssid"]);
  copyStr(net.ch, sizeof net.ch, d["ch"]);
  copyStr(net.band, sizeof net.band, d["band"]);
  copyStr(net.auth, sizeof net.auth, d["auth"]);
  copyStr(net.cipher, sizeof net.cipher, d["cipher"]);
  copyStr(net.cat, sizeof net.cat, d["cat"]);
  copyStr(net.ip, sizeof net.ip, d["ip"]);
  copyStr(net.gw, sizeof net.gw, d["gw"]);
  copyStr(net.gwmac, sizeof net.gwmac, d["gwmac"]);
  copyStr(net.dns, sizeof net.dns, d["dns"]);
  copyStr(net.arpdup, sizeof net.arpdup, d["arpdup"]);
  net.prefix = d["prefix"] | 0;
  net.wired = (d["wired"] | 0) == 1;
  bool was[3] = {net.trusted, net.gwChanged, net.dnsChanged};
  net.trusted = (d["trusted"] | 0) == 1;
  net.gwChanged = (d["gwchg"] | 0) == 1;
  net.dnsChanged = (d["dnschg"] | 0) == 1;
  net.pending = d["pend"] | 0;
  int seq = d["pseq"] | 0;
  // A device the companion hasn't seen on your network before: show PC
  // security (not over a game, and not when the companion just restarted).
  static bool seqKnown = false;
  if (seqKnown && seq > net.pendSeq && net.pending > 0 && currentPage() != &pcSecPage &&
      !(currentPage()->flags & PAGE_GAME)) {
    Serial.printf("[pc] new device on your network: opening PC security\n");
    alertOpen(&pcSecPage);
  }
  seqKnown = true;
  net.pendSeq = seq;
  // The same for something new on the PC itself (a device that can type, a startup program...).
  net.pcPending = d["pcw"] | 0;
  int wseq = d["wseq"] | 0;
  static bool wseqKnown = false;
  if (wseqKnown && wseq > net.pcSeq && net.pcPending > 0 && currentPage() != &pcSecPage &&
      !(currentPage()->flags & PAGE_GAME)) {
    Serial.printf("[pc] something new on the PC: opening PC security\n");
    alertOpen(&pcSecPage);
  }
  wseqKnown = true;
  net.pcSeq = wseq;
  static char lastKey[9] = "";
  if (strcmp(lastKey, net.key) || was[0] != net.trusted || was[1] != net.gwChanged || was[2] != net.dnsChanged) {
    strlcpy(lastKey, net.key, sizeof lastKey);
    Serial.printf("[pc] network \"%s\" (%s %s, %s), router %s %s%s%s%s\n", net.ssid[0] ? net.ssid : "wired", net.auth,
                  net.cipher, net.cat, net.gw, net.gwmac, net.trusted ? ", yours" : "",
                  net.gwChanged ? ", ROUTER ADDRESS CHANGED" : "", net.dnsChanged ? ", DNS CHANGED" : "");
  }
}

void handleInet(JsonDocument &d) {
  InetState &i = inet;
  char before[8];
  strlcpy(before, i.state, sizeof before);
  i.valid = true;
  i.receivedMs = millis();
  copyStr(i.state, sizeof i.state, d["s"]);
  copyStr(i.blame, sizeof i.blame, d["b"]);
  i.forS = d["for"] | 0u;
  i.net = d["net"] | -1;
  i.gw = d["gw"] | -2;
  const char *by = d["by"] | "";
  i.by = by[0];
  i.med = d["med"] | -1;
  i.loss = d["loss"] | 0;
  i.gloss = d["gloss"] | -1;
  i.gwEverAnswered = (d["gwok"] | 0) == 1;
  i.signal = d["sig"] | -1;
  i.histNet[i.head] = (int16_t)constrain(i.net, -2, 30000);
  i.histGw[i.head] = (int16_t)constrain(i.gw, -2, 30000);
  i.head = (i.head + 1) % INET_HISTORY;
  if (i.count < INET_HISTORY) i.count++;
  if (strcmp(before, i.state))
    Serial.printf("[inet] %s%s%s (%d ms, router %d ms)\n", i.state, i.blame[0] ? ", blame " : "", i.blame, i.net, i.gw);
}

void handleData(JsonDocument &d) {
  DataUse &u = data;
  u.valid = true;
  u.receivedMs = millis();
  copyStr(u.key, sizeof u.key, d["key"]);
  copyStr(u.net, sizeof u.net, d["net"]);
  copyStr(u.how, sizeof u.how, d["how"]);
  u.hot = (d["hot"] | 0) == 1;
  u.todayMb = d["today"] | 0.0f;
  u.monthMb = d["month"] | 0.0f;
  for (int i = 0; i < 7; i++) u.week[i] = d["week"][i] | 0.0f;
  u.topCount = 0;
  for (JsonArrayConst t : d["top"].as<JsonArrayConst>()) {
    if (u.topCount >= 4) break;
    copyStr(u.topName[u.topCount], sizeof u.topName[0], t[0]);
    u.topMb[u.topCount] = t[1] | 0.0f;
    u.topHot[u.topCount] = (t[2] | 0) == 1;
    u.topCount++;
  }
  // Past the day's warning on a hotspot: say so once a day (per network).
  uint64_t warn = dataWarnBytes();
  if (!u.hot || !warn || (uint64_t)(u.todayMb * 1048576.0f) < warn) return;
  static char warnedKey[9] = "";
  static long warnedDay = -1;
  time_t t = time(nullptr);
  long day = t > 1700000000 ? (long)((t + tzOffsetSeconds()) / 86400) : 0;
  if (warnedDay == day && !strcmp(warnedKey, u.key)) return;
  warnedDay = day;
  strlcpy(warnedKey, u.key, sizeof warnedKey);
  char lim[12];
  if (warn >= (1ULL << 30)) snprintf(lim, sizeof lim, "%u GB", (unsigned)(warn >> 30));
  else snprintf(lim, sizeof lim, "%u MB", (unsigned)(warn >> 20));
  secLogAdd(2, "data", 0, "Used %.0f MB on \"%s\" today: past your %s a day warning (it's a phone hotspot's data plan).",
            u.todayMb, u.net, lim);
  if (!(currentPage()->flags & PAGE_GAME) && currentPage() != &dataPage) alertOpen(&dataPage);
}

void handleUsage(JsonDocument &d) {
  char sid[7];
  copyStr(sid, sizeof sid, d["sid"]);
  if (!sid[0]) return;
  UsageRow *row = nullptr;
  for (int i = 0; i < usageCount; i++)
    if (!strcmp(usage[i].sid, sid)) row = &usage[i];
  if (!row) {
    if (usageCount < (int)(sizeof usage / sizeof usage[0])) row = &usage[usageCount++];
    else row = &usage[1 + (millis() / 1000) % (usageCount - 1)];  // full: reuse one (never the total)
    strlcpy(row->sid, sid, sizeof row->sid);
  }
  row->in = d["in"] | 0ULL;
  row->out = d["out"] | 0ULL;
}

void handleEvent(JsonDocument &d) {
  char text[SECLOG_TEXT], src[11];
  copyStr(text, sizeof text, d["t"]);
  copyStr(src, sizeof src, d["src"]);
  long long at = d["at"] | 0LL;
  if (!text[0] || at < 1700000000000LL) return;
  secLogAdd(d["m"] | 4, src[0] ? src : "pc", (uint32_t)(at / 1000), "%s", text);
}

void handleSec(JsonDocument &d) {
  sec.valid = true;
  sec.receivedMs = millis();
  for (int i = 0; i < 3; i++) sec.fw[i] = d["fw"][i].is<int>() ? d["fw"][i].as<int>() : -1;
  copyStr(sec.av, sizeof sec.av, d["av"]);
  sec.avOn = d["avon"] | -1;
  sec.avOk = d["avok"] | -1;
  sec.defRt = d["defrt"] | -1;
  sec.defSigDays = d["defsig"] | -1;
  sec.updDays = d["upd"] | -1;
  sec.uac = d["uac"] | -1;
  sec.portCount = d["nports"] | 0;
  sec.portsShown = 0;
  for (JsonArrayConst p : d["ports"].as<JsonArrayConst>()) {
    if (sec.portsShown >= 8) break;
    sec.port[sec.portsShown] = p[0] | 0;
    copyStr(sec.portProc[sec.portsShown], sizeof sec.portProc[0], p[1]);
    sec.portsShown++;
  }
}

void handleLan(const char *kind, JsonDocument &d) {
  LanScan &lan = lanRef();
  lan.updatedMs = millis();
  if (!strcmp(kind, "status")) {
    copyStr(lan.state, sizeof lan.state, d["state"]);
    copyStr(lan.text, sizeof lan.text, d["text"]);
    Serial.printf("[lan] %s: %s\n", lan.state, lan.text);
  } else if (!strcmp(kind, "start")) {
    lan.count = lan.newCount = 0;
    copyStr(lan.key, sizeof lan.key, d["key"]);
    strlcpy(lan.state, "receiving", sizeof lan.state);
  } else if (!strcmp(kind, "dev")) {
    int i = d["i"] | -1;
    if (i < 0 || i >= LAN_MAX) return;
    LanDevice &v = lan.dev[i];
    copyStr(v.ip, sizeof v.ip, d["ip"]);
    copyStr(v.mac, sizeof v.mac, d["mac"]);
    copyStr(v.name, sizeof v.name, d["name"]);
    copyStr(v.tag, sizeof v.tag, d["tag"]);
    copyStr(v.kind, sizeof v.kind, d["kind"]);
    v.isNew = (d["new"] | 0) == 1;
    v.live = (d["live"] | 0) == 1;
    if (i >= lan.count) lan.count = i + 1;
  } else if (!strcmp(kind, "done")) {
    lan.newCount = d["new"] | 0;
    lan.tookMs = d["ms"] | 0u;
    strlcpy(lan.state, "done", sizeof lan.state);
    snprintf(lan.text, sizeof lan.text, "%d devices, %d new", lan.count, lan.newCount);
    Serial.printf("[lan] done: %d devices, %d new, %lu ms\n", lan.count, lan.newCount, (unsigned long)lan.tookMs);
    for (int i = 0; i < lan.count; i++)
      Serial.printf("[lan]   %-15s %s %s%s%s%s%s%s\n", lan.dev[i].ip, lan.dev[i].mac, lan.dev[i].name,
                    lan.dev[i].kind[0] ? " / " : "", lan.dev[i].kind, lan.dev[i].tag[0] ? " [" : "", lan.dev[i].tag,
                    lan.dev[i].tag[0] ? "]" : "");
  }
}

void handleTitle(JsonDocument &d) {
  char sid[7], title[49];
  copyStr(sid, sizeof sid, d["sid"]);
  copyStr(title, sizeof title, d["title"]);
  if (!sid[0]) return;
  uint32_t now = millis();
  SessionTitle *slot = nullptr;
  for (auto &t : titles)
    if (!strcmp(t.sid, sid)) slot = &t;
  if (!slot) {  // a free slot, else the oldest title of a session no longer listed, else the oldest
    auto listed = [now](const SessionTitle &t) {
      for (const auto &s : claude.sessions)
        if (!strcmp(s.sid, t.sid)) return claudeSessionActive(s, now);
      return false;
    };
    for (auto &t : titles) {
      if (!t.sid[0]) { slot = &t; break; }
      if (!slot || (listed(*slot) && !listed(t)) || (listed(*slot) == listed(t) && t.atMs < slot->atMs)) slot = &t;
    }
    strlcpy(slot->sid, sid, sizeof slot->sid);
    slot->title[0] = 0;
  }
  slot->atMs = now;
  if (strcmp(slot->title, title)) {
    strlcpy(slot->title, title, sizeof slot->title);
    claude.changes++;
    Serial.printf("[claude] session %s is called \"%s\"\n", sid, title);
  }
}

}  // namespace

const char *claudeTitle(const char *sid) {
  for (const auto &t : titles)
    if (t.sid[0] && !strcmp(t.sid, sid)) return t.title;
  return "";
}

bool hostLinkHandleLine(const char *line) {
  if (line[0] != '@') return false;
  const char *json = strchr(line, ' ');
  if (!json) return true;
  JsonDocument d;
  if (deserializeJson(d, json + 1)) return true;  // ignore broken lines
  lastDataMs = millis();
  if (!strncmp(line, "@sys ", 5)) handleSys(d);
  else if (!strncmp(line, "@procs ", 7)) handleProcs(d);
  else if (!strncmp(line, "@claude ", 8)) handleClaude(d);
  else if (!strncmp(line, "@ctitle ", 8)) handleTitle(d);
  else if (!strncmp(line, "@time ", 6)) {  // the PC's clock: UTC milliseconds and its time zone in minutes
    long long ms = d["ms"] | 0LL;
    if (ms > 1700000000000LL) clockSetFromPc(ms, (long)(d["tz"] | 0) * 60);
  } else if (!strncmp(line, "@net ", 5)) handleNet(d);
  else if (!strncmp(line, "@pcsec ", 7)) handleSec(d);
  else if (!strncmp(line, "@lan ", 5)) handleLan("dev", d);
  else if (!strncmp(line, "@lanstatus ", 11)) handleLan("status", d);
  else if (!strncmp(line, "@lanstart ", 10)) handleLan("start", d);
  else if (!strncmp(line, "@landone ", 9)) handleLan("done", d);
  else if (!strncmp(line, "@toolstatus ", 12)) handleFind("status", d);
  else if (!strncmp(line, "@findstart ", 11)) handleFind("start", d);
  else if (!strncmp(line, "@find ", 6)) handleFind("item", d);
  else if (!strncmp(line, "@finddone ", 10)) handleFind("done", d);
  else if (!strncmp(line, "@inet ", 6)) handleInet(d);
  else if (!strncmp(line, "@event ", 7)) handleEvent(d);
  else if (!strncmp(line, "@data ", 6)) handleData(d);
  else if (!strncmp(line, "@cuse ", 6)) handleUsage(d);
  else if (!strncmp(line, "@bakinfo ", 9)) backupHandle("info", d);
  else if (!strncmp(line, "@restore ", 9)) backupHandle("blob", d);
  else if (!strncmp(line, "@restorelog ", 12)) backupHandle("log", d);
  else if (!strncmp(line, "@restoredone ", 13)) backupHandle("done", d);
  else if (!strncmp(line, "@packbegin ", 11)) packHandle("begin", d);
  else if (!strncmp(line, "@packput ", 9)) packHandle("put", d);
  else if (!strncmp(line, "@packend ", 9)) packHandle("end", d);
  else if (!strncmp(line, "@hello ", 7)) {
    copyStr(stats.host, sizeof stats.host, d["host"]);
    copyStr(stats.os, sizeof stats.os, d["os"]);
    Serial.printf("[pc] companion connected: %s (%s)\n", stats.host, stats.os);
    backupOnHello();  // introduce this board for its backup
  }
  return true;
}

const PcNet &pcNet() { return net; }
const InetState &inetState() { return inet; }
const DataUse &dataUse() { return data; }

void requestHotspot(bool on) { Serial.printf("@req hotspot {\"key\":\"%s\",\"on\":%d}\n", data.key, on ? 1 : 0); }

bool claudeUsage(const char *sid, uint64_t &in, uint64_t &out) {
  for (int i = 0; i < usageCount; i++)
    if (!strcmp(usage[i].sid, sid)) {
      in = usage[i].in;
      out = usage[i].out;
      return true;
    }
  return false;
}

void fmtTokens(char *out, size_t n, uint64_t t) {
  if (t < 1000) snprintf(out, n, "%u", (unsigned)t);
  else if (t < 1000000) snprintf(out, n, "%uk", (unsigned)(t / 1000));
  else if (t < 10000000) snprintf(out, n, "%.1fM", t / 1e6);
  else snprintf(out, n, "%uM", (unsigned)(t / 1000000));
}
const PcSecurity &pcSecurity() { return sec; }
const LanScan &lanScan() { return lanRef(); }

void requestLanScan(bool confirmMine) {
  // A log line the companion acts on; it checks the key against the network it's on.
  Serial.printf("@req lanscan {\"key\":\"%s\",\"confirm\":%d}\n", net.key, confirmMine ? 1 : 0);
  LanScan &lan = lanRef();
  strlcpy(lan.state, "asked", sizeof lan.state);
  strlcpy(lan.text, "Asking the PC...", sizeof lan.text);
  lan.updatedMs = millis();
}

void acceptNetChanges() { Serial.printf("@req netok {\"key\":\"%s\"}\n", net.key); }
void acceptPcChanges() { Serial.printf("@req pcok {}\n"); }

void requestFocus(const char *sid) {
  ActiveFindings *f = findingsFor("focus");
  if (!f) return;
  char safe[7];
  printableCopy(safe, sizeof safe, sid);
  for (char *c = safe; *c; c++)
    if (*c == '"' || *c == '\\') *c = '_';
  Serial.printf("@req focus {\"sid\":\"%s\"}\n", safe);
  strlcpy(f->state, "asked", sizeof f->state);
  strlcpy(f->text, "Asking the PC...", sizeof f->text);
  f->updatedMs = millis();
}

const ActiveFindings &activeFindings(const char *tool) {
  const ActiveFindings *f = findingsFor(tool);
  if (f) return *f;
  static ActiveFindings *none = new ActiveFindings();  // only for an unknown tool name
  return *none;
}

void requestActive(const char *tool, bool confirmMine) {
  ActiveFindings *f = findingsFor(tool);
  if (!f) return;
  Serial.printf("@req %s {\"key\":\"%s\",\"confirm\":%d}\n", tool, net.key, confirmMine ? 1 : 0);
  strlcpy(f->state, "asked", sizeof f->state);
  strlcpy(f->text, "Asking the PC...", sizeof f->text);
  f->updatedMs = millis();
}

bool hostLinkAlive(uint32_t now) { return lastDataMs && now - lastDataMs < 4000; }
const HostStats &hostStats() { return stats; }
const ProcList &hostProcs(bool byMemory) { return byMemory ? procsByMem : procsByCpu; }
const ClaudeView &claudeView() { return claude; }

int claudeSessionList(uint32_t now, const ClaudeSession **out) {
  auto rank = [](ClaudeState st) {
    switch (st) {
      case CLAUDE_WAITING: return 0;
      case CLAUDE_BUSY: return 1;
      case CLAUDE_DONE: return 2;
      case CLAUDE_IDLE: return 3;
      default: return 4;
    }
  };
  int n = 0;
  for (const auto &s : claude.sessions)
    if (claudeSessionActive(s, now)) out[n++] = &s;
  for (int i = 1; i < n; i++)  // insertion sort: stable, and n <= CLAUDE_SESSIONS
    for (int j = i; j > 0 && rank(out[j]->state) < rank(out[j - 1]->state); j--) {
      const ClaudeSession *t = out[j];
      out[j] = out[j - 1];
      out[j - 1] = t;
    }
  return n;
}

bool claudeSessionActive(const ClaudeSession &s, uint32_t now) {
  if (!s.sid[0] || s.state == CLAUDE_NONE) return false;
  uint32_t quiet = now - s.lastEventMs;
  if (s.state == CLAUDE_ENDED) return quiet < 60 * 1000;
  if (s.state == CLAUDE_WAITING) return quiet < 60 * 60 * 1000;
  return quiet < 10 * 60 * 1000;
}

int hostHistory(float *cpu, float *gpu, float *memPct, int max) {
  int n = min(histCount, max);
  for (int k = 0; k < n; k++) {
    int i = (histHead - n + k + HOST_HISTORY) % HOST_HISTORY;
    cpu[k] = histCpu[i];
    gpu[k] = histGpu[i];
    memPct[k] = histMem[i];
  }
  return n;
}
