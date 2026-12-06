// Radar (a main page): every WiFi access point and Bluetooth device the shared
// PASSIVE scanners hear (scan_wifi.h, scan_ble.h), drawn as blips. Nothing is
// sent: the scanners only listen to what devices broadcast anyway.
//
// How to read it: the board is the white dot in the middle. The closer a blip
// is to the middle, the stronger its signal: -35 dBm at the centre, -100 dBm
// at the edge, with rings at -50, -70 and -90. The board has ONE antenna, so
// it can't tell which direction a signal comes from. Each blip's angle is made
// up from its address (a "hash": the same address always gives the same
// angle), so a device stays at its angle while its distance changes. The
// rotating sweep line is only for looks: it brightens the blips it passes.
//
// Access points that look like cameras (a camera maker's address, or a name
// like a camera's own hotspot) are red in every view.
//
// Trackers: only Bluetooth item trackers (AirTag-style Find My items away from
// their owner, Tile, Samsung SmartTag, Google Find My), the same ones the
// Trackers page lists. Apple items near their owner (AirPods, an AirTag next
// to its owner's iPhone) aren't shown, only counted in the header, as there.
//
// Cameras: only signs of WiFi cameras. The radio switches from the scanner to
// the listen-only capture Hidden cameras uses (sniff.h: who sends data frames,
// never their contents): devices from camera makers (red), devices uploading
// like a video stream and camera-like hotspots (orange). A pass over all
// channels takes about 14 s.
//
//   lower button: filter  Both -> WiFi -> Bluetooth -> Trackers -> Cameras
//   (upper button: next main page, like on every main page; hold: home menu)

#include <new>  // std::nothrow
#include "pages.h"
#include "display.h"
#include "page_colors.h"
#include "settings.h"
#include "scan_wifi.h"
#include "scan_ble.h"
#include "sniff.h"
#include "camera_signs.h"

