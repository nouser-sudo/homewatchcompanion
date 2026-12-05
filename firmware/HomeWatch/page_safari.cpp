// Radio safari: every WiFi network and Bluetooth device nearby hatches a
// little creature, made from its address (the same device always gives the
// same creature: its shape, colours, eyes and name). Walk close enough to its
// signal and catch it; your collection is kept on the board.
//   hunt:        lower tap: next creature    upper tap: catch (when close enough)
//                lower hold: your collection
//   collection:  lower tap: next page        upper tap: back to the hunt
//   (hold upper: home menu, as on every page)
// Rarer: hidden networks, printers' and TVs' direct networks (DIRECT-...),
// camera-like hotspots, named Bluetooth gadgets; and now and then (1 in 61) a
// legendary. Phones' Bluetooth addresses keep changing, so unnamed ones with a
// made-up address don't hatch anything. Only the scanners' passive listening
// is used; only a 32-bit fingerprint of each device is saved, not its address.

#include <Preferences.h>
#include <new>
#include "games.h"
#include "display.h"
#include "scan_wifi.h"
#include "scan_ble.h"
#include "camera_signs.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_BG = rgb(14, 24, 18), C_PANEL = rgb(22, 40, 30), C_TEXT = rgb(215, 230, 215), C_DIM = rgb(110, 140, 115);
constexpr uint16_t C_GOLD = rgb(255, 210, 60), C_EYE = rgb(20, 20, 25);
const uint16_t HUES[16] = {rgb(240, 90, 90),  rgb(250, 150, 70), rgb(245, 210, 80), rgb(170, 225, 90),
                           rgb(90, 210, 120), rgb(70, 200, 190), rgb(80, 170, 240), rgb(120, 120, 245),
                           rgb(175, 110, 240), rgb(235, 110, 200), rgb(200, 160, 120), rgb(150, 200, 230),
                           rgb(240, 180, 200), rgb(180, 240, 160), rgb(255, 230, 150), rgb(160, 160, 175)};
const char *const SYL1[16] = {"Zib", "Mor", "Kel", "Fen", "Pip", "Quo", "Ras", "Tul", "Vex", "Wob", "Yar", "Lum", "Nix", "Gor", "Bim", "Sol"};
const char *const SYL2[16] = {"ble", "pa", "rix", "dor", "mo", "zin", "lo", "kit", "va", "nub", "ster", "ly", "gle", "fo", "ret", "wix"};
const char *const RARITY[4] = {"common", "uncommon", "rare", "LEGENDARY"};
const uint16_t RARITY_C[4] = {rgb(170, 190, 170), rgb(110, 200, 255), rgb(240, 120, 255), rgb(255, 210, 60)};

constexpr int8_t CATCH_DBM = -60;
constexpr int NEAR_MAX = 40, DEX_MAX = 140;

struct Creature {
  uint32_t h;
  uint8_t rarity;  // 0..3
  bool wifi;
  int8_t rssi;
};
struct __attribute__((packed)) DexEntry {
  uint32_t h;
  uint8_t info;  // rarity in bits 0-1, bit 2 = from WiFi
  uint16_t day;  // days since 2026-01-01 it was caught (0 = clock unknown)
};
Creature nearby[NEAR_MAX];
int nearCount = 0, sel = 0;
DexEntry *dex = nullptr;
int dexCount = 0;
bool loaded = false;
enum View : uint8_t { HUNT, COLLECTION };
View view = HUNT;
int dexPage = 0;
uint32_t lastScanMs = 0, lastDrawMs = 0, caughtAt = 0, failAt = 0;
uint32_t caughtH = 0;
ApInfo *aps = nullptr;
BleInfo *devs = nullptr;

uint32_t fnv(const uint8_t *p, size_t n, uint32_t h = 2166136261u) {
  for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
  return h;
}

