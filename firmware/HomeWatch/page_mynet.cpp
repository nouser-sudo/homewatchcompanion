// My network: how secure your WiFi looks from outside, and whether anything
// nearby is pretending to be it. PASSIVE: it reads the shared scanner (the
// beacons access points broadcast anyway) and what the PC companion reports.
//
// "Your network" = WIFI_SSID from homewatch_config.h, and the network the PC
// is on. For each one it checks:
//   security    WPA3 / WPA2 / WPA / WEP / open, the cipher (TKIP is the old,
//               weak one), and WPS (its PIN can be brute-forced)
//   protection  from its beacons (a 1.5 s listen on its channel every 30 s):
//               protected management frames (PMF / 802.11w) required,
//               optional or off (off = fake disconnect frames work), and
//               WPA2/WPA3 mixed "transition" mode
//   twins       access points using your network's name that you haven't
//               trusted, above all ones with weaker security or none: an
//               "evil twin" lures devices onto it to read their traffic or
//               capture the password
//   lookalikes  names one letter off yours nearby (Home vs H0me)
// Trusted access points: the PC's own (and the other radios of that same
// router) automatically, the first ones seen if nothing is trusted yet, and
// the rest when you hold the lower button. Do that at home, when you know
// every access point there is yours (router, extenders, mesh nodes).
//   lower tap: scroll     hold: trust the access points seen now
// The board only hears 2.4 GHz (the PC version hears 2.4, 5 and 6 GHz).

#include <Preferences.h>
#include <WiFi.h>
#include <new>  // std::nothrow
#include "security_pages.h"
#include "display.h"
#include "report.h"
#include "scan_wifi.h"
#include "seclog.h"
#include "sniff.h"
#include "wifi_link.h"
#include "hostlink.h"

