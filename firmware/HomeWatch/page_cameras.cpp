// Hidden cameras (menu "Security", listen-only): signs of WiFi cameras near
// you, for a hotel room or a rental. The board listens on every 2.4 GHz
// channel, about a second each, and looks at who sends data frames, never at
// what's in them (it's encrypted anyway):
//   - a device whose hardware address belongs to a camera maker (camera_ouis.h)
//   - a device that keeps uploading a lot, the way a camera streams video
//   - access points named like a cheap camera's own hotspot (IPCAM, V380...)
// It can't hear 5 GHz cameras, wired ones, or ones that only record to a card.
// A phone's flashlight, shone around the room, shows lenses as small glints.
// Findings:  lower tap: scroll    hold: start over    upper tap: pick a signal to track
// Pick list: everything heard, suspects first.  lower tap: next   hold: previous
//            upper tap: track it in Finder (the first row goes back to the findings)
// Tracking happens in Finder (finderTrackHeard): its warmer / colder meter
// follows that one transmitter with the listener on its channel; any tap
// there comes back to this list, with what was heard kept.
// Nothing is transmitted: the radio only receives (sniff.h).

#include <new>
#include <utility>  // std::swap
#include "security_pages.h"
#include "scanner_pages.h"  // finderTrackHeard
#include "display.h"
#include "report.h"
#include "sniff.h"
#include "seclog.h"
#include "camera_ouis.h"
#include "camera_signs.h"

