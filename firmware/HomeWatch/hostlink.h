#pragma once
// Data from the computer the board is plugged into, sent over the USB cable
// by the HomeWatch companion (companion/homewatch-companion.ps1) as lines:
//   @hello {"host","os","ver"}           when it connects
//   @sys {cpu, mem, gpu, net, ...}       once a second
//   @procs {"by","n","l"}               the PC's programs by CPU and by memory, every 3 s (ProcList)
//   @claude {"ago","ev","sid","dir","tool","what"[,"pc"]}   for each Claude Code step ("pc": on another PC)
//   @ctitle {"sid","title"}             a session's title (as in the Claude app's sidebar)
//   @time {"ms","tz"}                   the PC's clock (UTC ms) and time zone (minutes), on connect and every 10 min
//   @net {...}                          the PC's network: WiFi security, router, DNS, alerts (every 30 s)
//   @pcsec {...}                        the PC's firewall, antivirus, updates, UAC, open ports (every 5 min)
//   @lanstatus / @lanstart / @lan / @landone   a LAN scan's progress and devices
//   @toolstatus / @findstart / @find / @finddone   the other active checks' progress and findings
//   @inet {...}                         internet health, every 5 s
//   @event {"at","m","src","t"}         an entry for the Security log (seclog.h)
// Besides its debug log, the board sends the companion requests, printed as
// log lines starting "@req " (see requestLanScan() below).

#include <Arduino.h>

struct HostStats {
  bool valid = false;
  uint32_t receivedMs = 0;
  char host[24] = "", os[28] = "";
  float cpu = NAN;
  int cores = 0;
  float ghz = NAN;       // the CPU's speed now, as Task Manager's "Speed"
  float caseTemp = NAN;  // °C, Windows' hottest thermal zone (a case sensor, not the CPU itself)
  int heatLimit = -1;    // % of full speed heat allows the CPU (100 = not slowed), -1 unknown
  float memUsed = NAN, memTotal = NAN;  // GB
  float gpu = NAN;                      // busiest engine, %
  char gname[28] = "";
  float vramUsed = NAN, vramTotal = NAN;  // GB
  float gtemp = NAN;                      // °C
  float netDown = NAN, netUp = NAN;       // KB/s
  float disk = NAN;                       // busy %
  int batPct = -1;
  bool charging = false;
  uint32_t uptimeS = 0;
  bool locked = false;  // the PC's lock screen is up
  int topCount = 0;
  char topName[3][16];
  float topCpu[3];
};

enum ClaudeState : uint8_t { CLAUDE_NONE, CLAUDE_IDLE, CLAUDE_BUSY, CLAUDE_WAITING, CLAUDE_DONE, CLAUDE_ENDED };

// Times below are board millis() values; one from before the board booted
// wraps around below zero, so compare them only with claudeAfter() and take
// ages as (now - t), never with < or >.
inline bool claudeAfter(uint32_t a, uint32_t b) { return (int32_t)(a - b) > 0; }

struct ClaudeEvent {
  uint32_t atMs;  // board millis() when it happened on the PC (may be from before boot)
  char ev[6], tool[17], what[41], sid[7], dir[25];
};

constexpr int CLAUDE_SESSIONS = 10;  // sessions tracked at once (this PC's and your other PCs')
constexpr int CLAUDE_RECENT = 6;     // recent steps kept per session

// One Claude Code session (one conversation), told apart by the first 6
// characters of its session id. Every session on the PC runs the same hook;
// sessions on your other PCs come through their companions (pc = that PC's name).
struct ClaudeSession {
  char sid[7] = "", dir[25] = "";
  char pc[16] = "";  // "" = the PC the board is plugged into
  ClaudeState state = CLAUDE_NONE;
  uint32_t stateSinceMs = 0, turnStartMs = 0, lastEventMs = 0;
  int toolsThisTurn = 0;
  char nowTool[17] = "", nowWhat[41] = "";
  int recentCount = 0;
  ClaudeEvent recent[CLAUDE_RECENT];  // newest first
};