void nameOf(uint32_t h, char *out, size_t n) {
  if ((h >> 20) & 1) snprintf(out, n, "%s%s%s", SYL1[(h >> 12) & 15], SYL2[(h >> 16) & 15], SYL2[(h >> 24) & 15]);
  else snprintf(out, n, "%s%s", SYL1[(h >> 12) & 15], SYL2[(h >> 16) & 15]);
}

void loadDex() {
  if (loaded) return;
  loaded = true;
  if (!dex) dex = (DexEntry *)heap_caps_calloc(DEX_MAX, sizeof(DexEntry), MALLOC_CAP_SPIRAM);
  if (!dex) return;
  Preferences p;
  p.begin("safari", true);
  size_t n = p.getBytesLength("dex");
  if (n && n % sizeof(DexEntry) == 0 && n <= DEX_MAX * sizeof(DexEntry)) {
    p.getBytes("dex", dex, n);
    dexCount = n / sizeof(DexEntry);
  }
  p.end();
}

void saveDex() {
  Preferences p;
  p.begin("safari", false);
  p.putBytes("dex", dex, dexCount * sizeof(DexEntry));
  p.end();
}

bool caught(uint32_t h) {
  for (int i = 0; i < dexCount; i++)
    if (dex[i].h == h) return true;
  return false;
}

// What's around: access points and the Bluetooth devices that keep a steady identity.
void scan() {
  nearCount = 0;
  int na = wifiScanSnapshot(aps, WIFI_MAX_APS, 20000, false);
  for (int i = 0; i < na && nearCount < NEAR_MAX; i++) {
    const ApInfo &a = aps[i];
    Creature &c = nearby[nearCount++];
    c.h = fnv(a.bssid, 6);
    c.wifi = true;
    c.rssi = a.rssi;
    bool direct = !strncmp(a.ssid, "DIRECT-", 7);
    c.rarity = (c.h % 61 == 0) ? 3 : (direct || cameraLikeName(a.ssid) || cameraMaker(a.bssid)) ? 2 : !a.ssid[0] ? 1 : 0;
  }
  int nb = bleScanSnapshot(devs, BLE_MAX_DEVICES, 30000, false);
  for (int i = 0; i < nb && nearCount < NEAR_MAX; i++) {
    const BleInfo &d = devs[i];
    bool steady = d.addrType == 0;  // a public (fixed) address
    if (!steady && !d.name[0]) continue;  // made-up, changing addresses: no steady creature
    Creature &c = nearby[nearCount++];
    c.h = steady ? fnv(d.addr, 6, 0x811C9DC5u ^ 0xB1E) : fnv((const uint8_t *)d.name, strlen(d.name), 0x5AFA21u);
    c.wifi = false;
    c.rssi = (int8_t)lroundf(d.rssiAvg);
    c.rarity = (c.h % 61 == 0) ? 3 : d.tracker != TRACKER_NONE ? 2 : d.name[0] ? 1 : 0;
  }
  // Strongest first, so the one you're next to is on top.
  for (int i = 1; i < nearCount; i++)
    for (int j = i; j > 0 && nearby[j].rssi > nearby[j - 1].rssi; j--) {
      Creature t = nearby[j];
      nearby[j] = nearby[j - 1];
      nearby[j - 1] = t;
    }
  if (sel >= nearCount) sel = 0;
}

