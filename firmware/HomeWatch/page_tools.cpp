// Battery, Flashlight and Dice & coin: small tools in the "Tools" section of
// the home menu.
//
// Buttons (holding the upper button always opens the home menu):
//   Battery      no buttons; it updates once a second
//   Flashlight   lower: white -> warm white -> red (night vision)
//   Dice & coin  upper: next mode (d6, 2d6, d20, coin, 1-100)   lower: roll

#include <esp_random.h>  // esp_random(): the chip's hardware random number generator
#include "tools.h"
#include "display.h"
#include "settings.h"
#include "board.h"      // PIN_POWER_ON, PIN_BUTTON_2
#include "hal/usb_serial_jtag_ll.h"  // the USB frame counter (a PC on the lines)
#include <esp_sleep.h>  // switching off when the battery is empty

namespace {

// Draws s centred on x with its top at y, in the given font and colour.
void drawCentered(const char *s, int x, int y, int font, uint16_t color) {
  frame.setTextFont(font);
  frame.setTextColor(color);
  frame.setTextDatum(TC_DATUM);
  drawClipped(s, x, y, SCREEN_W - 8);
  frame.setTextDatum(TL_DATUM);
}

// =================================================================================
// Battery
// =================================================================================
// The board measures the battery through a 1:2 resistor divider on GPIO4
// (batteryMillivolts() undoes the divider). While USB is plugged in, the
// charger holds that point near 5 V, so the reading tells you nothing about
// the battery: LilyGO's own notes say the same.

constexpr int USB_POWER_MV = 4500;           // above this we are running from USB
constexpr int HISTORY_LEN = 60;              // one hour...
constexpr uint32_t SAMPLE_EVERY_MS = 60000;  // ...of one sample a minute

// A ring buffer: the newest sample overwrites the oldest, so it always holds
// the last hour. Volts; NAN ("not a number") marks "no sample" (not taken
// yet, or on USB power then), and the graph leaves a gap there.
float voltHistory[HISTORY_LEN];
int historyNext = 0;  // where the next sample goes
bool historyStarted = false;
uint32_t lastSampleMs = 0;

// The ADC is a little noisy, so average a few readings (well under a millisecond).
int readBatteryMv() {
  long sum = 0;
  for (int i = 0; i < 8; i++) sum += batteryMillivolts();
  return (int)(sum / 8);
}

// Rough charge left, from the voltage. A Li-ion cell's voltage is not a
// straight line: it drops quickly from full, sits around 3.7-3.9 V for most
// of its charge, then falls off fast near empty. These points follow that
// shape (3.3 V = empty, 4.2 V = full); between two points we draw a straight line.
struct CurvePoint {
  int mv, pct;
};
const CurvePoint CURVE[] = {{3300, 0},  {3500, 5},  {3600, 10}, {3700, 25}, {3750, 40}, {3800, 52},
                            {3850, 62}, {3900, 70}, {4000, 82}, {4100, 92}, {4200, 100}};
constexpr int CURVE_LEN = sizeof(CURVE) / sizeof(CURVE[0]);

int batteryPercent(int mv) {
  if (mv <= CURVE[0].mv) return 0;
  for (int i = 1; i < CURVE_LEN; i++) {
    if (mv <= CURVE[i].mv) {
      const CurvePoint &a = CURVE[i - 1], &b = CURVE[i];
      return a.pct + (b.pct - a.pct) * (mv - a.mv) / (b.mv - a.mv);
    }
  }
  return 100;
}

// A battery outline with a nub on the right, filled pct% from the left.
void drawBatteryIcon(int x, int y, int w, int h, int pct) {
  frame.drawRect(x, y, w, h, TFT_WHITE);
  frame.drawRect(x + 1, y + 1, w - 2, h - 2, TFT_WHITE);
  frame.fillRect(x + w, y + h / 4, 5, h / 2, TFT_WHITE);
  uint16_t c = pct > 50 ? TFT_GREEN : pct > 20 ? TFT_YELLOW : TFT_RED;
  int fill = (w - 8) * pct / 100;
  if (fill > 0) frame.fillRect(x + 4, y + 4, fill, h - 8, c);
}

bool batteryWasUsb = false;
int batteryLoggedPct = -100;
uint32_t batteryDrawnMs = 0;

void drawBattery(int mv) {
  frame.fillSprite(TFT_BLACK);
  char buf[48];
  if (mv > USB_POWER_MV) {
    drawHeader("Battery", "USB power", TFT_GREEN);
    drawCentered("On USB power", SCREEN_W / 2, 22, 4, TFT_WHITE);
    drawCentered("The battery can't be read while USB is plugged in", SCREEN_W / 2, 52, 2, TFT_LIGHTGREY);
    drawCentered("(LilyGO's note). Unplug USB to see it.", SCREEN_W / 2, 70, 2, TFT_LIGHTGREY);
  } else {
    int pct = batteryPercent(mv);
    int left = batteryMinutesLeft();
    if (left >= 0) snprintf(buf, sizeof buf, "about %d%%, ~%dh %02dm left", pct, left / 60, left % 60);
    else snprintf(buf, sizeof buf, "about %d%%", pct);
    drawHeader("Battery", buf, pct <= 15 ? TFT_ORANGE : TFT_GREEN);
    // The voltage, big. Font 6 has only digits and '.', so the "V" is in font 4.
    snprintf(buf, sizeof buf, "%.2f", mv / 1000.0f);
    frame.setTextFont(6);
    frame.setTextColor(TFT_WHITE);
    frame.setTextDatum(TL_DATUM);
    frame.drawString(buf, 12, 24);
    int w = frame.textWidth(buf);
    frame.setTextFont(4);
    frame.drawString("V", 18 + w, 44);
    drawBatteryIcon(196, 28, 104, 40, pct);
    frame.setTextFont(1);
    frame.setTextColor(TFT_DARKGREY);
    frame.setTextDatum(TL_DATUM);
    frame.drawString(settings.batterySaver ? "Battery saver on: dimmer, screen off after 5 min at most"
                                           : "Battery saver off (Settings)", 12, 78);
  }

  // The last hour, oldest on the left. Copy the ring buffer out in time order.
  float ordered[HISTORY_LEN];
  int samples = 0;
  for (int i = 0; i < HISTORY_LEN; i++) {
    ordered[i] = historyStarted ? voltHistory[(historyNext + i) % HISTORY_LEN] : NAN;
    if (!isnan(ordered[i])) samples++;
  }
  const int gx = 8, gy = 94, gw = SCREEN_W - 16, gh = 50;
  drawGraph(gx, gy, gw, gh, ordered, HISTORY_LEN, 3.3f, 4.2f, TFT_GREEN);
  frame.setTextFont(1);
  frame.setTextColor(TFT_DARKGREY);
  frame.drawString("4.2 V", gx + 3, gy + 3);
  frame.drawString("3.3 V", gx + 3, gy + gh - 11);
  frame.drawString("1 hour ago", gx, gy + gh + 4);
  frame.setTextDatum(TC_DATUM);
  frame.drawString("one reading a minute", gx + gw / 2, gy + gh + 4);
  frame.setTextDatum(TR_DATUM);
  frame.drawString("now", gx + gw, gy + gh + 4);
  frame.setTextDatum(TL_DATUM);
  if (!samples) drawCentered("no battery readings in the last hour", SCREEN_W / 2, gy + 17, 2, TFT_DARKGREY);
  pushFrame();
}

void logBattery(int mv) {
  if (mv > USB_POWER_MV) {
    Serial.println("[screen] Battery: on USB power (the battery can't be read)");
  } else {
    batteryLoggedPct = batteryPercent(mv);
    Serial.printf("[screen] Battery: %.2f V, about %d%%\n", mv / 1000.0f, batteryLoggedPct);
  }
}

void batteryEnter() {
  batteryDrawnMs = 0;  // draw at once
  int mv = readBatteryMv();
  batteryWasUsb = mv > USB_POWER_MV;
  logBattery(mv);
}

void batteryTick(uint32_t now, const Input &) {
  if (batteryDrawnMs && now - batteryDrawnMs < 1000) return;  // once a second is plenty
  batteryDrawnMs = now ? now : 1;
  int mv = readBatteryMv();
  bool usb = mv > USB_POWER_MV;
  // Log when USB is plugged in or out, or the rough % moves by 5 or more.
  if (usb != batteryWasUsb || (!usb && abs(batteryPercent(mv) - batteryLoggedPct) >= 5)) logBattery(mv);
  batteryWasUsb = usb;
  drawBattery(mv);
}

// =================================================================================
// Flashlight
// =================================================================================

struct LightColor {
  const char *name;
  uint8_t r, g, b;
};
const LightColor LIGHTS[] = {
    {"white", 255, 255, 255},
    {"warm white", 255, 190, 120},       // a little yellow: softer on the eyes
    {"red (night vision)", 255, 0, 0},  // red light doesn't spoil eyes used to the dark
};
constexpr int LIGHT_COUNT = sizeof(LIGHTS) / sizeof(LIGHTS[0]);
int lightIdx = 0;
bool lightDirty = true;

void flashlightEnter() {
  setBacklightDuty(255);  // full brightness; flashlightLeave() puts it back
  lightDirty = true;
  Serial.printf("[screen] Flashlight: %s\n", LIGHTS[lightIdx].name);
}

void flashlightLeave() { setBacklightLevel(shownBrightness()); }

void flashlightTick(uint32_t, const Input &in) {
  if (in.lowerShort) {
    lightIdx = (lightIdx + 1) % LIGHT_COUNT;
    lightDirty = true;
    Serial.printf("[screen] Flashlight: %s\n", LIGHTS[lightIdx].name);
  }
  if (!lightDirty) return;  // nothing moves: draw only when the colour changes
  lightDirty = false;
  const LightColor &c = LIGHTS[lightIdx];
  frame.fillSprite(frame.color565(c.r, c.g, c.b));
  frame.setTextFont(2);
  frame.setTextColor(TFT_DARKGREY);
  frame.setTextDatum(TL_DATUM);
  frame.drawString(c.name, 4, SCREEN_H - 16);
  drawHints(nullptr, "colour");
  pushFrame();
}

// =================================================================================
// Dice & coin
// =================================================================================

enum DiceMode : uint8_t { D6, TWO_D6, D20, COIN, PERCENT, MODE_COUNT };
const char *const MODE_NAMES[MODE_COUNT] = {"d6", "2d6", "d20", "coin", "1-100"};
constexpr uint32_t ROLL_MS = 600;  // how long the tumbling lasts
constexpr int HISTORY = 5;         // results kept on the right

DiceMode diceMode = D6;
int valueA = 0, valueB = 0;  // what's on show (0 = nothing rolled yet); B is the second die of 2d6
bool rolling = false;
uint32_t rollStartMs = 0, nextTumbleMs = 0;
int jitterX = 0, jitterY = 0;  // a small random shake while tumbling
char diceHistory[HISTORY][20];  // newest first
int diceHistoryCount = 0;
bool diceDirty = true;

// A random whole number from lo to hi (both included). esp_random() comes
// from the chip's hardware random number generator, not a repeating formula.
int randomBetween(int lo, int hi) { return lo + (int)(esp_random() % (uint32_t)(hi - lo + 1)); }

// New random values for the current mode: used for every tumbling frame and for the real result.
void throwValues() {
  switch (diceMode) {
    case D6: valueA = randomBetween(1, 6); break;
    case TWO_D6: valueA = randomBetween(1, 6); valueB = randomBetween(1, 6); break;
    case D20: valueA = randomBetween(1, 20); break;
    case COIN: valueA = randomBetween(1, 2); break;  // 1 = heads, 2 = tails
    default: valueA = randomBetween(1, 100); break;
  }
}

void resultText(char *out, size_t n) {
  switch (diceMode) {
    case TWO_D6: snprintf(out, n, "2d6 %d+%d=%d", valueA, valueB, valueA + valueB); break;
    case COIN: snprintf(out, n, "coin %s", valueA == 1 ? "heads" : "tails"); break;
    default: snprintf(out, n, "%s %d", MODE_NAMES[diceMode], valueA); break;
  }
}

// One die face, size s pixels, top-left corner at (x, y), showing 1 to 6 pips.
void drawDie(int x, int y, int s, int value, uint16_t body) {
  frame.fillRoundRect(x, y, s, s, s / 6, body);
  int r = s / 11;                                             // pip radius
  int left = x + s / 4, mid = x + s / 2, right = x + s * 3 / 4;  // pip columns
  int top = y + s / 4, cen = y + s / 2, bottom = y + s * 3 / 4;  // pip rows
  auto pip = [&](int px, int py) { frame.fillCircle(px, py, r, TFT_BLACK); };
  if (value % 2 == 1) pip(mid, cen);                    // 1, 3, 5: the middle pip
  if (value >= 2) { pip(left, top); pip(right, bottom); }  // 2 and up: two corners
  if (value >= 4) { pip(right, top); pip(left, bottom); }  // 4 and up: the other two corners
  if (value == 6) { pip(left, cen); pip(right, cen); }     // 6: the middle row
}

void finishRoll() {
  rolling = false;
  throwValues();  // the real result
  for (int i = HISTORY - 1; i > 0; i--) strcpy(diceHistory[i], diceHistory[i - 1]);  // shift older ones down
  resultText(diceHistory[0], sizeof diceHistory[0]);
  if (diceHistoryCount < HISTORY) diceHistoryCount++;
  diceDirty = true;
  Serial.printf("[screen] Dice & coin: rolled %s\n", diceHistory[0]);
}

void drawDice(uint32_t now) {
  frame.fillSprite(TFT_BLACK);
  drawHeader("Dice & coin", MODE_NAMES[diceMode], TFT_VIOLET);
  const int cx = 108, cy = 86;  // centre of the result area (the left two thirds)
  uint16_t color = rolling ? TFT_LIGHTGREY : TFT_WHITE;
  int jx = rolling ? jitterX : 0, jy = rolling ? jitterY : 0;
  char buf[12];

  if (valueA == 0) {  // nothing rolled yet in this mode
    drawCentered(MODE_NAMES[diceMode], cx, 56, 4, TFT_VIOLET);
    drawCentered("press lower to roll", cx, 92, 2, TFT_DARKGREY);
  } else {
    switch (diceMode) {
      case D6:
        drawDie(cx - 48 + jx, cy - 52 + jy, 96, valueA, color);
        break;
      case TWO_D6:
        drawDie(16 + jx, 26 + jy, 64, valueA, color);
        drawDie(96 - jx, 26 - jy, 64, valueB, color);
        snprintf(buf, sizeof buf, "%d", valueA + valueB);
        drawCentered(buf, 88, 98, 6, rolling ? TFT_DARKGREY : TFT_YELLOW);  // the total
        break;
      case D20: {
        // A hexagon outline, roughly the shape of a d20 seen from above, behind the number.
        const int r = 70;  // corner distance from the centre
        for (int k = 0; k < 6; k++) {  // six edges, corner k to corner k+1 (60 degrees apart)
          float a1 = k * PI / 3, a2 = (k + 1) * PI / 3;
          int x1 = cx + jx + (int)(r * cosf(a1)), y1 = cy + jy + (int)(r * sinf(a1));
          int x2 = cx + jx + (int)(r * cosf(a2)), y2 = cy + jy + (int)(r * sinf(a2));
          frame.drawLine(x1, y1, x2, y2, TFT_PURPLE);
        }
        snprintf(buf, sizeof buf, "%d", valueA);
        drawCentered(buf, cx + jx, cy - 37 + jy, 8, color);
        break;
      }
      case COIN: {
        // While tumbling the coin squashes and stretches, as if spinning in the air.
        int rx = 50;
        if (rolling) rx = max(4, (int)(50 * fabsf(cosf((now - rollStartMs) / 45.0f))));
        frame.fillEllipse(cx, cy, rx, 50, TFT_GOLD);
        frame.drawEllipse(cx, cy, rx, 50, 0xC460);
        if (rx > 40) drawCentered(valueA == 1 ? "HEADS" : "TAILS", cx, cy - 12, 4, TFT_BLACK);
        break;
      }
      default:  // 1-100
        snprintf(buf, sizeof buf, "%d", valueA);
        drawCentered(buf, cx + jx, cy - 37 + jy, 8, color);
        break;
    }
  }

  // The last five results, newest at the top.
  frame.drawFastVLine(220, 24, 120, 0x2945);
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);
  frame.setTextColor(TFT_DARKGREY);
  frame.drawString("last 5", 228, 20);
  for (int i = 0; i < diceHistoryCount; i++) {
    frame.setTextColor(i == 0 ? TFT_WHITE : TFT_LIGHTGREY);
    frame.drawString(diceHistory[i], 228, 40 + i * 18);
  }
  drawHints("mode", "roll");
  pushFrame();
}