struct ClaudeView {
  uint32_t changes = 0;  // bumped by every event (or title) that changed a session
  ClaudeSession sessions[CLAUDE_SESSIONS];  // free slots have an empty sid
};

// Worth listing: active in the last 10 minutes, waiting for you (up to an
// hour), and not ended more than a minute ago.
bool claudeSessionActive(const ClaudeSession &s, uint32_t nowMs);
// The sessions worth listing, in display order: waiting for you, working,
// done, idle, ended (ties keep their slot order). Returns how many.
int claudeSessionList(uint32_t nowMs, const ClaudeSession **out);
// The session's title, or "" while the companion hasn't sent one.
const char *claudeTitle(const char *sid);

// ---- the PC's network and security, from the companion ----
struct PcNet {
  bool valid = false;
  uint32_t receivedMs = 0;
  char key[9] = "";  // identifies the network (name + router), echoed back in requests
  char ssid[33] = "", bssid[18] = "", ch[5] = "", band[9] = "", auth[23] = "", cipher[11] = "", cat[13] = "";
  char ip[16] = "", gw[16] = "", gwmac[18] = "", dns[41] = "", arpdup[41] = "";
  int prefix = 0;
  bool wired = false;
  bool trusted = false;     // you confirmed it's your network (LAN scans allowed)
  bool gwChanged = false;   // the router's hardware address differs from last time
  bool dnsChanged = false;  // so do the DNS servers
  int pending = 0;          // other changes waiting for you to accept: new devices, a changed IPv6 router
  int pendSeq = 0;          // goes up each time the companion notices a new device
  int pcPending = 0;        // things new on the PC itself (a device that can type, a startup program...)
  int pcSeq = 0;            // goes up each time one of those needs an answer
};

// Internet health, from the companion: a ping every 5 s to two public DNS
// services, and on a network you confirmed as yours also to the router.
constexpr int INET_HISTORY = 120;  // 10 minutes of 5-second checks
struct InetState {
  bool valid = false;
  uint32_t receivedMs = 0;
  char state[8] = "";   // "ok", "slow", "down", "offline"
  char blame[6] = "";   // "isp" (the router answers), "local" (it doesn't either), "?" (not checked)
  uint32_t forS = 0;    // in this state for
  int net = -1, gw = -2;  // ms of the last check; -1 no answer, -2 not checked
  char by = 0;          // router checked by 'p' ping or 'd' a DNS question
  int med = -1, loss = 0, gloss = -1;  // typical ms (last minute); % lost (5 min), the router's too (-1 not checked)
  bool gwEverAnswered = false;
  int signal = -1;      // the PC's WiFi signal, %
  int count = 0, head = 0;
  int16_t histNet[INET_HISTORY], histGw[INET_HISTORY];  // ring; -1 lost, -2 not checked
};
const InetState &inetState();

// Data used on the PC's current network, from the companion (every 30 s).
// "Hotspot": a phone's data plan (Windows calls it metered, an iPhone's
// address range, a phone-like name, or you marked it on the Data use page).
struct DataUse {
  bool valid = false;
  uint32_t receivedMs = 0;
  char key[9] = "", net[25] = "", how[8] = "";
  bool hot = false;
  float todayMb = 0, monthMb = 0;
  float week[7] = {};  // the last 7 days, oldest first, today last
  int topCount = 0;    // the networks used most this month
  char topName[4][21];
  float topMb[4];
  bool topHot[4];
};
const DataUse &dataUse();
void requestHotspot(bool on);  // count the PC's current network as a hotspot (or not)

// How much Claude work was done today (tokens), from the companion.
// sid "*" = all of this PC's sessions today. False while unknown.
bool claudeUsage(const char *sid, uint64_t &in, uint64_t &out);
void fmtTokens(char *out, size_t n, uint64_t tokens);  // "850", "12k", "3.4M"