namespace {

// ---- layout and timing ----
constexpr int CX = 84, CY = 94, R = 74;  // the radar circle: centre and radius, in pixels
constexpr int PANEL_X = 166;             // the list of the strongest, right of the radar
constexpr int TOP_COUNT = 7;             // how many the list shows
constexpr float NEAR_DBM = -35, FAR_DBM = -100;  // the signal at the centre / at the edge
constexpr uint32_t FRAME_MS = 66;          // a new frame every 66 ms: about 15 a second
constexpr uint32_t SWEEP_MS = 4000;        // one turn of the sweep line
constexpr uint32_t WIFI_SHOW_MS = 20000;   // show an access point for 20 s after it was last heard
constexpr uint32_t BLE_SHOW_MS = 30000;    // and a Bluetooth device for 30 s (same as the list pages)
constexpr uint32_t LOG_EVERY_MS = 5000;    // Serial summary at most this often
// A full circle in radians (2 x pi). A float on purpose: this chip does float
// maths in hardware, but Arduino's TWO_PI is a double, which is much slower.
constexpr float FULL_TURN = 6.2831853f;

// Colours are RGB565: 5 bits red, 6 bits green, 5 bits blue in one 16-bit number.
constexpr uint16_t WIFI_COLOR = COLOR_WIFI;  // the same colours as the WiFi and Bluetooth pages (page_colors.h)
constexpr uint16_t BLE_COLOR = COLOR_BLUETOOTH;
constexpr uint16_t TRACKER_COLOR = TFT_ORANGE;
constexpr uint16_t RING_COLOR = 0x0300;  // dark green
constexpr uint16_t SWEEP_COLOR = TFT_GREEN;
constexpr uint16_t CAMERA_COLOR = TFT_RED;     // a camera maker's device, or a camera-like access point
constexpr uint16_t CHECK_COLOR = TFT_ORANGE;   // Cameras view: worth checking (streams, camera-like name)
constexpr uint32_t CAM_SWEEP_MS = 14000;       // Cameras view: one pass over channels 1-13

constexpr uint32_t TRK_LISTEN_MS = 8000;       // Trackers view: "Listening..." this long before "none heard"

// The order the lower button steps through (the legend lists the colours in the same order).
enum Filter : uint8_t { SHOW_BOTH, SHOW_WIFI, SHOW_BLE, SHOW_TRACKERS, SHOW_CAMERAS, FILTER_COUNT };
const char *const FILTER_NAMES[] = {"Both", "WiFi", "Bluetooth", "Trackers", "Cameras"};
Filter filter = SHOW_BOTH;  // remembered until the board restarts

// A sign of a camera, for the Cameras view.
struct CamBlip {
  uint8_t mac[6];
  int8_t rssi;
  uint8_t level;  // 3 a camera maker's, 2 worth checking
  char label[40];
};

// Our copies of the scanner tables, refreshed every frame. Together they are
// about 16 KB, so they're allocated once with "new" the first time the page
// opens: allocations over 4 KB land in the board's big PSRAM instead of its
// small internal RAM, which WiFi and Bluetooth need.
struct Tables {
  ApInfo aps[WIFI_MAX_APS];
  BleInfo devs[BLE_MAX_DEVICES];
  Station stations[STATION_MAX];
  SniffAp sniffed[SNIFF_APS];
  CamBlip cams[STATION_MAX + SNIFF_APS];
};
Tables *t = nullptr;
int apCount = 0, devCount = 0, camCount = 0;
int nearOwnerCount = 0;   // Trackers view: Apple Find My items near their owner (counted, not shown)
uint32_t trkStartMs = 0;  // when the Trackers view started listening

bool holdingWifi = false, holdingBle = false;  // which scanners this page holds right now
bool holdingSniff = false;                     // the listen-only capture (Cameras view)
uint32_t camStartMs = 0, camRefreshMs = 0;
// The first pass over the channels is done. (Signed: the frame's "now" can be a moment before camStartMs.)
// The first pass over the channels is done (never on the PC version, which can't listen: no all-clear there).
bool camSwept(uint32_t now) { return SNIFF_POSSIBLE && (int32_t)(now - camStartMs) >= (int32_t)CAM_SWEEP_MS; }
bool redrawNow = true;
uint32_t lastFrameMs = 0, lastLogMs = 0;
int loggedAps = -1, loggedDevs = -1;

// Holds exactly the scanners we need and lets go of the others, so a scanner
// only runs while something on screen uses it.
void holdScanners(bool wifi, bool ble) {
  if (wifi && !holdingWifi) {
    wifiScanAcquire();
    wifiScanFocus(0);  // sweep all channels
  }
  if (!wifi && holdingWifi) wifiScanRelease();
  if (ble && !holdingBle) bleScanAcquire();
  if (!ble && holdingBle) bleScanRelease();
  holdingWifi = wifi;
  holdingBle = ble;
}

void applyFilter() {
  if (filter == SHOW_CAMERAS) {
    holdScanners(false, false);  // the radio can't scan and capture at once
    if (!holdingSniff) {
      sniffAcquire(SNIFF_DATA);
      holdingSniff = true;
      camStartMs = millis();
      camRefreshMs = 0;
      camCount = 0;
    }
    return;
  }
  if (holdingSniff) {
    sniffRelease();
    holdingSniff = false;
  }
  if (filter == SHOW_TRACKERS) trkStartMs = millis();
  holdScanners(filter == SHOW_BOTH || filter == SHOW_WIFI, filter != SHOW_WIFI);  // trackers: Bluetooth only
}

// Trackers view: keep only the item trackers (strongest first, as the scanner sorted them)
// and count the Apple items near their owners, like the Trackers page.
void keepTrackers() {
  int n = 0;
  nearOwnerCount = 0;
  for (int k = 0; k < devCount; k++) {
    if (t->devs[k].tracker == TRACKER_FINDMY) nearOwnerCount++;
    else if (t->devs[k].tracker != TRACKER_NONE) t->devs[n++] = t->devs[k];
  }
  devCount = n;
}

bool apIsCamera(const ApInfo &a) { return cameraMaker(a.bssid) || cameraLikeName(a.ssid); }

// Cameras view: the signs of cameras among what the capture heard, strongest first.
void refreshCams() {
  camCount = 0;
  int n = sniffStations(t->stations, STATION_MAX);
  for (int i = 0; i < n; i++) {
    const Station &s = t->stations[i];
    if (!s.upFrames || !s.rssi) continue;  // never heard it send: no signal of its own
    const char *who = cameraMaker(s.mac);
    uint32_t kbps = 0;
    bool streams = cameraStreams(s, &kbps);
    if (!who && !streams) continue;
    CamBlip &c = t->cams[camCount++];
    memcpy(c.mac, s.mac, 6);
    c.rssi = s.rssi;
    c.level = who ? 3 : 2;
    if (who) snprintf(c.label, sizeof c.label, "%s ..%02X:%02X", who, s.mac[4], s.mac[5]);
    else snprintf(c.label, sizeof c.label, "streams %lu kbit/s", (unsigned long)kbps);
  }
  int a = sniffAps(t->sniffed, SNIFF_APS);
  for (int i = 0; i < a; i++) {
    const SniffAp &p = t->sniffed[i];
    const char *who = cameraMaker(p.bssid);
    if (!who && !cameraLikeName(p.ssid)) continue;
    CamBlip &c = t->cams[camCount++];
    memcpy(c.mac, p.bssid, 6);
    c.rssi = p.rssi;
    c.level = who ? 3 : 2;
    if (who) snprintf(c.label, sizeof c.label, "%s \"%s\"", who, p.ssid);
    else snprintf(c.label, sizeof c.label, "\"%s\"", p.ssid);
  }
  for (int i = 1; i < camCount; i++)  // strongest first (insertion sort: a few entries)
    for (int j = i; j > 0 && t->cams[j].rssi > t->cams[j - 1].rssi; j--) {
      CamBlip x = t->cams[j];
      t->cams[j] = t->cams[j - 1];
      t->cams[j - 1] = x;
    }
}

// A made-up but stable angle for an address. FNV-1a (a tiny, well-known hash)
// mixes the 6 address bytes into one number, which we turn into 0..2*pi.
float angleFor(const uint8_t addr[6]) {
  uint32_t h = 2166136261u;
  for (int i = 0; i < 6; i++) {
    h ^= addr[i];
    h *= 16777619u;
  }
  return (h & 0xFFFF) * (FULL_TURN / 65536.0f);
}

// Signal strength -> distance from the centre in pixels.
float radiusFor(float dbm) {
  float k = (NEAR_DBM - dbm) / (NEAR_DBM - FAR_DBM);  // 0 at the centre .. 1 at the edge
  return R * constrain(k, 0.0f, 1.0f);
}

// The same colour, darker: k = 1 unchanged, k = 0 black.
uint16_t dim(uint16_t c, float k) {
  int r = ((c >> 11) & 31) * k, g = ((c >> 5) & 63) * k, b = (c & 31) * k;
  return (r << 11) | (g << 5) | b;
}

// Angle 0 points up and angles grow clockwise, like a compass.
int pointX(float angle, float r) { return CX + (int)lroundf(r * sinf(angle)); }
int pointY(float angle, float r) { return CY - (int)lroundf(r * cosf(angle)); }

// Short text for the list on the right.
void apLabel(const ApInfo &a, char *out, size_t n) {
  if (a.ssid[0]) printableCopy(out, n, a.ssid);
  else snprintf(out, n, "(hidden)");
}

void devLabel(const BleInfo &d, char *out, size_t n) {
  const char *maker = bleMakerName(d.company);
  if (d.ownPhone) snprintf(out, n, "Your iPhone");  // recognised from pairing
  else if (d.name[0]) snprintf(out, n, "%s", d.name);
  else if (d.tracker != TRACKER_NONE) snprintf(out, n, "%s", trackerName(d.tracker));
  else if (maker) snprintf(out, n, "%s", maker);
  else if (settings.showAddresses) fmtAddr(out, n, d.addr);
  else snprintf(out, n, "(no name)");
}

// Orange = what the Trackers view shows (so not Apple items near their owner, as on the Trackers page).
bool isTracker(const BleInfo &d) { return d.tracker != TRACKER_NONE && d.tracker != TRACKER_FINDMY; }
uint16_t devColor(const BleInfo &d) { return isTracker(d) ? TRACKER_COLOR : BLE_COLOR; }

// How many of the Bluetooth devices shown are trackers (the orange blips).
int trackersShown() {
  int n = 0;
  for (int k = 0; k < devCount; k++) n += isTracker(t->devs[k]);
  return n;
}

void drawRings() {
  frame.drawCircle(CX, CY, R, dim(SWEEP_COLOR, 0.45f));  // the edge: -100 dBm
  frame.drawFastHLine(CX - R, CY, 2 * R + 1, RING_COLOR);
  frame.drawFastVLine(CX, CY - R, 2 * R + 1, RING_COLOR);
  frame.setTextFont(1);
  frame.setTextColor(dim(SWEEP_COLOR, 0.6f));
  frame.setTextDatum(TL_DATUM);
  const int RINGS[] = {-50, -70, -90};
  for (int dbm : RINGS) {
    int r = (int)radiusFor(dbm);
    frame.drawCircle(CX, CY, r, RING_COLOR);
    char s[6];
    snprintf(s, sizeof s, "%d", dbm);
    frame.drawString(s, CX + 3, CY - r + 2);  // small label just inside the top of the ring
  }
}

// The sweep line with a short fading tail behind it.
void drawSweep(float a) {
  for (int i = 6; i >= 0; i--) {
    float ai = a - i * 0.06f;
    uint16_t c = i == 0 ? SWEEP_COLOR : dim(SWEEP_COLOR, 0.45f - i * 0.06f);
    frame.drawLine(CX, CY, pointX(ai, R), pointY(ai, R), c);
  }
}

void drawBlip(const uint8_t addr[6], float dbm, uint16_t color, float sweep) {
  float a = angleFor(addr);
  float behind = sweep - a;  // how far the sweep has gone past this blip
  if (behind < 0) behind += FULL_TURN;
  float glow = 1.0f - 0.7f * behind / FULL_TURN;  // bright just after the sweep passes, dim just before
  float r = radiusFor(dbm);
  frame.fillCircle(pointX(a, r), pointY(a, r), behind < 0.4f ? 3 : 2, dim(color, glow));
}

// The right-hand list: the strongest of what's shown. Both lists are already
// sorted strongest first, so we "merge" them: each row takes whichever of the
// two next candidates is stronger.
void drawStrongest() {
  frame.setTextFont(2);
  int i = 0, j = 0;  // next access point, next Bluetooth device
  int row = 0;
  for (; row < TOP_COUNT && (i < apCount || j < devCount || (filter == SHOW_CAMERAS && i < camCount)); row++) {
    bool takeAp = i < apCount && (j >= devCount || t->aps[i].rssi >= t->devs[j].rssiAvg);
    char label[40];
    int dbm;
    uint16_t color;
    if (filter == SHOW_CAMERAS) {  // the camera signs (already strongest first)
      const CamBlip &c = t->cams[i++];
      snprintf(label, sizeof label, "%s", c.label);
      dbm = c.rssi;
      color = c.level == 3 ? CAMERA_COLOR : CHECK_COLOR;
    } else if (takeAp) {
      apLabel(t->aps[i], label, sizeof label);
      dbm = t->aps[i].rssi;
      color = apIsCamera(t->aps[i]) ? CAMERA_COLOR : WIFI_COLOR;
      i++;
    } else {
      devLabel(t->devs[j], label, sizeof label);
      dbm = (int)lroundf(t->devs[j].rssiAvg);
      color = devColor(t->devs[j]);
      j++;
    }
    int y = 20 + row * 16;
    frame.fillCircle(PANEL_X + 3, y + 8, 3, color);
    char num[8];
    snprintf(num, sizeof num, "%d", dbm);
    frame.setTextColor(TFT_LIGHTGREY);
    frame.setTextDatum(TR_DATUM);
    frame.drawString(num, SCREEN_W - 3, y);
    frame.setTextDatum(TL_DATUM);
    frame.setTextColor(TFT_WHITE);
    drawClipped(label, PANEL_X + 10, y, SCREEN_W - 30 - (PANEL_X + 10));
  }
  if (row == 0) {
    frame.setTextColor(TFT_DARKGREY);
    if (filter == SHOW_CAMERAS && camSwept(millis())) {
      frame.drawString("No camera signs", PANEL_X + 10, 20);
      frame.drawString("on 2.4 GHz.", PANEL_X + 10, 36);
    } else if (filter == SHOW_CAMERAS && !SNIFF_POSSIBLE) {
      frame.drawString("Camera signs", PANEL_X + 10, 20);
      frame.drawString("need the board.", PANEL_X + 10, 36);
    } else if (filter == SHOW_TRACKERS && millis() - trkStartMs >= TRK_LISTEN_MS) {
      frame.drawString("No trackers", PANEL_X + 10, 20);
      frame.drawString("heard.", PANEL_X + 10, 36);
    } else {
      frame.drawString("Listening...", PANEL_X + 10, 20);
    }
  }
  // The honest small print.
  frame.setTextFont(1);
  frame.setTextColor(TFT_DARKGREY);
  frame.drawString("distance = signal,", PANEL_X, 136);
  frame.drawString("direction unknown", PANEL_X, 145);
}

// Which colour means what, in the bottom-left corner outside the circle, in the
// same order as the filters: WiFi, Bluetooth, trackers, cameras.
void drawLegend() {
  frame.setTextFont(1);
  frame.setTextDatum(TL_DATUM);
  if (filter == SHOW_CAMERAS) {
    frame.setTextColor(CAMERA_COLOR);
    frame.drawString("maker", 2, 151);
    frame.setTextColor(CHECK_COLOR);
    frame.drawString("check", 2, 160);
    return;
  }
  if (filter == SHOW_TRACKERS) {
    frame.setTextColor(TRACKER_COLOR);
    frame.drawString("tracker", 2, 160);
    return;
  }
  frame.setTextColor(WIFI_COLOR);
  frame.drawString("WiFi", 2, 133);
  frame.setTextColor(BLE_COLOR);
  frame.drawString("BT", 2, 142);
  frame.setTextColor(TRACKER_COLOR);
  frame.drawString("tracker", 2, 151);
  frame.setTextColor(CAMERA_COLOR);
  frame.drawString("cam", 2, 160);
}

// The top bar takes the colour of what the view shows: the Radar's own colour for
// Both, the WiFi / Bluetooth pages' colours for their views, trackers' orange, cameras' red.
uint16_t headerColor() {
  switch (filter) {
    case SHOW_WIFI: return WIFI_COLOR;
    case SHOW_BLE: return BLE_COLOR;
    case SHOW_TRACKERS: return TRACKER_COLOR;
    case SHOW_CAMERAS: return CAMERA_COLOR;
    default: return COLOR_RADAR;
  }
}

void draw(uint32_t now) {
  frame.fillSprite(TFT_BLACK);
  char right[40];
  if (filter == SHOW_BOTH) {  // counted by colour, like the legend: blue BT, orange trackers
    int trk = trackersShown();
    snprintf(right, sizeof right, "%d WiFi + %d BT + %d tracker%s", apCount, devCount - trk, trk, trk == 1 ? "" : "s");
  } else if (filter == SHOW_WIFI) snprintf(right, sizeof right, "WiFi only: %d", apCount);
  else if (filter == SHOW_BLE) snprintf(right, sizeof right, "Bluetooth only: %d", devCount);
  else if (filter == SHOW_TRACKERS && nearOwnerCount)
    snprintf(right, sizeof right, "Trackers: %d (+%d near owner)", devCount, nearOwnerCount);
  else if (filter == SHOW_TRACKERS) snprintf(right, sizeof right, "Trackers: %d", devCount);
  else if (camCount || camSwept(now)) snprintf(right, sizeof right, "Cameras: %d", camCount);
  else if (!SNIFF_POSSIBLE) snprintf(right, sizeof right, "Cameras: board only");
  else snprintf(right, sizeof right, "Cameras: listening %lus", (unsigned long)(max<int32_t>(0, (int32_t)(now - camStartMs)) / 1000));
  drawHeader("Radar", right, headerColor());

  float sweep = (now % SWEEP_MS) * (FULL_TURN / SWEEP_MS);
  drawRings();
  drawSweep(sweep);
  // Weakest first, so the strong (near) blips end up on top.
  for (int k = apCount - 1; k >= 0; k--)
    drawBlip(t->aps[k].bssid, t->aps[k].rssi, apIsCamera(t->aps[k]) ? CAMERA_COLOR : WIFI_COLOR, sweep);
  for (int k = devCount - 1; k >= 0; k--) drawBlip(t->devs[k].addr, t->devs[k].rssiAvg, devColor(t->devs[k]), sweep);
  if (filter == SHOW_CAMERAS)
    for (int k = camCount - 1; k >= 0; k--)
      drawBlip(t->cams[k].mac, t->cams[k].rssi, t->cams[k].level == 3 ? CAMERA_COLOR : CHECK_COLOR, sweep);
  frame.fillCircle(CX, CY, 3, TFT_WHITE);  // the board itself
  drawLegend();
  drawStrongest();
  drawHints(nullptr, "filter");
  pushFrame();
}

// A Serial summary when the counts change (at most every few seconds).
void logSummary(uint32_t now) {
  if (filter == SHOW_CAMERAS) {
    static int loggedCams = -1;
    static bool sweepLogged = false;
    bool swept = camSwept(now);
    if (loggedAps != -2) loggedCams = -1, sweepLogged = false;  // just switched to this view
    loggedAps = -2;
    if (camCount == loggedCams && (sweepLogged || !swept)) return;
    if (now - lastLogMs < LOG_EVERY_MS && camCount == loggedCams) return;
    lastLogMs = now;
    loggedCams = camCount;
    sweepLogged = swept;
    Serial.printf("[screen] Radar: filter Cameras, %d camera sign%s%s\n", camCount, camCount == 1 ? "" : "s",
                  swept ? "" : " so far (first pass over the channels)");
    for (int k = 0; k < camCount && k < 3; k++)
      Serial.printf("[screen] Radar:   %s %4d dBm  %s\n", t->cams[k].level == 3 ? "MAKER" : "check", t->cams[k].rssi,
                    t->cams[k].label);
    return;
  }
  if (apCount == loggedAps && devCount == loggedDevs) return;
  if (loggedAps >= 0 && now - lastLogMs < LOG_EVERY_MS) return;
  lastLogMs = now;
  loggedAps = apCount;
  loggedDevs = devCount;
  if (filter == SHOW_TRACKERS)
    Serial.printf("[screen] Radar: filter Trackers, %d tracker%s (+%d Apple items near their owners, not shown)\n",
                  devCount, devCount == 1 ? "" : "s", nearOwnerCount);
  else
    Serial.printf("[screen] Radar: filter %s, %d WiFi + %d Bluetooth blips (%d of them trackers)\n", FILTER_NAMES[filter],
                  apCount, devCount, trackersShown());
  char label[40];
  for (int k = 0; k < apCount && k < 3; k++) {
    apLabel(t->aps[k], label, sizeof label);
    Serial.printf("[screen] Radar:   WiFi %4d dBm  %s\n", t->aps[k].rssi, label);
  }
  for (int k = 0; k < devCount && k < 3; k++) {
    devLabel(t->devs[k], label, sizeof label);
    Serial.printf("[screen] Radar:   BT   %4d dBm  %s%s\n", (int)lroundf(t->devs[k].rssiAvg), label,
                  isTracker(t->devs[k]) ? "  (tracker)" : "");
  }
}

void drawNoMemory() {
  frame.fillSprite(TFT_BLACK);
  drawHeader("Radar", "", COLOR_RADAR);
  frame.setTextFont(2);
  frame.setTextColor(TFT_RED);
  frame.drawString("Not enough memory for the radar.", 8, 70);
  pushFrame();
}

void enter() {
  if (!t) t = new (std::nothrow) Tables;  // nullptr if there's no room
  holdingWifi = holdingBle = false;
  applyFilter();
  redrawNow = true;
  loggedAps = loggedDevs = -1;
  Serial.printf("[screen] Radar: filter %s (distance = signal strength; direction unknown)\n", FILTER_NAMES[filter]);
  if (!t) {
    Serial.println("[screen] Radar: not enough memory");
    drawNoMemory();
  }
}

void leave() {
  holdScanners(false, false);
  if (holdingSniff) sniffRelease();
  holdingSniff = false;
}

void tick(uint32_t now, const Input &in) {
  if (!t) return;
  if (in.lowerShort) {
    filter = (Filter)((filter + 1) % FILTER_COUNT);
    applyFilter();
    Serial.printf("[screen] Radar: filter %s\n", FILTER_NAMES[filter]);
    loggedAps = loggedDevs = -1;  // log the new counts straight away
    redrawNow = true;
  }
  if (!redrawNow && now - lastFrameMs < FRAME_MS) return;
  redrawNow = false;
  lastFrameMs = now;
  apCount = holdingWifi ? wifiScanSnapshot(t->aps, WIFI_MAX_APS, WIFI_SHOW_MS, true) : 0;
  devCount = holdingBle ? bleScanSnapshot(t->devs, BLE_MAX_DEVICES, BLE_SHOW_MS, true) : 0;
  if (filter == SHOW_TRACKERS) keepTrackers();
  if (holdingSniff && now - camRefreshMs >= 500) {
    camRefreshMs = now;
    refreshCams();
  }
  logSummary(now);
  draw(now);
}

}  // namespace

const Page radarPage = {"Radar", enter, leave, tick, PAGE_MAIN};