void diceEnter() {
  diceDirty = true;
  Serial.printf("[screen] Dice & coin: mode %s\n", MODE_NAMES[diceMode]);
}

void diceLeave() {
  if (rolling) finishRoll();  // don't leave a half-rolled die behind
}

void diceTick(uint32_t now, const Input &in) {
  if (rolling) {
    uint32_t t = now - rollStartMs;
    if (t >= ROLL_MS) {
      finishRoll();
    } else if ((int32_t)(now - nextTumbleMs) >= 0) {
      throwValues();  // a random face, only for the animation
      jitterX = randomBetween(-6, 6);
      jitterY = randomBetween(-6, 6);
      nextTumbleMs = now + 40 + t / 5;  // quick at first, slower at the end, like a die settling
      diceDirty = true;
    }
  } else {  // buttons are ignored while the dice tumble
    if (in.upperShort) {
      diceMode = (DiceMode)((diceMode + 1) % MODE_COUNT);
      valueA = valueB = 0;
      diceDirty = true;
      Serial.printf("[screen] Dice & coin: mode %s\n", MODE_NAMES[diceMode]);
    }
    if (in.lowerShort) {
      rolling = true;
      rollStartMs = now;
      nextTumbleMs = now;  // first tumbling frame straight away
    }
  }
  if (diceDirty) {
    drawDice(now);
    diceDirty = false;
  }
}

}  // namespace