// The creature itself, centred on (cx, cy), about 2*r across.
void drawCreature(int cx, int cy, int r, uint32_t h, uint8_t rarity, uint32_t now) {
  uint16_t body = HUES[(h >> 2) & 15], dark = (body >> 1) & 0x7BEF;
  int bob = (int)(sinf(now / 300.0f + (h & 7)) * r / 14);
  cy += bob;
  if (rarity == 3)  // legendary: a golden halo
    frame.drawCircle(cx, cy - r - 4, r / 2, C_GOLD), frame.drawCircle(cx, cy - r - 4, r / 2 - 1, C_GOLD);
  switch ((h >> 8) & 3) {  // something on top
    case 0: frame.drawLine(cx, cy - r, cx + r / 3, cy - r - r / 2, dark), frame.fillCircle(cx + r / 3, cy - r - r / 2, max(2, r / 8), body); break;
    case 1: frame.fillTriangle(cx, cy - r + 2, cx - r / 2, cy - r - r / 3, cx - 2, cy - r - 2, rgb(80, 180, 90)); break;
    case 2: frame.fillTriangle(cx - r / 2, cy - r / 2, cx - r / 3, cy - r - r / 4, cx - r / 5, cy - r / 2, dark),
            frame.fillTriangle(cx + r / 2, cy - r / 2, cx + r / 3, cy - r - r / 4, cx + r / 5, cy - r / 2, dark); break;
    default: break;
  }
  switch (h & 3) {  // the body
    case 0: frame.fillCircle(cx, cy, r, body); break;
    case 1: frame.fillEllipse(cx, cy, r * 3 / 4, r, body); break;
    case 2: frame.fillRoundRect(cx - r, cy - r * 4 / 5, 2 * r, r * 8 / 5, r / 3, body); break;
    default: frame.fillTriangle(cx, cy - r, cx - r, cy + r * 4 / 5, cx + r, cy + r * 4 / 5, body), frame.fillCircle(cx, cy + r / 5, r * 3 / 4, body); break;
  }
  switch ((h >> 10) & 3) {  // markings
    case 0: for (int k = 0; k < 3; k++) frame.fillCircle(cx - r / 2 + k * r / 2, cy + r / 2, max(1, r / 9), dark); break;
    case 1: for (int k = -1; k <= 1; k++) frame.drawFastHLine(cx - r / 2, cy + r / 3 + k * r / 6, r, dark); break;
    case 2: frame.fillEllipse(cx, cy + r / 3, r / 2, r / 3, rgb(240, 235, 220)); break;
    default: break;
  }
  int ey = cy - r / 5, er = max(2, r / 6);
  switch ((h >> 6) & 3) {  // eyes
    case 0: frame.fillCircle(cx, ey, er + 2, TFT_WHITE), frame.fillCircle(cx, ey, er, C_EYE); break;  // one big eye
    case 1:
      for (int s = -1; s <= 1; s += 2) frame.fillCircle(cx + s * r / 3, ey, er, C_EYE), frame.drawPixel(cx + s * r / 3 - 1, ey - 1, TFT_WHITE);
      break;
    case 2:
      for (int s = -1; s <= 1; s++) frame.fillCircle(cx + s * r / 3, ey - (s == 0 ? r / 6 : 0), max(1, er - 1), C_EYE);
      break;
    default:
      for (int s = -1; s <= 1; s += 2) frame.drawFastHLine(cx + s * r / 3 - er, ey, 2 * er, C_EYE);  // sleepy
      break;
  }
  frame.drawFastHLine(cx - r / 6, cy + r / 6, r / 3, C_EYE);  // a little mouth
}

void drawSignal(int x, int y, int8_t rssi) {
  int bars = rssi >= -50 ? 4 : rssi >= -60 ? 3 : rssi >= -70 ? 2 : rssi >= -82 ? 1 : 0;
  for (int i = 0; i < 4; i++) frame.fillRect(x + i * 4, y + 9 - (3 + i * 2), 3, 3 + i * 2, i < bars ? TFT_GREEN : 0x2104);
}

