// Settings and About.
// Settings: lower button = next row, upper = change the value up,
// hold lower = change it down. Every change is saved at once.

#include <WiFi.h>
#include <esp_mac.h>
#include "pages.h"
#include "display.h"
#include "settings.h"
#include "board.h"

namespace {

// ---- Settings -------------------------------------------------------------------

// The "Cycle:" rows follow MAIN_PAGES' order: row R_CYCLE_FIRST + i is main page i.
enum Row : uint8_t {
  R_BRIGHT, R_TIMEOUT, R_FLIP,
  R_CYCLE_WIFI, R_CYCLE_BLE, R_CYCLE_RADAR,
  R_CYCLE_PC, R_CYCLE_CLAUDE, R_CYCLE_PHONE,
  R_START,
  R_CLAUDE_ALERT, R_TZ, R_DST, R_TEMP_UNIT, R_NIGHT, R_BATTERY_SAVER, R_DATA_WARN,
  R_HIDE_HIDDEN, R_MIN_SIGNAL, R_ADDRESSES, R_RESET, R_DONE, R_COUNT
};
constexpr int R_CYCLE_FIRST = R_CYCLE_WIFI, R_CYCLE_LAST = R_CYCLE_PHONE;
static_assert(R_CYCLE_LAST - R_CYCLE_FIRST + 1 == MAIN_PAGE_COUNT, "one Cycle row per main page");
const char *const LABELS[] = {
    "Brightness", "Screen off after", "Screen flip",
    "Cycle: WiFi", "Cycle: Bluetooth", "Cycle: Radar",
    "Cycle: PC", "Cycle: Claude", "Cycle: iPhone",
    "Start on",
    "Claude alerts", "Time zone", "Daylight saving", "Temperature", "Night mode", "Battery saver", "Hotspot data warn",
    "Hide unnamed WiFi", "Hide weaker than", "Show addresses", "Reset all settings", "Done"};
static_assert(sizeof LABELS / sizeof LABELS[0] == R_COUNT, "one label per row");
// "Start on" choices: the menu, then the main pages in MAIN_PAGES' order.
const char *const START_NAMES[] = {"Menu", "WiFi", "Bluetooth", "Radar",
                                   "PC", "Claude", "iPhone"};
static_assert(sizeof START_NAMES / sizeof START_NAMES[0] == MAIN_PAGE_COUNT + 1, "one Start on choice per main page");
int sel = 0, top = 0;
constexpr int VISIBLE = 8;
bool confirmReset = false, dirty = true;

void valueText(int r, char *out, size_t n) {
  static const char *ON_OFF[] = {"off", "on"};
  if (r >= R_CYCLE_FIRST && r <= R_CYCLE_LAST) {
    snprintf(out, n, "%s", ON_OFF[(settings.mainPages >> (r - R_CYCLE_FIRST)) & 1]);
    return;
  }
  switch (r) {
    case R_BRIGHT: snprintf(out, n, "%u / 10", settings.brightness); break;
    case R_TIMEOUT: { static const char *T[] = {"never", "1 min", "5 min", "15 min"}; snprintf(out, n, "%s", T[settings.timeoutIdx]); break; }
    case R_FLIP: snprintf(out, n, settings.flip ? "USB on the left" : "USB on the right"); break;
    case R_START: snprintf(out, n, "%s", START_NAMES[min<int>(settings.startPage, MAIN_PAGE_COUNT)]); break;
    case R_CLAUDE_ALERT: snprintf(out, n, settings.claudeAlert ? "show page" : "off"); break;
    case R_TZ: {
      int m = settings.tzHalfHours * 30;
      snprintf(out, n, "UTC%c%d:%02d%s", m < 0 ? '-' : '+', abs(m) / 60, abs(m) % 60,
               pcTimeZoneKnown() ? " (PC's used)" : "");
      break;
    }
    case R_DST: snprintf(out, n, settings.dst ? "on (+1 h)" : "off"); break;
    case R_TEMP_UNIT: snprintf(out, n, settings.fahrenheit ? "Fahrenheit (F)" : "Celsius (C)"); break;
    case R_NIGHT: { static const char *N[] = {"off", "21:00-7:00", "22:00-7:00", "23:00-7:00", "always"}; snprintf(out, n, "%s", N[min<uint8_t>(settings.nightIdx, 4)]); break; }
    case R_BATTERY_SAVER: snprintf(out, n, "%s", ON_OFF[settings.batterySaver]); break;
    case R_DATA_WARN: { static const char *D[] = {"off", "500 MB a day", "1 GB a day", "2 GB a day", "5 GB a day"}; snprintf(out, n, "%s", D[min<uint8_t>(settings.dataWarnIdx, 4)]); break; }
    case R_HIDE_HIDDEN: snprintf(out, n, "%s", ON_OFF[settings.hideHidden]); break;
    case R_MIN_SIGNAL: { static const char *M[] = {"off", "-90 dBm", "-80 dBm", "-70 dBm"}; snprintf(out, n, "%s", M[settings.minSignalIdx]); break; }
    case R_ADDRESSES: snprintf(out, n, "%s", ON_OFF[settings.showAddresses]); break;
    case R_RESET: snprintf(out, n, confirmReset ? "press again" : "press top"); break;
    case R_DONE: snprintf(out, n, "back to menu"); break;
  }
}

template <typename T>
void step(T &v, int dir, int lo, int hi) {  // wraps around
  int x = (int)v + dir;
  if (x > hi) x = lo;
  if (x < lo) x = hi;
  v = (T)x;
}

void change(int dir) {
  if (sel == R_DONE) {
    goHome();
    return;
  }
  if (sel >= R_CYCLE_FIRST && sel <= R_CYCLE_LAST) {
    uint8_t bit = 1 << (sel - R_CYCLE_FIRST);
    if ((settings.mainPages & ~bit) & ALL_MAIN_PAGES) settings.mainPages ^= bit;  // keep at least one on
  }
  switch (sel) {
    case R_BRIGHT: step(settings.brightness, dir, 1, 10); setBacklightLevel(shownBrightness()); break;
    case R_TIMEOUT: step(settings.timeoutIdx, dir, 0, 3); break;
    case R_FLIP: settings.flip = !settings.flip; applyRotation(); break;
    case R_START: step(settings.startPage, dir, 0, MAIN_PAGE_COUNT); break;
    case R_CLAUDE_ALERT: settings.claudeAlert = !settings.claudeAlert; break;
    case R_TZ: step(settings.tzHalfHours, dir, -24, 28); break;
    case R_DST: settings.dst = !settings.dst; break;
    case R_TEMP_UNIT: settings.fahrenheit = !settings.fahrenheit; break;
    case R_NIGHT: step(settings.nightIdx, dir, 0, 4); displayService(0); break;  // takes effect at once
    case R_BATTERY_SAVER: settings.batterySaver = !settings.batterySaver; setBacklightLevel(shownBrightness()); break;
    case R_DATA_WARN: step(settings.dataWarnIdx, dir, 0, 4); break;
    case R_HIDE_HIDDEN: settings.hideHidden = !settings.hideHidden; break;
    case R_MIN_SIGNAL: step(settings.minSignalIdx, dir, 0, 3); break;
    case R_ADDRESSES: settings.showAddresses = !settings.showAddresses; break;
    case R_RESET:
      if (!confirmReset) {
        confirmReset = true;
      } else {
        settingsReset();
        setBacklightLevel(shownBrightness());
        applyRotation();
        confirmReset = false;
        Serial.println("[settings] reset to defaults");
      }
      dirty = true;
      return;
  }
  settingsSave();
  char v[24];
  valueText(sel, v, sizeof v);
  Serial.printf("[settings] %s = %s\n", LABELS[sel], v);
  dirty = true;
}

void drawSettings() {
  frame.fillSprite(TFT_BLACK);
  drawHeader("Settings", "hold top: menu", TFT_LIGHTGREY);
  frame.setTextFont(2);
  for (int i = 0; i < VISIBLE && top + i < R_COUNT; i++) {
    int r = top + i, y = 20 + i * 16;
    if (r == sel) frame.fillRoundRect(2, y, SCREEN_W - 8, 16, 3, 0x1A5F);
    frame.setTextColor(r == sel ? TFT_WHITE : TFT_LIGHTGREY);
    frame.setTextDatum(TL_DATUM);
    frame.drawString(LABELS[r], 8, y);
    char v[24];
    valueText(r, v, sizeof v);
    frame.setTextColor(r == R_RESET && confirmReset ? TFT_ORANGE : (r == sel ? TFT_YELLOW : TFT_SKYBLUE));
    frame.setTextDatum(TR_DATUM);
    frame.drawString(v, SCREEN_W - 12, y);
    frame.setTextDatum(TL_DATUM);
  }
  // scrollbar
  int barH = 128 * VISIBLE / R_COUNT, barY = 20 + (128 - barH) * top / (R_COUNT - VISIBLE);
  frame.fillRect(SCREEN_W - 3, 20, 3, 128, 0x2104);
  frame.fillRect(SCREEN_W - 3, barY, 3, barH, TFT_LIGHTGREY);
  drawHints("change", "next");
  pushFrame();
}

void settingsEnter() {
  confirmReset = false;
  dirty = true;
  Serial.println("[screen] Settings");
}
void settingsLeave() { settingsSave(); }

void settingsTick(uint32_t, const Input &in) {
  if (in.lowerShort) {
    sel = (sel + 1) % R_COUNT;
    confirmReset = false;
    if (sel == 0) top = 0;
    if (sel >= top + VISIBLE) top = sel - VISIBLE + 1;
    dirty = true;
  }
  if (in.upperShort) change(+1);
  if (in.lowerLong) change(-1);
  // Keep holding: keep stepping down, but only on rows with a range of values
  // (never Reset, Done or the on/off ones, which would flip back and forth).
  bool ranged = sel == R_BRIGHT || sel == R_TIMEOUT || sel == R_START || sel == R_TZ || sel == R_MIN_SIGNAL;
  if (in.lowerRepeat && ranged) change(-1);
  if (dirty) {
    drawSettings();
    dirty = false;
  }
}

// ---- About ----------------------------------------------------------------------

uint32_t aboutDrawnMs = 0;

void aboutEnter() {
  aboutDrawnMs = 0;
  logMemory("About page");
}

void aboutTick(uint32_t now, const Input &) {
  if (aboutDrawnMs && now - aboutDrawnMs < 1000) return;
  aboutDrawnMs = now;
  frame.fillSprite(TFT_BLACK);
  drawHeader("About", "", TFT_LIGHTGREY);
  frame.setTextFont(2);
  frame.setTextColor(TFT_LIGHTGREY);
  char line[80], a[16], b[16];
  int y = 20;
  auto put = [&](const char *s) { frame.drawString(s, 6, y); y += 16; };
  put("HomeWatch");
  snprintf(line, sizeof line, "Built %s %s", __DATE__, __TIME__);
  put(line);
  snprintf(line, sizeof line, "%s rev %d, %lu MHz, flash %lu MB, PSRAM %u MB", ESP.getChipModel(), ESP.getChipRevision(),
           (unsigned long)ESP.getCpuFreqMHz(), (unsigned long)(ESP.getFlashChipSize() >> 20),
           heap_caps_get_total_size(MALLOC_CAP_SPIRAM) >> 20);
  put(line);
  snprintf(line, sizeof line, "RAM free %u KB (lowest %u KB), PSRAM free %u KB",
           heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024, heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024,
           heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024);
  put(line);
  fmtDuration(a, sizeof a, millis() / 1000);
  fmtDuration(b, sizeof b, totalRuntimeS());
  snprintf(line, sizeof line, "Up %s; on %s in total over %lu boots", a, b, (unsigned long)bootCount());
  put(line);
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(line, sizeof line, "WiFi MAC %02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  put(line);
  esp_read_mac(mac, ESP_MAC_BT);
  snprintf(line, sizeof line, "BT MAC   %02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  put(line);
  int mv = batteryMillivolts();
  if (mv > 4500) snprintf(line, sizeof line, "Power: USB (battery can't be read while plugged in)");
  else snprintf(line, sizeof line, "Battery %.2f V", mv / 1000.0f);
  put(line);
  pushFrame();
}

}  // namespace

const Page settingsPage = {"Settings", settingsEnter, settingsLeave, settingsTick, 0};
const Page aboutPage = {"About", aboutEnter, [] {}, aboutTick, 0};
