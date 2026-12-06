#include "sniff.h"
#include <WiFi.h>
#include <esp_wifi.h>
#include <algorithm>
#include "display.h"  // printableCopy
#ifdef HOMEWATCH_PC
#include "wifi_pc.h"  // wifiPcBeaconSecurity
#endif

namespace {

constexpr uint32_t HOP_MS = 250;  // 13 channels: round in ~3 s

// What the radio callback hands over (it runs in the WiFi task, so it only
// copies the few fields we need into a ring; the main loop does the rest).
struct Raw {
  uint32_t ms;
  uint8_t sub, ch;
  int8_t rssi;
  bool prot;
  uint8_t a1[6], a2[6], a3[6];  // receiver, sender, network (BSSID)
  uint16_t reason;
  uint8_t ssidLen;
  char ssid[32];
  uint8_t sec;  // beacons: SEC_* bits below
  bool watched, newAp;  // beacons: from an access point My network asked about / one Hidden cameras hasn't listed yet
};
enum : uint8_t { SEC_RSN = 1, SEC_PSK = 2, SEC_SAE = 4, SEC_ENT = 8, SEC_OWE = 16, SEC_MFPC = 32, SEC_MFPR = 64, SEC_CAPS = 128 };

// Beacons: only from the access points My network asked about.
uint8_t watchB[BEACON_WATCH][6];
volatile int watchN = 0;
BeaconSecurity beaconSec[BEACON_WATCH];
int beaconSecN = 0;

// The RSN element (tag 48) of a beacon: which key management suites it
// offers and its capabilities field (bit 7 = management-frame protection
// capable, bit 6 = required). Layout: version 2, group cipher 4, pairwise
// count 2 + 4 each, AKM count 2 + 4 each, capabilities 2.
uint8_t parseRsn(const uint8_t *e, int len) {
  uint8_t s = SEC_RSN;
  int p = 2 + 4;  // version, group cipher
  if (p + 2 > len) return s;
  int pc = e[p] | (e[p + 1] << 8);
  p += 2 + 4 * pc;
  if (p + 2 > len) return s;
  int ac = e[p] | (e[p + 1] << 8);
  p += 2;
  for (int k = 0; k < ac && p + 4 <= len; k++, p += 4) {
    if (e[p] != 0x00 || e[p + 1] != 0x0f || e[p + 2] != 0xac) continue;  // not an 802.11 standard suite
    switch (e[p + 3]) {
      case 2: case 4: case 6: s |= SEC_PSK; break;           // PSK, FT-PSK, PSK-SHA256 (WPA2-Personal)
      case 8: case 9: case 24: case 25: s |= SEC_SAE; break;  // SAE (WPA3-Personal), FT-SAE, SAE-EXT
      case 18: s |= SEC_OWE; break;                           // Enhanced Open
      default: s |= SEC_ENT; break;                           // 802.1X variants (Enterprise)
    }
  }
  if (p + 2 <= len) {
    uint16_t caps = e[p] | (e[p + 1] << 8);
    s |= SEC_CAPS;
    if (caps & 0x80) s |= SEC_MFPC;
    if (caps & 0x40) s |= SEC_MFPR;
  }
  return s;
}
constexpr int RING = 64;
Raw *ring = nullptr;  // the big tables live in PSRAM, made the first time a page listens
volatile int head = 0, tail = 0;
volatile uint32_t dropped = 0, framesSeen = 0;
volatile uint8_t want = 0;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

int holders = 0;
bool on = false;
uint8_t lockCh = 0, curCh = 1;
uint32_t lastHopMs = 0;
const char *note = "";

DeauthStats ds;
uint16_t secCount[60];
uint32_t secStamp[60];

ProbeDevice *probes = nullptr;
uint16_t (*nameHash)[12] = nullptr;  // names heard per device, to count them without storing them all
uint8_t *nameHashN = nullptr;

// SNIFF_DATA: senders of data frames (filled in by the radio callback, under mux) and access points.
Station *stations = nullptr;
volatile int stationN = 0;
SniffAp *apList = nullptr;
volatile int apN = 0;
uint32_t listenMs[14];   // per channel, since listening started
uint32_t chSinceMs = 0;  // when the radio moved to the current channel
uint8_t appliedFilter = 0;

bool allocate() {
  if (!ring) ring = (Raw *)heap_caps_calloc(RING, sizeof(Raw), MALLOC_CAP_SPIRAM);
  if (!probes) probes = (ProbeDevice *)heap_caps_calloc(PROBE_DEVICES, sizeof(ProbeDevice), MALLOC_CAP_SPIRAM);
  if (!nameHash) nameHash = (uint16_t(*)[12])heap_caps_calloc(PROBE_DEVICES, sizeof(uint16_t) * 12, MALLOC_CAP_SPIRAM);
  if (!nameHashN) nameHashN = (uint8_t *)heap_caps_calloc(PROBE_DEVICES, 1, MALLOC_CAP_SPIRAM);
  if (!stations) stations = (Station *)heap_caps_calloc(STATION_MAX, sizeof(Station), MALLOC_CAP_SPIRAM);
  if (!apList) apList = (SniffAp *)heap_caps_calloc(SNIFF_APS, sizeof(SniffAp), MALLOC_CAP_SPIRAM);
  return ring && probes && nameHash && nameHashN && stations && apList;
}

int apIndex(const uint8_t *bssid) {
  for (int k = 0; k < apN; k++)
    if (!memcmp(apList[k].bssid, bssid, 6)) return k;
  return -1;
}
bool apListed(const uint8_t *bssid) { return apIndex(bssid) >= 0; }

// A data frame (radio callback): who sent it to whom, and how long it was. Only
// frames between a device and an access point; the contents are never read.
volatile uint32_t dataFrames = 0;  // every data frame the radio passed up, for the page's summary

// One transmitter being tracked down (sniffTrack): its latest signal.
volatile bool trackOn = false;
uint8_t trackMac[6];
volatile int8_t trackRssi = 0;
volatile uint32_t trackMs = 0, trackFrames = 0;

inline void trackCheck(const uint8_t *frame, const wifi_promiscuous_pkt_t *p) {
  if (!trackOn || memcmp(frame + 10, trackMac, 6)) return;  // address 2 = whoever transmitted the frame
  trackRssi = p->rx_ctrl.rssi;
  trackMs = millis();
  trackFrames = trackFrames + 1;
}

void onData(const wifi_promiscuous_pkt_t *p) {
  int len = p->rx_ctrl.sig_len;
  const uint8_t *f = p->payload;
  dataFrames++;
  if (len < 24 || !stations) return;
  trackCheck(f, p);
  uint8_t dir = f[1] & 3;  // bit 0: to the access point, bit 1: from it
  if (dir != 1 && dir != 2) return;
  const uint8_t *sta = dir == 1 ? f + 10 : f + 4;
  const uint8_t *bss = dir == 1 ? f + 4 : f + 10;
  if (sta[0] & 1) return;  // a group address, not a device
  uint32_t ms = millis();
  portENTER_CRITICAL(&mux);
  int k = 0;
  while (k < stationN && memcmp(stations[k].mac, sta, 6)) k++;
  if (k == stationN) {
    if (stationN < STATION_MAX) stationN++;
    else  // full: reuse the one heard longest ago
      for (int j = k = 0; j < STATION_MAX; j++)
        if ((int32_t)(stations[j].lastMs - stations[k].lastMs) < 0) k = j;
    memset(&stations[k], 0, sizeof(Station));
    memcpy(stations[k].mac, sta, 6);
    stations[k].firstMs = ms;
  }
  Station &s = stations[k];
  if (dir == 1) {
    s.upFrames++;
    s.upBytes += len;
    s.rssi = p->rx_ctrl.rssi;
  } else {
    s.downBytes += len;
  }
  memcpy(s.bssid, bss, 6);
  s.ch = p->rx_ctrl.channel;
  s.lastMs = ms;
  portEXIT_CRITICAL(&mux);
}
int probeCount = 0;
uint32_t probeFrames = 0;

const uint8_t BROADCAST[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

void onFrame(void *buf, wifi_promiscuous_pkt_type_t type) {
  if (!ring) return;
  framesSeen = framesSeen + 1;
  const auto *p = (const wifi_promiscuous_pkt_t *)buf;
  if (type == WIFI_PKT_DATA) {
    if (want & SNIFF_DATA) onData(p);
    return;
  }
  if (type != WIFI_PKT_MGMT) return;
  int len = (int)p->rx_ctrl.sig_len - 4;  // without the checksum
  const uint8_t *f = p->payload;
  if (len < 24) return;
  trackCheck(f, p);
  uint8_t sub = f[0] >> 4;
  bool deauth = sub == 12 || sub == 10;  // deauthentication, disassociation
  bool watched = false, newAp = false;
  if (sub == 8) {  // beacons: only from the access points asked about, or ones not listed yet
    if (want & SNIFF_BEACONS)
      for (int k = 0; k < watchN && !watched; k++) watched = !memcmp(watchB[k], f + 16, 6);
    if ((want & SNIFF_DATA) && apList) {
      int k = apIndex(f + 16);
      if (k >= 0) apList[k].rssi = p->rx_ctrl.rssi;  // listed already: keep its signal current
      else newAp = apN < SNIFF_APS;
    }
  }
  bool beacon = watched || newAp;
  if (!((deauth && (want & SNIFF_DEAUTH)) || (sub == 4 && (want & SNIFF_PROBES)) || beacon)) return;
  Raw r;
  r.ms = millis();
  r.sub = sub;
  r.ch = p->rx_ctrl.channel;
  r.rssi = p->rx_ctrl.rssi;
  r.prot = f[1] & 0x40;
  memcpy(r.a1, f + 4, 6);
  memcpy(r.a2, f + 10, 6);
  memcpy(r.a3, f + 16, 6);
  r.reason = (deauth && len >= 26) ? (f[24] | (f[25] << 8)) : 0;
  r.ssidLen = 0;
  r.sec = 0;
  r.watched = watched;
  r.newAp = newAp;
  if (beacon)  // tagged fields start after the 12 fixed bytes (timestamp, interval, capabilities)
    for (int i = 36; i + 2 <= len;) {
      uint8_t tag = f[i], l = f[i + 1];
      if (i + 2 + l > len) break;
      if (tag == 0 && !r.ssidLen) {
        r.ssidLen = min<int>(l, 32);
        memcpy(r.ssid, f + i + 2, r.ssidLen);
      }
      if (tag == 48) r.sec = parseRsn(f + i + 2, l);
      i += 2 + l;
    }
  if (sub == 4)  // probe request: find the SSID element among the tagged fields
    for (int i = 24; i + 2 <= len;) {
      uint8_t tag = f[i], l = f[i + 1];
      if (i + 2 + l > len) break;
      if (tag == 0) {
        r.ssidLen = min<int>(l, 32);
        memcpy(r.ssid, f + i + 2, r.ssidLen);
        break;
      }
      i += 2 + l;
    }
  portENTER_CRITICAL(&mux);
  int next = (head + 1) % RING;
  if (next != tail) {
    ring[head] = r;
    head = next;
  } else {
    dropped++;
  }
  portEXIT_CRITICAL(&mux);
}

void handleDeauth(const Raw &r) {
  ds.total++;
  if (!memcmp(r.a1, BROADCAST, 6)) ds.broadcast++;
  if (r.ch < 14) ds.perChannel[r.ch]++;
  uint32_t s = r.ms / 1000;
  int i = s % 60;
  if (secStamp[i] != s) {
    secStamp[i] = s;
    secCount[i] = 0;
  }
  secCount[i]++;
  memmove(&ds.recent[1], &ds.recent[0], sizeof(DeauthEvent) * (DEAUTH_RECENT - 1));
  DeauthEvent &e = ds.recent[0];
  e.ms = r.ms;
  e.ch = r.ch;
  e.rssi = r.rssi;
  memcpy(e.src, r.a2, 6);
  memcpy(e.dst, r.a1, 6);
  memcpy(e.bssid, r.a3, 6);
  e.reason = r.reason;
  e.disassoc = r.sub == 10;
  e.prot = r.prot;
  if (ds.recentCount < DEAUTH_RECENT) ds.recentCount++;
}

uint16_t hashName(const char *s, int n) {
  uint16_t h = 5381;
  for (int i = 0; i < n; i++) h = h * 33 + (uint8_t)s[i];
  return h ? h : 1;
}

void handleProbe(const Raw &r) {
  probeFrames++;
  int k = 0;
  while (k < probeCount && memcmp(probes[k].mac, r.a2, 6)) k++;
  if (k == probeCount) {
    if (probeCount < PROBE_DEVICES) probeCount++;
    else  // full: forget the one heard longest ago
      for (int j = k = 0; j < PROBE_DEVICES; j++)
        if ((int32_t)(probes[j].lastMs - probes[k].lastMs) < 0) k = j;
    memset(&probes[k], 0, sizeof probes[k]);
    memcpy(probes[k].mac, r.a2, 6);
    probes[k].randomized = r.a2[0] & 0x02;  // "locally administered": a made-up address
    probes[k].firstMs = r.ms;
    nameHashN[k] = 0;
  }
  ProbeDevice &d = probes[k];
  d.rssi = r.rssi;
  d.lastMs = r.ms;
  d.count++;
  if (!r.ssidLen) return;  // "any network": no name given
  uint16_t h = hashName(r.ssid, r.ssidLen);
  for (int j = 0; j < nameHashN[k]; j++)
    if (nameHash[k][j] == h) return;
  if (nameHashN[k] < 12) nameHash[k][nameHashN[k]++] = h;
  if (d.ssidTotal < 255) d.ssidTotal++;
  if (d.ssidCount < 4) {
    char raw[33];
    memcpy(raw, r.ssid, r.ssidLen);
    raw[r.ssidLen] = 0;
    printableCopy(d.ssids[d.ssidCount++], sizeof d.ssids[0], raw);
  }
}

void handleBeacon(const Raw &r) {
  int k = 0;
  while (k < beaconSecN && memcmp(beaconSec[k].bssid, r.a3, 6)) k++;
  if (k == beaconSecN) {
    if (beaconSecN < BEACON_WATCH) beaconSecN++;
    else
      for (int j = k = 0; j < BEACON_WATCH; j++)  // full: reuse the one heard longest ago
        if ((int32_t)(beaconSec[j].lastMs - beaconSec[k].lastMs) < 0) k = j;
    memcpy(beaconSec[k].bssid, r.a3, 6);
  }
  BeaconSecurity &b = beaconSec[k];
  b.lastMs = r.ms;
  b.rsn = r.sec & SEC_RSN;
  b.psk = r.sec & SEC_PSK;
  b.sae = r.sec & SEC_SAE;
  b.enterprise = r.sec & SEC_ENT;
  b.owe = r.sec & SEC_OWE;
  b.capsKnown = r.sec & SEC_CAPS;
  b.mfpCapable = r.sec & SEC_MFPC;
  b.mfpRequired = r.sec & SEC_MFPR;
}

void handleNewAp(const Raw &r) {
  if (apN >= SNIFF_APS || apListed(r.a3)) return;
  SniffAp &a = apList[apN];
  memcpy(a.bssid, r.a3, 6);
  a.ch = r.ch;
  a.rssi = r.rssi;
  char raw[33];
  memcpy(raw, r.ssid, r.ssidLen);
  raw[r.ssidLen] = 0;
  printableCopy(a.ssid, sizeof a.ssid, raw);
  apN = apN + 1;
}

}  // namespace

void sniffWatchBeacons(const uint8_t (*bssids)[6], int n) {
  n = constrain(n, 0, BEACON_WATCH);
  watchN = 0;  // the radio callback stops matching while the list changes
  for (int k = 0; k < n; k++) memcpy(watchB[k], bssids[k], 6);
  watchN = n;
}

bool sniffBeaconSecurity(const uint8_t bssid[6], BeaconSecurity &out) {
#ifdef HOMEWATCH_PC
  return wifiPcBeaconSecurity(bssid, out);  // Windows passes each beacon's elements on with its scans
#endif
  for (int k = 0; k < beaconSecN; k++)
    if (!memcmp(beaconSec[k].bssid, bssid, 6)) {
      out = beaconSec[k];
      return true;
    }
  return false;
}

void sniffAcquire(uint8_t what) {
  allocate();
  if (!holders++) {  // a fresh start: forget what earlier pages heard
    ds = DeauthStats();
    memset(secStamp, 0, sizeof secStamp);
    probeCount = 0;
    probeFrames = 0;
    dropped = 0;
    portENTER_CRITICAL(&mux);
    stationN = 0;
    portEXIT_CRITICAL(&mux);
    apN = 0;
    dataFrames = 0;
    memset(listenMs, 0, sizeof listenMs);
  }
  want |= what;
}

void sniffRelease() {
  if (holders > 0) holders--;
  if (!holders) {
    want = 0;
    lockCh = 0;
  }
}

void sniffLockChannel(uint8_t ch) { lockCh = ch <= 13 ? ch : 0; }
uint8_t sniffChannel() { return on ? curCh : 0; }
bool sniffBusy() { return (SNIFF_POSSIBLE && holders > 0) || on; }  // the PC never takes the radio
bool sniffHopping() { return on && !lockCh && WiFi.status() != WL_CONNECTED; }
const char *sniffNote() { return note; }
uint32_t sniffProbeFrames() { return probeFrames; }
uint32_t sniffDropped() { return dropped; }
uint32_t sniffFramesSeen() { return framesSeen; }

void sniffService(uint32_t now) {
#ifdef HOMEWATCH_PC
  note = holders > 0 ? SNIFF_PC_NOTE : "";
  return;
#endif
  if (holders > 0 && !on) {
    if (!allocate()) {
      note = "out of memory";
      return;
    }
    if (WiFi.scanComplete() == WIFI_SCAN_RUNNING) return;  // let the last page's scan finish first
    if (WiFi.getMode() == WIFI_OFF) WiFi.mode(WIFI_STA);
    appliedFilter = 0;
    esp_wifi_set_promiscuous_rx_cb(&onFrame);
    if (esp_wifi_set_promiscuous(true) != ESP_OK) {
      note = "couldn't start listening";
      return;
    }
    on = true;
    lastHopMs = 0;
    chSinceMs = now;
    note = "";
    Serial.println("[sniff] listening (receive only)");
  }
  if (!holders && on) {
    esp_wifi_set_promiscuous(false);
    on = false;
    Serial.println("[sniff] stopped");
    return;
  }
  if (!on) return;
  // Data frames only when Hidden cameras asks for them (there are many).
  uint8_t filter = (want & SNIFF_DATA) ? 2 : 1;
  if (filter != appliedFilter) {
    wifi_promiscuous_filter_t flt = {};
    flt.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT |
                      (filter == 2 ? WIFI_PROMIS_FILTER_MASK_DATA | WIFI_PROMIS_FILTER_MASK_DATA_MPDU | WIFI_PROMIS_FILTER_MASK_DATA_AMPDU : 0);
    esp_wifi_set_promiscuous_filter(&flt);
    appliedFilter = filter;
    Serial.printf("[sniff] %s\n", filter == 2 ? "also counting data frames (addresses and length only)" : "management frames only");
  }

  for (int n = 0; n < 48; n++) {  // hand over what the radio caught
    Raw r;
    bool got = false;
    portENTER_CRITICAL(&mux);
    if (tail != head) {
      r = ring[tail];
      tail = (tail + 1) % RING;
      got = true;
    }
    portEXIT_CRITICAL(&mux);
    if (!got) break;
    if (r.sub == 4) handleProbe(r);
    else if (r.sub == 8) {
      if (r.watched) handleBeacon(r);
      if (r.newAp) handleNewAp(r);
    } else handleDeauth(r);
  }

  if (WiFi.status() == WL_CONNECTED) {  // joined: the radio must stay on the network's channel
    curCh = WiFi.channel();
    note = "WiFi is joined: listening on its channel only";
    return;
  }
  note = "";
  uint32_t dwell = (want & SNIFF_DATA) ? 1000 : HOP_MS;  // longer for Hidden cameras: enough to measure a stream
  uint8_t target = lockCh ? lockCh : (now - lastHopMs >= dwell ? curCh % 13 + 1 : curCh);
  if (target != curCh || !lastHopMs) {
    if (curCh >= 1 && curCh <= 13) listenMs[curCh] += now - chSinceMs;
    chSinceMs = now;
    if (esp_wifi_set_channel(target, WIFI_SECOND_CHAN_NONE) == ESP_OK) curCh = target;
    lastHopMs = now ? now : 1;
  }
}

int sniffStations(Station *out, int max) {
  if (!stations) return 0;
  portENTER_CRITICAL(&mux);
  int n = min((int)stationN, max);
  for (int i = 0; i < n; i++) out[i] = stations[i];
  portEXIT_CRITICAL(&mux);
  std::sort(out, out + n, [](const Station &a, const Station &b) { return a.upBytes > b.upBytes; });
  return n;
}

int sniffAps(SniffAp *out, int max) {
  if (!apList) return 0;
  int n = min((int)apN, max);
  for (int i = 0; i < n; i++) out[i] = apList[i];
  return n;
}

uint32_t sniffDataFrames() { return dataFrames; }

void sniffTrack(const uint8_t *mac) {
  trackOn = false;  // the radio callback stops matching while the address changes
  trackFrames = 0;
  trackMs = 0;
  if (!mac) return;
  memcpy(trackMac, mac, 6);
  trackOn = true;
}

bool sniffTrackReading(int8_t &rssi, uint32_t &lastMs, uint32_t &frames) {
  rssi = trackRssi;
  lastMs = trackMs;
  frames = trackFrames;
  return frames > 0;
}

uint32_t sniffListenMs(uint8_t ch) {
  if (ch < 1 || ch > 13) return 0;
  return listenMs[ch] + (on && ch == curCh ? millis() - chSinceMs : 0);
}

void sniffDeauth(DeauthStats &out) {
  out = ds;
  uint32_t nowS = millis() / 1000;
  out.lastMinute = out.last10s = 0;
  for (int k = 0; k < 60; k++) {
    uint32_t s = nowS - k;
    int i = s % 60;
    out.perSecond[k] = secStamp[i] == s ? secCount[i] : 0;
    out.lastMinute += out.perSecond[k];
    if (k < 10) out.last10s += out.perSecond[k];
  }
}

int sniffProbes(ProbeDevice *out, int max) {
  if (!probes) return 0;
  int n = min(probeCount, max);
  for (int i = 0; i < probeCount && i < max; i++) out[i] = probes[i];
  std::sort(out, out + n, [](const ProbeDevice &a, const ProbeDevice &b) { return (int32_t)(a.lastMs - b.lastMs) > 0; });
  return n;
}
