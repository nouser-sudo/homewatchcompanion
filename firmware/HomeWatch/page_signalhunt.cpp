// Signal hunt: the board secretly picks one nearby radio (a WiFi access point
// or a Bluetooth device it has been hearing steadily) and you go looking for
// it, carrying the board. A big meter shows how hot the signal is and whether
// you're getting warmer or colder. Keep it above about -45 dBm for 2 seconds
// and you've found it: the board shows what it was and how long you took.
//   lower button: start / pick a new target
//   upper button: show or hide the hint (WiFi or Bluetooth, which channel)
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// Only the shared PASSIVE scanners are used: the board just listens, it never
// sends anything. While hunting only the target's scanner runs (WiFi and
// Bluetooth share one radio), and a WiFi target gets the scanner focused on
// its channel for several readings a second, like Finder does.
// Best (fastest) time in flash (Preferences "games", key "hunt_best", seconds).

#include <Preferences.h>
#include <new>
#include "games.h"
#include "display.h"
#include "scan_wifi.h"
#include "scan_ble.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_BG = rgb(10, 16, 26), C_PANEL = rgb(22, 30, 50), C_TEXT = rgb(220, 225, 235), C_DIM = rgb(110, 120, 145);
constexpr uint16_t C_GOLD = rgb(255, 210, 60), C_HOT = rgb(255, 80, 50), C_COLD = rgb(80, 150, 255);

constexpr float FOUND_DBM = -45;          // this strong ...
constexpr uint32_t FOUND_HOLD_MS = 2000;  // ... for this long: found
constexpr uint32_t LOST_MS = 20000;       // not heard this long: look on every channel again
constexpr float METER_LO = -95, METER_HI = -40;

enum State : uint8_t { TITLE, PLAYING, GAME_OVER, PAUSED };
State state = TITLE;
uint32_t stateMs = 0, lastDrawMs = 0, lastPickTryMs = 0;
int bestS = 0;  // fastest find in seconds, 0 = none yet

// The target.
bool haveTarget = false, targetWifi = true, refinding = false, showHint = false;
uint8_t targetAddr[6];
uint8_t targetChannel = 0;
char targetName[34];  // shown only once found
const char *targetMaker = nullptr;
uint32_t pausedAtMs = 0, huntStartMs = 0, lastStamp = 0, lastHeardMs = 0, hotSinceMs = 0, foundS = 0;
float level = NAN, slow = NAN;  // smoothed signal, and a slower average for warmer / colder
bool holdingWifi = false, holdingBle = false;

// Scanner snapshots, only while picking a target (allocated in enter, freed in leave).
ApInfo *aps = nullptr;
BleInfo *devs = nullptr;

void loadBest() {
  Preferences p;
  p.begin("games", true);
  bestS = p.getUInt("hunt_best", 0);
  p.end();
}
void saveBest() {
  Preferences p;
  p.begin("games", false);
  p.putUInt("hunt_best", bestS);
  p.end();
}

void holdScanners(bool wifi, bool ble) {
  if (wifi && !holdingWifi) wifiScanAcquire();
  if (!wifi && holdingWifi) wifiScanRelease();
  if (ble && !holdingBle) bleScanAcquire();
  if (!ble && holdingBle) bleScanRelease();
  holdingWifi = wifi;
  holdingBle = ble;
}

// Back to listening for everything, to choose a new target.
void startPicking(uint32_t now) {
  haveTarget = false;
  refinding = false;
  wifiScanFocus(0);
  holdScanners(true, true);
  state = PLAYING;
  stateMs = now;
  lastPickTryMs = 0;
  Serial.println("[screen] Signal hunt: listening for a target");
}

