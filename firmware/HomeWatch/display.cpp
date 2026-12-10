#include "display.h"
#include "board.h"
#include "settings.h"
#include "pages.h"  // currentPage, PAGE_NO_NIGHT
#include "tools.h"  // onExternalPower
#ifdef HOMEWATCH_PC
#include "pc.h"  // pcHeadless
#endif
#include <soc/soc_memory_layout.h>  // esp_ptr_external_ram() on IDF 4.4 (core 2.0.x)

TFT_eSPI tft;
TFT_eSprite frame(&tft);
char pageLabel[12] = "";
constexpr uint8_t BL_CHANNEL = 0;

namespace {
uint8_t curLevel = 0;  // the backlight level last set (0 = off: the screen is asleep)
bool nightNow = false, batteryNow = false;

// Night by the clock (the PC's, once the companion has sent it).
bool nightByClock() {
  uint8_t idx = settings.nightIdx;
  if (idx == 0) return false;
  if (idx >= 4) return true;
#ifdef HOMEWATCH_PC
  if (pcHeadless()) return false;  // test runs show the normal colours whatever the hour (the owner, 2026-12-06)
#endif
  time_t t = time(nullptr);
  if (t < 1700000000) return false;  // the clock isn't known yet
  long local = (long)(t + tzOffsetSeconds());
  int hour = (int)((local / 3600) % 24);
  return hour >= 20 + idx || hour < 7;  // 21, 22 or 23 h until 7 h
}

bool noNightHere() {  // the flashlight (and anything else that must keep its colours)
  const Page *p = currentPage();
  return p && (p->flags & PAGE_NO_NIGHT);
}
}  // namespace

bool nightActive() { return nightNow; }
bool onBattery() { return batteryNow; }

uint8_t shownBrightness() {
  uint8_t b = settings.brightness;
  if (nightNow) b = min<uint8_t>(b, 2);
  if (batteryNow && settings.batterySaver) b = min<uint8_t>(b, 4);
  return max<uint8_t>(b, 1);
}

void displayService(uint32_t now) {
  static uint32_t last = 0;
  if (last && now - last < 2000) return;
  last = now ? now : 1;
  int mv = batteryMillivolts();
  bool bat = mv > 2500 && !onExternalPower(mv);  // over 4.5 V, a PC on the USB lines, or charging: USB
  bool night = nightByClock();
  if (night == nightNow && bat == batteryNow) return;
  if (night != nightNow) Serial.printf("[ui] night mode %s\n", night ? "on" : "off");
  if (bat != batteryNow) Serial.printf("[ui] running on %s\n", bat ? "the battery" : "USB power");
  nightNow = night;
  batteryNow = bat;
  if (curLevel && !noNightHere()) setBacklightLevel(shownBrightness());  // not while the screen sleeps
}

void setBacklightDuty(uint8_t duty) { ledcWrite(BL_CHANNEL, duty); }

void setBacklightLevel(uint8_t level) {
  curLevel = level;
  if (level == 0) return setBacklightDuty(0);
  float k = powf(min<uint8_t>(level, 10) / 10.0f, 1.8f);  // roughly even steps to the eye
  setBacklightDuty(max(4, (int)(255 * k + 0.5f)));
}

void applyRotation() { tft.setRotation(settings.flip ? 3 : 1); }

int batteryMillivolts() { return analogReadMilliVolts(PIN_BAT_VOLT) * 2; }  // board has a 1:2 divider

void drawHints(const char *upperText, const char *lowerText) {
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);
  int y = SCREEN_H - 16, x = SCREEN_W - 4;
  const uint16_t c = TFT_DARKGREY;
  auto item = [&](const char *t, bool up) {
    if (!t || !*t) return;
    x -= frame.textWidth(t);
    frame.setTextColor(c);
    frame.drawString(t, x, y);
    x -= 10;
    int cx = x + 3, cy = y + 8;
    if (up) frame.fillTriangle(cx - 3, cy + 2, cx + 3, cy + 2, cx, cy - 4, c);
    else frame.fillTriangle(cx - 3, cy - 3, cx + 3, cy - 3, cx, cy + 3, c);
    x -= 10;
  };
  item(lowerText, false);
  item(upperText, true);
}

void fmtDuration(char *out, size_t n, uint32_t s) {
  if (s < 60) snprintf(out, n, "%lus", (unsigned long)s);
  else if (s < 3600) snprintf(out, n, "%lum %02lus", (unsigned long)(s / 60), (unsigned long)(s % 60));
  else if (s < 86400) snprintf(out, n, "%luh %02lum", (unsigned long)(s / 3600), (unsigned long)(s / 60 % 60));
  else snprintf(out, n, "%lud %02luh", (unsigned long)(s / 86400), (unsigned long)(s / 3600 % 24));
}

