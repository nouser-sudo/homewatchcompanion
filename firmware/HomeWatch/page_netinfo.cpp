// Network info: what the board knows about its WiFi.
// Display only: opening this page never joins WiFi (no button may do that).
//   lower button: scroll

#include <WiFi.h>
#include "pages.h"
#include "display.h"
#include "settings.h"
#include "wifi_link.h"

namespace {

char lines[24][64];
int lineCount = 0, first = 0;
uint32_t lastBuildMs = 0;

void add(const char *fmt, ...) {
  if (lineCount >= 24) return;
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  // Wrap long text across lines (font 2, screen width).
  frame.setTextFont(2);
  const char *p = buf;
  while (*p && lineCount < 24) {
    int n = strlen(p);
    char tmp[64];
    int fit = min(n, 63);
    for (;;) {
      memcpy(tmp, p, fit);
      tmp[fit] = 0;
      if (frame.textWidth(tmp) <= SCREEN_W - 14 || fit <= 1) break;
      int sp = fit - 1;  // break at a space if there is one
      while (sp > 0 && p[sp] != ' ') sp--;
      fit = sp > 0 ? sp : fit - 1;
    }
    strlcpy(lines[lineCount++], tmp, 64);
    p += fit;
    while (*p == ' ') p++;
  }
}

void build(uint32_t now) {
  lineCount = 0;
  add("WiFi: %s", wifiLinkStatusText());
  if (wifiLinkUp()) {
    add("Board %s  mask %s", WiFi.localIP().toString().c_str(), WiFi.subnetMask().toString().c_str());
    add("Gateway %s  DNS %s", WiFi.gatewayIP().toString().c_str(), WiFi.dnsIP().toString().c_str());
    add("Signal %d dBm on channel %d", WiFi.RSSI(), WiFi.channel());
  }
  add("MAC %s", WiFi.macAddress().c_str());
  add("RAM free %u KB, PSRAM free %u KB", heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024,
      heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024);
}

void draw() {
  frame.fillSprite(TFT_BLACK);
  drawHeader("Network info", "", TFT_LIGHTGREY);
  frame.setTextFont(2);
  frame.setTextColor(TFT_LIGHTGREY);
  for (int i = 0; i < 8 && first + i < lineCount; i++) frame.drawString(lines[first + i], 6, 20 + i * 16);
  drawHints(nullptr, lineCount > 8 ? "scroll" : nullptr);
  pushFrame();
}

void enter() {
  first = 0;
  lastBuildMs = 0;
  Serial.println("[screen] Network info");
}

void tick(uint32_t now, const Input &in) {
  bool dirty = false;
  if (in.lowerShort && lineCount > 8) {
    first = first + 8 >= lineCount ? 0 : first + 8;
    dirty = true;
  }
  if ((in.lowerLong || in.lowerRepeat) && first > 0) {  // hold: back up, one line at a time
    first--;
    dirty = true;
  }
  if (!lastBuildMs || now - lastBuildMs >= 1000) {
    build(now);
    if (!lastBuildMs)
      for (int i = 0; i < lineCount; i++) Serial.printf("[screen] Network info: %s\n", lines[i]);
    lastBuildMs = now;
    dirty = true;
  }
  if (dirty) draw();
}

}  // namespace

const Page netInfoPage = {"Network info", enter, [] {}, tick, 0};

// Showing its last screen (or all of it fits): the PC dashboard's tap goes on from here.
bool netInfoAtEnd() { return lineCount <= 8 || first + 8 >= lineCount; }