// The time left on the battery, from how fast the charge fell over the last
// half hour (the samples in voltHistory); -1 while there's too little to go on.
int batteryMinutesLeft() {
  if (!historyStarted || !onBattery()) return -1;
  int newest = (historyNext + HISTORY_LEN - 1) % HISTORY_LEN;
  if (isnan(voltHistory[newest])) return -1;
  int oldest = -1, age = 0;
  for (int k = 1; k <= 30; k++) {  // back up to 30 minutes, as long as it was on battery
    int i = (newest - k + HISTORY_LEN) % HISTORY_LEN;
    if (isnan(voltHistory[i])) break;
    oldest = i;
    age = k;
  }
  if (oldest < 0 || age < 10) return -1;  // at least 10 minutes of readings
  int now = batteryPercent((int)(voltHistory[newest] * 1000)), then = batteryPercent((int)(voltHistory[oldest] * 1000));
  if (then <= now) return -1;  // not falling (yet): no estimate
  float perMin = (then - now) / (float)age;
  return (int)(now / perMin);
}

namespace {
// Switches the board off before the battery is flat (a lithium cell run right
// down wears out): everything is saved already; a button press starts it again.
void batteryShutdown(int mv) {
  Serial.printf("[battery] %.2f V: switching off to protect the battery\n", mv / 1000.0f);
  settingsSave();
  setBacklightLevel(3);
  frame.fillSprite(TFT_BLACK);
  drawCentered("Battery empty", SCREEN_W / 2, 40, 4, TFT_ORANGE);
  drawCentered("Switching off to protect the battery.", SCREEN_W / 2, 76, 2, TFT_WHITE);
  drawCentered(settings.flip ? "Plug in USB, then press the bottom button." : "Plug in USB, then press the top button.",
               SCREEN_W / 2, 96, 2, TFT_LIGHTGREY);
  pushFrame();
  Serial.flush();
  delay(4000);
  setBacklightLevel(0);
  digitalWrite(PIN_POWER_ON, LOW);  // the screen and other parts off
  esp_sleep_enable_ext0_wakeup((gpio_num_t)PIN_BUTTON_2, 0);  // the KEY button (not BOOT) wakes it
  esp_deep_sleep_start();
}
}  // namespace

