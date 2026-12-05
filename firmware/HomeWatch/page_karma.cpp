// Fake hotspots (menu "Active scans"): is a "say yes to every name" access
// point nearby? Devices like the WiFi Pineapple (Karma / MANA attacks) answer
// any network name a phone asks for, so the phone joins them thinking it's
// home, and they read its traffic.
//
// The test: the board asks, on every 2.4 GHz channel, for a made-up network
// name nobody uses (a normal "probe request", what every phone sends all the
// time). A real access point never answers to a name that isn't its own; a
// fake one does. It asks three times, a few seconds apart, with the same
// name, because some fake hotspots only answer names they've heard asked
// before.
//
// ACTIVE: the board transmits. So, like the other active scans, it only runs
// while the PC is on a network you confirmed as yours (the companion checks
// that gate; the board then does the radio part itself).
//   lower tap: scroll     hold: run (first time on a network: hold again to confirm)

#include <WiFi.h>
#include "security_pages.h"
#include "display.h"
#include "report.h"
#include "hostlink.h"
#include "scan_wifi.h"
#include "seclog.h"
#include "sniff.h"

namespace {

enum Phase : uint8_t { IDLE, ASKED, WAIT_RADIO, SCANNING, GAP, DONE };
constexpr int ROUNDS = 3;
constexpr uint32_t GAP_MS = 4000;

struct Hit {
  uint8_t bssid[6];
  uint8_t channel;
  int8_t rssi;
  uint8_t rounds;  // how many of the rounds it answered
};
constexpr int MAX_HITS = 8;

Phase phase = IDLE;
uint32_t phaseMs = 0, askedMs = 0, confirmUntil = 0, lastDrawMs = 0, doneMs = 0;
int round_ = 0, hitCount = 0;
bool built = false;
char testName[16] = "";  // static: the scan keeps a pointer to it while it runs
char failText[61] = "";
Hit hits[MAX_HITS];
Report rep;

inline uint16_t rgb565(int r, int g, int b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
const uint16_t ACTIVE_COLOR = rgb565(200, 60, 160);

void macText(char *out, size_t n, const uint8_t *b) {
  snprintf(out, n, "%02X:%02X:%02X:%02X:%02X:%02X", b[0], b[1], b[2], b[3], b[4], b[5]);
}

void setPhase(Phase p, uint32_t now) {
  phase = p;
  phaseMs = now;
}

void finish(uint32_t now, const char *why) {
  WiFi.scanDelete();
  wifiScanPause(false);
  if (why) strlcpy(failText, why, sizeof failText);
  setPhase(why ? IDLE : DONE, now);
  doneMs = now;
  built = false;
  if (!why) {
    Serial.printf("[karma] done: %d access point%s answered the made-up name \"%s\"\n", hitCount, hitCount == 1 ? "" : "s",
                  testName);
    for (int i = 0; i < hitCount; i++) {
      char mac[18];
      macText(mac, sizeof mac, hits[i].bssid);
      Serial.printf("[karma]   %s ch %u %d dBm, %u of %d rounds\n", mac, hits[i].channel, hits[i].rssi, hits[i].rounds, ROUNDS);
      secLogAdd(3, "karma", 0, "Fake hotspot nearby: %s (channel %u) answered a made-up network name, as Karma/Pineapple devices do.",
                mac, hits[i].channel);
    }
  } else Serial.printf("[karma] stopped: %s\n", why);
}

void startRound(uint32_t now) {
  if (WiFi.getMode() == WIFI_OFF) WiFi.mode(WIFI_STA);
  // Active scan of all channels for one SSID: the radio sends a probe
  // request naming it and keeps only answers for exactly that name.
  int16_t r = WiFi.scanNetworks(true, true, false, 120, 0, testName);
  if (r != WIFI_SCAN_RUNNING) {
    finish(now, "The radio was busy; hold to try again.");
    return;
  }
  Serial.printf("[karma] round %d: asking every channel for \"%s\"\n", round_ + 1, testName);
  setPhase(SCANNING, now);
}

void collect() {
  int n = WiFi.scanComplete();
  for (int i = 0; i < n; i++) {
    if (WiFi.SSID(i) != testName) continue;  // only answers to the made-up name count
    const uint8_t *b = WiFi.BSSID(i);
    int k = 0;
    while (k < hitCount && memcmp(hits[k].bssid, b, 6)) k++;
    if (k == hitCount) {
      if (hitCount >= MAX_HITS) continue;
      hitCount++;
      memcpy(hits[k].bssid, b, 6);
      hits[k].rounds = 0;
    }
    hits[k].channel = WiFi.channel(i);
    hits[k].rssi = WiFi.RSSI(i);
    hits[k].rounds++;
  }
  WiFi.scanDelete();
}

void service(uint32_t now) {
  const ActiveFindings &gate = activeFindings("karma");
  switch (phase) {
    case ASKED:
      if (!strcmp(gate.state, "go") && (int32_t)(gate.updatedMs - askedMs) >= 0) {
        // The PC confirmed it's your network: take the radio.
        hitCount = 0;
        round_ = 0;
        failText[0] = 0;
        snprintf(testName, sizeof testName, "hw-%08lx", (unsigned long)esp_random());
        wifiScanPause(true);
        setPhase(WAIT_RADIO, now);
      } else if (!strcmp(gate.state, "untrusted") || !strcmp(gate.state, "error")) {
        strlcpy(failText, gate.text, sizeof failText);
        setPhase(IDLE, now);
      } else if (now - askedMs > 10000) {
        strlcpy(failText, hostLinkAlive(now) ? "The PC didn't answer. Hold to try again." : "No answer: is the PC companion running?",
                sizeof failText);
        setPhase(IDLE, now);
      }
      break;
    case WAIT_RADIO:  // the shared scanner's sweep and any frame listening must finish first
      if (wifiScanIdle() && !sniffBusy() && WiFi.scanComplete() != WIFI_SCAN_RUNNING) startRound(now);
      else if (now - phaseMs > 10000) finish(now, "The radio stayed busy; hold to try again.");
      break;
    case SCANNING: {
      int16_t n = WiFi.scanComplete();
      if (n == WIFI_SCAN_RUNNING && now - phaseMs < 8000) break;
      if (n >= 0) collect();
      else WiFi.scanDelete();
      if (++round_ >= ROUNDS) finish(now, nullptr);
      else setPhase(GAP, now);
      break;
    }
    case GAP:
      if (now - phaseMs >= GAP_MS) startRound(now);
      break;
    default: break;
  }
}

void build() {
  reportClear(rep);
  if (!hitCount) {
    reportAdd(rep, MARK_OK, "No access point answered to a made-up network name (%d tries on channels 1-13): no Karma-style fake hotspot nearby right now.", ROUNDS);
  } else {
    for (int i = 0; i < hitCount; i++) {
      char mac[18];
      macText(mac, sizeof mac, hits[i].bssid);
      reportAdd(rep, MARK_BAD,
                "FAKE HOTSPOT: %s (channel %u, %d dBm) answered to the made-up name \"%s\" (%u of %d tries). It can pose as "
                "any network your phone remembers. Find it with Finder; don't join unknown open networks.",
                mac, hits[i].channel, hits[i].rssi, testName, hits[i].rounds, ROUNDS);
    }
  }
  reportAdd(rep, MARK_INFO, "The board asked for \"%s\" on every channel %d times, a few seconds apart.", testName, ROUNDS);
  reportAdd(rep, MARK_INFO, "Only 2.4 GHz. A fake hotspot that's switched off, or only answers to names from a list, won't show.");
}

void draw(uint32_t now) {
  const PcNet &n = pcNet();
  char line[96];
  if (phase == DONE && (int32_t)(confirmUntil - now) <= 0) {
    if (!built) {
      int first = rep.first;
      build();
      rep.first = first;
      built = true;
      reportLog(rep, "Fake hotspots");
    }
    char right[24];
    uint16_t color = TFT_GREEN;
    if (rep.bad) snprintf(right, sizeof right, "%d found", rep.bad), color = TFT_RED;
    else snprintf(right, sizeof right, "none found");
    reportDraw(rep, "Fake hotspots", right, color, nullptr, rep.count > 8 ? "scroll, hold: again" : "hold: again");
    return;
  }
  frame.fillSprite(TFT_BLACK);
  drawHeader("Fake hotspots", "active scan", ACTIVE_COLOR);
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);
  if (!n.valid) snprintf(line, sizeof line, hostLinkAlive(now) ? "Waiting for the PC's network..." : "No data from the PC companion");
  else snprintf(line, sizeof line, "PC on %s%s", n.ssid[0] ? n.ssid : "a wired network", n.trusted ? "  (yours)" : "");
  frame.setTextColor(n.trusted ? TFT_GREENYELLOW : TFT_LIGHTGREY);
  drawClipped(line, 4, 20, SCREEN_W - 8);

  if ((int32_t)(confirmUntil - now) > 0) {
    frame.fillRoundRect(6, 42, SCREEN_W - 12, 86, 6, rgb565(90, 20, 70));
    frame.setTextColor(TFT_WHITE);
    snprintf(line, sizeof line, "Is \"%s\" YOUR network?", n.ssid[0] ? n.ssid : n.gw);
    drawClipped(line, 14, 48, SCREEN_W - 28);
    frame.setTextColor(TFT_LIGHTGREY);
    frame.drawString("This test transmits WiFi requests.", 14, 68);
    frame.drawString("Run active scans only at home.", 14, 86);
    frame.setTextColor(TFT_YELLOW);
    snprintf(line, sizeof line, "Hold the lower button again to confirm (%lus)", (unsigned long)((confirmUntil - now) / 1000 + 1));
    drawClipped(line, 14, 106, SCREEN_W - 28);
    drawHints(nullptr, "hold: yes, run");
  } else if (phase == ASKED || phase == WAIT_RADIO || phase == SCANNING || phase == GAP) {
    frame.setTextColor(TFT_YELLOW);
    const char *what = phase == ASKED ? "Asking the PC" : phase == WAIT_RADIO ? "Waiting for the radio" : "Asking for a made-up name";
    snprintf(line, sizeof line, "%s%s", what, &"..."[3 - (now / 400) % 4]);
    drawClipped(line, 6, 46, SCREEN_W - 12);
    if (phase == SCANNING || phase == GAP) {
      frame.setTextColor(TFT_LIGHTGREY);
      snprintf(line, sizeof line, "Round %d of %d: \"%s\", channels 1-13", min(round_ + 1, ROUNDS), ROUNDS, testName);
      drawClipped(line, 6, 64, SCREEN_W - 12);
      frame.setTextColor(hitCount ? TFT_RED : TFT_DARKGREY);
      snprintf(line, sizeof line, hitCount ? "%d answered so far!" : "No answers so far", hitCount);
      drawClipped(line, 6, 82, SCREEN_W - 12);
    }
    frame.setTextColor(TFT_DARKGREY);
    drawClipped("About 20 seconds.", 6, 104, SCREEN_W - 12);
  } else {
    if (failText[0]) {
      frame.setTextColor(TFT_ORANGE);
      drawClipped(failText, 6, 42, SCREEN_W - 12);
    }
    frame.setTextColor(TFT_LIGHTGREY);
    drawClipped("Asks for a made-up network name: a real", 6, 64, SCREEN_W - 12);
    drawClipped("router never answers, a fake hotspot does.", 6, 80, SCREEN_W - 12);
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString(n.trusted ? "Hold the lower button to run it." : "Only on your own network: hold the lower", 6, 104);
    if (!n.trusted) frame.drawString("button, then confirm it's yours.", 6, 120);
    drawHints(nullptr, n.valid ? "hold: run" : nullptr);
  }
  pushFrame();
}

void enter() {
  confirmUntil = 0;
  lastDrawMs = 0;
  rep.first = 0;
  built = false;
  if (phase != DONE) {
    phase = IDLE;
    failText[0] = 0;
  }
  Serial.println("[screen] Fake hotspots (active scan)");
}

void leave() {
  if (phase == WAIT_RADIO || phase == SCANNING || phase == GAP) finish(millis(), "Stopped: you left the page.");
  else if (phase == ASKED) phase = IDLE;
}

void tick(uint32_t now, const Input &in) {
  const PcNet &n = pcNet();
  bool busy = phase == ASKED || phase == WAIT_RADIO || phase == SCANNING || phase == GAP;
  if (in.lowerShort && phase == DONE) reportScroll(rep);
  if (in.lowerLong && n.valid && !busy) {
    bool confirming = (int32_t)(confirmUntil - now) > 0;
    if (n.trusted || confirming) {
      confirmUntil = 0;
      rep.first = 0;
      failText[0] = 0;
      Serial.printf("[ui] Fake hotspots: run on \"%s\"%s\n", n.ssid, confirming ? " (confirmed as yours)" : "");
      requestActive("karma", confirming);
      askedMs = now;
      setPhase(ASKED, now);
    } else if (n.gwmac[0]) {
      confirmUntil = now + 6000;
      Serial.printf("[ui] Fake hotspots: is \"%s\" yours? hold again to confirm\n", n.ssid);
    }
  }
  service(now);
  if (now - lastDrawMs >= 200 || in.lowerShort || in.lowerLong) {
    lastDrawMs = now;
    draw(now);
  }
}

}  // namespace

const Page karmaPage = {"Fake hotspots", enter, leave, tick, 0};