namespace {

// The beacon listen: which channel, when it started hearing, when to stop.
uint32_t capAskedMs = 0, capHeardMs = 0, nextCapMs = 0;
uint8_t capCh = 0;
int capTurn = 0;

#ifdef HOMEWATCH_PC
constexpr int KNOWN_NETS = 3, KNOWN_APS = 24;  // 3 bands x mesh nodes (the PC version's own flash)
#else
constexpr int KNOWN_NETS = 3, KNOWN_APS = 12;
#endif

// The PC version hears 2.4, 5 and 6 GHz. A tri-band router normally runs a
// different security per band (WPA3 only on 6 GHz, WPA2/WPA3 on the others),
// so security is compared within each band there. The board hears 2.4 GHz only.
inline int bandSlot(uint8_t band) {
#ifdef HOMEWATCH_PC
  return band == 6 ? 2 : band == 5 ? 1 : 0;
#else
  (void)band;
  return 0;
#endif
}
struct KnownNet {
  char ssid[33];
  uint8_t count;
  uint8_t bssid[KNOWN_APS][6];
  uint8_t auth[KNOWN_APS];
};
KnownNet known[KNOWN_NETS];
bool loaded = false;

Report rep;
ApInfo *aps = nullptr;  // our copy of the scanner's table (~3.5 KB, allocated once)
int apCount = 0;
uint32_t lastBuildMs = 0, lastSweeps = 0, noteUntil = 0;
char note[64] = "";
int loggedBad = -1, loggedWarn = -1, loggedLines = -1;

void load() {
  if (loaded) return;
  loaded = true;
  Preferences p;
  if (p.begin("netsec", true)) {
    if (p.getBytesLength("known") == sizeof known) p.getBytes("known", known, sizeof known);
    p.end();
  }
}

void save() {
  Preferences p;
  p.begin("netsec", false);
  p.putBytes("known", known, sizeof known);
  p.end();
}

KnownNet *findKnown(const char *ssid, bool create) {
  for (auto &k : known)
    if (k.ssid[0] && !strcmp(k.ssid, ssid)) return &k;
  if (!create) return nullptr;
  KnownNet *slot = &known[KNOWN_NETS - 1];  // no free slot: reuse the last
  for (auto &k : known)
    if (!k.ssid[0]) {
      slot = &k;
      break;
    }
  memset(slot, 0, sizeof *slot);
  strlcpy(slot->ssid, ssid, sizeof slot->ssid);
  return slot;
}

// Two radios of the same router usually differ only in the first byte's
// "locally administered" bit and/or the last byte.
bool sameDevice(const uint8_t *a, const uint8_t *b) { return !memcmp(a + 1, b + 1, 4); }

bool parseMac(const char *s, uint8_t out[6]) {
  unsigned v[6];
  if (sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return false;
  for (int i = 0; i < 6; i++) out[i] = v[i];
  return true;
}

void macText(char *out, size_t n, const uint8_t *b) {
  snprintf(out, n, "%02X:%02X:%02X:%02X:%02X:%02X", b[0], b[1], b[2], b[3], b[4], b[5]);
}

int authRank(uint8_t a) {  // higher = stronger
  switch (a) {
    case WIFI_AUTH_OPEN: return 0;
    case WIFI_AUTH_WEP: return 1;
    case WIFI_AUTH_WPA_PSK: return 2;
    case WIFI_AUTH_WPA_WPA2_PSK: return 3;
    case WIFI_AUTH_WPA2_PSK: return 4;
    case WIFI_AUTH_WPA2_WPA3_PSK:
    case WIFI_AUTH_WPA2_ENTERPRISE: return 5;
    case WIFI_AUTH_WPA3_PSK: return 6;
    default: return 3;
  }
}

int pcAuthRank(const char *s) {  // Windows' words, e.g. "WPA2-Personal", "WPA3-Personal (H2E)", "Open"
  if (strstr(s, "WPA3")) return strstr(s, "WPA2") ? 5 : 6;
  if (strstr(s, "WPA2")) return 4;
  if (strstr(s, "WPA")) return 2;
  if (strstr(s, "WEP")) return 1;
  if (strstr(s, "Open")) return 0;
  return -1;
}

const char *rankName(int r) {
  static const char *N[] = {"no password", "WEP", "WPA", "WPA/WPA2", "WPA2", "WPA2/WPA3", "WPA3"};
  return r >= 0 && r <= 6 ? N[r] : "?";
}

int mySsids(const char *out[2]) {
  int n = 0;
  const char *cfg = wifiLinkSsid();
  if (cfg && cfg[0]) out[n++] = cfg;
  const PcNet &pn = pcNet();
  if (pn.valid && !pn.wired && pn.ssid[0] && (!n || strcmp(pn.ssid, out[0]))) out[n++] = pn.ssid;
  return n;
}

bool trustedAp(const KnownNet *k, const uint8_t *b, const uint8_t *pcBssid) {
  if (pcBssid && sameDevice(pcBssid, b)) return true;
  if (!k) return false;
  for (int i = 0; i < k->count; i++)
    if (!memcmp(k->bssid[i], b, 6) || sameDevice(k->bssid[i], b)) return true;
  return false;
}

// Lookalike names: the same once case, separators and look-alike characters
// (0/o, 1/l/i, 5/s, ...) are ignored, or one edit apart.
void normalize(const char *s, char *out, size_t n) {
  size_t k = 0;
  for (; *s && k + 1 < n; s++) {
    char c = tolower((unsigned char)*s);
    switch (c) {
      case '0': c = 'o'; break;
      case '1': case 'i': case '|': case '!': c = 'l'; break;
      case '3': c = 'e'; break;
      case '4': case '@': c = 'a'; break;
      case '5': case '$': c = 's'; break;
      case '7': c = 't'; break;
    }
    if (isalnum((unsigned char)c)) out[k++] = c;
  }
  out[k] = 0;
}

int editDistance(const char *a, const char *b) {
  int la = strlen(a), lb = strlen(b);
  if (la > 32 || lb > 32) return 99;
  int prev[33], cur[33];
  for (int j = 0; j <= lb; j++) prev[j] = j;
  for (int i = 1; i <= la; i++) {
    cur[0] = i;
    for (int j = 1; j <= lb; j++)
      cur[j] = min(min(prev[j] + 1, cur[j - 1] + 1), prev[j - 1] + (a[i - 1] != b[j - 1]));
    memcpy(prev, cur, sizeof prev);
  }
  return prev[lb];
}

bool lookalike(const char *mine, const char *other) {
  if (!other[0] || !strcmp(mine, other)) return false;
  char a[33], b[33];
  normalize(mine, a, sizeof a);
  normalize(other, b, sizeof b);
  if (!a[0]) return false;
  return !strcmp(a, b) || (strlen(a) >= 5 && editDistance(a, b) == 1);
}

void checkNetwork(const char *ssid) {
  const PcNet &pn = pcNet();
  bool pcOnIt = pn.valid && !pn.wired && !strcmp(pn.ssid, ssid);
  uint8_t pcB[6];
  bool havePcB = pcOnIt && parseMac(pn.bssid, pcB);
  KnownNet *k = findKnown(ssid, false);

  // Its access points on the air now.
  int idx[WIFI_MAX_APS], n = 0;
  for (int i = 0; i < apCount; i++)
    if (!strcmp(aps[i].ssid, ssid)) idx[n++] = i;

#ifdef HOMEWATCH_PC
  reportAdd(rep, MARK_INFO, "\"%s\" (this PC is on it)", ssid);  // the PC version's network is the PC's own
#else
  reportAdd(rep, MARK_INFO, "\"%s\"%s", ssid, pcOnIt ? " (this PC is on it)" : " (from homewatch_config.h)");
#endif
  if (pcOnIt)
    reportAdd(rep, MARK_INFO, "This PC: %s, %s, %s channel %s", pn.auth, pn.cipher, pn.band[0] ? pn.band : "?", pn.ch);
  if (!n) {
#ifdef HOMEWATCH_PC
    reportAdd(rep, MARK_INFO, "Not on the air nearby, so nothing to check here right now.");
#else
    reportAdd(rep, MARK_INFO, pcOnIt && strstr(pn.band, "5")
                                  ? "Not heard on 2.4 GHz: the board can't hear 5 GHz, so it can't check this one for twins."
                                  : "Not on the air nearby (2.4 GHz), so nothing to check here right now.");
#endif
    return;
  }

  // Nothing trusted yet and the PC's access point isn't heard: trust what's
  // here now, keeping only the strongest security (a weaker one is suspect).
  bool anyTrusted = false;
  for (int j = 0; j < n; j++) anyTrusted |= trustedAp(k, aps[idx[j]].bssid, havePcB ? pcB : nullptr);
  if (!anyTrusted) {
    int best[3] = {-1, -1, -1};  // per band (one slot on the board)
#ifdef HOMEWATCH_PC
    int top = pcOnIt ? pcAuthRank(pn.auth) : -1;
#else
    int top = -1;  // the board: one band, so its best is the top (unchanged)
#endif
    for (int j = 0; j < n; j++) {
      int &b = best[bandSlot(aps[idx[j]].band)];
      b = max(b, authRank(aps[idx[j]].auth));
      top = max(top, b);
    }
    // A band's best is trusted only within the normal tri-band difference
    // (WPA2/WPA3 mixed beside WPA3 only): anything weaker beside your
    // strongest radio, say an open one on 2.4 GHz, is a twin, not yours.
    int floorRank = top == 6 ? 5 : top;
    k = findKnown(ssid, true);
    for (int j = 0; j < n && k->count < KNOWN_APS; j++)
      if (authRank(aps[idx[j]].auth) == best[bandSlot(aps[idx[j]].band)] && authRank(aps[idx[j]].auth) >= floorRank) {
        memcpy(k->bssid[k->count], aps[idx[j]].bssid, 6);
        k->auth[k->count++] = aps[idx[j]].auth;
      }
    save();
    reportAdd(rep, MARK_INFO, "First look at it: trusted the %d access point%s seen now.", k->count,
              k->count == 1 ? "" : "s");
  }

  // The security it's supposed to have, per band: the strongest of the trusted
  // ones there, and the PC's view on the band the PC is connected on.
  int expBand[3] = {-1, -1, -1};
  const ApInfo *ref = nullptr;
  for (int j = 0; j < n; j++) {
    const ApInfo &a = aps[idx[j]];
    int &e = expBand[bandSlot(a.band)];
#ifdef HOMEWATCH_PC
    bool pcsAp = havePcB && !memcmp(a.bssid, pcB, 6);
    if (pcOnIt && (pcsAp || !havePcB)) e = max(e, pcAuthRank(pn.auth));
#else
    if (pcOnIt) e = max(e, pcAuthRank(pn.auth));
#endif
    if (!trustedAp(k, a.bssid, havePcB ? pcB : nullptr)) continue;
    e = max(e, authRank(a.auth));
    if (!ref || a.rssi > ref->rssi) ref = &a;
  }
  if (!ref) ref = &aps[idx[0]];
  // A band with nothing trusted on it expects at least the weakest of your other bands:
  // weaker than all your own radios is still a twin.
  int floorExp = -1;
  for (int e : expBand)
    if (e >= 0) floorExp = floorExp < 0 ? e : min(floorExp, e);
  for (int &e : expBand)
    if (e < 0) e = floorExp;

  // Security of the network itself.
  int r = authRank(ref->auth);
  if (r == 0) reportAdd(rep, MARK_BAD, "No password: anyone nearby can join and see what's sent. Turn on WPA2 or WPA3.");
  else if (r == 1) reportAdd(rep, MARK_BAD, "WEP can be cracked in minutes. Switch the router to WPA2 or WPA3.");
  else if (r == 2) reportAdd(rep, MARK_BAD, "WPA (version 1) is broken. Switch the router to WPA2 or WPA3.");
  else if (r == 3) reportAdd(rep, MARK_WARN, "Still allows old WPA (WPA/WPA2 mixed). Set the router to WPA2 only, or WPA3.");
  else reportAdd(rep, MARK_OK, "Security %s%s", wifiAuthName(ref->auth),
                 r == 4 ? " (good; WPA3 is better if all your devices support it)" : " (good)");
  if (ref->pairwise == WIFI_CIPHER_TYPE_TKIP || ref->pairwise == WIFI_CIPHER_TYPE_TKIP_CCMP ||
      ref->group == WIFI_CIPHER_TYPE_TKIP)
    reportAdd(rep, MARK_WARN, "Uses the old TKIP cipher (%s). Set the router to AES/CCMP only.",
              wifiCipherName(ref->pairwise));
  else if (r >= 2) reportAdd(rep, MARK_OK, "Cipher %s", wifiCipherName(ref->pairwise));
  bool wps = false;
  for (int j = 0; j < n; j++) wps |= aps[idx[j]].wps && trustedAp(k, aps[idx[j]].bssid, havePcB ? pcB : nullptr);
  if (wps)
    reportAdd(rep, MARK_WARN, "WPS is on. Its PIN can be brute-forced to get your WiFi password: turn WPS off in the router.");
  else reportAdd(rep, MARK_OK, "WPS off");

  // What its beacons say about frame protection (heard by the short listens).
  BeaconSecurity bs;
  bool haveBs = false;
  for (int j = 0; j < n && !haveBs; j++)
    if (trustedAp(k, aps[idx[j]].bssid, havePcB ? pcB : nullptr)) haveBs = sniffBeaconSecurity(aps[idx[j]].bssid, bs);
  if (!haveBs) {
    if (r >= 3) reportAdd(rep, MARK_INFO, "Listening to its beacons for frame protection (PMF)...");
  } else if (bs.rsn && bs.capsKnown) {
    if (bs.mfpRequired)
      reportAdd(rep, MARK_OK, "Management frames protected (PMF required): fake disconnect frames can't knock your devices off.");
    else if (bs.mfpCapable)
      reportAdd(rep, MARK_INFO,
                "Frame protection (PMF) is optional: devices that use it can't be knocked off with fake disconnect frames, "
                "older ones still can. Set PMF to 'required' in the router if all your devices cope.");
    else
      reportAdd(rep, MARK_WARN,
                "No frame protection (PMF / 802.11w): anyone nearby can knock your devices off the WiFi with fake disconnect "
                "frames, the attack Attack watch looks for. Turn PMF on in the router, or use WPA3.");
    if (bs.psk && bs.sae)
      reportAdd(rep, MARK_INFO,
                "WPA2/WPA3 mixed (transition) mode: an attacker's twin can lure devices to the weaker WPA2 side. Fine while some "
                "devices only do WPA2; switch to WPA3 only once they all can.");
  }

  // Twins: access points with this name that aren't yours.
  int twins = 0;
  for (int j = 0; j < n; j++) {
    const ApInfo &a = aps[idx[j]];
    char mac[18];
    macText(mac, sizeof mac, a.bssid);
    bool mine = trustedAp(k, a.bssid, havePcB ? pcB : nullptr);
    int ar = authRank(a.auth);
    int expected = expBand[bandSlot(a.band)];
    if (ar < expected) {
      twins++;
      if (mine)
        reportAdd(rep, MARK_BAD, "Your access point %s now offers weaker security (%s, not %s). Check the router.", mac,
                  wifiAuthName(a.auth), rankName(expected));
      else {
        reportAdd(rep, MARK_BAD, "EVIL TWIN likely: %s calls itself \"%s\" with %s (yours: %s), ch %d, %d dBm. Don't join it.",
                  mac, ssid, ar == 0 ? "no password" : wifiAuthName(a.auth), rankName(expected), a.channel, a.rssi);
        // Into the Security log once per access point (this list is rebuilt every few seconds).
        static uint8_t logged[8][6];
        static int loggedNext = 0, loggedN = 0;
        bool already = false;
        for (int q = 0; q < loggedN && !already; q++) already = !memcmp(logged[q], a.bssid, 6);
        if (!already) {
          memcpy(logged[loggedNext], a.bssid, 6);
          loggedNext = (loggedNext + 1) % 8;
          loggedN = min(loggedN + 1, 8);
          secLogAdd(3, "mynet", 0, "Evil twin likely: %s calls itself \"%s\" with %s (yours: %s), channel %d.", mac, ssid,
                    ar == 0 ? "no password" : wifiAuthName(a.auth), rankName(expected), a.channel);
        }
      }
    } else if (!mine) {
      twins++;
      reportAdd(rep, MARK_WARN,
                "Unknown access point %s with your network's name (ch %d, %d dBm). Your extender or mesh node? "
                "Then hold the lower button to trust it. If not, it may be a twin.",
                mac, a.channel, a.rssi);
    }
  }
  if (!twins) {
    char chans[40] = "";
    for (int j = 0; j < n; j++) {
      bool seen = false;
      for (int m = 0; m < j; m++) seen |= aps[idx[m]].channel == aps[idx[j]].channel;
      if (seen) continue;
      char c[8];
      snprintf(c, sizeof c, "%s%d", chans[0] ? ", " : "", aps[idx[j]].channel);
      strlcat(chans, c, sizeof chans);
    }
    reportAdd(rep, MARK_OK, "No twins: %d access point%s, all yours (channel %s)", n, n == 1 ? "" : "s", chans);
  }
}

void build(uint32_t now) {
  load();
  reportClear(rep);
  if (!aps) aps = new (std::nothrow) ApInfo[WIFI_MAX_APS];
  if (!aps) {
    reportAdd(rep, MARK_BAD, "Out of memory");
    return;
  }
  apCount = wifiScanSnapshot(aps, WIFI_MAX_APS, 30000, false);
  if (!apCount && !wifiScanSweeps()) {
    reportAdd(rep, MARK_INFO, "Listening for access points...");
    return;
  }
  const char *mine[2];
  int nm = mySsids(mine);
  if (!nm) {
#ifdef HOMEWATCH_PC
    reportAdd(rep, MARK_INFO, "Which network is yours? Connect this PC to it: the PC version checks the network the PC is on.");
#else
    reportAdd(rep, MARK_INFO,
              "Which network is yours? Connect this PC to it (the companion tells the board), or put its name in "
              "WIFI_SSID in homewatch_config.h.");
#endif
  }
  for (int i = 0; i < nm; i++) checkNetwork(mine[i]);

  // Lookalike names of yours, one line per name.
  for (int i = 0; i < nm; i++)
    for (int a = 0; a < apCount; a++) {
      if (!lookalike(mine[i], aps[a].ssid)) continue;
      bool dup = false;
      for (int b = 0; b < a; b++) dup |= !strcmp(aps[b].ssid, aps[a].ssid);
      if (dup) continue;
      reportAdd(rep, MARK_WARN, "Lookalike name \"%s\" (ch %d, %d dBm) next to \"%s\": a possible trap. Don't join it.",
                aps[a].ssid, aps[a].channel, aps[a].rssi, mine[i]);
    }
#ifdef HOMEWATCH_PC
  if (nm) reportAdd(rep, MARK_INFO, "%d access points around (2.4, 5 and 6 GHz).", apCount);
#else
  if (nm) reportAdd(rep, MARK_INFO, "The board only hears 2.4 GHz. %d access points around.", apCount);
#endif
}

void trustNow() {
  const char *mine[2];
  int nm = mySsids(mine), total = 0;
  for (int i = 0; i < nm; i++) {
    int n = 0;
    for (int a = 0; a < apCount; a++) n += !strcmp(aps[a].ssid, mine[i]);
    if (!n) continue;
    KnownNet *k = findKnown(mine[i], true);
    k->count = 0;
    for (int a = 0; a < apCount && k->count < KNOWN_APS; a++)
      if (!strcmp(aps[a].ssid, mine[i])) {
        memcpy(k->bssid[k->count], aps[a].bssid, 6);
        k->auth[k->count++] = aps[a].auth;
      }
    total += k->count;
    Serial.printf("[mynet] trusted %d access points of \"%s\"\n", k->count, mine[i]);
  }
  if (total) save();
  snprintf(note, sizeof note, total ? "Trusted the %d access point%s seen now" : "None of your networks is on the air here",
           total, total == 1 ? "" : "s");
  noteUntil = millis() + 4000;
}

// Every 30 s, a 1.5 s listen to your own access points' beacons on one of
// their channels (taking turns), for what the scanner can't tell: frame
// protection and transition mode. Receive only; the scanner pauses meanwhile.
void captureService(uint32_t now) {
  if (!SNIFF_POSSIBLE) return;  // the PC version can't listen to beacons
  if (capAskedMs) {
    if (!capHeardMs && sniffChannel() == capCh) capHeardMs = now;
    bool heardEnough = capHeardMs && now - capHeardMs >= 1500;
    if (heardEnough || now - capAskedMs > 8000) {
      sniffRelease();
      sniffWatchBeacons(nullptr, 0);
      capAskedMs = 0;
      nextCapMs = now + 30000;
      lastBuildMs = 0;  // show what it heard
    }
    return;
  }
  if ((int32_t)(now - nextCapMs) < 0 || !aps) return;
  uint8_t list[BEACON_WATCH][6], chans[BEACON_WATCH];
  int n = 0, nc = 0;
  for (int i = 0; i < apCount && n < BEACON_WATCH; i++) {
    if (!aps[i].ssid[0] || !netsecIsMySsid(aps[i].ssid) || !netsecIsMyAp(aps[i].bssid)) continue;
    memcpy(list[n++], aps[i].bssid, 6);
    bool have = false;
    for (int c = 0; c < nc; c++) have |= chans[c] == aps[i].channel;
    if (!have && aps[i].channel >= 1 && aps[i].channel <= 13) chans[nc++] = aps[i].channel;
  }
  if (!n || !nc) {
    nextCapMs = now + 5000;
    return;
  }
  capCh = chans[capTurn++ % nc];
  sniffWatchBeacons(list, n);
  sniffAcquire(SNIFF_BEACONS);
  sniffLockChannel(capCh);
  capAskedMs = now;
  capHeardMs = 0;
  Serial.printf("[mynet] listening to %d of your access points' beacons on channel %u\n", n, capCh);
}

void draw(uint32_t now) {
  char right[24];
  uint16_t color = TFT_GREEN;
  if (rep.bad) snprintf(right, sizeof right, "%d problem%s", rep.bad, rep.bad == 1 ? "" : "s"), color = TFT_RED;
  else if (rep.warn) snprintf(right, sizeof right, "%d warning%s", rep.warn, rep.warn == 1 ? "" : "s"), color = TFT_ORANGE;
  else snprintf(right, sizeof right, "%s", apCount ? "all good" : "");
  reportDraw(rep, "My network", right, color, nullptr, rep.count > 8 ? "scroll, hold: trust" : "hold: trust");
  if ((int32_t)(noteUntil - now) > 0) {  // a short confirmation over the list
    frame.fillRoundRect(20, 60, SCREEN_W - 40, 40, 6, TFT_DARKGREY);
    frame.setTextColor(TFT_WHITE);
    frame.setTextDatum(MC_DATUM);
    frame.drawString(note, SCREEN_W / 2, 80);
    frame.setTextDatum(TL_DATUM);
    pushFrame();
  }
}

void enter() {
  rep.first = 0;
  lastBuildMs = 0;
  loggedBad = loggedWarn = loggedLines = -1;
  wifiScanAcquire();
  capAskedMs = 0;
  nextCapMs = millis() + 4000;  // after the first sweep has found your access points
  Serial.println("[screen] My network");
}

void leave() {
  if (capAskedMs) {
    sniffRelease();
    sniffWatchBeacons(nullptr, 0);
    capAskedMs = 0;
  }
  wifiScanRelease();
}

void tick(uint32_t now, const Input &in) {
  bool dirty = false;
  captureService(now);
  if (in.lowerShort && reportScroll(rep)) dirty = true;
  if (in.lowerLong) {
    trustNow();
    lastBuildMs = 0;
  }
  if (!lastBuildMs || wifiScanSweeps() != lastSweeps || now - lastBuildMs >= 2000) {
    lastSweeps = wifiScanSweeps();
    lastBuildMs = now;
    int first = rep.first;
    build(now);
    rep.first = first;
    if (rep.bad != loggedBad || rep.warn != loggedWarn || rep.count != loggedLines) {
      loggedBad = rep.bad;
      loggedWarn = rep.warn;
      loggedLines = rep.count;
      reportLog(rep, "My network");
    }
    dirty = true;
  }
  if (dirty || (int32_t)(noteUntil - now) > -300) draw(now);
}

}  // namespace

bool netsecIsMySsid(const char *ssid) {
  const char *mine[2];
  int nm = mySsids(mine);
  for (int i = 0; i < nm; i++)
    if (!strcmp(mine[i], ssid)) return true;
  return false;
}

bool netsecIsMyAp(const uint8_t bssid[6]) {
  load();
  const PcNet &pn = pcNet();
  uint8_t pcB[6];
  if (pn.valid && !pn.wired && parseMac(pn.bssid, pcB) && sameDevice(pcB, bssid)) return true;
  for (const auto &k : known)
    if (k.ssid[0] && netsecIsMySsid(k.ssid) && trustedAp(&k, bssid, nullptr)) return true;
  return false;
}

const Page myNetPage = {"My network", enter, leave, tick, 0};
