// Clock, Timer, Stopwatch and Focus timer: the time-keeping apps in the
// "Tools" section of the home menu.
//
// How the timers keep going after you leave their page: none of them counts
// seconds by itself. Each one remembers the millis() moment it started (or
// will finish) and works out what to show from that. The only background work
// is timersService(), which the main loop runs every loop: it notices when the
// countdown timer or the focus timer reaches zero and brings up its page.
//
// Buttons (holding the upper button always opens the home menu):
//   Clock      hold lower: set the time by hand (then lower +1, hold lower +10, upper next / done)
//   Timer      upper: start / pause   lower: +1 min   hold lower: +5 min (stopped) or reset (paused)
//   Stopwatch  upper: start / stop    lower: lap (running) or reset (stopped)
//   Focus      upper: start / pause   lower: skip to the next phase   hold lower: reset (not running)
//   While the timer alarm or a focus flash is showing, any button stops it.

#include <time.h>
#include <sys/time.h>  // settimeofday()
#include "esp_sntp.h"  // to hear when the internet time arrives
#include "tools.h"
#include "display.h"
#include "settings.h"
#include "wifi_link.h"

namespace {

// =================================================================================
// Shared helpers
// =================================================================================

// Draws s centred on x with its top at y, in the given font and colour
// (trimmed with ".." if it is wider than the screen).
void drawCentered(const char *s, int x, int y, int font, uint16_t color) {
  frame.setTextFont(font);
  frame.setTextColor(color);
  frame.setTextDatum(TC_DATUM);
  drawClipped(s, x, y, SCREEN_W - 8);
  frame.setTextDatum(TL_DATUM);
}

// "MM:SS" with all the minutes in MM (99 minutes is "99:00"), for the Timer and
// Focus pages. Five characters always fit across the screen in font 8.
void fmtMinSec(char *out, size_t n, uint32_t seconds) {
  snprintf(out, n, "%02lu:%02lu", (unsigned long)(seconds / 60), (unsigned long)(seconds % 60));
}

// Milliseconds from now until endMs, or 0 once it has passed. Comparing the
// difference as a signed number keeps this right when millis() wraps around
// to 0 (every 49 days).
uint32_t msUntil(uint32_t endMs, uint32_t now) {
  int32_t d = (int32_t)(endMs - now);
  return d > 0 ? (uint32_t)d : 0;
}

// Whole seconds to show for ms left. Rounded up, so a 5 minute timer shows
// 05:00 when it starts and 00:01 until the very end.
uint32_t secondsShown(uint32_t ms) { return (ms + 999) / 1000; }

// A thin progress bar, frac (0..1) of it filled.
void drawBar(int x, int y, int w, int h, float frac, uint16_t color) {
  frame.drawRect(x, y, w, h, 0x4208);
  int fill = (int)((w - 2) * constrain(frac, 0.0f, 1.0f));
  if (fill > 0) frame.fillRect(x + 1, y + 1, fill, h - 2, color);
}

// Alarm flashes swap between two colours four times a second.
constexpr uint32_t FLASH_STEP_MS = 250;
bool flashPhase(uint32_t now) { return (now / FLASH_STEP_MS) % 2; }

// =================================================================================
// Clock
// =================================================================================
// The ESP32 keeps the time once something tells it (the internet, or you by
// hand here) but forgets it when the power goes. time(nullptr) gives seconds
// since 1 Jan 1970 in UTC; until the time is set it just counts up from 0.

constexpr time_t TIME_SET_AFTER = 1700000000;  // Nov 2023: anything earlier means "not set yet"
constexpr time_t HAND_SET_DAY = 1735689600;    // 1 Jan 2025 00:00 UTC: stands in for the date when we don't know it

const char *const DAY_NAMES[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
const char *const MONTH_NAMES[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                   "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

bool ntpStarted = false;         // configTime() runs once per boot
volatile uint32_t ntpSyncs = 0;  // counted up (by the network task) each time the internet sets the clock
uint32_t ntpSyncsSeen = 0;       // how many of those we have noticed
const char *timeSource = "";     // shown small under the date: where the time came from
bool dateUnknown = false;        // set by hand before the internet told us the date

enum ClockMode : uint8_t { SHOW_TIME, SET_HOUR, SET_MINUTE };
ClockMode clockMode = SHOW_TIME;
int setHour = 12, setMinute = 0;  // the numbers being edited in set mode
bool clockDirty = true;           // something changed: redraw
bool clockWasSet = false;
time_t clockDrawnSec = 0;
uint32_t clockDrawnMs = 0;

// Called by the network task (not the main loop) when the time arrives, so it
// only counts; clockTick() does the rest.
void onNtpSync(struct timeval *) { ntpSyncs = ntpSyncs + 1; }

bool timeIsSet() { return time(nullptr) > TIME_SET_AFTER; }

// Local time = UTC + the time zone from Settings. We do that sum ourselves
// (instead of using localtime()) so a time-zone change in Settings shows at once.
void localTime(struct tm *out) {
  time_t t = time(nullptr) + tzOffsetSeconds();
  gmtime_r(&t, out);
}

// "UTC+1:00", plus "+DST" when daylight saving is on.
void tzText(char *out, size_t n) {
  int m = settings.tzHalfHours * 30;
  snprintf(out, n, "UTC%c%d:%02d%s", m < 0 ? '-' : '+', abs(m) / 60, abs(m) % 60, settings.dst ? " +DST" : "");
}

void dateText(char *out, size_t n, const struct tm &t) {
  snprintf(out, n, "%s %d %s %d", DAY_NAMES[t.tm_wday], t.tm_mday, MONTH_NAMES[t.tm_mon], 1900 + t.tm_year);
}

// Sets the clock to setHour:setMinute:00 local time, keeping today's date if we know it.
void applyHandSetTime() {
  time_t localMidnight;
  if (timeIsSet()) {
    time_t local = time(nullptr) + tzOffsetSeconds();
    localMidnight = local - local % 86400;  // 86400 seconds in a day
  } else {
    localMidnight = HAND_SET_DAY;  // no idea of the date: use a stand-in day
    dateUnknown = true;
  }
  struct timeval tv;
  tv.tv_sec = localMidnight + setHour * 3600 + setMinute * 60 - tzOffsetSeconds();  // back to UTC
  tv.tv_usec = 0;
  settimeofday(&tv, nullptr);
  timeSource = "set by hand";
  Serial.printf("[screen] Clock: time set by hand to %02d:%02d%s\n", setHour, setMinute,
                dateUnknown ? " (date unknown)" : "");
}

void drawClock() {
  frame.fillSprite(TFT_BLACK);
  char buf[48];
  tzText(buf, sizeof buf);
  drawHeader("Clock", buf, TFT_SKYBLUE);

  if (clockMode != SHOW_TIME) {
    // Set mode: HH:MM with the field being changed in yellow and underlined.
    drawCentered(clockMode == SET_HOUR ? "Set the hour" : "Set the minute", SCREEN_W / 2, 24, 4, TFT_WHITE);
    const int w = 2 * 32 + 12 + 2 * 32;  // two digits, a colon, two digits in font 7
    const int x = (SCREEN_W - w) / 2, y = 62;
    frame.setTextFont(7);
    frame.setTextDatum(TL_DATUM);
    snprintf(buf, sizeof buf, "%02d", setHour);
    frame.setTextColor(clockMode == SET_HOUR ? TFT_YELLOW : TFT_DARKGREY);
    frame.drawString(buf, x, y);
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString(":", x + 64, y);
    snprintf(buf, sizeof buf, "%02d", setMinute);
    frame.setTextColor(clockMode == SET_MINUTE ? TFT_YELLOW : TFT_DARKGREY);
    frame.drawString(buf, x + 76, y);
    frame.fillRect(clockMode == SET_HOUR ? x : x + 76, y + 52, 64, 3, TFT_YELLOW);
    drawHints(clockMode == SET_HOUR ? "next" : "done", "+1, hold +10");
  } else if (!timeIsSet()) {
    drawCentered("Time not set", SCREEN_W / 2, 34, 4, TFT_ORANGE);
    drawCentered(wifiLinkStatusText(), SCREEN_W / 2, 70, 2, TFT_LIGHTGREY);
    drawCentered("It comes from the PC (HomeWatch companion),", SCREEN_W / 2, 94, 2, TFT_DARKGREY);
    drawCentered("or the internet over WiFi, or hold the", SCREEN_W / 2, 110, 2, TFT_DARKGREY);
    drawCentered("lower button to set it by hand.", SCREEN_W / 2, 126, 2, TFT_DARKGREY);
    drawHints(nullptr, "hold: set time");
  } else {
    struct tm t;
    localTime(&t);
    snprintf(buf, sizeof buf, "%02d:%02d:%02d", t.tm_hour, t.tm_min, t.tm_sec);
    drawCentered(buf, SCREEN_W / 2, 28, 7, TFT_WHITE);
    if (dateUnknown) {
      drawCentered("date unknown", SCREEN_W / 2, 88, 4, TFT_DARKGREY);
    } else {
      dateText(buf, sizeof buf, t);
      drawCentered(buf, SCREEN_W / 2, 88, 4, TFT_SKYBLUE);
    }
    frame.setTextFont(2);
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString(timeSource, 6, SCREEN_H - 16);
    drawHints(nullptr, "hold: set time");
  }
  pushFrame();
}

void clockEnter() {
  wifiLinkAcquire();  // the internet time needs WiFi; let go of it in clockLeave()
  clockMode = SHOW_TIME;
  clockDirty = true;
  clockWasSet = timeIsSet();
  if (clockWasSet) {
    struct tm t;
    localTime(&t);
    char date[32];
    dateText(date, sizeof date, t);
    Serial.printf("[screen] Clock: %02d:%02d:%02d, %s\n", t.tm_hour, t.tm_min, t.tm_sec,
                  dateUnknown ? "date unknown" : date);
  } else {
    Serial.printf("[screen] Clock: time not set (%s)\n", wifiLinkStatusText());
  }
}

void clockLeave() {
  wifiLinkRelease();
  clockMode = SHOW_TIME;  // a half-finished hand setting is dropped
}

void clockTick(uint32_t now, const Input &in) {
  // 1. Ask the internet for the time, once per boot, as soon as WiFi is joined.
  //    SNTP then keeps the clock right by itself (it asks again every hour).
  if (!ntpStarted && wifiLinkUp()) {
    ntpStarted = true;
    sntp_set_time_sync_notification_cb(onNtpSync);
    configTime(tzOffsetSeconds(), 0, "pool.ntp.org", "time.google.com");
    Serial.println("[clock] WiFi is up: asking pool.ntp.org for the time");
  }

  // 2. Notice when the answer arrived.
  if (ntpSyncs != ntpSyncsSeen) {
    ntpSyncsSeen = ntpSyncs;
    timeSource = "from the internet";
    dateUnknown = false;
    clockDirty = true;
    struct tm t;
    localTime(&t);
    Serial.printf("[screen] Clock: time set from the internet: %02d:%02d:%02d\n", t.tm_hour, t.tm_min, t.tm_sec);
  }
  bool isSet = timeIsSet();
  if (isSet != clockWasSet) {
    clockWasSet = isSet;
    clockDirty = true;
  }

  // 3. Buttons.
  if (clockMode == SHOW_TIME) {
    if (in.lowerLong) {
      if (isSet) {  // start from the time on show
        struct tm t;
        localTime(&t);
        setHour = t.tm_hour;
        setMinute = t.tm_min;
      }
      clockMode = SET_HOUR;
      clockDirty = true;
      Serial.printf("[screen] Clock: setting the time by hand, hour %02d\n", setHour);
    }
  } else {
    bool hour = clockMode == SET_HOUR;
    int &field = hour ? setHour : setMinute;
    int step = in.lowerShort ? 1 : in.lowerLong ? 10 : 0;
    if (step) {
      field = (field + step) % (hour ? 24 : 60);  // wraps: 23 -> 0, 59 -> 0
      clockDirty = true;
      Serial.printf("[screen] Clock: set %s %02d\n", hour ? "hour" : "minute", field);
    }
    if (in.upperShort) {
      if (hour) {
        clockMode = SET_MINUTE;
        Serial.printf("[screen] Clock: setting the time by hand, minute %02d\n", setMinute);
      } else {
        applyHandSetTime();
        clockMode = SHOW_TIME;
      }
      clockDirty = true;
    }
  }

  // 4. Draw when something changed, when the second ticks over, or once a
  //    second anyway (the WiFi status line can change).
  time_t sec = time(nullptr);
  if (clockDirty || (clockMode == SHOW_TIME && sec != clockDrawnSec) || now - clockDrawnMs >= 1000) {
    drawClock();
    clockDirty = false;
    clockDrawnSec = sec;
    clockDrawnMs = now;
  }
}

// =================================================================================
// Timer (counts down)
// =================================================================================

enum TimerState : uint8_t { TIMER_SET, TIMER_RUNNING, TIMER_PAUSED, TIMER_RINGING };
const char *const TIMER_STATE_NAMES[] = {"set", "running", "paused", "time's up"};
constexpr int TIMER_MAX_MIN = 99;  // so it always fits as MM:SS; going past 99 wraps round to 1

TimerState timerState = TIMER_SET;
int timerMinutes = 5;       // the time you set
uint32_t timerEndMs = 0;    // while running: the millis() when it reaches zero
uint32_t timerLeftMs = 0;   // while paused: how much was left
bool timerDirty = true;
uint32_t timerShownSec = 0;
bool timerFlashShown = false;

uint32_t timerRemainingMs(uint32_t now) {
  switch (timerState) {
    case TIMER_RUNNING: return msUntil(timerEndMs, now);
    case TIMER_PAUSED: return timerLeftMs;
    case TIMER_RINGING: return 0;
    default: return timerMinutes * 60000UL;
  }
}

void timerStopRinging() {
  timerState = TIMER_SET;  // ready to run the same time again
  setBacklightLevel(shownBrightness());
  timerDirty = true;
  Serial.println("[screen] Timer: alarm stopped");
}

void drawTimer(uint32_t now) {
  char buf[16];
  if (timerState == TIMER_RINGING) {
    // Full-screen flash: orange and white take turns.
    frame.fillSprite(flashPhase(now) ? TFT_ORANGE : TFT_WHITE);
    drawCentered("TIME'S UP", SCREEN_W / 2, 12, 4, TFT_BLACK);
    drawCentered("00:00", SCREEN_W / 2, 46, 8, TFT_BLACK);
    drawCentered("press any button", SCREEN_W / 2, 132, 2, TFT_BLACK);
    pushFrame();
    return;
  }
  frame.fillSprite(TFT_BLACK);
  drawHeader("Timer", TIMER_STATE_NAMES[timerState], TFT_ORANGE);
  uint32_t left = timerRemainingMs(now);
  fmtMinSec(buf, sizeof buf, secondsShown(left));
  drawCentered(buf, SCREEN_W / 2, 24, 8, timerState == TIMER_PAUSED ? TFT_LIGHTGREY : TFT_WHITE);
  drawBar(8, 106, SCREEN_W - 16, 6, (float)left / (timerMinutes * 60000UL), TFT_ORANGE);
  switch (timerState) {
    case TIMER_SET:
      drawCentered("set the minutes, then start", SCREEN_W / 2, 118, 2, TFT_DARKGREY);
      drawHints("start", "+1, hold +5");
      break;
    case TIMER_RUNNING:
      drawCentered("keeps running if you leave this page", SCREEN_W / 2, 118, 2, TFT_DARKGREY);
      drawHints("pause", nullptr);
      break;
    default:  // paused
      drawCentered("paused", SCREEN_W / 2, 118, 2, TFT_LIGHTGREY);
      drawHints("resume", "hold: reset");
      break;
  }
  pushFrame();
}

void timerEnter() {
  timerDirty = true;
  if (timerState == TIMER_RINGING) setBacklightDuty(255);  // alarm: full brightness
  char buf[16];
  fmtMinSec(buf, sizeof buf, secondsShown(timerRemainingMs(millis())));
  Serial.printf("[screen] Timer: %s, %s\n", buf, TIMER_STATE_NAMES[timerState]);
}

void timerLeave() {
  if (timerState == TIMER_RINGING) timerStopRinging();  // leaving counts as "seen it"
}

void timerTick(uint32_t now, const Input &in) {
  if (timerState == TIMER_RINGING) {
    if (in.pressed) {   // any button, the moment it goes down
      inputSwallow();   // ...and that press does nothing else (not even its long hold)
      timerStopRinging();
      return;
    }
    bool phase = flashPhase(now);
    if (timerDirty || phase != timerFlashShown) {  // redraw only when the colour swaps
      drawTimer(now);
      timerFlashShown = phase;
      timerDirty = false;
    }
    return;
  }

  switch (timerState) {
    case TIMER_SET:
      if (in.lowerShort || in.lowerLong) {
        timerMinutes += in.lowerShort ? 1 : 5;
        if (timerMinutes > TIMER_MAX_MIN) timerMinutes -= TIMER_MAX_MIN;
        timerDirty = true;
        Serial.printf("[screen] Timer: set to %d min\n", timerMinutes);
      }
      if (in.upperShort) {
        timerEndMs = now + timerMinutes * 60000UL;
        timerState = TIMER_RUNNING;
        timerDirty = true;
        Serial.printf("[screen] Timer: started, %d min\n", timerMinutes);
      }
      break;
    case TIMER_RUNNING:
      if (in.upperShort) {
        timerLeftMs = msUntil(timerEndMs, now);
        timerState = TIMER_PAUSED;
        timerDirty = true;
        Serial.printf("[screen] Timer: paused, %lus left\n", (unsigned long)secondsShown(timerLeftMs));
      }
      break;
    case TIMER_PAUSED:
      if (in.upperShort) {
        timerEndMs = now + timerLeftMs;
        timerState = TIMER_RUNNING;
        timerDirty = true;
        Serial.println("[screen] Timer: resumed");
      } else if (in.lowerLong) {
        timerState = TIMER_SET;
        timerDirty = true;
        Serial.printf("[screen] Timer: reset to %d min\n", timerMinutes);
      }
      break;
    default:
      break;
  }

  uint32_t sec = secondsShown(timerRemainingMs(now));
  if (timerDirty || sec != timerShownSec) {  // at most once a second while running
    drawTimer(now);
    timerShownSec = sec;
    timerDirty = false;
  }
}

// Background part: has the running timer reached zero?
void timerCheck(uint32_t now) {
  if (timerState != TIMER_RUNNING || msUntil(timerEndMs, now) > 0) return;
  timerState = TIMER_RINGING;
  timerDirty = true;
  Serial.println("[screen] Timer: time's up! (flashing until a button is pressed)");
  alertOpen(&timerPage);  // wakes the screen and shows the Timer page
  setBacklightDuty(255);  // after alertOpen: leaving the old page may have set the brightness back
}

// =================================================================================
// Stopwatch
// =================================================================================

bool swRunning = false;
uint32_t swStartMs = 0;   // millis() at the last start
uint32_t swBeforeMs = 0;  // time counted before the last start (stop, then start again, adds up)

struct Lap {
  uint16_t number;
  uint32_t lapMs;    // this lap on its own
  uint32_t totalMs;  // the stopwatch reading at the lap
};
constexpr int SHOWN_LAPS = 4;
Lap swLaps[SHOWN_LAPS];  // the newest lap first; older ones fall off the end
int swLapCount = 0;      // laps since the last reset
uint32_t swLastLapTotalMs = 0;
bool swDirty = true;
uint32_t swDrawnMs = 0;

uint32_t swElapsed(uint32_t now) { return swBeforeMs + (swRunning ? now - swStartMs : 0); }

// "MM:SS.cc" (to a hundredth of a second) under an hour, "H:MM:SS" after.
void fmtStopwatch(char *out, size_t n, uint32_t ms) {
  unsigned long s = ms / 1000;
  if (s >= 3600) snprintf(out, n, "%lu:%02lu:%02lu", s / 3600, s / 60 % 60, s % 60);
  else snprintf(out, n, "%02lu:%02lu.%02lu", s / 60, s % 60, (unsigned long)(ms % 1000 / 10));
}

void drawStopwatch(uint32_t now) {
  frame.fillSprite(TFT_BLACK);
  uint32_t total = swElapsed(now);
  drawHeader("Stopwatch", swRunning ? "running" : (total ? "stopped" : ""), TFT_GREENYELLOW);
  char buf[16];
  fmtStopwatch(buf, sizeof buf, total);
  drawCentered(buf, SCREEN_W / 2, 24, 7, swRunning ? TFT_WHITE : TFT_YELLOW);

  // The last four laps: number, lap time, and the total at that lap.
  frame.setTextFont(2);
  for (int i = 0; i < SHOWN_LAPS && i < swLapCount; i++) {
    const Lap &lap = swLaps[i];
    int y = 80 + i * 16;
    frame.setTextColor(i == 0 ? TFT_WHITE : TFT_LIGHTGREY);
    frame.setTextDatum(TL_DATUM);
    snprintf(buf, sizeof buf, "Lap %u", lap.number);
    frame.drawString(buf, 24, y);
    frame.setTextDatum(TR_DATUM);
    fmtStopwatch(buf, sizeof buf, lap.lapMs);
    frame.drawString(buf, 190, y);
    frame.setTextColor(TFT_DARKGREY);
    fmtStopwatch(buf, sizeof buf, lap.totalMs);
    frame.drawString(buf, 290, y);
  }
  frame.setTextDatum(TL_DATUM);
  if (swRunning) drawHints("stop", "lap");
  else drawHints("start", total ? "reset" : nullptr);
  pushFrame();
}

void stopwatchEnter() {
  swDirty = true;
  char buf[16];
  fmtStopwatch(buf, sizeof buf, swElapsed(millis()));
  Serial.printf("[screen] Stopwatch: %s, %s, %d laps\n", buf, swRunning ? "running" : "stopped", swLapCount);
}

void stopwatchTick(uint32_t now, const Input &in) {
  char buf[16];
  if (in.upperShort) {
    if (swRunning) {
      swBeforeMs = swElapsed(now);  // bank the time so far
      swRunning = false;
      fmtStopwatch(buf, sizeof buf, swBeforeMs);
      Serial.printf("[screen] Stopwatch: stopped at %s\n", buf);
    } else {
      swStartMs = now;
      swRunning = true;
      Serial.println("[screen] Stopwatch: started");
    }
    swDirty = true;
  }
  if (in.lowerShort) {
    if (swRunning) {  // lap
      uint32_t total = swElapsed(now);
      for (int i = SHOWN_LAPS - 1; i > 0; i--) swLaps[i] = swLaps[i - 1];  // shift the older laps down
      swLaps[0] = {(uint16_t)(swLapCount + 1), total - swLastLapTotalMs, total};
      swLapCount++;
      swLastLapTotalMs = total;
      char t[16];
      fmtStopwatch(buf, sizeof buf, swLaps[0].lapMs);
      fmtStopwatch(t, sizeof t, total);
      Serial.printf("[screen] Stopwatch: lap %d %s (total %s)\n", swLapCount, buf, t);
    } else if (swElapsed(now)) {  // reset
      swBeforeMs = 0;
      swLapCount = 0;
      swLastLapTotalMs = 0;
      Serial.println("[screen] Stopwatch: reset");
    }
    swDirty = true;
  }
  // Running: redraw about 25 times a second so the hundredths move.
  // Stopped: only when something changed.
  if (swDirty || (swRunning && now - swDrawnMs >= 40)) {
    drawStopwatch(now);
    swDirty = false;
    swDrawnMs = now;
  }
}

// =================================================================================
// Focus timer (25 minutes of focus, then a break)
// =================================================================================

enum FocusPhase : uint8_t { FOCUS, SHORT_BREAK, LONG_BREAK };
const char *const PHASE_NAMES[] = {"Focus", "Break", "Long break"};
const uint16_t PHASE_COLORS[] = {0xFB08 /* tomato red */, TFT_GREEN, TFT_CYAN};
const uint32_t PHASE_MS[] = {25 * 60000UL, 5 * 60000UL, 15 * 60000UL};
constexpr uint32_t FOCUS_FLASH_MS = 3000;  // the flash at the end of a phase

FocusPhase focusPhase = FOCUS;
bool focusRunning = false;
uint32_t focusEndMs = 0;                 // while running: when this phase ends
uint32_t focusLeftMs = PHASE_MS[FOCUS];  // while not running: how much is left
uint16_t focusDone = 0;                  // focus sessions that ran to the end
uint16_t focusBreaks = 0;                // breaks so far; every 4th one is long
uint32_t focusFlashUntilMs = 0;          // 0 = not flashing
bool focusDirty = true;
uint32_t focusShownSec = 0;
bool focusFlashShown = false;

uint32_t focusRemainingMs(uint32_t now) { return focusRunning ? msUntil(focusEndMs, now) : focusLeftMs; }

// The phase that comes after this one (for the "next:" line).
FocusPhase focusNext() {
  if (focusPhase != FOCUS) return FOCUS;
  return (focusBreaks + 1) % 4 == 0 ? LONG_BREAK : SHORT_BREAK;
}

// Moves to the next phase. finished: it ran to the end (rather than being skipped).
void focusNextPhase(uint32_t now, bool finished) {
  FocusPhase old = focusPhase;
  focusPhase = focusNext();  // (decided before the break below is counted)
  if (old == FOCUS) {
    if (finished) focusDone++;
    focusBreaks++;  // a break starts now
  }
  focusLeftMs = PHASE_MS[focusPhase];
  focusEndMs = now + focusLeftMs;  // used if running; if paused, focusLeftMs is used instead
  focusDirty = true;
  Serial.printf("[screen] Focus timer: %s %s (%u focus sessions done); now %s, %lu min%s\n", PHASE_NAMES[old],
                finished ? "finished" : "skipped", focusDone, PHASE_NAMES[focusPhase],
                (unsigned long)(PHASE_MS[focusPhase] / 60000), focusRunning ? "" : " (paused)");
}

void focusEndFlash() {
  focusFlashUntilMs = 0;
  setBacklightLevel(shownBrightness());
  focusDirty = true;
}

void drawFocus(uint32_t now) {
  char buf[32];
  uint16_t color = PHASE_COLORS[focusPhase];
  uint32_t left = focusRemainingMs(now);

  if (focusFlashUntilMs) {
    // A short flash in the colour of the new phase.
    frame.fillSprite(flashPhase(now) ? color : TFT_WHITE);
    drawCentered(focusPhase == FOCUS ? "Back to focus" : "Take a break", SCREEN_W / 2, 12, 4, TFT_BLACK);
    fmtMinSec(buf, sizeof buf, secondsShown(left));
    drawCentered(buf, SCREEN_W / 2, 46, 8, TFT_BLACK);
    pushFrame();
    return;
  }

  frame.fillSprite(TFT_BLACK);
  snprintf(buf, sizeof buf, "%u done", focusDone);
  drawHeader("Focus timer", buf, color);
  frame.setTextFont(4);
  frame.setTextColor(color);
  frame.setTextDatum(TL_DATUM);
  frame.drawString(PHASE_NAMES[focusPhase], 8, 21);
  const char *state = focusRunning ? "running" : (left == PHASE_MS[focusPhase] ? "ready" : "paused");
  frame.setTextFont(2);
  frame.setTextColor(TFT_LIGHTGREY);
  frame.setTextDatum(TR_DATUM);
  frame.drawString(state, SCREEN_W - 8, 26);
  frame.setTextDatum(TL_DATUM);

  fmtMinSec(buf, sizeof buf, secondsShown(left));
  drawCentered(buf, SCREEN_W / 2, 48, 8, focusRunning ? TFT_WHITE : TFT_LIGHTGREY);
  drawBar(8, 126, SCREEN_W - 16, 6, (float)left / PHASE_MS[focusPhase], color);

  FocusPhase next = focusNext();
  snprintf(buf, sizeof buf, "next: %s, %lu min", PHASE_NAMES[next], (unsigned long)(PHASE_MS[next] / 60000));
  frame.setTextFont(2);
  frame.setTextColor(TFT_DARKGREY);
  frame.drawString(buf, 8, 136);
  drawHints(focusRunning ? "pause" : "start", focusRunning ? "skip" : "skip, hold: reset");
  pushFrame();
}

void focusEnter() {
  focusDirty = true;
  if (focusFlashUntilMs) setBacklightDuty(255);
  char buf[16];
  fmtMinSec(buf, sizeof buf, secondsShown(focusRemainingMs(millis())));
  Serial.printf("[screen] Focus timer: %s %s, %s; %u focus sessions done\n", PHASE_NAMES[focusPhase], buf,
                focusRunning ? "running" : "not running", focusDone);
}

void focusLeave() {
  if (focusFlashUntilMs) focusEndFlash();
}

void focusTick(uint32_t now, const Input &in) {
  if (focusFlashUntilMs) {
    bool pressed = in.pressed;
    if (pressed || msUntil(focusFlashUntilMs, now) == 0) {
      if (pressed) inputSwallow();  // the press only stops the flash
      focusEndFlash();
      return;
    }
    bool phase = flashPhase(now);
    if (focusDirty || phase != focusFlashShown) {
      drawFocus(now);
      focusFlashShown = phase;
      focusDirty = false;
    }
    return;
  }

  if (in.upperShort) {
    if (focusRunning) {
      focusLeftMs = msUntil(focusEndMs, now);
      focusRunning = false;
      Serial.printf("[screen] Focus timer: paused (%s)\n", PHASE_NAMES[focusPhase]);
    } else {
      focusEndMs = now + focusLeftMs;
      focusRunning = true;
      Serial.printf("[screen] Focus timer: started (%s)\n", PHASE_NAMES[focusPhase]);
    }
    focusDirty = true;
  }
  if (in.lowerShort) focusNextPhase(now, false);
  if (in.lowerLong && !focusRunning) {  // reset: back to the first focus session, count from 0
    focusPhase = FOCUS;
    focusLeftMs = PHASE_MS[FOCUS];
    focusDone = 0;
    focusBreaks = 0;
    focusDirty = true;
    Serial.println("[screen] Focus timer: reset");
  }

  uint32_t sec = secondsShown(focusRemainingMs(now));
  if (focusDirty || sec != focusShownSec) {
    drawFocus(now);
    focusShownSec = sec;
    focusDirty = false;
  }
}

// Background part: has the running phase ended?
void focusCheck(uint32_t now) {
  if (!focusRunning || msUntil(focusEndMs, now) > 0) return;
  focusNextPhase(now, true);  // the next phase starts straight away
  if (timerState == TIMER_RINGING) return;  // don't pull the screen away from the timer's alarm
  focusFlashUntilMs = now + FOCUS_FLASH_MS;
  if (!focusFlashUntilMs) focusFlashUntilMs = 1;  // 0 means "not flashing"
  alertOpen(&focusPage);  // wakes the screen and shows the Focus page
  setBacklightDuty(255);  // after alertOpen: leaving the old page may have set the brightness back
}

// Everything the timer, stopwatch and focus timer need to carry on after a restart.
struct TimersSaved {
  uint8_t version = 1;
  uint8_t timerState = 0, focusPhase = 0;
  bool swRunning = false, focusRunning = false;
  int16_t timerMinutes = 5, swLapCount = 0;
  uint16_t focusDone = 0, focusBreaks = 0;
  uint32_t timerLeftMs = 0, swElapsedMs = 0, swLastLapTotalMs = 0, focusLeftMs = 0;
  Lap swLaps[SHOWN_LAPS];
};

}  // namespace

size_t timersSave(uint8_t *buf, size_t n) {
  if (n < sizeof(TimersSaved)) return 0;
  uint32_t now = millis();
  TimersSaved s;
  s.timerState = timerState == TIMER_RINGING ? TIMER_SET : timerState;  // an alarm going off isn't carried over
  s.timerMinutes = timerMinutes;
  s.timerLeftMs = timerState == TIMER_RUNNING ? msUntil(timerEndMs, now) : timerLeftMs;
  s.swRunning = swRunning;
  s.swElapsedMs = swElapsed(now);
  s.swLapCount = swLapCount;
  s.swLastLapTotalMs = swLastLapTotalMs;
  memcpy(s.swLaps, swLaps, sizeof swLaps);
  s.focusPhase = focusPhase;
  s.focusRunning = focusRunning;
  s.focusLeftMs = focusRemainingMs(now);
  s.focusDone = focusDone;
  s.focusBreaks = focusBreaks;
  memcpy(buf, &s, sizeof s);
  return sizeof s;
}

void timersRestore(const uint8_t *buf, size_t n, uint32_t lostMs) {
  TimersSaved s;
  if (n != sizeof s) return;
  memcpy(&s, buf, sizeof s);
  if (s.version != 1) return;
  uint32_t now = millis();
  auto lessLost = [&](uint32_t left) { return left > lostMs ? left - lostMs : 1; };  // 1 ms: it runs out at once
  timerMinutes = s.timerMinutes;
  timerState = (TimerState)s.timerState;
  if (timerState == TIMER_RUNNING) timerEndMs = now + lessLost(s.timerLeftMs);
  else timerLeftMs = s.timerLeftMs;
  swRunning = s.swRunning;
  swBeforeMs = s.swElapsedMs + (s.swRunning ? lostMs : 0);
  swStartMs = now;
  swLapCount = s.swLapCount;
  swLastLapTotalMs = s.swLastLapTotalMs;
  memcpy(swLaps, s.swLaps, sizeof swLaps);
  focusPhase = (FocusPhase)s.focusPhase;
  focusRunning = s.focusRunning;
  focusDone = s.focusDone;
  focusBreaks = s.focusBreaks;
  if (focusRunning) focusEndMs = now + lessLost(s.focusLeftMs);
  else focusLeftMs = s.focusLeftMs;
  timerDirty = swDirty = focusDirty = true;
  Serial.printf("[clock] timers carried over the restart: timer %s, stopwatch %s, focus %s\n",
                timerState == TIMER_RUNNING ? "running" : "stopped", swRunning ? "running" : "stopped",
                focusRunning ? "running" : "stopped");
}

// Run every loop from runServices(). Both checks return at once unless a timer just ran out.
void timersService(uint32_t now) {
  timerCheck(now);
  focusCheck(now);
}

const Page clockPage = {"Clock", clockEnter, clockLeave, clockTick, PAGE_STAY_AWAKE};
const Page timerPage = {"Timer", timerEnter, timerLeave, timerTick, PAGE_STAY_AWAKE};
const Page stopwatchPage = {"Stopwatch", stopwatchEnter, [] {}, stopwatchTick, PAGE_STAY_AWAKE};
const Page focusPage = {"Focus timer", focusEnter, focusLeave, focusTick, PAGE_STAY_AWAKE};

// The companion sends the PC's time ("@time") when it connects and every 10
// minutes, so the clock is right without WiFi and without setting it by hand.
// The PC's time zone (daylight saving included) is used from then on.
void clockSetFromPc(long long unixMs, long tzSeconds) { clockSetFrom(unixMs, tzSeconds, "from the PC"); }

// The same for any source that knows the time and its time zone (the PC, the iPhone).
void clockSetFrom(long long unixMs, long tzSeconds, const char *source) {
  setPcTimeZone(tzSeconds);
  bool wasSet = timeIsSet();
  time_t before = time(nullptr);
  struct timeval tv;
  tv.tv_sec = (time_t)(unixMs / 1000);
  tv.tv_usec = (suseconds_t)((unixMs % 1000) * 1000);
  settimeofday(&tv, nullptr);
  timeSource = source;
  dateUnknown = false;
  clockDirty = true;
  if (!wasSet || labs((long)(before - tv.tv_sec)) > 2) {
    struct tm t;
    localTime(&t);
    Serial.printf("[clock] time %s: %02d:%02d:%02d (UTC%+ld min)%s\n", source, t.tm_hour, t.tm_min, t.tm_sec,
                  tzSeconds / 60, wasSet ? ", corrected" : "");
  }
}
