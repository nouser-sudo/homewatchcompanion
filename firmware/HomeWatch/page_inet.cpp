// Internet health (menu "Tools"): is the internet working right now, and when
// it isn't, is it your WiFi / router or your internet provider?
// From the companion, which checks every 5 s: a ping to two public DNS
// services (1.1.1.1 and 8.8.8.8) and, on a network you confirmed as yours (LAN
// devices), one to the router too. The router answering while the internet
// doesn't = your provider's side; neither answering = your WiFi or the router.
// Outages longer than 30 s go to the Security log, even with the board unplugged.
//   lower tap: graph of the internet / of the router

#include "pages.h"
#include "display.h"
#include "hostlink.h"
#include "seclog.h"
#include "tools.h"

namespace {

uint32_t lastDrawMs = 0, lastRx = 0, lastLog = 0xFFFFFFFF;
bool routerGraph = false;
char lastOutage[SECLOG_TEXT + 24] = "";

bool is(const InetState &i, const char *s) { return !strcmp(i.state, s); }

uint16_t stateColor(const InetState &i) {
  if (is(i, "ok")) return TFT_GREENYELLOW;
  if (is(i, "slow")) return TFT_YELLOW;
  if (is(i, "down")) return TFT_RED;
  return TFT_DARKGREY;
}

const char *blameText(const InetState &i) {
  if (!strcmp(i.blame, "isp")) return "The router answers, the internet doesn't: your provider's side.";
  if (!strcmp(i.blame, "local")) return "The router doesn't answer either: your WiFi or the router.";
  return "Router not checked: confirm this network in LAN devices to tell WiFi from provider.";
}

void findLastOutage() {
  lastOutage[0] = 0;
  SecLogEntry e;
  for (int k = 0; k < secLogCount() && secLogGet(k, e); k++) {
    if (strcmp(e.src, "internet")) continue;
    char when[24];
    secLogWhen(e, when, sizeof when);
    snprintf(lastOutage, sizeof lastOutage, "Logged %s: %s", when, e.text);
    return;
  }
}

void draw(uint32_t now) {
  const InetState &i = inetState();
  bool fresh = i.valid && now - i.receivedMs < 15000;
  frame.fillSprite(TFT_BLACK);
  const char *word = !i.valid             ? ""
                     : !fresh             ? "no data"
                     : is(i, "ok")        ? "working"
                     : is(i, "slow")      ? "SLOW"
                     : is(i, "down")      ? "DOWN"
                     : is(i, "offline")   ? "PC offline"
                                          : i.state;
  uint16_t color = fresh ? stateColor(i) : TFT_DARKGREY;
  drawHeader("Internet", word, color);
  frame.setTextDatum(TL_DATUM);
  if (!i.valid) {
    frame.setTextFont(2);
    frame.setTextColor(TFT_LIGHTGREY);
    frame.drawString(hostLinkAlive(now) ? "Waiting for the first check (5 s)..." : "No data from the PC.", 8, 46);
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString("The HomeWatch companion checks the internet", 8, 70);
    frame.drawString("every 5 s and sends it here.", 8, 86);
    pushFrame();
    return;
  }

  // The big line: how it is now.
  char big[40], d[16];
  uint32_t forS = i.forS + (now - i.receivedMs) / 1000;
  fmtDuration(d, sizeof d, forS);
  if (is(i, "down")) snprintf(big, sizeof big, "Down for %s", d);
  else if (is(i, "offline")) snprintf(big, sizeof big, "PC not connected");
  else if (i.net > 0) snprintf(big, sizeof big, "%d ms", i.net);
  else snprintf(big, sizeof big, "no answer");
  frame.setTextFont(4);
  frame.setTextColor(color);
  frame.drawString(big, 6, 22);
  frame.setTextFont(2);
  if (i.signal >= 0) {
    char sig[20];
    snprintf(sig, sizeof sig, "WiFi %d%%", i.signal);
    frame.setTextColor(i.signal < 40 ? TFT_ORANGE : TFT_LIGHTGREY);
    frame.setTextDatum(TR_DATUM);
    frame.drawString(sig, SCREEN_W - 6, 26);
    frame.setTextDatum(TL_DATUM);
  }

  char line[120];
  frame.setTextColor(TFT_LIGHTGREY);
  if (i.med > 0) snprintf(line, sizeof line, "Typical %d ms; %d%% of checks lost (5 min)", i.med, i.loss);
  else snprintf(line, sizeof line, "%d%% of checks lost (5 min)", i.loss);
  drawClipped(line, 6, 48, SCREEN_W - 12);
  if (is(i, "down") || is(i, "slow")) {
    frame.setTextColor(TFT_ORANGE);
    drawClipped(blameText(i), 6, 64, SCREEN_W - 12);
  } else if (i.gw > 0) {
    snprintf(line, sizeof line, "Router %d ms (by %s), lost %d%%", i.gw, i.by == 'd' ? "DNS" : "ping", max(i.gloss, 0));
    drawClipped(line, 6, 64, SCREEN_W - 12);
  } else {
    frame.setTextColor(TFT_DARKGREY);
    drawClipped(i.gw == -2 ? "Router not checked (confirm this network in LAN devices)"
                           : i.gwEverAnswered ? "Router: no answer to the last check"
                                              : "The router ignores pings and DNS questions",
                6, 64, SCREEN_W - 12);
  }

  // Graph: the last 10 minutes, oldest on the left; lost checks as red ticks.
  static float vals[INET_HISTORY];
  const int16_t *src = routerGraph ? i.histGw : i.histNet;
  int n = i.count;
  float hi = 100;
  for (int k = 0; k < n; k++) {
    int16_t v = src[(i.head - n + k + INET_HISTORY) % INET_HISTORY];
    vals[k] = v > 0 ? (float)v : NAN;
    if (v > hi) hi = v;
  }
  hi = min(hi * 1.2f, 1500.0f);
  const int gx = 34, gy = 84, gw = SCREEN_W - gx - 6, gh = 40;
  drawGraph(gx, gy, gw, gh, vals, n, 0, hi, routerGraph ? TFT_SKYBLUE : TFT_GREENYELLOW);
  for (int k = 0; k < n && n > 1; k++) {
    int16_t v = src[(i.head - n + k + INET_HISTORY) % INET_HISTORY];
    if (v == -1) frame.drawFastVLine(gx + 1 + (gw - 3) * k / (n - 1), gy + gh - 7, 6, TFT_RED);  // same spacing as drawGraph
  }
  frame.setTextColor(TFT_DARKGREY);
  snprintf(line, sizeof line, "%d", (int)hi);
  frame.drawString(line, 2, gy - 2);
  frame.drawString(routerGraph ? "rtr" : "net", 2, gy + gh - 14);

  // The last outage in the Security log.
  frame.setTextColor(lastOutage[0] ? TFT_LIGHTGREY : TFT_DARKGREY);
  drawClipped(lastOutage[0] ? lastOutage : "No outages logged.", 6, 128, SCREEN_W - 12);
  if (!fresh) {
    frame.setTextColor(TFT_ORANGE);
    fmtDuration(d, sizeof d, (now - i.receivedMs) / 1000);
    snprintf(line, sizeof line, "no data for %s: is the companion running?", d);
    drawClipped(line, 6, 144, SCREEN_W - 80);
  }
  drawHints(nullptr, routerGraph ? "internet" : "router");
  pushFrame();
}

void enter() {
  lastDrawMs = 0;
  lastLog = 0xFFFFFFFF;
  const InetState &i = inetState();
  Serial.printf("[screen] Internet: %s, %d ms (typical %d), %d%% lost, router %d ms%s%s\n", i.valid ? i.state : "no data",
                i.net, i.med, i.loss, i.gw, i.blame[0] ? ", blame " : "", i.blame);
}

void tick(uint32_t now, const Input &in) {
  bool dirty = false;
  if (in.lowerShort) {
    routerGraph = !routerGraph;
    dirty = true;
  }
  if (secLogChanges() != lastLog) {
    lastLog = secLogChanges();
    findLastOutage();
    dirty = true;
  }
  const InetState &i = inetState();
  if (i.receivedMs != lastRx) {
    lastRx = i.receivedMs;
    dirty = true;
  }
  if (dirty || now - lastDrawMs >= 1000) {
    lastDrawMs = now;
    draw(now);
  }
}

}  // namespace

const Page inetPage = {"Internet health", enter, [] {}, tick, 0};