void drawHunt(uint32_t now) {
  frame.fillSprite(C_BG);
  char s[48], nm[20];
  snprintf(s, sizeof s, "caught %d", dexCount);
  drawHeader("Radio safari", s, rgb(110, 200, 120));
  frame.setTextDatum(TL_DATUM);
  if (!nearCount) {
    frame.setTextFont(2);
    frame.setTextColor(C_DIM);
    frame.drawString("Listening for creatures...", 10, 60);
    frame.drawString("(WiFi networks and Bluetooth gadgets nearby)", 10, 78);
    pushFrame();
    return;
  }
  const Creature &c = nearby[sel];
  // The selected one, big, on the left.
  frame.fillRoundRect(4, 22, 134, 130, 8, C_PANEL);
  bool justCaught = now - caughtAt < 1500 && caughtH == c.h;
  drawCreature(70, 74, 30, c.h, c.rarity, now);
  if (justCaught) for (int k = 0; k < 8; k++) {  // sparkles
      float a = k * 0.785f + now / 200.0f;
      frame.fillCircle(70 + (int)(cosf(a) * 44), 74 + (int)(sinf(a) * 36), 2, C_GOLD);
    }
  nameOf(c.h, nm, sizeof nm);
  frame.setTextFont(2);
  frame.setTextColor(C_TEXT);
  frame.setTextDatum(TC_DATUM);
  frame.drawString(nm, 71, 112);
  frame.setTextColor(RARITY_C[c.rarity]);
  snprintf(s, sizeof s, "%s %s", RARITY[c.rarity], c.wifi ? "(WiFi)" : "(Bluetooth)");
  frame.drawString(s, 71, 128);
  frame.setTextDatum(TL_DATUM);
  // Nearby, on the right.
  int rows = min(nearCount, 7);
  int top = sel >= rows ? sel - rows + 1 : 0;
  for (int i = 0; i < rows; i++) {
    const Creature &n = nearby[top + i];
    int y = 22 + i * 17;
    if (top + i == sel) frame.fillRoundRect(142, y - 1, SCREEN_W - 146, 17, 3, 0x1A5F);
    frame.fillCircle(150, y + 7, 5, HUES[(n.h >> 2) & 15]);
    nameOf(n.h, nm, sizeof nm);
    frame.setTextColor(caught(n.h) ? C_DIM : RARITY_C[n.rarity]);
    frame.drawString(nm, 160, y);
    if (caught(n.h)) frame.drawString("got", 248, y);
    drawSignal(SCREEN_W - 22, y + 2, n.rssi);
  }
  // Can it be caught from here?
  frame.setTextFont(2);
  if (justCaught) {
    frame.setTextColor(C_GOLD);
    snprintf(s, sizeof s, "Caught %s!", nm);
  } else if (caught(c.h)) {
    frame.setTextColor(C_DIM);
    snprintf(s, sizeof s, "Already in your collection");
  } else if (c.rssi >= CATCH_DBM) {
    frame.setTextColor(TFT_GREEN);
    snprintf(s, sizeof s, "Close enough: catch it! (%d dBm)", c.rssi);
  } else {
    frame.setTextColor(now - failAt < 800 ? TFT_RED : TFT_ORANGE);
    snprintf(s, sizeof s, "Get closer: %d dBm, needs %d", c.rssi, CATCH_DBM);
  }
  drawClipped(s, 6, 154, 190);
  drawHints("catch", "next");
  pushFrame();
}

