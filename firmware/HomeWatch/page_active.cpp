// The companion's on-request checks. It runs them on the PC and words the
// findings; this page shows them.
//
// ACTIVE SCANS (menu "Active scans"): they probe devices, so they only run on
// the network the PC is on, once you've confirmed it's yours (the same
// confirmation as LAN devices; the companion enforces it).
//   Router openings  asks the router, over UPnP, which ports it has opened to
//                    the internet and for which device. Read-only.
//   Open ports       tries 16 telling ports on every device, then reads what
//                    the open ones say about themselves (SSH/web server
//                    versions, TLS version, SMBv1, VNC without password).
//                    No logins.
//   Guest network    with the PC on your guest WiFi: can your main network's
//                    devices and the router's admin page be reached from it?
// SECURITY CHECKS (menu "Security"): they only talk to public sites, the way
// a browser does, so they're fine on any network; run them on request.
//   Tampering check  is this network interfering with your connections? Two
//                    checks run together, one list:
//                    HTTPS: opens 5 well-known HTTPS sites and checks who
//                    signed their certificates (is anything decrypting?);
//                    DNS: looks up 5 sites with your DNS and makes each
//                    address prove it's the real site; tries a name that
//                    can't exist; rebinding protection; the hosts file.
//   Internet exposure  what Shodan has seen open on this network's internet
//                    address, and this PC's IPv6 address (sends them to
//                    ipify.org and Shodan).
//   VPN check        is a VPN (WireGuard...) up, what goes through it, and
//                    does IPv6 or DNS leak around it?
//   lower tap: scroll     hold: run (active scans, first time on a network: hold again to confirm)

#include "security_pages.h"
#include "display.h"
#include "report.h"
#include "hostlink.h"