// Chooses the target among what the scanners heard: something heard steadily,
// with a middling signal (not already right next to you, not about to vanish).
// strict = false relaxes "steadily" when nothing qualifies.
bool pickTarget(uint32_t now, bool strict) {
  if (!aps || !devs) return false;
  int na = wifiScanSnapshot(aps, WIFI_MAX_APS, 15000, false);
  int nb = bleScanSnapshot(devs, BLE_MAX_DEVICES, 15000, false);
  int candidates = 0;
  // Two passes: count, then take the k-th, so no list of candidates is needed.
  auto okAp = [&](const ApInfo &a) {
    if (a.rssi > -58 || a.rssi < (strict ? -82 : -90)) return false;
    return !strict || a.lastSeenMs - a.firstSeenMs >= 15000;
  };
  auto okDev = [&](const BleInfo &d) {
    int r = (int)lroundf(d.rssiAvg);
    if (r > -58 || r < (strict ? -82 : -90)) return false;
    if (!strict) return d.adverts >= 3;
    // Changing private addresses can vanish mid-hunt: prefer fixed or named ones.
    return d.adverts >= 10 && (d.addrType == 0 || d.name[0]) && (int32_t)(d.lastSeenMs - d.firstSeenMs) >= 15000;
  };
  for (int i = 0; i < na; i++) candidates += okAp(aps[i]);
  for (int i = 0; i < nb; i++) candidates += okDev(devs[i]);
  if (!candidates) return false;
  int k = random(candidates);
  float startRssi = 0;
  for (int i = 0; i < na && k >= 0; i++)
    if (okAp(aps[i]) && k-- == 0) {
      const ApInfo &a = aps[i];
      targetWifi = true;
      memcpy(targetAddr, a.bssid, 6);
      targetChannel = a.channel;
      targetMaker = nullptr;
      if (a.ssid[0]) printableCopy(targetName, sizeof targetName, a.ssid);
      else snprintf(targetName, sizeof targetName, "a hidden network");
      startRssi = a.rssi;
      lastStamp = a.lastSeenMs;
    }
  for (int i = 0; i < nb && k >= 0; i++)
    if (okDev(devs[i]) && k-- == 0) {
      const BleInfo &d = devs[i];
      targetWifi = false;
      memcpy(targetAddr, d.addr, 6);
      targetChannel = 0;
      targetMaker = d.tracker != TRACKER_NONE ? trackerName(d.tracker) : bleMakerName(d.company);
      if (d.name[0]) printableCopy(targetName, sizeof targetName, d.name);
      else fmtAddr(targetName, sizeof targetName, d.addr);
      startRssi = d.rssiAvg;
      lastStamp = d.adverts;
    }
  haveTarget = true;
  level = slow = startRssi;
  lastHeardMs = now;
  hotSinceMs = 0;
  huntStartMs = now;
  // Only the target's scanner from now on: more radio time for it.
  if (targetWifi) {
    holdScanners(true, false);
    wifiScanFocus(targetChannel);
  } else {
    holdScanners(false, true);
  }
  Serial.printf("[screen] Signal hunt: target picked (%s, %d dBm, %d candidates%s)\n", targetWifi ? "WiFi" : "Bluetooth",
                (int)startRssi, candidates, strict ? "" : ", relaxed");
  return true;
}

// Takes any new reading of the target (the same way Finder does).
void readTarget() {
  uint32_t stamp, seenMs;
  int rssi;
  if (targetWifi) {
    ApInfo a;
    if (!wifiScanFind(targetAddr, a)) return;
    stamp = seenMs = a.lastSeenMs;
    rssi = a.rssi;
    if (stamp != lastStamp && (refinding || a.channel != targetChannel)) {
      targetChannel = a.channel;
      wifiScanFocus(a.channel);
      if (refinding) Serial.printf("[screen] Signal hunt: heard the target again on channel %d\n", a.channel);
      refinding = false;
    }
  } else {
    BleInfo d;
    if (!bleScanFind(targetAddr, d)) return;
    stamp = d.adverts;
    seenMs = d.lastSeenMs;
    rssi = d.rssi;
  }
  if (stamp == lastStamp) return;
  lastStamp = stamp;
  lastHeardMs = seenMs;
  level = isnan(level) ? rssi : level + (rssi - level) * 0.3f;
}

