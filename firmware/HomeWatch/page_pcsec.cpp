// PC security: a health check of the computer the board is plugged into and
// the network it's on, from the companion's background checks (they only read
// the PC's own settings; nothing is sent on the network).
//   firewall, antivirus, Windows updates, UAC
//   the WiFi it's on: security type and cipher; Public or Private profile
//   the router: its hardware address compared with last time (a change, or
//     another address answering with it, is how ARP spoofing looks: someone
//     putting themselves between you and the internet)
//   DNS servers compared with last time (changed DNS can send you to fake sites)
// (Programs that accept connections from the network are on Connections,
// with the programs reaching out.)
// Plus findings the companion words itself ("pcx"):
//   new devices on your network (only on one you confirmed as yours), noticed
//     from the PC's neighbour tables and announcements devices send anyway
//   the IPv6 router (a second one, or a different device than the IPv4 router)
//   Windows hardening: SMBv1, LLMNR/NetBIOS, Remote Desktop, BitLocker,
//     Secure Boot, sharing allowed on Public networks
//   saved WiFi networks: open ones the PC joins by itself
//   what's new on the PC: devices that can type (BadUSB), network adapters,
//     startup programs, scheduled tasks, services, admins, user accounts,
//     trusted root certificates
//   lower tap: scroll     hold: the router / DNS / IPv6 change, new devices and
//                         what's new on the PC are expected (accept them)

#include "security_pages.h"
#include "display.h"
#include "report.h"
#include "hostlink.h"