void drawCollection(uint32_t now) {
  frame.fillSprite(C_BG);
  int perPage = 12, pages = max(1, (dexCount + perPage - 1) / perPage);
  if (dexPage >= pages) dexPage = 0;
  char s[40], nm[20];
  int counts[4] = {};
  for (int i = 0; i < dexCount; i++) counts[dex[i].info & 3]++;
  snprintf(s, sizeof s, "%d  (page %d/%d)", dexCount, dexPage + 1, pages);
  drawHeader("Collection", s, rgb(110, 200, 120));
  if (!dexCount) {
    frame.setTextFont(2);
    frame.setTextColor(C_DIM);
    frame.drawString("Nothing caught yet: get close to a", 10, 60);
    frame.drawString("creature's signal and press the top button.", 10, 78);
  }
  for (int k = 0; k < perPage && dexPage * perPage + k < dexCount; k++) {
    const DexEntry &e = dex[dexPage * perPage + k];
    int cx = 27 + (k % 6) * 53, cy = 44 + (k / 6) * 62;
    drawCreature(cx, cy, 15, e.h, e.info & 3, now);
    nameOf(e.h, nm, sizeof nm);
    frame.setTextFont(1);
    frame.setTextColor(RARITY_C[e.info & 3]);
    frame.setTextDatum(TC_DATUM);
    frame.drawString(nm, cx, cy + 22);
    frame.setTextDatum(TL_DATUM);
  }
  frame.setTextFont(1);
  frame.setTextColor(C_DIM);
  snprintf(s, sizeof s, "%d common  %d uncommon  %d rare  %d legendary", counts[0], counts[1], counts[2], counts[3]);
  frame.drawString(s, 6, 148);
  drawHints("hunt", pages > 1 ? "next page" : nullptr);
  pushFrame();
}

void enter() {
  loadDex();
  if (!aps) aps = new (std::nothrow) ApInfo[WIFI_MAX_APS];
  if (!devs) devs = new (std::nothrow) BleInfo[BLE_MAX_DEVICES];
  wifiScanAcquire();
  wifiScanFocus(0);
  bleScanAcquire();
  view = HUNT;
  lastScanMs = lastDrawMs = 0;
  Serial.printf("[screen] Radio safari: %d caught so far\n", dexCount);
}

void leave() {
  wifiScanRelease();
  bleScanRelease();
}

void tick(uint32_t now, const Input &in) {
  if (!aps || !devs || !dex) return;
  if (view == COLLECTION) {
    if (in.lowerShort) dexPage++;
    if (in.upperShort) view = HUNT;
    if (now - lastDrawMs >= 100 || in.lowerShort) {
      lastDrawMs = now;
      if (view == COLLECTION) drawCollection(now);
    }
    return;
  }
  if (in.lowerLong) {
    view = COLLECTION;
    dexPage = 0;
    Serial.printf("[screen] Radio safari: collection, %d caught\n", dexCount);
    drawCollection(now);
    return;
  }
  if (in.lowerShort && nearCount) sel = (sel + 1) % nearCount;
  if (in.upperShort && nearCount) {
    const Creature &c = nearby[sel];
    char nm[20];
    nameOf(c.h, nm, sizeof nm);
    if (caught(c.h)) {
      failAt = now;
    } else if (c.rssi < CATCH_DBM) {
      failAt = now;
      Serial.printf("[screen] Radio safari: %s is too far (%d dBm)\n", nm, c.rssi);
    } else if (dexCount < DEX_MAX) {
      time_t t = time(nullptr);
      DexEntry &e = dex[dexCount++];
      e.h = c.h;
      e.info = (c.rarity & 3) | (c.wifi ? 4 : 0);
      e.day = t > 1767225600 ? (uint16_t)((t - 1767225600) / 86400) : 0;  // days since 2026-01-01
      saveDex();
      caughtAt = now;
      caughtH = c.h;
      Serial.printf("[screen] Radio safari: caught %s (%s, %s), %d in the collection\n", nm, RARITY[c.rarity],
                    c.wifi ? "WiFi" : "Bluetooth", dexCount);
    }
  }
  if (!lastScanMs || now - lastScanMs >= 1000) {
    lastScanMs = now;
    uint32_t keep = nearCount ? nearby[sel].h : 0;
    scan();
    for (int i = 0; i < nearCount; i++)  // keep the same creature selected as the list re-sorts
      if (nearby[i].h == keep) sel = i;
  }
  if (now - lastDrawMs >= 66) {
    lastDrawMs = now;
    drawHunt(now);
  }
}

}  // namespace

// Wandering around is the point: the screen stays on.
const Page safariPage = {"Radio safari", enter, leave, tick, PAGE_STAY_AWAKE};