uint32_t silentMs(uint32_t now) {  // the BLE task can stamp a moment after `now`
  int32_t d = (int32_t)(now - lastHeardMs);
  return d > 0 ? (uint32_t)d : 0;
}

void found(uint32_t now) {
  foundS = (now - huntStartMs + 500) / 1000;
  state = GAME_OVER;
  stateMs = now;
  bool record = !bestS || (int)foundS < bestS;
  if (record) bestS = foundS, saveBest();
  int seeds = foundS < 60 ? 5 : foundS < 120 ? 4 : foundS < 240 ? 3 : foundS < 480 ? 2 : 1;
  gardenAddSeeds(seeds);
  holdScanners(false, false);
  wifiScanFocus(0);
  Serial.printf("[screen] Signal hunt: found it in %lus%s, %d seeds\n", (unsigned long)foundS, record ? " (new best!)" : "", seeds);
}

void text(const char *t, int y, int font, uint16_t c) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(TC_DATUM);
  frame.drawString(t, SCREEN_W / 2, y);
  frame.setTextDatum(TL_DATUM);
}

uint16_t heatColour(float f) {  // 0 cold blue .. 1 hot red
  f = constrain(f, 0.0f, 1.0f);
  return rgb((uint8_t)(80 + 175 * f), (uint8_t)(150 - 70 * f + 60 * sinf(f * 3.14f)), (uint8_t)(255 - 205 * f));
}

void drawMeter(uint32_t now) {
  float f = isnan(level) ? 0 : (level - METER_LO) / (METER_HI - METER_LO);
  f = constrain(f, 0.0f, 1.0f);
  const int x = 20, y = 92, w = SCREEN_W - 40, h = 22;
  for (int i = 0; i < w; i++) frame.drawFastVLine(x + i, y, h, (i & 1) ? heatColour((float)i / w) : C_PANEL);
  frame.drawRect(x - 1, y - 1, w + 2, h + 2, C_DIM);
  int fx = x + (int)((FOUND_DBM - METER_LO) / (METER_HI - METER_LO) * w);
  frame.drawFastVLine(fx, y - 4, h + 8, C_GOLD);  // the "found" line
  int mx = x + (int)(f * w);
  frame.fillRect(x, y, mx - x, h, heatColour(f));
  frame.fillTriangle(mx, y - 2, mx - 6, y - 10, mx + 6, y - 10, C_TEXT);
  frame.fillTriangle(mx, y + h + 1, mx - 6, y + h + 9, mx + 6, y + h + 9, C_TEXT);
  // Pulsing rings, faster when hotter.
  float speed = 0.002f + f * 0.012f;
  int r = 4 + (int)(fmodf(now * speed, 1.0f) * 16);
  frame.drawCircle(SCREEN_W - 26, 46, r, heatColour(f));
  frame.drawCircle(SCREEN_W - 26, 46, max(2, r - 8), heatColour(f));
  frame.fillCircle(SCREEN_W - 26, 46, 3, heatColour(f));
}

