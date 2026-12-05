// Bluetooth spam, watched in the background and shown in Attack watch
// (page_deauth.cpp): gadgets like the Flipper Zero can flood every phone and
// PC nearby with fake "pair with me" pop-ups (AirPods, "set up your new
// iPhone", Android Fast Pair, Samsung, Windows Swift Pair), each from a new
// made-up address; some phones slow down or crash. A real pair of earbuds is
// one device; an attack is dozens of new ones within seconds. This counts the
// devices not heard before that ask for a pop-up (scan_ble.h), per kind,
// every second.
//
// btSpamService (every loop) watches whenever the Bluetooth scanner runs
// (Attack watch, the Bluetooth / Radar / Finder / Trackers pages, Device
// history's background listens): an attack goes to the Security log and
// opens Attack watch. Nothing is sent: the scanner only listens.

#include "security_pages.h"
#include "display.h"
#include "scan_ble.h"
#include "seclog.h"

namespace {

constexpr int WINDOW_S = 10, HIST_S = 60;
constexpr uint32_t ATTACK_IN_WINDOW = 15;  // new pop-up devices of one kind within 10 s
constexpr uint32_t QUIET_END_MS = 30000;   // an attack is over after 30 s without one
const char *const KIND_NAMES[POPUP_KINDS] = {"", "Apple (AirPods, setup)", "Android Fast Pair", "Samsung", "Windows Swift Pair"};
const char *const KIND_SHORT[POPUP_KINDS] = {"", "Apple", "Android", "Samsung", "Windows"};

uint32_t last[POPUP_KINDS] = {};           // counts at the previous second
uint16_t perSec[POPUP_KINDS][HIST_S] = {};  // new devices per second, [0] = the last second
uint32_t lastSecMs = 0, attackUntil = 0, sinceOpen[POPUP_KINDS] = {};
bool primed = false, attack = false;
int attackKind = 0;

uint32_t inWindow(int k) {
  uint32_t n = 0;
  for (int s = 0; s < WINDOW_S; s++) n += perSec[k][s];
  return n;
}

}  // namespace

void btSpamService(uint32_t now) {
  if (now - lastSecMs < 1000) return;
  lastSecMs = now;
  for (int k = 1; k < POPUP_KINDS; k++) {
    uint32_t c = blePopupNew((BlePopup)k);
    uint32_t d = primed ? c - last[k] : 0;
    last[k] = c;
    memmove(&perSec[k][1], &perSec[k][0], sizeof(uint16_t) * (HIST_S - 1));
    perSec[k][0] = (uint16_t)min<uint32_t>(d, 60000);
    sinceOpen[k] += d;
  }
  primed = true;
  if (!bleScanRunning()) return;
  for (int k = 1; k < POPUP_KINDS; k++) {
    uint32_t n = inWindow(k);
    if (n < ATTACK_IN_WINDOW) continue;
    attackUntil = now + QUIET_END_MS;
    if (!attack) {
      attack = true;
      attackKind = k;
      Serial.printf("[btspam] ATTACK: %lu new %s pop-up devices in %d s\n", (unsigned long)n, KIND_SHORT[k], WINDOW_S);
      secLogAdd(3, "bt", 0,
                "Bluetooth spam attack: %lu fake %s pop-up devices in %d s. A gadget nearby (Flipper Zero or similar) "
                "is flooding phones; turn Bluetooth off for a while if your phone acts up.",
                (unsigned long)n, KIND_SHORT[k], WINDOW_S);
      if (!(currentPage()->flags & PAGE_GAME) && currentPage() != &attackPage) alertOpen(&attackPage);
    }
  }
  if (attack && (int32_t)(now - attackUntil) > 0) {
    attack = false;
    Serial.println("[btspam] the attack stopped");
  }
}


bool btSpamAttack() { return attack; }
void btSpamResetCounts() {
  for (auto &s : sinceOpen) s = 0;
}

// Attack watch's Bluetooth half: a status bar, new pop-up devices per kind in
// the last 10 s, and the last minute as a graph. y to y + 54.
void btSpamDrawSection(int y, uint32_t now) {
  uint32_t total = 0;
  for (int k = 1; k < POPUP_KINDS; k++) total += inWindow(k);
  uint16_t bg = attack ? ((now / 400) % 2 ? TFT_RED : 0x7800) : total ? TFT_GREENYELLOW : TFT_GREEN;
  frame.fillRoundRect(4, y, SCREEN_W - 8, 20, 5, bg);
  frame.setTextFont(2);
  frame.setTextColor(attack ? TFT_WHITE : TFT_BLACK);
  frame.setTextDatum(ML_DATUM);
  char t[64];
  if (attack) snprintf(t, sizeof t, "Bluetooth: SPAM ATTACK (%s)", KIND_SHORT[attackKind]);
  else snprintf(t, sizeof t, "Bluetooth pop-ups: %s", total ? "a few (normal)" : "quiet");
  frame.drawString(t, 10, y + 10);
  frame.setTextDatum(MR_DATUM);
  snprintf(t, sizeof t, "%lu new in 10 s", (unsigned long)total);
  frame.drawString(t, SCREEN_W - 10, y + 10);
  frame.setTextDatum(TL_DATUM);
  // Per kind, this 10 s window (since the page opened in brackets).
  int x = 6;
  for (int k = 1; k < POPUP_KINDS; k++) {
    uint32_t n = inWindow(k);
    snprintf(t, sizeof t, "%s %lu", KIND_SHORT[k], (unsigned long)n);
    frame.setTextColor(n >= ATTACK_IN_WINDOW ? TFT_RED : n ? TFT_ORANGE : TFT_LIGHTGREY);
    frame.drawString(t, x, y + 23);
    x += frame.textWidth(t) + 14;
  }
  static float g[HIST_S];
  float hi = 5;
  for (int s = 0; s < HIST_S; s++) {
    float v = 0;
    for (int k = 1; k < POPUP_KINDS; k++) v += perSec[k][HIST_S - 1 - s];
    g[s] = v;
    hi = max(hi, v);
  }
  drawGraph(6, y + 41, SCREEN_W - 12, 13, g, HIST_S, 0, hi, attack ? TFT_RED : TFT_SKYBLUE);
}

void btSpamLog() {
  Serial.printf("[btspam] new pop-up devices in 10 s (since open):");
  for (int k = 1; k < POPUP_KINDS; k++)
    Serial.printf(" %s %lu (%lu)", KIND_SHORT[k], (unsigned long)inWindow(k), (unsigned long)sinceOpen[k]);
  Serial.printf("; %s\n", attack ? "ATTACK" : "quiet");
}