// Run every loop from runServices(). Returns at once unless something is due:
// every 10 s on battery a low / empty check, once a minute a sample for the graph.
// ---- USB or battery ----
// On USB the battery pin normally reads over 4.5 V (above). In case it reads the
// cell itself instead (a battery fitted and charging reads 3.3-4.2 V), two more
// signs of USB power count too: a PC sending start-of-frame packets (the USB frame
// counter moves; a wall charger sends none), and the battery voltage rising over the
// last minute (charging). So a flat battery on USB is never "low" or switched off.
namespace {
uint32_t lastFrame = 0, frameMovedMs = 0, frameCheckMs = 0;
bool charging = false;
int voltRing[6];  // the last minute of 10-second readings
int voltCount = 0, voltNext = 0;
}  // namespace

void powerService(uint32_t now) {
  if (frameCheckMs && now - frameCheckMs < 100) return;
  frameCheckMs = now ? now : 1;
  uint32_t f = REG_READ(USB_SERIAL_JTAG_FRAM_NUM_REG) & USB_SERIAL_JTAG_SOF_FRAME_INDEX;
  if (f != lastFrame) {
    lastFrame = f;
    frameMovedMs = now ? now : 1;
  }
}

bool usbHostActive() { return frameMovedMs && millis() - frameMovedMs < 400; }
bool onExternalPower(int mv) { return mv > USB_POWER_MV || usbHostActive() || charging; }