struct PcSecurity {
  bool valid = false;
  uint32_t receivedMs = 0;
  int8_t fw[3] = {-1, -1, -1};  // firewall for Domain, Private, Public networks: 1 on, 0 off, -1 unknown
  char av[29] = "";             // antivirus product
  int8_t avOn = -1, avOk = -1, defRt = -1, uac = -1;
  int defSigDays = -1, updDays = -1;
  int portCount = 0, portsShown = 0;  // TCP ports open to the network, and how many are listed below
  uint16_t port[8];
  char portProc[8][13];
};

constexpr int LAN_MAX = 64;
struct LanDevice {
  char ip[16], mac[18], name[33], tag[8];  // tag: "router", "this PC" or ""
  char kind[21];                            // what it says it is: "Chromecast", "printer", a model...
  bool isNew, live;                         // first time seen on this network; answered just now
};
struct LanScan {
  char state[12] = "";  // "", "scanning", "untrusted", "error", "done"
  char text[61] = "";
  char key[9] = "";     // the network the devices belong to
  uint32_t updatedMs = 0, tookMs = 0;
  int count = 0, newCount = 0;
  LanDevice dev[LAN_MAX];
};

const PcNet &pcNet();
const PcSecurity &pcSecurity();
const LanScan &lanScan();
// Ask the companion to scan the PC's current network (ACTIVE: it pings every
// address). confirmMine = you confirmed it's your network; the companion
// refuses a network nobody confirmed.
void requestLanScan(bool confirmMine);
// The router-address / DNS change on the PC's network is expected: make it the new normal.
void acceptNetChanges();
// What the companion found new on the PC itself is yours: accept it.
void acceptPcChanges();
// Bring this Claude session's window to the front on the PC (answer: activeFindings("focus").state/text).
void requestFocus(const char *sid);

// Results of the companion's other checks, as findings it words itself:
// "upnp" the router's open ports, "ports" risky ports on devices and what they
// run, "guest" can your devices be reached from the guest WiFi (all ACTIVE),
// "tls" HTTPS interception, "dns" DNS hijacking, "expose" internet exposure,
// "vpn" what goes through a VPN and what leaks around it; "pcx" PC security's
// extras (Windows hardening, saved WiFi, IPv6, new devices: sent unasked);
// "karma" only says whether the board may run its fake-hotspot test; "lanx"
// advice after a LAN devices scan (smart gadgets, a second router).
constexpr int FIND_MAX = 24;
struct ActiveFindings {
  char state[12] = "";  // "", "asked", "scanning", "untrusted", "error", "done"
  char text[61] = "";
  char key[9] = "";     // the network they belong to
  uint32_t updatedMs = 0, tookMs = 0;
  int count = 0;
  uint8_t mark[FIND_MAX];  // 1 ok, 2 warning, 3 problem, 4 note (report.h's Mark)
  char line[FIND_MAX][201];
};
const ActiveFindings &activeFindings(const char *tool);
// Like requestLanScan(), for the checks above (confirmMine only matters for
// the active ones).
void requestActive(const char *tool, bool confirmMine);

constexpr int HOST_HISTORY = 120;  // two minutes at one sample a second

// The PC's programs, grouped by name like Task Manager (all chrome.exe together),
// from "@procs" lines every 3 s: the 8 busiest, and the 8 using the most memory.
constexpr int PROC_ROWS = 8;
struct ProcList {
  uint32_t receivedMs = 0;  // 0 = never (an older companion doesn't send them)
  int total = 0;            // processes running on the PC
  int count = 0;
  char name[PROC_ROWS][19];
  float cpu[PROC_ROWS];     // % of all cores, like Task Manager
  uint32_t mb[PROC_ROWS];   // private memory (Task Manager's "Memory" column)
  uint16_t procs[PROC_ROWS];  // how many processes share the name
};

bool hostLinkHandleLine(const char *line);  // true if it was one of our "@" lines
bool hostLinkAlive(uint32_t nowMs);         // heard from the companion in the last 4 s
const HostStats &hostStats();
const ProcList &hostProcs(bool byMemory);   // false: the busiest first; true: the biggest first
// Copies up to max samples, oldest first; NAN where there was no value. Returns the count.
int hostHistory(float *cpu, float *gpu, float *memPct, int max);
const ClaudeView &claudeView();