namespace {

struct Tool {
  const char *id, *title;
  bool gated;  // an active scan: only on a network confirmed as yours
  const char *intro1, *intro2, *takes;
  const char *id2;  // a second check run together with the first (one list), or nullptr
  const char *head1, *head2;  // their headings in that list
};
const Tool TOOLS[] = {
    {"upnp", "Router openings", true, "Asks your router which ports it has opened", "to the internet (UPnP), and for which device.",
     "Asking the router; a few seconds."},
    {"ports", "Open ports", true, "Tries 16 risky ports on every device, then", "reads what each open one runs. No logins.",
     "Finding devices, trying ports, reading them: up to a minute."},
    {"tls", "Tampering check", false, "Is this network interfering with your", "connections? Checks HTTPS and DNS answers.",
     "Opening and looking up 5 sites; a few seconds.", "dns", "HTTPS: is anything decrypting your traffic?",
     "DNS: do the answers lead to the real sites?"},
    {"expose", "Internet exposure", false, "What Shodan has seen open on this network's", "internet address. Sends it that address.",
     "Asking ipify.org and Shodan; a few seconds."},
    {"vpn", "VPN check", false, "Is your VPN up, what goes through it, and", "does IPv6 or DNS leak around it?",
     "Reading routes, asking ipify.org; a few seconds."},
    {"guest", "Guest network", true, "Run it on your guest WiFi: can guests reach", "your main network's devices or router page?",
     "Trying your main network's devices; a few seconds."},
};
constexpr int TOOL_COUNT = sizeof(TOOLS) / sizeof(TOOLS[0]);
struct State {
  uint32_t confirmUntil = 0, lastDrawMs = 0, builtFrom = 0;
};
State st[TOOL_COUNT];
Report rep;  // one page at a time, so they share it

inline uint16_t rgb565(int r, int g, int b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
const uint16_t ACTIVE_COLOR = rgb565(200, 60, 160);

// A request the PC never answered (the companion was stopped or paused when
// it went out) must not lock the page: after 10 s without an answer, or 2
// minutes without a result, it counts as over and you can ask again.
bool running(const ActiveFindings &f) {
  uint32_t age = millis() - f.updatedMs;
  if (!strcmp(f.state, "asked")) return age < 10000;
  if (!strcmp(f.state, "scanning") || !strcmp(f.state, "receiving")) return age < 120000;
  return false;
}
bool unanswered(const ActiveFindings &f) {
  return (!strcmp(f.state, "asked") || !strcmp(f.state, "scanning") || !strcmp(f.state, "receiving")) && !running(f);
}

void networkLine(char *out, size_t n, bool gated) {
  const PcNet &p = pcNet();
  if (!p.valid) snprintf(out, n, hostLinkAlive(millis()) ? "Waiting for the PC's network..." : "No data from the PC companion");
  else
    snprintf(out, n, "%s  %s/%d  router %s%s", p.ssid[0] ? p.ssid : "wired", p.ip, p.prefix, p.gw,
             gated && p.trusted ? "  (yours)" : "");
}

bool doneHere(const ActiveFindings &f) { return !strcmp(f.state, "done") && f.count && !strcmp(f.key, pcNet().key); }

// A tool's checks as one: f, and g when two run together (Tampering check).
struct Look {
  const ActiveFindings *f, *g;
  bool busy, done;
  const ActiveFindings &active() const { return running(*f) || !g ? *f : *g; }  // for the "running" / error text
};
Look look(const Tool &t) {
  Look l;
  l.f = &activeFindings(t.id);
  l.g = t.id2 ? &activeFindings(t.id2) : nullptr;
  l.busy = running(*l.f) || (l.g && running(*l.g));
  l.done = !l.busy && (doneHere(*l.f) || (l.g && doneHere(*l.g)));
  return l;
}

void addFindings(const ActiveFindings &f, const char *heading) {
  if (heading) reportAdd(rep, MARK_INFO, "%s", heading);
  if (doneHere(f))
    for (int i = 0; i < f.count; i++) reportAdd(rep, (Mark)constrain(f.mark[i], 1, 4), "%s", f.line[i]);
  else if (heading) reportAdd(rep, MARK_INFO, "This part didn't run%s%s", f.text[0] ? ": " : ".", f.text);
}

void draw(int k, uint32_t now) {
  const Tool &t = TOOLS[k];
  State &s = st[k];
  const PcNet &n = pcNet();
  Look l = look(t);
  const ActiveFindings &f = l.active();
  bool done = l.done;
  char line[96];

  if (done && (int32_t)(s.confirmUntil - now) <= 0) {  // the findings
    uint32_t stamp = l.f->updatedMs + (l.g ? l.g->updatedMs * 3 : 0);
    if (s.builtFrom != stamp) {
      s.builtFrom = stamp;
      int first = rep.first;
      reportClear(rep);
      addFindings(*l.f, t.head1);
      if (l.g) addFindings(*l.g, t.head2);
      rep.first = first;  // (no "took N s" line: it pushed short results onto a second screen)
      reportLog(rep, t.title);
    }
    char right[24];
    uint16_t color = TFT_GREEN;
    if (rep.bad) snprintf(right, sizeof right, "%d problem%s", rep.bad, rep.bad == 1 ? "" : "s"), color = TFT_RED;
    else if (rep.warn) snprintf(right, sizeof right, "%d warning%s", rep.warn, rep.warn == 1 ? "" : "s"), color = TFT_ORANGE;
    else snprintf(right, sizeof right, "all good");
    reportDraw(rep, t.title, right, color, nullptr, rep.count > 8 ? "scroll, hold: again" : "hold: again");
    return;
  }

  frame.fillSprite(TFT_BLACK);
  drawHeader(t.title, t.gated ? "active scan" : "on request", t.gated ? ACTIVE_COLOR : TFT_LIGHTGREY);
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);
  networkLine(line, sizeof line, t.gated);
  frame.setTextColor(t.gated && n.trusted ? TFT_GREENYELLOW : TFT_LIGHTGREY);
  drawClipped(line, 4, 20, SCREEN_W - 8);

  if ((int32_t)(s.confirmUntil - now) > 0) {
    frame.fillRoundRect(6, 42, SCREEN_W - 12, 86, 6, rgb565(90, 20, 70));
    frame.setTextColor(TFT_WHITE);
    snprintf(line, sizeof line, "Is \"%s\" YOUR network?", n.ssid[0] ? n.ssid : n.gw);
    drawClipped(line, 14, 48, SCREEN_W - 28);
    frame.setTextColor(TFT_LIGHTGREY);
    frame.drawString("Active scans send traffic to its devices.", 14, 68);
    frame.drawString("Only scan networks you own.", 14, 86);
    frame.setTextColor(TFT_YELLOW);
    snprintf(line, sizeof line, "Hold the lower button again to confirm (%lus)", (unsigned long)((s.confirmUntil - now) / 1000 + 1));
    drawClipped(line, 14, 106, SCREEN_W - 28);
    drawHints(nullptr, "hold: yes, scan");
  } else if (running(f)) {
    frame.setTextColor(TFT_YELLOW);
    snprintf(line, sizeof line, "%s%s", f.text[0] ? f.text : "Running", &"..."[3 - (now / 400) % 4]);
    drawClipped(line, 6, 46, SCREEN_W - 12);
    frame.setTextColor(TFT_DARKGREY);
    drawClipped(t.takes, 6, 64, SCREEN_W - 12);
  } else {
    if (!strcmp(f.state, "error") || !strcmp(f.state, "untrusted")) {
      frame.setTextColor(TFT_ORANGE);
      drawClipped(f.text, 6, 42, SCREEN_W - 12);
    } else if (unanswered(f)) {
      frame.setTextColor(TFT_ORANGE);
      drawClipped(hostLinkAlive(now) ? "The PC didn't answer. Hold to try again." : "No answer: is the PC companion running?", 6, 42,
                  SCREEN_W - 12);
    }
    frame.setTextColor(TFT_LIGHTGREY);
    drawClipped(t.intro1, 6, 64, SCREEN_W - 12);
    drawClipped(t.intro2, 6, 80, SCREEN_W - 12);
    frame.setTextColor(TFT_DARKGREY);
    if (!t.gated) frame.drawString("Hold the lower button to run it.", 6, 104);
    else {
      frame.drawString(n.trusted ? "Hold the lower button to run it." : "Only on your own network: hold the lower", 6, 104);
      if (!n.trusted) frame.drawString("button, then confirm it's yours.", 6, 120);
    }
    drawHints(nullptr, n.valid ? "hold: run" : nullptr);
  }
  pushFrame();
}

void enter(int k) {
  st[k].confirmUntil = 0;
  st[k].lastDrawMs = 0;
  st[k].builtFrom = 0;
  rep.first = 0;
  Serial.printf("[screen] %s%s\n", TOOLS[k].title, TOOLS[k].gated ? " (active scan)" : "");
}

void tick(int k, uint32_t now, const Input &in) {
  State &s = st[k];
  const Tool &t = TOOLS[k];
  const PcNet &n = pcNet();
  Look l = look(t);
  bool done = l.done;
  if (in.lowerShort && done) reportScroll(rep);
  if (in.lowerLong && n.valid && !l.busy) {
    bool confirming = (int32_t)(s.confirmUntil - now) > 0;
    if (!t.gated || n.trusted || confirming) {
      s.confirmUntil = 0;
      rep.first = 0;
      Serial.printf("[ui] %s: run on \"%s\"%s\n", t.title, n.ssid, confirming ? " (confirmed as yours)" : "");
      requestActive(t.id, confirming);
      if (t.id2) requestActive(t.id2, confirming);
    } else if (n.gwmac[0]) {
      s.confirmUntil = now + 6000;
      Serial.printf("[ui] %s: is \"%s\" yours? hold again to confirm\n", t.title, n.ssid);
    }
  }
  if (now - s.lastDrawMs >= 200 || in.lowerShort || in.lowerLong) {
    s.lastDrawMs = now;
    draw(k, now);
  }
}

}  // namespace

#define TOOL_PAGE(var, k, name) \
  const Page var = {name, [] { enter(k); }, [] {}, [](uint32_t now, const Input &in) { tick(k, now, in); }, 0};
TOOL_PAGE(routerPage, 0, "Router openings")
TOOL_PAGE(portsPage, 1, "Open ports")
TOOL_PAGE(tamperPage, 2, "Tampering check")
TOOL_PAGE(exposePage, 3, "Internet exposure")
TOOL_PAGE(vpnPage, 4, "VPN check")
TOOL_PAGE(guestPage, 5, "Guest network")