void drawGraph(int x, int y, int w, int h, const float *vals, int n, float lo, float hi, uint16_t color) {
  frame.drawRect(x, y, w, h, 0x2945);
  if (n < 2 || hi <= lo) return;
  int px = -1, py = 0;
  for (int i = 0; i < n; i++) {
    if (isnan(vals[i])) {
      px = -1;
      continue;
    }
    int cx = x + 1 + (w - 3) * i / (n - 1);
    int cy = y + h - 2 - (int)((h - 3) * constrain((vals[i] - lo) / (hi - lo), 0.0f, 1.0f));
    if (px >= 0) frame.drawLine(px, py, cx, cy, color);
    else frame.drawPixel(cx, cy, color);
    px = cx;
    py = cy;
  }
}

bool displayBegin() {
  pinMode(PIN_POWER_ON, OUTPUT);
  digitalWrite(PIN_POWER_ON, HIGH);

  tft.init();       // switches the backlight on at its end (TFT_BL)...
  digitalWrite(PIN_LCD_BL, LOW);  // ...so off again until the screen is clear: no flash of leftover pixels
  applyRotation();  // landscape, 320 x 170
  tft.fillScreen(TFT_BLACK);

  // Backlight on a PWM channel so brightness can be set.
  ledcSetup(BL_CHANNEL, 5000, 8);
  ledcAttachPin(PIN_LCD_BL, BL_CHANNEL);
  setBacklightLevel(settings.brightness);

  // Note: on core 2.0.14 with this board entry psramFound() reports false even
  // though all 8MB of PSRAM is initialised and in the heap. Large mallocs
  // (over 4KB) go to PSRAM anyway, so this 108KB buffer lands there.
  frame.setColorDepth(16);
  void *buf = frame.createSprite(SCREEN_W, SCREEN_H);
  return buf != nullptr;
}