void batteryService(uint32_t now) {
  static uint32_t lastCheckMs = 0;
  static bool warnedLow = false;
  static int emptyCount = 0;
  if (now - lastCheckMs >= 10000) {
    lastCheckMs = now;
    int mv = readBatteryMv();
    // Charging: up 40 mV or more on a minute ago (a cell on a charger jumps 0.1 V or more).
    if (voltCount >= 4) charging = mv - voltRing[(voltNext + 6 - voltCount) % 6] >= 40;
    voltRing[voltNext] = mv;
    voltNext = (voltNext + 1) % 6;
    if (voltCount < 6) voltCount++;
    if (onExternalPower(mv) || mv < 2500) {  // on USB (or no reading): reset the warnings
      warnedLow = false;
      emptyCount = 0;
    } else {
      int pct = batteryPercent(mv);
      if (pct <= 15 && !warnedLow) {
        warnedLow = true;
        Serial.printf("[battery] low: about %d%% (%.2f V)\n", pct, mv / 1000.0f);
        if (!(currentPage()->flags & PAGE_GAME) && currentPage() != &batteryPage) alertOpen(&batteryPage);
      } else if (pct > 25) {
        warnedLow = false;
      }
      emptyCount = mv < 3350 ? emptyCount + 1 : 0;
      if (emptyCount >= 3) batteryShutdown(mv);  // 30 s below 3.35 V: not just a dip
    }
  }
  if (historyStarted && now - lastSampleMs < SAMPLE_EVERY_MS) return;
  if (!historyStarted) {  // first call after boot: mark every slot "no sample"
    for (int i = 0; i < HISTORY_LEN; i++) voltHistory[i] = NAN;
    historyStarted = true;
  }
  lastSampleMs = now;
  int mv = readBatteryMv();
  voltHistory[historyNext] = mv > USB_POWER_MV ? NAN : mv / 1000.0f;
  historyNext = (historyNext + 1) % HISTORY_LEN;
}

const Page batteryPage = {"Battery", batteryEnter, [] {}, batteryTick, 0};
const Page flashlightPage = {"Flashlight", flashlightEnter, flashlightLeave, flashlightTick, PAGE_STAY_AWAKE | PAGE_NO_NIGHT};
const Page dicePage = {"Dice & coin", diceEnter, diceLeave, diceTick, 0};
