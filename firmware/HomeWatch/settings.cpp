#include "settings.h"
#include <Preferences.h>
#include "display.h"  // onBattery
#include <stddef.h>

Settings settings;

namespace {
Preferences prefs;
uint32_t storedRuntimeS = 0;  // runtime saved before this boot
uint32_t boots = 0;
uint32_t lastSaveMs = 0;
// Once a minute: ~1,400 small writes a day, which NVS spreads across its pages,
// so the flash lasts decades. A power cut loses at most a minute of the count.
constexpr uint32_t RUNTIME_SAVE_MS = 60 * 1000;
}  // namespace

void settingsBegin() {
  prefs.begin("homewatch", false);
  // Settings saved by an older firmware are a shorter prefix of this struct:
  // load what's there and keep the defaults for the fields added since.
  Settings loaded;
  size_t len = prefs.getBytesLength("s");
  if (len >= 2 && len <= sizeof(Settings)) {
    prefs.getBytes("s", &loaded, len);
    if (loaded.version == Settings().version) {
      for (int i = loaded.mainPagesKnown; i < MAIN_PAGE_COUNT; i++) loaded.mainPages |= 1 << i;  // new main pages: on
      loaded.mainPagesKnown = MAIN_PAGE_COUNT;
      settings = loaded;
    }
  }
  settings.brightness = constrain(settings.brightness, 1, 10);
  settings.mainPages &= ALL_MAIN_PAGES;
  if (!settings.mainPages) settings.mainPages = ALL_MAIN_PAGES;
  if (settings.startPage > MAIN_PAGE_COUNT) settings.startPage = 1;
  storedRuntimeS = prefs.getUInt("runtime", 0);
  boots = prefs.getUInt("boots", 0) + 1;
  prefs.putUInt("boots", boots);
  Serial.printf("[settings] loaded: brightness %u, timeout %u, flip %d, pages 0x%X, start %u; boot #%lu, "
                "runtime so far %lus\n",
                settings.brightness, settings.timeoutIdx, settings.flip, settings.mainPages, settings.startPage,
                (unsigned long)boots, (unsigned long)storedRuntimeS);
}

void settingsSave() {
  prefs.putBytes("s", &settings, sizeof settings);
  prefs.putUInt("runtime", totalRuntimeS());
  lastSaveMs = millis();
}

void settingsReset() {
  settings = Settings();
  settingsSave();
}

void settingsService(uint32_t now) {
  if (now - lastSaveMs >= RUNTIME_SAVE_MS) {
    prefs.putUInt("runtime", totalRuntimeS());
    lastSaveMs = now;
  }
}

uint32_t totalRuntimeS() { return storedRuntimeS + millis() / 1000; }
uint32_t bootCount() { return boots; }

uint32_t screenTimeoutMs() {
  static const uint32_t T[] = {0, 60000, 300000, 900000};
  uint32_t t = T[min<uint8_t>(settings.timeoutIdx, 3)];
  if (onBattery() && settings.batterySaver && (t == 0 || t > 300000)) t = 300000;  // save the battery
  return t;
}
uint64_t dataWarnBytes() {
  static const uint64_t B[] = {0, 500ULL << 20, 1ULL << 30, 2ULL << 30, 5ULL << 30};
  return B[min<uint8_t>(settings.dataWarnIdx, 4)];
}
int minSignalDbm() {
  static const int M[] = {-127, -90, -80, -70};
  return M[min<uint8_t>(settings.minSignalIdx, 3)];
}
namespace {
bool pcTzKnown = false;
long pcTzSeconds = 0;
}  // namespace
// The PC's own time zone wins: it already follows daylight saving.
#ifdef HOMEWATCH_PC
long pcWindowsTzSeconds();  // pc/src/arduino_pc.cpp: the PC version runs on that PC
long tzOffsetSeconds() { return pcTzKnown ? pcTzSeconds : pcWindowsTzSeconds(); }
#else
long tzOffsetSeconds() { return pcTzKnown ? pcTzSeconds : settings.tzHalfHours * 1800L + (settings.dst ? 3600 : 0); }
#endif
void setPcTimeZone(long offsetSeconds) {
  pcTzSeconds = offsetSeconds;
  pcTzKnown = true;
}
bool pcTimeZoneKnown() { return pcTzKnown; }

void logMemory(const char *when) {
  Serial.printf("[mem] %s: internal free %u (lowest %u, largest block %u), PSRAM free %u of %u\n", when,
                heap_caps_get_free_size(MALLOC_CAP_INTERNAL), heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL), heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                heap_caps_get_total_size(MALLOC_CAP_SPIRAM));
}