void draw(uint32_t now) {
  frame.fillSprite(C_BG);
  frame.fillRect(0, 0, SCREEN_W, 20, C_PANEL);
  char s[64], d[16];
  frame.setTextFont(2);
  frame.setTextColor(C_TEXT);
  if (state == PLAYING && haveTarget) {
    fmtDuration(d, sizeof d, (now - huntStartMs) / 1000);
    snprintf(s, sizeof s, "Signal hunt   %s", d);
  } else {
    snprintf(s, sizeof s, "Signal hunt");
  }
  frame.drawString(s, 4, 2);
  frame.setTextDatum(TR_DATUM);
  if (bestS) fmtDuration(d, sizeof d, bestS), snprintf(s, sizeof s, "best %s", d);
  else snprintf(s, sizeof s, "no best yet");
  frame.drawString(s, SCREEN_W - 4, 2);
  frame.setTextDatum(TL_DATUM);
  bool blink = (now / 500) % 2;

  if (state == PLAYING || state == PAUSED) {
    if (!haveTarget) {
      text("Listening...", 50, 4, C_TEXT);
      text("choosing something nearby to hide", 86, 2, C_DIM);
      text("(needs a WiFi network or Bluetooth device", 106, 2, C_DIM);
      text("heard steadily, not too close)", 122, 2, C_DIM);
    } else {
      float trend = level - slow;
      bool quiet = silentMs(now) > 6000;
      const char *word;
      uint16_t wc;
      if (quiet) word = "Can't hear it", wc = C_DIM;
      else if (level >= FOUND_DBM) word = "Burning hot!", wc = C_GOLD;
      else if (trend > 1.5f) word = trend > 4 ? "Much warmer!" : "Warmer", wc = C_HOT;
      else if (trend < -1.5f) word = trend < -4 ? "Much colder!" : "Colder", wc = C_COLD;
      else word = "Steady...", wc = C_TEXT;
      text(word, 36, 4, wc);
      drawMeter(now);
      frame.setTextFont(2);
      frame.setTextColor(C_DIM);
      frame.drawString("cold", 20, 124);
      frame.setTextDatum(TR_DATUM);
      frame.drawString("hot", SCREEN_W - 20, 124);
      frame.setTextDatum(TL_DATUM);
      if (!isnan(level)) {
        snprintf(s, sizeof s, "%d dBm", (int)lroundf(level));
        text(s, 64, 2, C_DIM);
      }
      if (showHint) {
        if (targetWifi) snprintf(s, sizeof s, "Hint: a WiFi network, channel %d", targetChannel);
        else if (targetMaker) snprintf(s, sizeof s, "Hint: a Bluetooth device (%s)", targetMaker);
        else snprintf(s, sizeof s, "Hint: a Bluetooth device");
        frame.setTextColor(C_GOLD);
        drawClipped(s, 6, 148, 220);
      } else if (refinding) {
        frame.setTextColor(TFT_ORANGE);
        frame.drawString("Lost it: listening everywhere", 6, 148);
      }
    }
    if (state == PLAYING) drawHints("hint", "new target");
  }

  if (state != PLAYING) {
    frame.fillRoundRect(30, 30, SCREEN_W - 60, 110, 8, C_PANEL);
    if (state == TITLE) {
      text("Signal hunt", 36, 4, C_GOLD);
      text("The board hides a nearby radio. Walk around", 66, 2, C_TEXT);
      text("with it: warmer / colder shows the way.", 82, 2, C_TEXT);
      text("lower: new target    upper: hint", 102, 2, C_DIM);
      if (blink) text("press a button to start", 120, 2, C_GOLD);
    } else if (state == GAME_OVER) {
      text(bestS == (int)foundS ? "Found it! New best!" : "Found it!", 36, 4, C_GOLD);
      frame.setTextFont(2);
      frame.setTextColor(C_TEXT);
      frame.setTextDatum(TC_DATUM);
      snprintf(s, sizeof s, "It was %s%s:", targetWifi ? "WiFi " : "Bluetooth ", targetMaker ? targetMaker : "");
      frame.drawString(s, SCREEN_W / 2, 66);
      frame.setTextDatum(TL_DATUM);
      frame.setTextColor(C_GOLD);
      int tw = min((int)frame.textWidth(targetName), SCREEN_W - 80);
      drawClipped(targetName, (SCREEN_W - tw) / 2, 84, SCREEN_W - 80);
      fmtDuration(d, sizeof d, foundS);
      snprintf(s, sizeof s, "found in %s", d);
      text(s, 102, 2, C_TEXT);
      if (blink && now - stateMs > 1000) text("press a button for another", 120, 2, C_GOLD);
    } else {
      text("Paused", 36, 4, C_TEXT);
      text("lower button: new target", 78, 2, C_DIM);
      if (blink) text("upper button: carry on", 100, 2, C_GOLD);
    }
  }
  pushFrame();
}