namespace {

constexpr uint32_t SWEEP_MS = 14000;       // one pass over channels 1-13
constexpr uint32_t STREAM_KBPS = 250;      // a steady upload this big looks like video
Report rep;
Station *st = nullptr;
SniffAp aps[SNIFF_APS];
uint32_t startMs = 0, lastBuildMs = 0;
int suspects = 0;
int loggedBad = -1, loggedWarn = -1;

enum View : uint8_t { V_REPORT, V_PICK };
View view = V_REPORT;
bool resuming = false;  // camerasResume(): back from Finder, the listener already held

// Everything heard, for the pick list: suspects first, then by signal strength.
struct Signal {
  uint8_t mac[6];
  uint8_t ch;
  int8_t rssi;
  uint8_t level;  // 3 a camera maker's, 2 worth checking (streams, camera-like name), 0 the rest
  bool ap;
  char label[48];
};
constexpr int SIGNALS_MAX = 40;
Signal *sig = nullptr;  // in PSRAM
int sigCount = 0, pick = 0, pickTop = 0;  // pick 0 = "back to the findings", k = sig[k - 1]
constexpr int PICK_ROWS = 8;

const char *maker(const uint8_t *mac) {
  if (mac[0] & 0x02) return nullptr;  // a made-up (randomized) address has no maker
  uint32_t oui = ((uint32_t)mac[0] << 16) | (mac[1] << 8) | mac[2];
  for (const CameraOui *c = CAMERA_OUIS; c->maker; c++)
    if (c->oui == oui) return c->maker;
  return nullptr;
}

bool cameraName(const char *ssid) {
  char up[33];
  int n = 0;
  for (; ssid[n] && n < 32; n++) up[n] = toupper((unsigned char)ssid[n]);
  up[n] = 0;
  if (strstr(up, "CAM") || !strncmp(up, "IPC-", 4) || !strncmp(up, "IPC_", 4) || !strncmp(up, "V380", 4) ||
      !strncmp(up, "YCC365", 6))
    return true;
  if (!strncmp(up, "MV", 2) && n >= 8) {  // "MV" + a long number: V380-style cameras' hotspots
    for (int i = 2; i < n; i++)
      if (!isdigit((unsigned char)up[i])) return false;
    return true;
  }
  return false;
}

const char *networkName(const uint8_t *bssid, int apCount) {
  for (int i = 0; i < apCount; i++)
    if (!memcmp(aps[i].bssid, bssid, 6)) return aps[i].ssid[0] ? aps[i].ssid : "(hidden name)";
  return "an unknown network";
}

const char *closeness(int rssi) {
  if (!rssi) return "";
  return rssi > -50 ? ", very close" : rssi > -65 ? ", nearby" : rssi > -80 ? ", further away" : ", far";
}

// Each suspect goes to the Security log once.
void logOnce(Mark m, const uint8_t *mac, const char *fmt, const char *a, const char *b) {
  static uint8_t logged[8][6];
  static int next = 0, count = 0;
  for (int i = 0; i < count; i++)
    if (!memcmp(logged[i], mac, 6)) return;
  memcpy(logged[next], mac, 6);
  next = (next + 1) % 8;
  count = min(count + 1, 8);
  secLogAdd(m, "cameras", 0, fmt, a, b);
}

void build(uint32_t now) {
  int first = rep.first;
  reportClear(rep);
  suspects = 0;
  int n = sniffStations(st, STATION_MAX);
  int apCount = sniffAps(aps, SNIFF_APS);
  uint32_t listened = now - startMs;
  if (sniffNote()[0]) reportAdd(rep, MARK_INFO, "%s", sniffNote());
  if (listened < SWEEP_MS && SNIFF_POSSIBLE)
    reportAdd(rep, MARK_INFO, "Listening on every 2.4 GHz channel: %lu of %lu s. Stay in the room.",
              (unsigned long)(listened / 1000), (unsigned long)(SWEEP_MS / 1000));

  char mac[18], line[120];
  int senders = 0;
  for (int i = 0; i < n; i++) {
    const Station &s = st[i];
    if (!s.upFrames) continue;
    senders++;
    snprintf(mac, sizeof mac, "%02X:%02X:%02X:%02X:%02X:%02X", s.mac[0], s.mac[1], s.mac[2], s.mac[3], s.mac[4], s.mac[5]);
    const char *net = networkName(s.bssid, apCount);
    const char *who = maker(s.mac);
    uint32_t heardMs = sniffListenMs(s.ch);
    uint32_t kbps = heardMs >= 2000 ? (uint32_t)((uint64_t)s.upBytes * 8 / heardMs) : 0;
    bool streams = kbps >= STREAM_KBPS && s.upFrames >= 100;
    bool madeUp = s.mac[0] & 0x02;
    if (who) {
      suspects++;
      reportAdd(rep, MARK_BAD, "CAMERA MAKER: %s (%s) on \"%s\", ch %d, %d dBm%s%s", who, mac, net, s.ch, s.rssi,
                closeness(s.rssi), streams ? ", streaming" : "");
      snprintf(line, sizeof line, "\"%s\", ch %d", net, s.ch);
      logOnce(MARK_BAD, s.mac, "Camera maker's device nearby: %s on %s.", who, line);
    } else if (streams && !madeUp) {
      suspects++;
      reportAdd(rep, MARK_WARN, "Uploads steadily, ~%lu kbit/s, like a video stream: %s on \"%s\", ch %d, %d dBm%s. A camera, or a PC on a video call?",
                (unsigned long)kbps, mac, net, s.ch, s.rssi, closeness(s.rssi));
      snprintf(line, sizeof line, "%s on \"%s\"", mac, net);
      logOnce(MARK_WARN, s.mac, "Device uploading like a video stream: %s%s.", line, "");
    } else if (streams) {
      reportAdd(rep, MARK_INFO, "Uploads steadily, ~%lu kbit/s: %s (a made-up address: usually a phone or laptop) on \"%s\"%s.",
                (unsigned long)kbps, mac, net, closeness(s.rssi));
    }
  }
  for (int i = 0; i < apCount; i++) {
    const char *who = maker(aps[i].bssid);  // many cameras offer a hotspot of their own
    if (!who && !cameraName(aps[i].ssid)) continue;
    suspects++;
    snprintf(mac, sizeof mac, "%02X:%02X:%02X:%02X:%02X:%02X", aps[i].bssid[0], aps[i].bssid[1], aps[i].bssid[2],
             aps[i].bssid[3], aps[i].bssid[4], aps[i].bssid[5]);
    if (who) {
      reportAdd(rep, MARK_BAD, "CAMERA MAKER's hotspot: %s \"%s\" (%s, ch %d, %d dBm%s).", who, aps[i].ssid, mac, aps[i].ch,
                aps[i].rssi, closeness(aps[i].rssi));
      logOnce(MARK_BAD, aps[i].bssid, "Camera maker's hotspot nearby: %s \"%s\".", who, aps[i].ssid);
    } else {
      reportAdd(rep, MARK_WARN, "\"%s\" is named like a camera's own hotspot (%s, ch %d, %d dBm%s).", aps[i].ssid, mac,
                aps[i].ch, aps[i].rssi, closeness(aps[i].rssi));
      logOnce(MARK_WARN, aps[i].bssid, "WiFi named like a camera's hotspot nearby: \"%s\" (%s).", aps[i].ssid, mac);
    }
  }
  if (!suspects && listened >= SWEEP_MS && SNIFF_POSSIBLE)  // the PC version hears nothing: no all-clear
    reportAdd(rep, MARK_OK, "No camera signs on 2.4 GHz: %d device%s sending (%lu data frames), %d access point%s heard.",
              senders, senders == 1 ? "" : "s", (unsigned long)sniffDataFrames(), apCount, apCount == 1 ? "" : "s");
  if (!CAMERA_OUIS[0].maker) reportAdd(rep, MARK_INFO, "Camera-maker check not set up yet (no list of makers' addresses).");
  reportAdd(rep, MARK_INFO,
            "Hears data from WiFi 4 gear (most cameras), not from WiFi 6 phones and laptops. Can't hear 5 GHz or wired "
            "cameras, or ones that only record to a card. Also look: a phone's flashlight shows lenses as glints.");
  rep.first = first;
}

void draw() {
  char right[24];
  uint16_t color = TFT_GREEN;
  if (rep.bad) snprintf(right, sizeof right, "%d likely", rep.bad), color = TFT_RED;
  else if (rep.warn) snprintf(right, sizeof right, "%d to check", rep.warn), color = TFT_ORANGE;
  else if (!SNIFF_POSSIBLE) snprintf(right, sizeof right, "needs the board");
  else snprintf(right, sizeof right, "%s", millis() - startMs < SWEEP_MS ? "listening" : "none seen");
  reportDraw(rep, "Hidden cameras", right, color, "pick & track", rep.count > 8 ? "scroll, hold: restart" : "hold: restart");
}

// ---- pick a signal ----------------------------------------------------------------

void buildSignals(uint32_t) {
  sigCount = 0;
  if (!sig) return;
  int n = sniffStations(st, STATION_MAX);
  int apCount = sniffAps(aps, SNIFF_APS);
  for (int i = 0; i < n && sigCount < SIGNALS_MAX; i++) {
    const Station &s = st[i];
    if (!s.upFrames) continue;  // only heard being sent to: no signal of its own to follow
    Signal &g = sig[sigCount++];
    memcpy(g.mac, s.mac, 6);
    g.ch = s.ch;
    g.rssi = s.rssi;
    g.ap = false;
    const char *who = maker(s.mac);
    uint32_t heardMs = sniffListenMs(s.ch);
    uint32_t kbps = heardMs >= 2000 ? (uint32_t)((uint64_t)s.upBytes * 8 / heardMs) : 0;
    bool streams = kbps >= STREAM_KBPS && s.upFrames >= 100;
    g.level = who ? 3 : (streams && !(s.mac[0] & 0x02)) ? 2 : 0;
    char tail[24];
    snprintf(tail, sizeof tail, "..%02X:%02X:%02X", s.mac[3], s.mac[4], s.mac[5]);
    if (who) snprintf(g.label, sizeof g.label, "%s camera? %s", who, tail);
    else if (streams) snprintf(g.label, sizeof g.label, "streams %lu kbit/s %s", (unsigned long)kbps, tail);
    else snprintf(g.label, sizeof g.label, "device %s on %s", tail, networkName(s.bssid, apCount));
  }
  for (int i = 0; i < apCount && sigCount < SIGNALS_MAX; i++) {
    Signal &g = sig[sigCount++];
    memcpy(g.mac, aps[i].bssid, 6);
    g.ch = aps[i].ch;
    g.rssi = aps[i].rssi;
    g.ap = true;
    const char *who = maker(aps[i].bssid);
    g.level = who ? 3 : cameraName(aps[i].ssid) ? 2 : 0;
    if (who) snprintf(g.label, sizeof g.label, "%s hotspot \"%s\"", who, aps[i].ssid);
    else snprintf(g.label, sizeof g.label, "WiFi \"%s\"", aps[i].ssid[0] ? aps[i].ssid : "(hidden)");
  }
  // Suspects first, then the strongest.
  for (int i = 1; i < sigCount; i++)
    for (int j = i; j > 0; j--) {
      const Signal &a = sig[j - 1], &b = sig[j];
      if (b.level > a.level || (b.level == a.level && b.rssi > a.rssi)) std::swap(sig[j - 1], sig[j]);
      else break;
    }
}

uint16_t levelColor(uint8_t level) { return level == 3 ? TFT_RED : level == 2 ? TFT_ORANGE : TFT_LIGHTGREY; }

void drawPick() {
  frame.fillSprite(TFT_BLACK);
  char right[24];
  snprintf(right, sizeof right, "%d heard", sigCount);
  drawHeader("Track which one?", right, TFT_ORANGE);
  frame.setTextFont(2);
  for (int i = 0; i < PICK_ROWS && pickTop + i <= sigCount; i++) {
    int idx = pickTop + i, y = 20 + i * 16;
    if (idx == pick) frame.fillRoundRect(2, y, SCREEN_W - 8, 16, 3, 0x1A5F);
    frame.setTextDatum(TL_DATUM);
    if (idx == 0) {
      frame.setTextColor(TFT_DARKGREY);
      frame.drawString(sigCount ? "< back to the findings" : "< back (nothing heard yet)", 8, y);
      continue;
    }
    const Signal &g = sig[idx - 1];
    char where[16];
    snprintf(where, sizeof where, "%d dBm ch%d", g.rssi, g.ch);
    frame.setTextColor(idx == pick ? TFT_WHITE : levelColor(g.level));
    drawClipped(g.label, 8, y, SCREEN_W - 110);
    frame.setTextColor(idx == pick ? TFT_YELLOW : TFT_SKYBLUE);
    frame.setTextDatum(TR_DATUM);
    frame.drawString(where, SCREEN_W - 10, y);
    frame.setTextDatum(TL_DATUM);
  }
  drawHints(pick ? "track" : "back", "next, hold: prev");
  pushFrame();
}

// ---- the page ---------------------------------------------------------------------

void restart(uint32_t now) {
  sniffRelease();  // a fresh start forgets what was heard
  sniffAcquire(SNIFF_DATA);
  startMs = now;
  lastBuildMs = 0;
  rep.first = 0;
}

void enter() {
  if (!st) {
    void *m = heap_caps_calloc(STATION_MAX, sizeof(Station), MALLOC_CAP_SPIRAM);
    st = m ? (Station *)m : new (std::nothrow) Station[STATION_MAX];
  }
  if (!sig) sig = (Signal *)heap_caps_calloc(SIGNALS_MAX, sizeof(Signal), MALLOC_CAP_SPIRAM);
  if (resuming && sig) {  // back from Finder: the listener kept going, so keep what it heard
    resuming = false;
    int was = pick;
    buildSignals(millis());
    pick = constrain(was, 0, sigCount);
    view = V_PICK;
    Serial.printf("[screen] Hidden cameras: back from Finder, %d signals heard\n", sigCount);
    drawPick();
    return;
  }
  if (resuming) sniffRelease(), resuming = false;  // (no memory for the list: start over)
  view = V_REPORT;
  loggedBad = loggedWarn = -1;
  restart(millis());
  Serial.println(SNIFF_POSSIBLE ? "[screen] Hidden cameras: listening on channels 1-13 (receive only)"
                                : "[screen] Hidden cameras: needs the board (the PC version can't listen to raw WiFi)");
}

void leave() {
  sniffRelease();  // (when "track" opened Finder, Finder holds the listener already)
  view = V_REPORT;
}

void tick(uint32_t now, const Input &in) {
  if (!st) return;
  if (view == V_PICK) {
    bool dirty = false;
    int total = sigCount + 1;
    if (in.lowerShort) pick = (pick + 1) % total, dirty = true;
    if (in.lowerLong || in.lowerRepeat) pick = (pick + total - 1) % total, dirty = true;
    if (pick < pickTop) pickTop = pick;
    if (pick >= pickTop + PICK_ROWS) pickTop = pick - PICK_ROWS + 1;
    if (in.upperShort) {
      if (pick == 0) {
        view = V_REPORT;
        lastBuildMs = 0;  // redrawn on the next round
      } else {
        const Signal &g = sig[pick - 1];
        Serial.printf("[ui] Hidden cameras: track %02X:%02X:%02X:%02X:%02X:%02X on ch %d in Finder (%s)\n", g.mac[0],
                      g.mac[1], g.mac[2], g.mac[3], g.mac[4], g.mac[5], g.ch, g.label);
        finderTrackHeard(g.mac, g.ch, g.label, levelColor(g.level) == TFT_LIGHTGREY ? TFT_WHITE : levelColor(g.level));
      }
      return;
    }
    if (dirty) drawPick();
    return;
  }
  bool dirty = false;
  if (in.upperShort && view == V_REPORT && sig) {  // pick a signal to track
    buildSignals(now);
    pick = sigCount ? 1 : 0;
    pickTop = 0;
    view = V_PICK;
    Serial.printf("[ui] Hidden cameras: pick a signal (%d heard)\n", sigCount);
    drawPick();
    return;
  }
  if (in.lowerShort && reportScroll(rep)) dirty = true;
  if (in.lowerLong) {
    restart(now);
    Serial.println("[ui] Hidden cameras: starting over");
  }
  if (!lastBuildMs || now - lastBuildMs >= 2000) {
    lastBuildMs = now;
    build(now);
    static uint32_t sweptFor = 0;  // the start time whose first full sweep has been logged
    if (now - startMs >= SWEEP_MS && sweptFor != startMs) {
      sweptFor = startMs;
      loggedBad = -1;  // log the whole list once the first sweep is done
    }
    if (rep.bad != loggedBad || rep.warn != loggedWarn) {
      loggedBad = rep.bad;
      loggedWarn = rep.warn;
      reportLog(rep, "Hidden cameras");
    }
    dirty = true;
  }
  if (dirty) draw();
}

}  // namespace

// The scan has to keep going for a while: the screen stays on.
const Page camerasPage = {"Hidden cameras", enter, leave, tick, PAGE_STAY_AWAKE};

// ---- shared with the Radar (camera_signs.h) ----
const char *cameraMaker(const uint8_t mac[6]) { return maker(mac); }
bool cameraLikeName(const char *ssid) { return cameraName(ssid); }
bool cameraStreams(const Station &s, uint32_t *kbps) {
  uint32_t heardMs = sniffListenMs(s.ch);
  uint32_t k = heardMs >= 2000 ? (uint32_t)((uint64_t)s.upBytes * 8 / heardMs) : 0;
  if (kbps) *kbps = k;
  return k >= STREAM_KBPS && s.upFrames >= 100 && !(s.mac[0] & 0x02);
}

// Finder hands the listener back: take it over before Finder lets go, so it
// never stops and the next enter keeps what was heard.
void camerasResume() {
  sniffAcquire(SNIFF_DATA);
  resuming = true;
}