namespace {

Report rep;
uint32_t lastBuildMs = 0, lastNetMs = 0, lastSecMs = 0, lastPcxMs = 0, noteUntil = 0;
int loggedBad = -1, loggedWarn = -1;

// The companion's extra findings; first = only the ones that need an answer
// now (they start "NEW DEVICE" or "NEW ON THIS PC"), else the rest.
void addExtras(bool first) {
  const ActiveFindings &x = activeFindings("pcx");
  if (strcmp(x.state, "done")) return;
  for (int i = 0; i < x.count; i++) {
    bool urgent = !strncmp(x.line[i], "NEW DEVICE", 10) || !strncmp(x.line[i], "NEW ON THIS PC", 14);
    if (urgent == first) reportAdd(rep, (Mark)constrain(x.mark[i], 1, 4), "%s", x.line[i]);
  }
}

void build(uint32_t now) {
  const PcNet &n = pcNet();
  const PcSecurity &s = pcSecurity();
  reportClear(rep);
  if (!n.valid && !s.valid) {
    reportAdd(rep, MARK_INFO, hostLinkAlive(now) ? "Waiting for the first check (up to 30 s)..."
                                                 : "No data from the PC: is the HomeWatch companion running?");
    return;
  }
  addExtras(true);
  if (s.valid) {
    static const char *PROF[] = {"Domain", "Private", "Public"};
    char off[40] = "";
    int unknown = 0;
    for (int i = 0; i < 3; i++) {
      if (s.fw[i] == 0) {
        strlcat(off, off[0] ? ", " : "", sizeof off);
        strlcat(off, PROF[i], sizeof off);
      }
      unknown += s.fw[i] < 0;
    }
    if (off[0]) reportAdd(rep, MARK_BAD, "Firewall OFF for %s networks. Turn it on in Windows Security.", off);
    else if (unknown == 3) reportAdd(rep, MARK_INFO, "Firewall: couldn't read its state");
    else reportAdd(rep, MARK_OK, "Firewall on for all networks");

    if (!s.av[0]) reportAdd(rep, MARK_BAD, "No antivirus registered with Windows Security");
    else if (s.avOn == 0) reportAdd(rep, MARK_BAD, "%s is OFF", s.av);
    else if (s.avOk == 0) reportAdd(rep, MARK_WARN, "%s: virus definitions out of date", s.av);
    else reportAdd(rep, MARK_OK, "%s on and up to date", s.av);
    if (s.defRt == 0 && strstr(s.av, "Defender")) reportAdd(rep, MARK_BAD, "Defender real-time protection is off");
    if (s.defSigDays > 3 && strstr(s.av, "Defender"))
      reportAdd(rep, MARK_WARN, "Defender's virus definitions are %d days old", s.defSigDays);

    if (s.updDays < 0) reportAdd(rep, MARK_INFO, "Windows Update: couldn't tell when it last installed something");
    else if (s.updDays > 60) reportAdd(rep, MARK_BAD, "Last Windows update installed %d days ago. Check Windows Update.", s.updDays);
    else if (s.updDays > 30) reportAdd(rep, MARK_WARN, "Last Windows update installed %d days ago", s.updDays);
    else reportAdd(rep, MARK_OK, "Windows updates: last one %d day%s ago", s.updDays, s.updDays == 1 ? "" : "s");

    if (s.uac == 0) reportAdd(rep, MARK_BAD, "User Account Control is OFF: programs can change the system without asking");
    else if (s.uac == 1) reportAdd(rep, MARK_OK, "User Account Control on");
  }

  if (n.valid) {
    if (n.wired) reportAdd(rep, MARK_INFO, "Wired network, router %s", n.gw);
    else if (!n.ssid[0]) reportAdd(rep, MARK_INFO, "Not on WiFi right now");
    else {
      bool open = strstr(n.auth, "Open") != nullptr, wep = strstr(n.auth, "WEP") != nullptr;
      bool tkip = strstr(n.cipher, "TKIP") != nullptr;
      bool wpa1 = strstr(n.auth, "WPA") && !strstr(n.auth, "WPA2") && !strstr(n.auth, "WPA3");
      Mark m = (open || wep) ? MARK_BAD : (tkip || wpa1) ? MARK_WARN : MARK_OK;
      reportAdd(rep, m, "WiFi \"%s\": %s, %s, %s ch %s%s", n.ssid, n.auth, n.cipher, n.band, n.ch,
                open ? ". No password: others on it can see your unencrypted traffic; use a VPN or another network."
                : wep ? ". WEP is broken."
                : tkip ? ". TKIP is outdated."
                       : "");
      if (open && !strcmp(n.cat, "Private"))
        reportAdd(rep, MARK_WARN, "Windows treats this open network as Private (sharing allowed). Make it Public.");
    }
    if (n.cat[0])
      reportAdd(rep, MARK_INFO, "Windows network profile: %s%s", n.cat,
                !strcmp(n.cat, "Public") ? " (strictest: right for networks you don't control)" : "");
    if (n.gwChanged)
      reportAdd(rep, MARK_BAD,
                "The router's hardware address CHANGED since last time (now %s). New router? Then hold the lower button. "
                "If not, someone may be intercepting traffic (ARP spoofing).",
                n.gwmac);
    else if (n.gwmac[0]) reportAdd(rep, MARK_OK, "Router %s at %s, same as before", n.gw, n.gwmac);
    if (n.arpdup[0])
      reportAdd(rep, MARK_BAD, "Other addresses answer with the router's hardware address (%s): a sign of ARP spoofing.",
                n.arpdup);
    if (n.dnsChanged)
      reportAdd(rep, MARK_WARN,
                "DNS servers CHANGED since last time (now %s). Expected? Then hold the lower button. If not, something may "
                "be redirecting your web traffic.",
                n.dns);
    else if (n.dns[0]) reportAdd(rep, MARK_OK, "DNS servers %s, same as before", n.dns);
  }

  addExtras(false);
  char a[16];
  fmtDuration(a, sizeof a, (now - max(n.receivedMs, s.receivedMs)) / 1000);
  reportAdd(rep, MARK_INFO, "Checked %s ago. Network every 30 s, the rest every 5 minutes.", a);
}

void draw(uint32_t now) {
  char right[24];
  uint16_t color = TFT_GREEN;
  if (rep.bad) snprintf(right, sizeof right, "%d problem%s", rep.bad, rep.bad == 1 ? "" : "s"), color = TFT_RED;
  else if (rep.warn) snprintf(right, sizeof right, "%d warning%s", rep.warn, rep.warn == 1 ? "" : "s"), color = TFT_ORANGE;
  else snprintf(right, sizeof right, "%s", pcSecurity().valid ? "all good" : "");
  const PcNet &n = pcNet();
  bool canAccept = n.valid && (n.gwChanged || n.dnsChanged || n.pending > 0 || n.pcPending > 0);
  reportDraw(rep, "PC security", right, color, nullptr,
             rep.count > 8 ? (canAccept ? "scroll, hold: accept" : "scroll") : (canAccept ? "hold: accept change" : nullptr));
  if ((int32_t)(noteUntil - now) > 0) {
    frame.fillRoundRect(20, 60, SCREEN_W - 40, 40, 6, TFT_DARKGREY);
    frame.setTextColor(TFT_WHITE);
    frame.setTextDatum(MC_DATUM);
    frame.drawString("Accepted as the new normal", SCREEN_W / 2, 80);
    frame.setTextDatum(TL_DATUM);
    pushFrame();
  }
}

void enter() {
  rep.first = 0;
  lastBuildMs = 0;
  loggedBad = loggedWarn = -1;
  Serial.println("[screen] PC security");
}

void tick(uint32_t now, const Input &in) {
  bool dirty = false;
  if (in.lowerShort && reportScroll(rep)) dirty = true;
  const PcNet &n = pcNet();
  if (in.lowerLong && n.valid && (n.gwChanged || n.dnsChanged || n.pending > 0 || n.pcPending > 0)) {
    if (n.gwChanged || n.dnsChanged || n.pending > 0) acceptNetChanges();
    if (n.pcPending > 0) acceptPcChanges();
    noteUntil = now + 3000;
    Serial.println("[ui] PC security: accepted the router / DNS / IPv6 change, new devices and what's new on the PC");
  }
  const ActiveFindings &x = activeFindings("pcx");
  if (!lastBuildMs || now - lastBuildMs >= 1000 || n.receivedMs != lastNetMs || pcSecurity().receivedMs != lastSecMs ||
      x.updatedMs != lastPcxMs) {
    lastNetMs = n.receivedMs;
    lastSecMs = pcSecurity().receivedMs;
    lastPcxMs = x.updatedMs;
    lastBuildMs = now;
    int first = rep.first;
    build(now);
    rep.first = first;
    if (rep.bad != loggedBad || rep.warn != loggedWarn) {
      loggedBad = rep.bad;
      loggedWarn = rep.warn;
      reportLog(rep, "PC security");
    }
    dirty = true;
  }
  if (dirty || (int32_t)(noteUntil - now) > -300) draw(now);
}

}  // namespace

const Page pcSecPage = {"PC security", enter, [] {}, tick, 0};
