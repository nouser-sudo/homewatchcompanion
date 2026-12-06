// Attack watch: listens for the two flood attacks, on one screen.
//
// WiFi: counts the "disconnect" frames in the air (deauthentication and
// disassociation). A few now and then are normal: a router dropping an idle
// device. A flood is an attack: someone knocking devices off a network,
// usually to make them reconnect to an evil twin, or to capture the WiFi
// password's handshake. Frames aimed at "everyone" (broadcast) are the
// classic sign. It hops over channels 1-13, so it hears each one about a
// quarter of the time; a real flood is continuous, so it still shows up.
// Locking to your network's channel hears everything there.
//
// Bluetooth: fake "pair with me" pop-up floods (page_btspam.cpp, which also
// watches in the background whenever the Bluetooth scanner runs).
//
// The two take turns on the one radio (WiFi alone 6 s, then Bluetooth too
// 4 s): Bluetooth scanning would otherwise leave WiFi nearly deaf.
// PASSIVE: the radios only listen (sniff.h, scan_ble.h); the screen stays on.
//   lower tap: hop over all channels / stay on your network's channel

#include "security_pages.h"
#include "display.h"
#include "sniff.h"
#include "scan_wifi.h"
#include "seclog.h"
#include "scan_ble.h"

namespace {

DeauthStats st;
uint32_t lastDrawMs = 0, lastLogMs = 0, loggedTotal = 0, btLogMs = 0;
uint8_t myCh = 0;  // your network's channel, from the scanner's last look
int level = -1;

inline uint16_t rgb565(int r, int g, int b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }

// 0 quiet, 1 some (normal housekeeping), 2 suspicious, 3 flood
int assess(const DeauthStats &s) {
  if (s.last10s >= 30 || (s.broadcast >= 10 && s.lastMinute >= 20)) return 3;
  if (s.lastMinute >= 15 || s.broadcast >= 3) return 2;
  if (s.lastMinute > 0) return 1;
  return 0;
}

void mac(char *out, size_t n, const uint8_t *b) {
  bool bc = true;
  for (int i = 0; i < 6; i++) bc &= b[i] == 0xff;
  if (bc) snprintf(out, n, "everyone");
  else snprintf(out, n, "%02X:%02X:%02X:%02X:%02X:%02X", b[0], b[1], b[2], b[3], b[4], b[5]);
}

uint8_t findMyChannel() {
  ApInfo aps[24];
  int n = wifiScanSnapshot(aps, 24, 600000, false);  // whatever the scanner heard in the last 10 minutes
  for (int i = 0; i < n; i++)
    if (netsecIsMyAp(aps[i].bssid) || netsecIsMySsid(aps[i].ssid)) return aps[i].channel;
  return 0;
}

void draw(uint32_t now) {
  frame.fillSprite(TFT_BLACK);
  char right[24];
  uint8_t ch = sniffChannel();
  if (!SNIFF_POSSIBLE) snprintf(right, sizeof right, "PC version");
  else if (!ch) snprintf(right, sizeof right, "starting");
  else if (sniffHopping()) snprintf(right, sizeof right, "hopping, ch %d", ch);
  else snprintf(right, sizeof right, "ch %d only", ch);
  bool alarm = level == 3 || btSpamAttack();
  drawHeader("Attack watch", right, alarm ? TFT_RED : TFT_LIGHTGREY);

  // ---- WiFi: disconnect floods ----
  static const char *WORD[] = {"quiet", "a few (normal)", "SUSPICIOUS", "DEAUTH FLOOD"};
  uint16_t bg = level == 3 ? ((now / 400) % 2 ? TFT_RED : rgb565(120, 0, 0))
                : level == 2 ? TFT_ORANGE
                : level == 1 ? TFT_GREENYELLOW
                             : TFT_GREEN;
  if (!SNIFF_POSSIBLE) bg = TFT_DARKGREY;  // the PC version hears none: never a green "quiet"
  frame.fillRoundRect(4, 20, SCREEN_W - 8, 20, 5, bg);
  frame.setTextFont(2);
  frame.setTextColor(level == 3 ? TFT_WHITE : TFT_BLACK);
  frame.setTextDatum(ML_DATUM);
  char t[64];
  snprintf(t, sizeof t, "WiFi disconnects: %s", SNIFF_POSSIBLE ? WORD[max(level, 0)] : "not heard on a PC");
  frame.drawString(t, 10, 30);
  frame.setTextDatum(MR_DATUM);
  snprintf(t, sizeof t, "%lu in a minute", (unsigned long)st.lastMinute);
  if (SNIFF_POSSIBLE) frame.drawString(t, SCREEN_W - 10, 30);
  frame.setTextDatum(TL_DATUM);

  // Frames per second over the last minute, oldest on the left.
  float hist[60];
  float peak = 4;
  for (int k = 0; k < 60; k++) {
    hist[59 - k] = st.perSecond[k];
    peak = max(peak, (float)st.perSecond[k]);
  }
  drawGraph(6, 44, SCREEN_W - 12, 13, hist, 60, 0, peak, level >= 2 ? TFT_ORANGE : TFT_GREENYELLOW);

  // The latest two: who sent it to whom, on which channel.
  for (int i = 0; i < st.recentCount && i < 2; i++) {
    const DeauthEvent &e = st.recent[i];
    int y = 60 + i * 16;
    char ago[12], src[20], dst[20], line[96];
    fmtDuration(ago, sizeof ago, (now - e.ms) / 1000);
    mac(src, sizeof src, e.src);
    mac(dst, sizeof dst, e.dst);
    bool mine = netsecIsMyAp(e.bssid);
    snprintf(line, sizeof line, "%s%s ch%d %s > %s%s", mine ? "YOURS " : "", e.disassoc ? "disassoc" : "deauth", e.ch, src,
             dst, e.prot ? " (protected)" : "");
    frame.setTextColor(TFT_DARKGREY);
    frame.setTextDatum(TR_DATUM);
    frame.drawString(ago, 44, y);
    frame.setTextDatum(TL_DATUM);
    frame.setTextColor(mine ? TFT_ORANGE : TFT_LIGHTGREY);
    drawClipped(line, 50, y, SCREEN_W - 54);
  }
  frame.setTextColor(TFT_DARKGREY);
  if (!st.recentCount) frame.drawString(sniffNote()[0] ? sniffNote() : "None heard yet. The board only listens.", 6, 60);
  else if (st.recentCount < 2) {
    snprintf(t, sizeof t, "Since open: %lu, %lu to everyone", (unsigned long)st.total, (unsigned long)st.broadcast);
    frame.drawString(t, 6, 76);
  }

  // ---- Bluetooth: pop-up spam floods ----
  btSpamDrawSection(96, now);
  drawHints(nullptr, sniffHopping() || !myCh ? (myCh ? "your channel" : nullptr) : "all channels");
  pushFrame();
}

// WiFi and Bluetooth share one radio, and the Bluetooth scanner takes 90% of
// it while it runs: listening for both at once leaves WiFi nearly deaf. So
// they take turns: WiFi alone, then Bluetooth joins for a while. Both floods
// are continuous (dozens of frames or new devices a second), so a turn is
// plenty to catch either.
constexpr uint32_t WIFI_TURN_MS = 6000, BLE_TURN_MS = 4000;
bool bleTurn = false;
uint32_t turnStartMs = 0, turnFrames = 0, turnAdverts = 0;

void nextTurn(uint32_t now) {
  uint32_t frames = sniffFramesSeen() - turnFrames, adverts = bleScanAdverts() - turnAdverts;
  Serial.printf("[attack] %s turn (%lu s): %lu WiFi frames, %lu Bluetooth adverts\n", bleTurn ? "Bluetooth" : "WiFi-only",
                (unsigned long)((now - turnStartMs) / 1000), (unsigned long)frames, (unsigned long)adverts);
  bleTurn = !bleTurn;
  if (bleTurn) bleScanAcquire();
  else bleScanRelease();
  turnStartMs = now;
  turnFrames = sniffFramesSeen();
  turnAdverts = bleScanAdverts();
}

void enter() {
  lastDrawMs = 0;
  level = -1;
  loggedTotal = 0;
  myCh = findMyChannel();
  sniffAcquire(SNIFF_DEAUTH);
  bleTurn = false;  // WiFi first
  turnStartMs = millis();
  turnFrames = sniffFramesSeen();
  turnAdverts = bleScanAdverts();
  btSpamResetCounts();
  btLogMs = 0;
  Serial.printf("[screen] Attack watch (your network's channel: %d; WiFi %lu s, then Bluetooth too %lu s, in turns)\n",
                myCh, (unsigned long)(WIFI_TURN_MS / 1000), (unsigned long)(BLE_TURN_MS / 1000));
}

void leave() {
  sniffRelease();
  if (bleTurn) bleScanRelease();
  bleTurn = false;
}

void tick(uint32_t now, const Input &in) {
  if (in.lowerShort && myCh) {
    bool hopping = sniffHopping();
    sniffLockChannel(hopping ? myCh : 0);
    Serial.printf("[ui] Attack watch: %s\n", hopping ? "your network's channel only" : "all channels");
  }
  if (now - turnStartMs >= (bleTurn ? BLE_TURN_MS : WIFI_TURN_MS)) nextTurn(now);
  if (now - lastDrawMs < 200) return;
  lastDrawMs = now;
  if (now - btLogMs >= 10000) {  // the Bluetooth half to serial now and then
    btLogMs = now;
    btSpamLog();
  }
  sniffDeauth(st);
  int lv = assess(st);
  if (lv != level || (st.total != loggedTotal && now - lastLogMs > 5000)) {
    if (lv != level)
      Serial.printf("[screen] Attack watch: WiFi %s\n", !SNIFF_POSSIBLE ? "not heard (the PC version can't listen: needs the board)"
                                                      : lv == 3 ? "FLOOD" : lv == 2 ? "suspicious" : lv == 1 ? "a few" : "quiet");
    if (lv == 3 && level != 3)
      secLogAdd(3, "deauth", 0, "Deauth flood: %lu disconnect frames in a minute%s, latest on channel %d. Someone may be knocking devices off WiFi.",
                (unsigned long)st.lastMinute, st.broadcast ? ", some aimed at every device" : "",
                st.recentCount ? st.recent[0].ch : 0);
    if (st.total != loggedTotal && st.recentCount) {
      char src[20], dst[20];
      mac(src, sizeof src, st.recent[0].src);
      mac(dst, sizeof dst, st.recent[0].dst);
      Serial.printf("[deauth] %lu total, %lu in the last minute, %lu broadcast; latest ch %d %s > %s reason %u\n",
                    (unsigned long)st.total, (unsigned long)st.lastMinute, (unsigned long)st.broadcast, st.recent[0].ch, src,
                    dst, st.recent[0].reason);
    }
    level = lv;
    loggedTotal = st.total;
    lastLogMs = now;
  }
  draw(now);
}

}  // namespace

// Long listens are the point: the screen stays on.
const Page attackPage = {"Attack watch", enter, leave, tick, PAGE_STAY_AWAKE};