void pushFrame() {
  if (!nightNow || noNightHere()) {
    frame.pushSprite(0, 0);
    return;
  }
  // Night: each pixel becomes the same brightness in red (a touch warm), a
  // few lines at a time through a small buffer; the frame itself is left alone.
  constexpr int LINES = 10;
  static uint16_t *buf = nullptr;
  if (!buf) buf = (uint16_t *)heap_caps_malloc(SCREEN_W * LINES * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  const uint16_t *src = (const uint16_t *)frame.getPointer();
  if (!buf || !src) {
    frame.pushSprite(0, 0);
    return;
  }
  bool swap = tft.getSwapBytes();
  tft.setSwapBytes(false);  // sprite pixels are stored byte-swapped, ready for the screen
  for (int y = 0; y < SCREEN_H; y += LINES) {
    int n = min(LINES, SCREEN_H - y);
    const uint16_t *s = src + y * SCREEN_W;
    for (int i = 0; i < SCREEN_W * n; i++) {
      uint16_t c = (s[i] >> 8) | (s[i] << 8);
      int r = c >> 11, g = (c >> 5) & 63, b = c & 31;
      int lum = (r * 154 + g * 150 + b * 58) >> 8;  // 0..62, weighted as the eye sees
      uint16_t o = ((lum >> 1) << 11) | ((lum >> 3) << 5);
      buf[i] = (o >> 8) | (o << 8);
    }
    tft.pushImage(0, y, SCREEN_W, n, buf);
  }
  tft.setSwapBytes(swap);
}

bool frameInPsram() {
  void *p = frame.getPointer();
  return p && esp_ptr_external_ram(p);
}

int headerColorOverride = -1;

void drawHeader(const char *title, const char *right, uint16_t color) {
  if (headerColorOverride >= 0) color = (uint16_t)headerColorOverride;
  frame.fillRect(0, 0, SCREEN_W, 18, color);
  frame.setTextFont(2);
  // Black text, except on a very dark bar (e.g. the Radar's #102819), where it would vanish.
  // Brightness as people see it (the same weights as the colour editor); red, violet and
  // the other bars in use stay black.
  int r = ((color >> 11) & 31) * 255 / 31, g = ((color >> 5) & 63) * 255 / 63, b = (color & 31) * 255 / 31;
  frame.setTextColor((r * 299 + g * 587 + b * 114) / 1000 < 60 ? TFT_WHITE : TFT_BLACK);
  char buf[48];
  if (right && *right) snprintf(buf, sizeof buf, "%s   %s", right, pageLabel);
  else snprintf(buf, sizeof buf, "%s", pageLabel);
  frame.setTextDatum(TL_DATUM);
  drawClipped(title, 4, 1, SCREEN_W - 18 - frame.textWidth(buf));  // a long title stops short of the right side
  frame.setTextDatum(TR_DATUM);
  frame.drawString(buf, SCREEN_W - 4, 1);
  frame.setTextDatum(TL_DATUM);
}

// Four little bars, like a phone's signal icon. 16 x 12 pixels.
void drawSignalBars(int x, int y, int rssi) {
  int bars = rssi >= -55 ? 4 : rssi >= -67 ? 3 : rssi >= -78 ? 2 : rssi >= -88 ? 1 : 0;
  for (int i = 0; i < 4; i++) {
    int h = 3 + i * 3;
    uint16_t c = i < bars ? TFT_GREEN : 0x2104;
    frame.fillRect(x + i * 4, y + 12 - h, 3, h, c);
  }
}

// The built-in fonts are ASCII only. Common typographic characters become
// their ASCII look-alikes; anything else becomes '?'.
void printableCopy(char *out, size_t outSize, const char *s) {
  size_t i = 0;
  while (s && *s && i + 1 < outSize) {
    unsigned char c = (unsigned char)*s;
    if (c < 0x80) {
      out[i++] = (c < 0x20) ? ' ' : (char)c;
      s++;
      continue;
    }
    uint32_t cp;
    int extra;
    if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
    else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
    else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
    else { cp = 0xFFFD; extra = 0; }
    s++;
    for (int k = 0; k < extra && ((unsigned char)*s & 0xC0) == 0x80; k++) cp = (cp << 6) | ((unsigned char)*s++ & 0x3F);
    const char *rep = "?";
    switch (cp) {
      case 0x2018: case 0x2019: case 0x201B: case 0x2032: rep = "'"; break;
      case 0x201C: case 0x201D: case 0x2033: rep = "\""; break;
      case 0x2010: case 0x2011: case 0x2013: case 0x2014: case 0x2212: rep = "-"; break;
      case 0x2026: rep = "..."; break;
      case 0x00A0: case 0x2009: case 0x202F: rep = " "; break;
    }
    for (const char *r = rep; *r && i + 1 < outSize; r++) out[i++] = *r;
  }
  out[i] = 0;
}

void drawClipped(const char *s, int x, int y, int maxW) {
  if (frame.textWidth(s) <= maxW) {
    frame.drawString(s, x, y);
    return;
  }
  char buf[96];
  size_t n = strlen(s);
  if (n > sizeof buf - 3) n = sizeof buf - 3;
  int dots = frame.textWidth("..");
  while (n > 0) {
    memcpy(buf, s, n);
    buf[n] = 0;
    if (frame.textWidth(buf) + dots <= maxW) break;
    n--;
  }
  strcpy(buf + n, "..");
  frame.drawString(buf, x, y);
}

void drawList(const char *title, const char *right, uint16_t headerColor, const ListRow *rows,
              int count, int first, int textX, const char *emptyMsg) {
  frame.fillSprite(TFT_BLACK);
  drawHeader(title, right, headerColor);
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);
  if (count == 0) {
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString(emptyMsg, 8, 70);
    return;
  }
  for (int i = 0; i < LIST_ROWS && first + i < count; i++) {
    const ListRow &r = rows[first + i];
    int y = 20 + i * 16;
    drawSignalBars(4, y + 1, r.rssi);
    char db[8];
    snprintf(db, sizeof db, "%d", r.rssi);
    frame.setTextColor(TFT_LIGHTGREY);
    frame.setTextDatum(TR_DATUM);
    frame.drawString(db, 48, y);
    frame.setTextDatum(TL_DATUM);
    if (r.mid[0]) {
      frame.setTextColor(TFT_SKYBLUE);
      frame.drawString(r.mid, 56, y);
    }
    frame.setTextColor(r.color);
    drawClipped(r.text, textX, y, SCREEN_W - textX - 8);
  }
  if (count > LIST_ROWS) {  // scrollbar on the right edge
    int trackH = SCREEN_H - 20;
    int barH = max(8, trackH * LIST_ROWS / count);
    int barY = 20 + (trackH - barH) * first / max(1, count - LIST_ROWS);
    frame.fillRect(SCREEN_W - 3, 20, 3, trackH, 0x2104);
    frame.fillRect(SCREEN_W - 3, barY, 3, barH, TFT_LIGHTGREY);
  }
}