void enter() {
  loadBest();
  if (!aps) aps = new (std::nothrow) ApInfo[WIFI_MAX_APS];
  if (!devs) devs = new (std::nothrow) BleInfo[BLE_MAX_DEVICES];
  holdingWifi = holdingBle = false;
  if (state == PLAYING || state == PAUSED) {
    state = PAUSED;
    // Listen again for what we were doing: just the target, or everything.
    if (!haveTarget) holdScanners(true, true);
    else if (targetWifi) holdScanners(true, false), wifiScanFocus(targetChannel);
    else holdScanners(false, true);
  }
  lastDrawMs = 0;
  if (!aps || !devs) Serial.println("[screen] Signal hunt: not enough memory");
  Serial.printf("[screen] Signal hunt (best %ds)\n", bestS);
}

void leave() {
  if (state == PLAYING) state = PAUSED, pausedAtMs = millis();  // the clock stops while away
  wifiScanFocus(0);  // give the next page a scanner that sweeps every channel
  holdScanners(false, false);
  delete[] aps;
  delete[] devs;
  aps = nullptr;
  devs = nullptr;
}

void tick(uint32_t now, const Input &in) {
  if (!aps || !devs) {
    if (now - lastDrawMs >= 500) {
      lastDrawMs = now;
      frame.fillSprite(C_BG);
      text("Signal hunt", 40, 4, C_GOLD);
      text("Not enough memory for the scanners.", 80, 2, TFT_RED);
      pushFrame();
    }
    return;
  }
  bool pressed = in.upperShort || in.lowerShort;
  switch (state) {
    case TITLE:
      if (pressed) startPicking(now);
      break;
    case PLAYING:
      if (in.lowerShort) {
        if (haveTarget) Serial.println("[screen] Signal hunt: gave up, new target");
        startPicking(now);
        break;
      }
      if (in.upperShort) showHint = !showHint;
      if (!haveTarget) {
        if (now - lastPickTryMs >= 1000) {
          lastPickTryMs = now;
          // Give the scanners 5 s to fill in, then relax the rules after 20 s.
          if (now - stateMs >= 5000) pickTarget(now, now - stateMs < 20000);
        }
        break;
      }
      readTarget();
      if (!isnan(level)) slow = isnan(slow) ? level : slow + (level - slow) * 0.03f;
      if (!refinding && silentMs(now) > LOST_MS) {
        refinding = true;
        if (targetWifi) wifiScanFocus(0);  // it may have moved channel
        Serial.printf("[screen] Signal hunt: not heard for %lus\n", (unsigned long)(LOST_MS / 1000));
      }
      if (level >= FOUND_DBM && silentMs(now) < 3000) {
        if (!hotSinceMs) hotSinceMs = now;
        if (now - hotSinceMs >= FOUND_HOLD_MS) found(now);
      } else {
        hotSinceMs = 0;
      }
      break;
    case GAME_OVER:
      if (pressed && now - stateMs >= 1000) startPicking(now);
      break;
    case PAUSED:
      if (in.upperShort) {
        huntStartMs += now - pausedAtMs;  // time away does not count
        lastHeardMs = now;
        state = PLAYING, stateMs = now;
        Serial.println("[screen] Signal hunt: carry on");
      }
      else if (in.lowerShort) startPicking(now);
      break;
  }
  if (now - lastDrawMs < (state == PLAYING ? 66u : 150u)) return;
  lastDrawMs = now;
  draw(now);
}

}  // namespace

// Walking around with it is the point: the screen stays on.
const Page signalHuntPage = {"Signal hunt", enter, leave, tick, PAGE_GAME | PAGE_STAY_AWAKE};
