// Radio City Idle: one idle place with four views of the radios nearby, all fed by
// the same listening, which runs the whole time the page is open (so every
// view is already up to date when you switch to it). Not really a game: leave
// it running.
//   Town (Bluetooth): each new device moves in as something, guessed from its
//     name and maker: headphones, speakers and computers build a house, phones
//     and watches become a person, tags and trackers put up a street lamp,
//     anything unknown plants a tree. Heard right now: lit; gone quiet: dim.
//   Aquarium (WiFi): every network heard recently is a fish. Strong signal:
//     near the front, big and bright; weak: far back, small and faint. Its band
//     and channel set its colours and pattern. A network not seen before since
//     the board started arrives as a "new species"; quiet ones fade away.
//     Hidden networks are shy fish that hide behind the plants.
//   Weather: how busy the air is (networks and devices heard, and how strong):
//     sunny when quiet, then clouds, rain, and a thunderstorm in a crowd. A
//     diary keeps a sample every 10 minutes (last 6 hours) and today's busiest.
//   Night sky: every device ever met is a star. Its place comes from its
//     address, so the same device is always the same star; ones heard right now
//     twinkle. Stars often heard together and close in the sky get linked into
//     constellations. Met before this session: filler stars, one per device.
// A new device shows in every view at once (a person, a fish, a star, a bird in
// the weather) with a small banner.
//   upper button: next view (wraps)
//   lower button: look around: scroll the town / follow the newest fish (again:
//                 the next newest, then free) / open or close the diary /
//                 start or stop the sky turning
//   hold lower:   a caption about the newest arrival in this view (6 s)
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// Phones change their Bluetooth address every so often, so the same phone can
// move in again later as someone "new". After a restart every device is new again.
// Listening only: the shared PASSIVE WiFi and Bluetooth scanners, never a
// transmission. On the board WiFi and Bluetooth share one radio, so Bluetooth
// takes turns (longer turns while the town shows, short ones in the aquarium).
// The town, tank and sky live in memory only. Flash keeps just two counts of devices
// ever met (Preferences "games", keys "rw_wifi_met" and "rw_ble_met"; the
// Bluetooth count starts from the old Bluetooth crowd's "crowd_met"), saved at
// most once a minute and on leaving; never addresses or names.
// One seed for Sprig's garden per 10 new devices met.

#include <Preferences.h>
#include <new>
#include <time.h>
#include "games.h"
#include "display.h"
#include "settings.h"
#include "scan_wifi.h"
#include "scan_ble.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_PANEL = rgb(28, 32, 66), C_TEXT = rgb(222, 222, 238), C_DIM = rgb(115, 118, 150);
constexpr uint16_t C_GOLD = rgb(255, 210, 60), C_LIGHT = rgb(255, 225, 120);

constexpr int TOP = 18;
constexpr uint32_t SCAN_MS = 2000;      // how often we look at the scanners' tables
constexpr uint32_t SAVE_MS = 60000;     // save the counts at most this often
constexpr uint32_t CAPTION_MS = 6000;
constexpr uint32_t LIT_MS = 20000;      // heard this recently: "here now"
constexpr uint32_t SLIDE_MS = 250;      // view change
constexpr uint32_t BANNER_MS = 3500;
constexpr uint32_t ARRIVAL_MS = 5000;   // how long a newcomer sparkles
constexpr uint32_t INTRO_MS = 4000;
constexpr uint32_t DIARY_MS = 600000;   // a weather diary sample every 10 minutes

#ifdef HOMEWATCH_PC
constexpr bool SHARED_RADIO = false;  // the PC has separate WiFi and Bluetooth radios
#else
constexpr bool SHARED_RADIO = true;
#endif

enum View : uint8_t { VIEW_TOWN, VIEW_AQUARIUM, VIEW_WEATHER, VIEW_SKY, VIEW_COUNT };
const char *const VIEW_LOG[VIEW_COUNT] = {"town (Bluetooth)", "aquarium (WiFi)", "weather", "night sky"};
const uint16_t VIEW_ACCENT[VIEW_COUNT] = {rgb(255, 200, 110), rgb(90, 200, 240), rgb(150, 220, 120), rgb(190, 170, 255)};

uint32_t mix(uint32_t h) {
  h ^= h >> 16;
  h *= 0x7feb352dU;
  h ^= h >> 15;
  h *= 0x846ca68bU;
  h ^= h >> 16;
  return h;
}
uint32_t fnv(const uint8_t *p, size_t n, uint32_t h = 2166136261u) {
  for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
  return h;
}
float frand(uint32_t h) { return (h & 0xFFFF) / 65535.0f; }  // 0..1 from a hash
uint16_t dim(uint16_t c) { return (c >> 1) & 0x7BEF; }
// t = 0: a, t = 255: b
uint16_t blend(uint16_t a, uint16_t b, int t) {
  t = constrain(t, 0, 255);
  int ar = a >> 11, ag = (a >> 5) & 63, ab = a & 31, br = b >> 11, bg = (b >> 5) & 63, bb = b & 31;
  int r = ar + (br - ar) * t / 255, g = ag + (bg - ag) * t / 255, bl = ab + (bb - ab) * t / 255;
  return (uint16_t)((r << 11) | (g << 5) | bl);
}
bool recent(uint32_t now, uint32_t ms, uint32_t within) {  // ms was within the last `within` ms
  return ms && (int32_t)(now - ms) < (int32_t)within;    // (a scanner task can stamp a moment after `now`)
}
float signalWeight(int rssi) { return constrain((rssi + 95) / 45.0f, 0.2f, 1.0f); }
const char *bandName(uint8_t band) { return band == 6 ? "6 GHz" : band == 5 ? "5 GHz" : "2.4 GHz"; }

void text(const char *t, int x, int y, int font, uint16_t c, uint8_t datum = TC_DATUM) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(datum);
  frame.drawString(t, x, y);
  frame.setTextDatum(TL_DATUM);
}

// ---------------------------------------------------------------- shared state

View view = VIEW_TOWN;
bool sliding = false;
uint32_t slideStart = 0;
uint16_t *prevFrame = nullptr;  // the view we're sliding away from (PSRAM, only if there is some)

uint32_t lastMs = 0, lastDrawMs = 0, lastScanMs = 0, lastSaveMs = 0, enterMs = 0;
uint32_t captionUntil = 0, bannerUntil = 0, introUntil = 0;
View captionView = VIEW_TOWN;
char banner[48];
uint32_t wifiMet = 0, bleMet = 0, metThisVisit = 0;
bool dirty = false;
int heardWifi = 0, heardBle = 0;  // in the latest look
ApInfo *aps = nullptr;            // scanner snapshots (allocated in enter, freed in leave)
BleInfo *devs = nullptr;
bool bleOn = false;               // we hold the Bluetooth scanner right now
uint32_t turnMs = 0;

// Arrivals in the current look, for one banner and one log line.
int arrWifi = 0, arrBle = 0;
char arrLog[80];
// Birds flying over the weather, one per recent arrival.
constexpr int BIRDS = 4;
uint32_t birdMs[BIRDS];
uint8_t birdY[BIRDS];
int birdNext = 0;

// ---------------------------------------------------------------- stars (every device met this session)

constexpr int MAX_STARS = 256, MAX_LINKS = 128, LINK_MIN = 10;  // linked after 10 looks together (~20 s)
struct Star {
  uint32_t key;     // fingerprint of the address (memory only); lowest bit set = WiFi
  uint32_t lastMs;  // last heard
  uint32_t bornMs;  // met
};
Star stars[MAX_STARS];  // 3 KB
int starCount = 0;
struct Link {
  uint8_t a, b, n;  // star indices, looks seen together
};
Link links[MAX_LINKS];
int linkCount = 0;
float skyRot = 0;
bool skyTurning = false;
uint32_t newestStarMs = 0, newestStarKey = 0;

uint32_t wifiKey(const uint8_t *bssid) { return fnv(bssid, 6, 0xA0A1u) | 1u; }
uint32_t bleKey(const BleInfo &d) { return fnv(d.addr, 6, 0x7C40Du ^ d.addrType) & ~1u; }

int findStar(uint32_t key) {
  for (int i = 0; i < starCount; i++)
    if (stars[i].key == key) return i;
  return -1;
}

void dropLinks(int s) {
  int kept = 0;
  for (int i = 0; i < linkCount; i++)
    if (links[i].a != s && links[i].b != s) links[kept++] = links[i];
  linkCount = kept;
}

int addStar(uint32_t key, uint32_t now) {
  int k;
  if (starCount < MAX_STARS) {
    k = starCount++;
  } else {  // full: the one quiet for longest makes room
    k = 0;
    for (int i = 1; i < MAX_STARS; i++)
      if ((int32_t)(stars[k].lastMs - stars[i].lastMs) > 0) k = i;
    dropLinks(k);
  }
  stars[k].key = key;
  stars[k].lastMs = now;
  stars[k].bornMs = now;
  newestStarMs = now;
  newestStarKey = key;
  return k;
}

void bumpLink(int a, int b) {
  if (a > b) std::swap(a, b);
  for (int i = 0; i < linkCount; i++)
    if (links[i].a == a && links[i].b == b) {
      if (links[i].n < 255) links[i].n++;
      return;
    }
  int k = linkCount < MAX_LINKS ? linkCount++ : -1;
  if (k < 0) {  // full: replace one barely seen
    for (int i = 0; i < MAX_LINKS; i++)
      if (links[i].n <= 1) { k = i; break; }
    if (k < 0) return;
  }
  links[k] = {(uint8_t)a, (uint8_t)b, 1};
}

// The sky is a tilted dome: each star sits on an ellipse around the pole.
constexpr float SKY_CX = 160, SKY_CY = 84, SKY_A = 175, SKY_B = 74;
void starXY(uint32_t key, float rot, int &x, int &y) {
  uint32_t m = mix(key ^ 0x51A2u);
  float ang = frand(m) * 6.2831853f + rot, rad = sqrtf(frand(m >> 16));
  x = (int)(SKY_CX + cosf(ang) * rad * SKY_A);
  y = (int)(SKY_CY + sinf(ang) * rad * SKY_B);
}

// Stars heard in this look that are close in the sky: each one links to its
// nearest such neighbour; pairs that keep turning up together become lines.
void linkStars(uint32_t now) {
  constexpr int MAXH = 64;
  uint8_t idx[MAXH];
  int16_t xs[MAXH], ys[MAXH];
  int n = 0;
  for (int i = 0; i < starCount && n < MAXH; i++)
    if (recent(now, stars[i].lastMs, 5000)) {
      int x, y;
      starXY(stars[i].key, 0, x, y);
      idx[n] = (uint8_t)i, xs[n] = (int16_t)x, ys[n] = (int16_t)y, n++;
    }
  int8_t nearest[MAXH];
  for (int i = 0; i < n; i++) {
    int best = -1, bestD = 36 * 36;
    for (int j = 0; j < n; j++) {
      int dx = xs[i] - xs[j], dy = ys[i] - ys[j], d = dx * dx + dy * dy;
      if (j != i && d < bestD) bestD = d, best = j;
    }
    nearest[i] = (int8_t)best;
  }
  for (int i = 0; i < n; i++) {
    int j = nearest[i];
    if (j < 0 || (nearest[j] == i && j < i)) continue;  // a pair that picked each other counts once
    bumpLink(idx[i], idx[j]);
  }
}

// ---------------------------------------------------------------- the town (Bluetooth)

constexpr int GROUND_Y = 136, SLOT_W = 26, MAX_RES = 140;
enum Kind : uint8_t { KIND_HOUSE, KIND_PERSON, KIND_TREE, KIND_LAMP };
const char *const KIND_NAME[4] = {"a house", "a person", "a tree", "a street lamp"};

struct Resident {
  uint32_t h;       // fingerprint of the address (memory only)
  uint32_t lastMs;  // last heard
  uint8_t kind, look;
};
Resident town[MAX_RES];  // under 2 KB
int residents = 0;
float scrollX = 0, scrollTarget = 0;
uint32_t lastUserScrollMs = 0;

// The newest arrival, for its caption (memory only).
char newestName[24];
const char *newestMaker = nullptr;
int8_t newestRssi = 0;
uint32_t newestMs = 0, newestH = 0;

bool nameHas(const char *lower, const char *const *words, int n) {
  for (int i = 0; i < n; i++)
    if (strstr(lower, words[i])) return true;
  return false;
}

Kind kindOf(const BleInfo &d) {
  if (d.tracker != TRACKER_NONE) return KIND_LAMP;
  char lower[24];
  size_t i = 0;
  for (; d.name[i] && i < sizeof lower - 1; i++) lower[i] = (char)tolower((unsigned char)d.name[i]);
  lower[i] = 0;
  static const char *const AUDIO[] = {"bud", "pod", "ear", "head", "audio", "sound", "speak", "bass", "tv", "pc", "laptop"};
  static const char *const PHONE[] = {"phone", "galaxy", "pixel", "mobile", "watch", "band", "fit"};
  if (lower[0]) {
    if (nameHas(lower, PHONE, sizeof PHONE / sizeof *PHONE)) return KIND_PERSON;
    if (nameHas(lower, AUDIO, sizeof AUDIO / sizeof *AUDIO)) return KIND_HOUSE;
  }
  switch (d.company) {
    case 0x004C: case 0x0075: case 0x00E0: case 0x0087: case 0x0157: case 0x038F:
      return KIND_PERSON;  // phone and watch makers: most of what they advertise walks around in a pocket
    case 0x0006: return KIND_HOUSE;  // Windows PCs announcing themselves
    case 0x02E5: case 0x0059: return KIND_LAMP;  // little gadget chips
    default: return KIND_TREE;
  }
}

int findResident(uint32_t h) {
  for (int i = 0; i < residents; i++)
    if (town[i].h == h) return i;
  return -1;
}

int maxScroll() { return max(0, 12 + residents * SLOT_W - SCREEN_W); }

void moveIn(const BleInfo &d, uint32_t h, uint32_t now) {
  if (residents >= MAX_RES) {  // full: the oldest resident moves away
    memmove(town, town + 1, (MAX_RES - 1) * sizeof(Resident));
    residents--;
  }
  Resident &r = town[residents++];
  r.h = h;
  r.lastMs = d.lastSeenMs;
  r.kind = kindOf(d);
  r.look = (uint8_t)(mix(h) >> 24);
  newestH = h;
  newestMs = now;
  newestRssi = (int8_t)lroundf(d.rssiAvg);
  newestMaker = d.tracker != TRACKER_NONE ? trackerName(d.tracker) : bleMakerName(d.company);
  if (d.name[0]) printableCopy(newestName, sizeof newestName, d.name);
  else newestName[0] = 0;
  if (now - lastUserScrollMs > 15000) scrollTarget = maxScroll();  // follow the newcomers unless you're looking around
  snprintf(banner, sizeof banner, "New: %s moved into town", KIND_NAME[r.kind]);
  snprintf(arrLog, sizeof arrLog, "%s moved into town (%d in town)", KIND_NAME[r.kind], residents);
}

bool lit(const Resident &r, uint32_t now) { return recent(now, r.lastMs, LIT_MS); }

uint16_t lookColour(uint8_t look) {
  static const uint16_t C[8] = {rgb(220, 120, 100), rgb(120, 170, 230), rgb(230, 200, 120), rgb(150, 210, 140),
                                rgb(200, 140, 220), rgb(240, 160, 90), rgb(160, 160, 180), rgb(110, 200, 200)};
  return C[look & 7];
}

// Each resident drawn with its base centred at (cx, GROUND_Y).
void drawResident(const Resident &r, int cx, uint32_t now, int idx) {
  bool on = lit(r, now);
  uint16_t c = on ? lookColour(r.look) : dim(lookColour(r.look));
  int g = GROUND_Y;
  float t = now / 1000.0f + idx * 0.7f;
  switch (r.kind) {
    case KIND_HOUSE: {
      int w = 18 + (r.look >> 6) * 2, h = 14 + ((r.look >> 3) & 3) * 3;
      int x = cx - w / 2, y = g - h;
      frame.fillRect(x, y, w, h, c);
      uint16_t roof = on ? rgb(170, 70, 60) : rgb(70, 40, 40);
      frame.fillTriangle(x - 2, y, x + w + 1, y, cx, y - 8 - (r.look & 3), roof);
      bool flick = on && ((now / 700 + idx) % 11 == 0);
      uint16_t win = on && !flick ? C_LIGHT : rgb(30, 30, 45);
      frame.fillRect(x + 3, y + 3, 4, 4, win);
      frame.fillRect(x + w - 7, y + 3, 4, 4, win);
      frame.fillRect(cx - 2, g - 6, 4, 6, on ? rgb(90, 60, 40) : rgb(40, 30, 25));
      if (on && (r.look & 16)) {  // a chimney puffing smoke
        frame.fillRect(x + w - 6, y - 7, 3, 5, roof);
        int puff = (int)fmodf(t * 6, 12);
        frame.fillCircle(x + w - 5 + puff / 3, y - 9 - puff, 1 + puff / 5, rgb(150, 150, 160));
      }
      break;
    }
    case KIND_PERSON: {
      int off = on ? (int)(sinf(t * 0.8f) * 6) : 0;
      int x = cx + off, step = on ? (int)(now / 200 + idx) % 2 : 0;
      uint16_t skin = on ? rgb(245, 215, 185) : rgb(110, 100, 95);
      frame.drawLine(x, g - 5, x - 2 + step * 4 - (step ? 2 : 0), g, on ? C_TEXT : C_DIM);  // legs
      frame.drawLine(x, g - 5, x + 2 - step * 4 + (step ? 2 : 0), g, on ? C_TEXT : C_DIM);
      frame.fillRect(x - 2, g - 12, 5, 7, c);  // body
      frame.fillCircle(x, g - 15, 3, skin);
      if (r.look & 32) frame.fillRect(x - 3, g - 19, 7, 2, dim(c));  // a hat
      if (!on) {
        frame.setTextFont(1);
        frame.setTextColor(C_DIM);
        frame.drawString("z", x + 4, g - 24 - (int)(now / 600 % 3));
      }
      break;
    }
    case KIND_TREE: {
      int sway = on ? (int)(sinf(t * 1.3f) * 2) : 0;
      int h = 10 + ((r.look >> 2) & 3) * 3;
      frame.fillRect(cx - 1, g - h, 3, h, on ? rgb(110, 75, 45) : rgb(55, 40, 30));
      uint16_t leaf = on ? rgb(70, 170 + (r.look & 63), 80) : rgb(35, 70, 45);
      int rr = 6 + (r.look & 3);
      frame.fillCircle(cx + sway, g - h - rr + 3, rr, leaf);
      frame.fillCircle(cx - 4 + sway, g - h - 1, rr - 2, leaf);
      frame.fillCircle(cx + 4 + sway, g - h - 1, rr - 2, leaf);
      if (on && (r.look & 8)) frame.fillCircle(cx + 2 + sway, g - h - rr, 1, rgb(230, 80, 80));  // fruit
      break;
    }
    default: {  // street lamp
      frame.drawFastVLine(cx, g - 26, 26, on ? rgb(150, 150, 165) : rgb(70, 70, 80));
      frame.drawFastHLine(cx, g - 26, 5, on ? rgb(150, 150, 165) : rgb(70, 70, 80));
      if (on) {
        int glow = 5 + (int)(sinf(t * 2) * 1.5f);
        frame.drawCircle(cx + 5, g - 23, glow, dim(C_LIGHT));
        frame.fillCircle(cx + 5, g - 23, 2, C_LIGHT);
      } else {
        frame.fillCircle(cx + 5, g - 23, 2, rgb(60, 60, 70));
      }
      break;
    }
  }
}

int townHere(uint32_t now) {
  int here = 0;
  for (int i = 0; i < residents; i++) here += lit(town[i], now);
  return here;
}

void drawTown(uint32_t now) {
  constexpr uint16_t SKY = rgb(18, 22, 52);
  frame.fillSprite(SKY);
  for (int i = 0; i < 28; i++) {  // twinkling stars and a moon, drifting slowly with the scroll
    uint32_t s = fnv((const uint8_t *)&i, sizeof i);
    int x = (int)((s % 600) - scrollX * 0.2f) % SCREEN_W;
    if (x < 0) x += SCREEN_W;
    int y = TOP + 4 + (s >> 10) % 70;
    bool tw = ((now / 400) + i) % 9 == 0;
    frame.drawPixel(x, y, tw ? C_DIM : C_TEXT);
  }
  frame.fillCircle(270, 42, 10, rgb(235, 232, 210));
  frame.fillCircle(275, 38, 9, SKY);
  frame.fillRect(0, GROUND_Y, SCREEN_W, SCREEN_H - GROUND_Y, rgb(44, 70, 48));
  frame.fillRect(0, GROUND_Y + 12, SCREEN_W, 10, rgb(70, 70, 82));
  for (int x = -((int)scrollX % 20); x < SCREEN_W; x += 20) frame.drawFastHLine(x, GROUND_Y + 17, 8, C_DIM);

  int first = max(0, ((int)scrollX - 12) / SLOT_W - 1);
  for (int i = first; i < residents; i++) {
    int cx = 12 + i * SLOT_W + SLOT_W / 2 - (int)scrollX;
    if (cx > SCREEN_W + SLOT_W) break;
    drawResident(town[i], cx, now, i);
    bool mark = town[i].h == newestH && ((now < captionUntil && captionView == VIEW_TOWN) || recent(now, newestMs, ARRIVAL_MS));
    if (mark) frame.fillTriangle(cx, GROUND_Y - 34, cx - 4, GROUND_Y - 40, cx + 4, GROUND_Y - 40, C_GOLD);
  }
  if (!residents) {
    text("Listening for Bluetooth neighbours...", SCREEN_W / 2, 70, 2, C_DIM);
    if (!devs) text("(not enough memory for the scanner)", SCREEN_W / 2, 90, 2, TFT_RED);
  }
}

// ---------------------------------------------------------------- the aquarium (WiFi)

constexpr int MAX_FISH = 40, TANK_W = 520, PLANTS = 7, SAND_Y = 150;
enum : uint8_t { FISH_HIDDEN = 1, FISH_NEW = 2 };
struct Fish {
  uint32_t key, lastMs, bornMs, goneMs;  // goneMs: no longer heard at all (fading out), 0 = still around
  float depth;                           // 0 = front (strong) .. 1 = far back (weak), eased
  int8_t rssi;
  uint8_t ch, band, flags;
};
Fish fish[MAX_FISH];  // under 1.2 KB
int fishCount = 0;
float camX = 0;
int followRank = -1;  // -1: look around freely; 0 = the newest fish, 1 = the one before...
uint32_t followKey = 0;

// The newest fish, for its caption (memory only).
char newestSsid[33];
uint8_t newestFishCh = 0, newestFishBand = 2;
int8_t newestFishRssi = 0;
bool newestFishHidden = false;
uint32_t newestFishMs = 0, newestFishKey = 0;

int findFish(uint32_t key) {
  for (int i = 0; i < fishCount; i++)
    if (fish[i].key == key) return i;
  return -1;
}
float depthFor(int rssi) { return constrain((-45 - rssi) / 45.0f, 0.0f, 1.0f); }
int aliveFish() {
  int n = 0;
  for (int i = 0; i < fishCount; i++) n += fish[i].goneMs == 0;
  return n;
}

void addFish(const ApInfo &a, uint32_t key, bool newSpecies, uint32_t now) {
  int k = fishCount < MAX_FISH ? fishCount++ : -1;
  if (k < 0) {  // full: a fading or long-quiet fish makes room
    for (int i = 0; i < MAX_FISH; i++) {
      bool quiet = fish[i].goneMs || !recent(now, fish[i].lastMs, 20000);
      if (quiet && (k < 0 || (int32_t)(fish[k].lastMs - fish[i].lastMs) > 0)) k = i;
    }
    if (k < 0) return;
  }
  Fish &f = fish[k];
  f.key = key;
  f.lastMs = a.lastSeenMs;
  f.bornMs = now;
  f.goneMs = 0;
  f.rssi = a.rssi;
  f.depth = depthFor(a.rssi);
  f.ch = a.channel;
  f.band = a.band;
  f.flags = (a.ssid[0] ? 0 : FISH_HIDDEN) | (newSpecies ? FISH_NEW : 0);
  if (newSpecies) {
    newestFishKey = key;
    newestFishMs = now;
    newestFishCh = a.channel;
    newestFishBand = a.band;
    newestFishRssi = a.rssi;
    newestFishHidden = !a.ssid[0];
    printableCopy(newestSsid, sizeof newestSsid, a.ssid);
  }
}

uint16_t fishColour(const Fish &f) {
  static const uint16_t WARM[6] = {rgb(255, 120, 90), rgb(255, 160, 60), rgb(250, 210, 70),
                                   rgb(255, 150, 130), rgb(250, 120, 170), rgb(240, 90, 60)};
  static const uint16_t COOL[6] = {rgb(70, 200, 210), rgb(100, 170, 255), rgb(60, 130, 240),
                                   rgb(120, 230, 200), rgb(150, 220, 255), rgb(90, 220, 140)};
  static const uint16_t VIOLET[4] = {rgb(180, 120, 255), rgb(220, 150, 255), rgb(240, 110, 220), rgb(160, 150, 240)};
  if (f.band == 6) return VIOLET[(f.ch / 4) % 4];
  if (f.band == 5) return COOL[(f.ch / 4) % 6];
  return WARM[f.ch % 6];
}

int plantX(int i) { return 40 + i * 74; }
constexpr float PLANT_PARALLAX = 0.8f;

// Where a fish is in the tank (map x, screen y), and which way it faces.
void fishPos(const Fish &f, float t, float &x, float &y, bool &right) {
  uint32_t m = mix(f.key);
  float phase = ((m >> 20) & 255) / 40.0f;
  if (f.flags & FISH_HIDDEN) {  // shy: lurks behind a plant, peeking out now and then
    float s = t * 0.35f + phase;
    x = plantX(m % PLANTS) + sinf(s) * 8;
    y = 118 + (m >> 8) % 22 + sinf(t * 0.7f + phase) * 2;
    right = cosf(s) > 0;
    return;
  }
  float centre = 40 + (m % (TANK_W - 80)), amp = 25 + (m >> 8) % 90, w = 0.06f + ((m >> 16) & 15) * 0.012f;
  float s = t * w + phase;
  x = centre + amp * sinf(s);
  right = cosf(s) > 0;
  y = 34 + (m >> 4) % 100 + sinf(t * 0.9f + phase) * 3;
}

float fishParallax(const Fish &f) { return (f.flags & FISH_HIDDEN) ? PLANT_PARALLAX : 1.0f - 0.5f * f.depth; }

// 0 = vivid .. 255 = invisible
int fishFade(const Fish &f, uint32_t now) {
  float fade = 0.6f * f.depth;  // far back: fainter
  if (f.goneMs) fade = max(fade, 0.6f) + 0.4f * min(1.0f, (now - f.goneMs) / 2500.0f);
  else {
    int32_t quiet = (int32_t)(now - f.lastMs);
    if (quiet > 20000) fade = max(fade, min(0.85f, 0.3f + (quiet - 20000) / 40000.0f * 0.55f));
  }
  uint32_t age = now - f.bornMs;
  if (age < 1000) fade = max(fade, 1.0f - age / 1000.0f);  // fades in
  return (int)(min(fade, 1.0f) * 255);
}

void drawFish(const Fish &f, int x, int y, bool right, uint16_t water, uint32_t now, float t) {
  int fade = fishFade(f, now);
  if (fade >= 250) return;
  int len = 5 + (int)((1.0f - f.depth) * 11);
  int hgt = max(2, len * 55 / 100), dir = right ? 1 : -1;
  uint16_t base = fishColour(f), c = blend(base, water, fade), dark = blend(dim(base), water, fade);
  int wag = (int)(sinf(t * 6 + (f.key & 63)) * hgt * 0.4f);
  int tx = x - dir * len;
  frame.fillTriangle(tx + dir * 2, y, tx - dir * len * 6 / 10, y - hgt + wag, tx - dir * len * 6 / 10, y + hgt + wag, dark);
  if (f.band == 6) frame.fillTriangle(x - dir * len / 2, y - hgt + 1, x + dir * len / 4, y - hgt + 1, x - dir * len / 3, y - hgt - len / 2, dark);
  frame.fillEllipse(x, y, len, hgt, c);
  if (f.band == 5) {  // 5 GHz: spots
    for (int k = 0; k < 1 + f.ch % 3; k++) frame.fillCircle(x - dir * (len / 3 - k * len / 3), y + (k & 1 ? -hgt / 3 : hgt / 4), max(1, len / 7), dark);
  } else if (f.band != 6) {  // 2.4 GHz: stripes, one to three by channel
    int n = 1 + f.ch % 3;
    for (int k = 0; k < n; k++) frame.drawFastVLine(x - dir * (len / 4 - k * len / 3) , y - hgt + 2, 2 * hgt - 3, dark);
  }
  int ex = x + dir * len * 6 / 10, ey = y - hgt / 4;
  frame.fillCircle(ex, ey, max(1, len / 6), blend(TFT_WHITE, water, fade));
  frame.drawPixel(ex + dir, ey, blend(rgb(20, 20, 30), water, fade));
  if ((f.flags & FISH_NEW) && recent(now, f.bornMs, ARRIVAL_MS)) {  // a new species: a little flourish
    float a0 = t * 4;
    for (int k = 0; k < 6; k++) {
      float a = a0 + k * 1.047f;
      frame.fillCircle(x + (int)(cosf(a) * (len + 7)), y + (int)(sinf(a) * (hgt + 7)), 1, C_GOLD);
    }
    text("new species!", x, max(TOP + 2, y - hgt - 18), 1, C_GOLD);
  }
}

void drawPlant(int i, int sx, float t) {
  int h = 5 + (int)(mix(i * 77 + 3) % 4);
  uint16_t c1 = rgb(40, 150, 90), c2 = rgb(60, 180, 100);
  for (int side = -1; side <= 1; side += 2)
    for (int k = 0; k < h; k++) {
      int x = sx + side * 4 + (int)(sinf(t * 1.1f + k * 0.6f + i + side) * k * 1.1f);
      int y = SAND_Y - 3 - k * 7;
      frame.fillEllipse(x, y, 4, 6, (k + side) & 1 ? c1 : c2);
    }
}

void drawAquarium(uint32_t now) {
  float t = now / 1000.0f;
  const uint16_t TOPC = rgb(34, 100, 150), BOTC = rgb(10, 34, 70);
  for (int b = 0; b < 8; b++) {  // water, lighter near the surface
    int y0 = TOP + b * (SAND_Y - TOP) / 8, y1 = TOP + (b + 1) * (SAND_Y - TOP) / 8;
    frame.fillRect(0, y0, SCREEN_W, y1 - y0, blend(TOPC, BOTC, b * 255 / 7));
  }
  for (int k = 0; k < 3; k++) {  // light rays from the surface
    int x = (int)(60 + k * 110 - camX * 0.3f) % (SCREEN_W + 60);
    if (x < -30) x += SCREEN_W + 60;
    frame.fillTriangle(x, TOP, x + 26, TOP, x - 30 + (int)(sinf(t * 0.3f + k) * 10), SAND_Y, blend(TOPC, BOTC, 60));
  }
  uint16_t water = blend(TOPC, BOTC, 128);

  // Far fish first, then the shy ones, the plants, and the near fish in front.
  for (int pass = 0; pass < 3; pass++) {
    if (pass == 2) {
      for (int i = 0; i < PLANTS; i++) {
        int sx = plantX(i) - (int)(camX * PLANT_PARALLAX);
        if (sx > -20 && sx < SCREEN_W + 20) drawPlant(i, sx, t);
      }
    }
    for (int i = 0; i < fishCount; i++) {
      const Fish &f = fish[i];
      bool hidden = f.flags & FISH_HIDDEN;
      int want = hidden ? 1 : f.depth > 0.5f ? 0 : 2;
      if (want != pass) continue;
      float x, y;
      bool right;
      fishPos(f, t, x, y, right);
      int sx = (int)(x - camX * fishParallax(f));
      if (sx < -30 || sx > SCREEN_W + 30) continue;
      drawFish(f, sx, (int)y, right, water, now, t);
      bool ring = (followRank >= 0 && f.key == followKey) || (now < captionUntil && captionView == VIEW_AQUARIUM && f.key == newestFishKey);
      if (ring) {
        int len = 5 + (int)((1.0f - f.depth) * 11);
        frame.drawEllipse(sx, (int)y, len + 6, len * 55 / 100 + 6, C_GOLD);
        char s[24];
        snprintf(s, sizeof s, "ch %d, %d dBm", f.ch, f.rssi);
        text(s, sx, (int)y + len / 2 + 9, 1, C_GOLD);
      }
    }
  }
  for (int i = 0; i < 14; i++) {  // bubbles
    uint32_t m = mix(i * 131 + 7);
    float speed = 14 + (m >> 8) % 20;
    int y = SAND_Y - (int)fmodf(t * speed + (m >> 16) % 130, (float)(SAND_Y - TOP));
    int x = (int)(m % SCREEN_W) + (int)(sinf(t * 2 + i) * 3);
    frame.drawCircle(x, y, 1 + (m >> 4) % 2, rgb(150, 210, 240));
  }
  frame.fillRect(0, SAND_Y, SCREEN_W, SCREEN_H - SAND_Y, rgb(176, 156, 108));  // sand and pebbles
  for (int i = 0; i < 18; i++) {
    uint32_t m = mix(i * 59 + 1);
    int x = (int)((m % (TANK_W + 40)) - camX) ;
    if (x < -4 || x > SCREEN_W + 4) continue;
    frame.fillEllipse(x, SAND_Y + 4 + (m >> 12) % 14, 2 + (m >> 8) % 3, 1 + (m >> 10) % 2, (m & 1) ? rgb(130, 120, 100) : rgb(200, 185, 150));
  }
  if (!aliveFish()) {
    text("Listening for WiFi networks...", SCREEN_W / 2, 70, 2, rgb(170, 210, 230));
    if (!aps) text("(not enough memory for the scanner)", SCREEN_W / 2, 90, 2, TFT_RED);
  }
}

// The fish to follow: the newest by arrival, rank 0 first.
uint32_t fishByRank(int rank) {
  uint32_t lastBorn = 0xFFFFFFFFu, key = 0;
  bool anyBefore = false;
  for (int r = 0; r <= rank; r++) {
    int best = -1;
    for (int i = 0; i < fishCount; i++) {
      if (fish[i].goneMs) continue;
      if (anyBefore && (int32_t)(fish[i].bornMs - lastBorn) >= 0) continue;
      if (best < 0 || (int32_t)(fish[i].bornMs - fish[best].bornMs) > 0) best = i;
    }
    if (best < 0) return 0;
    key = fish[best].key;
    lastBorn = fish[best].bornMs;
    anyBefore = true;
  }
  return key;
}

// ---------------------------------------------------------------- the weather

constexpr int LEVELS = 5, DIARY_N = 36;  // 36 samples x 10 min = 6 hours
const char *const COND[LEVELS] = {"Sunny", "A few clouds", "Cloudy", "Rain", "Thunderstorm"};
const char *const COND_LOG[LEVELS] = {"sunny", "a few clouds", "cloudy", "rain", "a thunderstorm"};
const float LEVEL_AT[LEVELS - 1] = {6, 15, 30, 50};  // how busy (weighted devices heard) each step up needs
const uint16_t LEVEL_C[LEVELS] = {rgb(250, 210, 70), rgb(150, 200, 240), rgb(160, 165, 180), rgb(90, 130, 220), rgb(170, 110, 230)};
float busyNow = 0, busySmooth = -1;
int level = 0;
uint8_t diaryBusy[DIARY_N];
uint32_t diaryMs[DIARY_N];
int diaryCount = 0, diaryHead = 0;
uint32_t lastDiaryMs = 0;
float peakBusy = 0;
uint32_t peakMs = 0;
time_t peakLocal = 0;
long peakDay = -1;
bool diaryOpen = false;

int levelOf(float busy) {
  int l = 0;
  while (l < LEVELS - 1 && busy >= LEVEL_AT[l]) l++;
  return l;
}

bool clockKnown() { return time(nullptr) > 1767225600; }  // after 2026-01-01
time_t localNow() { return time(nullptr) + tzOffsetSeconds(); }

void updateWeather(uint32_t now) {
  busySmooth = busySmooth < 0 ? busyNow : busySmooth + (busyNow - busySmooth) * 0.25f;
  int up = levelOf(busySmooth - 1.5f), down = levelOf(busySmooth + 1.5f);  // a little stickiness
  int was = level;
  if (up > level) level = up;
  else if (down < level) level = down;
  if (level != was) Serial.printf("[screen] Radio City Idle: weather now %s (%d WiFi + %d Bluetooth heard)\n", COND_LOG[level], heardWifi, heardBle);
  long day = clockKnown() ? (long)(localNow() / 86400) : -2;  // without a clock: "today" = since the board started
  if (day != peakDay) peakDay = day, peakBusy = 0, peakMs = 0;
  if (busySmooth > peakBusy) {
    peakBusy = busySmooth;
    peakMs = now;
    peakLocal = clockKnown() ? localNow() : 0;
  }
  bool first = !diaryCount && now - enterMs >= 60000;
  if (first || (diaryCount && now - lastDiaryMs >= DIARY_MS)) {
    lastDiaryMs = now;
    diaryBusy[diaryHead] = (uint8_t)min(255.0f, busySmooth + 0.5f);
    diaryMs[diaryHead] = now;
    diaryHead = (diaryHead + 1) % DIARY_N;
    diaryCount = min(diaryCount + 1, DIARY_N);
    Serial.printf("[screen] Radio City Idle: diary, %s\n", COND_LOG[level]);
  }
}

int diaryAt(int k) { return (diaryHead - diaryCount + k + DIARY_N) % DIARY_N; }  // k = 0 the oldest

void drawCloud(int x, int y, int s, uint16_t c) {
  frame.fillCircle(x, y, s, c);
  frame.fillCircle(x - s, y + s / 3, s * 7 / 10, c);
  frame.fillCircle(x + s, y + s / 4, s * 3 / 4, c);
  frame.fillRoundRect(x - s - s * 6 / 10, y + s / 3, 2 * s + s * 13 / 10, s * 7 / 10, s / 3, c);
}

void drawBolt(int x, int y, int s, uint16_t c) {
  frame.drawLine(x, y, x - s / 2, y + s, c);
  frame.drawLine(x - s / 2, y + s, x + s / 3, y + s, c);
  frame.drawLine(x + s / 3, y + s, x - s / 4, y + 2 * s + s / 2, c);
}

// A tiny weather sign, about 14 px wide, centred on (x, y).
void drawIcon(int x, int y, int lvl) {
  if (lvl <= 1) frame.fillCircle(x - (lvl ? 2 : 0), y - (lvl ? 2 : 0), 4, rgb(250, 210, 70));
  if (lvl >= 1) drawCloud(x + 1, y, 3, lvl >= 3 ? rgb(120, 120, 140) : lvl == 2 ? rgb(190, 190, 200) : TFT_WHITE);
  if (lvl == 3)
    for (int k = -1; k <= 1; k++) frame.drawLine(x + k * 3, y + 5, x + k * 3 - 1, y + 7, rgb(120, 170, 255));
  if (lvl == 4) drawBolt(x + 1, y + 3, 3, C_GOLD);
}

void drawBird(int x, int y, float t, uint16_t c) {
  int flap = (int)(sinf(t * 10) * 3);
  frame.drawLine(x - 5, y - flap, x, y, c);
  frame.drawLine(x, y, x + 5, y - flap, c);
}

void peakText(char *s, size_t n, uint32_t now) {
  if (!peakMs) {
    snprintf(s, n, "Busiest today: not yet");
    return;
  }
  if (peakLocal) {
    struct tm tmv;
    gmtime_r(&peakLocal, &tmv);
    snprintf(s, n, "Busiest today: %s (%d) at %02d:%02d", COND[levelOf(peakBusy)], (int)(peakBusy + 0.5f), tmv.tm_hour, tmv.tm_min);
  } else {
    char ago[16];
    fmtDuration(ago, sizeof ago, (now - peakMs) / 1000);
    snprintf(s, n, "Busiest so far: %s (%d), %s ago", COND[levelOf(peakBusy)], (int)(peakBusy + 0.5f), ago);
  }
}

void drawDiary(uint32_t now) {
  frame.fillRoundRect(8, TOP + 4, SCREEN_W - 16, 126, 6, C_PANEL);
  text("Weather diary: every 10 min, last 6 h", 14, TOP + 6, 2, C_TEXT, TL_DATUM);
  char s[64];
  if (!diaryCount) {
    text("The first entry comes after a minute", SCREEN_W / 2, 64, 2, C_DIM);
    text("of listening, then one every 10 minutes.", SCREEN_W / 2, 82, 2, C_DIM);
  } else {
    int top = 0;
    for (int k = 0; k < diaryCount; k++) top = max(top, (int)diaryBusy[diaryAt(k)]);
    float scale = 58.0f / max(top, 60);
    constexpr int BASE = 112, BW = 8;
    int x0 = SCREEN_W - 14 - diaryCount * BW;
    frame.drawFastHLine(14, BASE, SCREEN_W - 28, C_DIM);
    for (int k = 0; k < diaryCount; k++) {
      int b = diaryBusy[diaryAt(k)], lvl = levelOf(b), h = max(2, (int)(b * scale));
      frame.fillRect(x0 + k * BW + 1, BASE - h, BW - 2, h, LEVEL_C[lvl]);
      if (k == diaryCount - 1 || (diaryCount - 1 - k) % 6 == 0) drawIcon(x0 + k * BW + BW / 2, BASE - h - 9, lvl);
    }
    char ago[16];
    fmtDuration(ago, sizeof ago, (now - diaryMs[diaryAt(0)]) / 1000);
    snprintf(s, sizeof s, "%s ago", ago);
    text(s, x0, BASE + 3, 1, C_DIM, TL_DATUM);
    text("now", SCREEN_W - 14, BASE + 3, 1, C_DIM, TR_DATUM);
  }
  peakText(s, sizeof s, now);
  frame.setTextFont(2);
  frame.setTextColor(C_GOLD);
  drawClipped(s, 14, 128, SCREEN_W - 28);
}

void drawWeather(uint32_t now) {
  float t = now / 1000.0f;
  static const uint16_t SKY_TOP[LEVELS] = {rgb(60, 140, 230), rgb(80, 135, 205), rgb(105, 115, 140), rgb(64, 74, 96), rgb(34, 34, 56)};
  static const uint16_t SKY_BOT[LEVELS] = {rgb(160, 210, 250), rgb(165, 195, 225), rgb(160, 165, 180), rgb(110, 118, 135), rgb(70, 66, 92)};
  bool flash = false;
  int boltX = 0;
  if (level == 4) {  // lightning: a quick flash somewhere in every few seconds
    uint32_t win = now / 3200, m = mix(win * 2654435761u);
    uint32_t at = m % 2600, in = now % 3200;
    flash = in >= at && in < at + 130;
    boltX = 40 + (int)((m >> 12) % 240);
  }
  for (int b = 0; b < 8; b++) {
    int y0 = TOP + b * 120 / 8, y1 = TOP + (b + 1) * 120 / 8;
    uint16_t c = blend(SKY_TOP[level], SKY_BOT[level], b * 255 / 7);
    frame.fillRect(0, y0, SCREEN_W, y1 - y0, flash ? blend(c, rgb(230, 230, 255), 170) : c);
  }
  frame.fillRect(0, TOP + 120, SCREEN_W, SCREEN_H - TOP - 120, SKY_BOT[level]);
  if (level <= 2) {  // the sun, rays turning slowly
    uint16_t sun = level == 2 ? blend(rgb(250, 220, 90), SKY_TOP[level], 140) : rgb(255, 220, 80);
    for (int k = 0; k < 10; k++) {
      float a = t * 0.2f + k * 0.628f;
      frame.drawLine(58 + (int)(cosf(a) * 19), 54 + (int)(sinf(a) * 19), 58 + (int)(cosf(a) * 25), 54 + (int)(sinf(a) * 25), sun);
    }
    frame.fillCircle(58, 54, 15, sun);
  }
  static const uint8_t CLOUDS[LEVELS] = {1, 3, 6, 7, 8};
  static const uint16_t CLOUD_C[LEVELS] = {TFT_WHITE, rgb(245, 245, 250), rgb(200, 202, 212), rgb(130, 134, 150), rgb(78, 76, 98)};
  for (int i = 0; i < CLOUDS[level]; i++) {
    uint32_t m = mix(i * 97 + 11);
    int s = 9 + (m >> 16) % 9 + (level >= 3 ? 3 : 0);
    float speed = 4 + (m >> 8) % 6 + level * 1.5f;
    int x = (int)fmodf((m % 400) + t * speed, (float)(SCREEN_W + 100)) - 50;
    int y = 34 + (int)((m >> 4) % 44) - (level >= 3 ? 6 : 0);
    drawCloud(x, y, s, flash ? rgb(200, 200, 230) : CLOUD_C[level]);
  }
  if (level >= 3) {  // rain
    int drops = level == 3 ? 45 : 80;
    for (int i = 0; i < drops; i++) {
      uint32_t m = mix(i * 53 + 5);
      float fall = 150 + (m >> 20) % 60;
      int y = 50 + (int)fmodf((m >> 8) % 100 + t * fall, 100.0f);
      int x = (int)fmodf((m % SCREEN_W) + t * 25 + (y - 50) * 0.25f, (float)SCREEN_W);
      frame.drawLine(x, y, x - 2, y + 6, rgb(150, 180, 240));
    }
  }
  if (flash) drawBolt(boltX, 60, 24, rgb(255, 250, 200));
  // Hills, a cottage and a windsock that flaps harder as it gets busier.
  uint16_t hill1 = blend(rgb(80, 160, 80), rgb(30, 50, 40), level * 50), hill2 = blend(rgb(60, 130, 70), rgb(24, 40, 32), level * 50);
  frame.fillEllipse(70, 162, 120, 26, hill1);
  frame.fillEllipse(250, 166, 140, 30, hill2);
  frame.fillRect(214, 126, 22, 14, rgb(220, 200, 170));
  frame.fillTriangle(211, 126, 239, 126, 225, 114, rgb(170, 70, 60));
  frame.fillRect(222, 132, 5, 8, rgb(90, 60, 40));
  frame.fillRect(217, 129, 4, 4, level >= 3 ? C_LIGHT : rgb(120, 150, 190));
  frame.drawFastVLine(270, 108, 30, rgb(200, 200, 210));
  float flap = sinf(t * (2 + level * 2)) * (6 - level), droop = 12.0f - level * 3;
  frame.fillTriangle(271, 108, 271, 114, 271 + 22 - (int)(droop * 0.6f), 111 + (int)(droop + flap * 0.4f), rgb(250, 120, 60));
  for (int i = 0; i < BIRDS; i++) {  // a bird for each newcomer
    if (!recent(now, birdMs[i], 6000)) continue;
    float p = (now - birdMs[i]) / 6000.0f;
    drawBird(-10 + (int)(p * (SCREEN_W + 20)), birdY[i] + (int)(sinf(p * 9) * 4), t + i, rgb(40, 40, 50));
  }
  // What it says.
  char s[64];
  text(COND[level], SCREEN_W - 8, TOP + 6, 4, TFT_WHITE, TR_DATUM);
  snprintf(s, sizeof s, "%d WiFi + %d Bluetooth heard", heardWifi, heardBle);
  text(s, SCREEN_W - 8, TOP + 34, 2, TFT_WHITE, TR_DATUM);
  if (diaryOpen) {
    drawDiary(now);
    return;
  }
  peakText(s, sizeof s, now);
  text(s, SCREEN_W - 8, TOP + 52, 1, rgb(240, 240, 250), TR_DATUM);
  // The diary strip: the last two hours.
  frame.fillRoundRect(4, 150, SCREEN_W - 8, 18, 4, rgb(24, 30, 48));
  text(diaryCount ? "diary" : "diary: first entry soon", 10, 155, 1, C_DIM, TL_DATUM);
  for (int k = 0; k < min(diaryCount, 12); k++) drawIcon(SCREEN_W - 16 - k * 21, 158, levelOf(diaryBusy[diaryAt(diaryCount - 1 - k)]));
}

// ---------------------------------------------------------------- the night sky

void drawSky(uint32_t now) {
  float t = now / 1000.0f;
  const uint16_t TOPC = rgb(6, 8, 26), BOTC = rgb(26, 30, 70);
  for (int b = 0; b < 8; b++) {
    int y0 = TOP + b * (SCREEN_H - TOP) / 8, y1 = TOP + (b + 1) * (SCREEN_H - TOP) / 8;
    frame.fillRect(0, y0, SCREEN_W, y1 - y0, blend(TOPC, BOTC, b * 255 / 7));
  }
  // Devices met before this session (or pushed out of memory): filler stars.
  uint32_t total = wifiMet + bleMet;
  int filler = (int)min<uint32_t>(total > (uint32_t)starCount ? total - starCount : 0, 300);
  for (int i = 0; i < filler; i++) {
    int x, y;
    starXY(mix(i * 7919u + 0xF111u), skyRot, x, y);
    if (y > TOP && y < SCREEN_H) frame.drawPixel(x, y, ((i * 37) & 3) ? rgb(80, 86, 120) : rgb(120, 124, 160));
  }
  // Constellations.
  for (int i = 0; i < linkCount; i++) {
    if (links[i].n < LINK_MIN || links[i].a >= starCount || links[i].b >= starCount) continue;
    const Star &a = stars[links[i].a], &b = stars[links[i].b];
    int ax, ay, bx, by;
    starXY(a.key, skyRot, ax, ay);
    starXY(b.key, skyRot, bx, by);
    bool both = recent(now, a.lastMs, LIT_MS) && recent(now, b.lastMs, LIT_MS);
    frame.drawLine(ax, ay, bx, by, both ? rgb(80, 100, 170) : rgb(40, 50, 90));
  }
  // This session's stars: the ones heard right now twinkle.
  for (int i = 0; i < starCount; i++) {
    const Star &s = stars[i];
    int x, y;
    starXY(s.key, skyRot, x, y);
    if (y < TOP - 2 || y > SCREEN_H + 2) continue;
    uint16_t c = (s.key & 1) ? rgb(170, 210, 255) : rgb(255, 225, 160);
    if (recent(now, s.lastMs, LIT_MS)) {
      float tw = 0.5f + 0.5f * sinf(t * (2.0f + (s.key >> 28) * 0.3f) + (s.key & 255));
      uint16_t cc = blend(c, TFT_WHITE, (int)(tw * 200));
      frame.drawPixel(x, y, cc);
      if (tw > 0.35f) {
        uint16_t arm = blend(c, BOTC, 120 - (int)(tw * 100));
        frame.drawPixel(x - 1, y, arm), frame.drawPixel(x + 1, y, arm), frame.drawPixel(x, y - 1, arm), frame.drawPixel(x, y + 1, arm);
      }
      if (tw > 0.9f) frame.drawPixel(x - 2, y, c), frame.drawPixel(x + 2, y, c);
    } else {
      frame.drawPixel(x, y, blend(c, BOTC, 130));
    }
    if (recent(now, s.bornMs, ARRIVAL_MS)) frame.drawCircle(x, y, 3 + (int)((now - s.bornMs) / 300) % 8, C_GOLD);
    if (now < captionUntil && captionView == VIEW_SKY && s.key == newestStarKey) frame.drawCircle(x, y, 6, C_GOLD);
  }
  // The moon and the hills.
  frame.fillCircle(286, 36, 10, rgb(235, 232, 210));
  frame.fillCircle(291, 32, 9, blend(TOPC, BOTC, 40));
  const uint16_t LAND = rgb(10, 14, 22);
  frame.fillEllipse(60, 168, 110, 18, LAND);
  frame.fillEllipse(250, 170, 130, 20, LAND);
  for (int k = 0; k < 5; k++) {
    int x = 20 + k * 67 + (k & 1) * 12, h = 10 + (k * 5) % 9;
    frame.fillTriangle(x - 5, 156, x + 5, 156, x, 156 - h, LAND);
  }
  frame.fillRect(0, 156, SCREEN_W, SCREEN_H - 156, LAND);
  int shining = 0;
  for (int i = 0; i < starCount; i++) shining += recent(now, stars[i].lastMs, LIT_MS);
  char s[64];
  snprintf(s, sizeof s, "%d tonight, %d shining now", starCount, shining);
  text(s, 6, 159, 1, C_DIM, TL_DATUM);
  if (skyTurning) text("turning", SCREEN_W - 6, 159, 1, C_DIM, TR_DATUM);
}

// ---------------------------------------------------------------- listening

void loadMet() {
  Preferences p;
  p.begin("games", true);
  wifiMet = p.getUInt("rw_wifi_met", 0);
  bleMet = p.getUInt("rw_ble_met", 0xFFFFFFFFu);
  if (bleMet == 0xFFFFFFFFu) bleMet = p.getUInt("crowd_met", 0);  // carry on from the Bluetooth crowd
  p.end();
}
void saveMet() {
  Preferences p;
  p.begin("games", false);
  p.putUInt("rw_wifi_met", wifiMet);
  p.putUInt("rw_ble_met", bleMet);
  p.end();
  dirty = false;
}

void arrival(bool wifi, uint32_t now) {
  (wifi ? wifiMet : bleMet)++;
  (wifi ? arrWifi : arrBle)++;
  metThisVisit++;
  dirty = true;
  if ((wifiMet + bleMet) % 10 == 0) gardenAddSeeds(1);
  birdMs[birdNext] = now;
  birdY[birdNext] = (uint8_t)(30 + mix(now + birdNext) % 50);
  birdNext = (birdNext + 1) % BIRDS;
}

void lookWifi(uint32_t now) {
  if (!aps) return;
  int n = wifiScanSnapshot(aps, WIFI_MAX_APS, 60000, false);
  heardWifi = n;
  for (int i = 0; i < n; i++) {
    const ApInfo &a = aps[i];
    busyNow += signalWeight(a.rssi);
    uint32_t key = wifiKey(a.bssid);
    int s = findStar(key);
    bool fresh = s < 0;
    if (fresh) {
      addStar(key, now);
      stars[findStar(key)].lastMs = a.lastSeenMs;
      arrival(true, now);
    } else {
      stars[s].lastMs = a.lastSeenMs;
    }
    int f = findFish(key);
    if (f >= 0) {
      fish[f].lastMs = a.lastSeenMs;
      fish[f].rssi = a.rssi;
      fish[f].goneMs = 0;  // came back
    } else if (i < MAX_FISH || fresh) {  // the strongest ones swim (and every newcomer, if there's room)
      addFish(a, key, fresh, now);
    }
    if (fresh) {
      snprintf(banner, sizeof banner, a.ssid[0] ? "New species: a fish on ch %d" : "New species: a shy fish on ch %d", a.channel);
      snprintf(arrLog, sizeof arrLog, "a new fish, ch %d %s%s (%d fish)", a.channel, bandName(a.band), a.ssid[0] ? "" : ", hidden",
               aliveFish());
    }
  }
  // Fish no longer heard at all fade out, then leave.
  for (int i = 0; i < fishCount; i++) {
    bool listed = false;
    for (int j = 0; j < n && !listed; j++) listed = wifiKey(aps[j].bssid) == fish[i].key;
    if (!listed && !fish[i].goneMs) fish[i].goneMs = now;
  }
}

void lookBle(uint32_t now) {
  if (!devs) return;
  int n = bleScanSnapshot(devs, BLE_MAX_DEVICES, 30000, false);
  heardBle = n;
  for (int i = 0; i < n; i++) {
    const BleInfo &d = devs[i];
    busyNow += signalWeight((int)lroundf(d.rssiAvg));
    uint32_t key = bleKey(d);
    int s = findStar(key);
    if (s >= 0) {
      stars[s].lastMs = d.lastSeenMs;
      int k = findResident(key);
      if (k >= 0) town[k].lastMs = d.lastSeenMs;
    } else if (d.adverts >= 2) {  // heard more than a single blip
      stars[addStar(key, now)].lastMs = d.lastSeenMs;
      arrival(false, now);
      moveIn(d, key, now);
    }
  }
}

void look(uint32_t now) {
  arrWifi = arrBle = 0;
  busyNow = 0;
  lookWifi(now);
  lookBle(now);
  updateWeather(now);
  linkStars(now);
  int arr = arrWifi + arrBle;
  if (arr) {
    if (arr > 1) {
      snprintf(banner, sizeof banner, "%d newcomers: %d WiFi, %d Bluetooth", arr, arrWifi, arrBle);
      Serial.printf("[screen] Radio City Idle: %d newcomers (%d WiFi, %d Bluetooth; %d in town, %d fish), %lu met in all\n", arr, arrWifi,
                    arrBle, residents, aliveFish(), (unsigned long)(wifiMet + bleMet));
    } else {
      Serial.printf("[screen] Radio City Idle: %s, %lu met in all\n", arrLog, (unsigned long)(wifiMet + bleMet));
    }
    bannerUntil = now + BANNER_MS;
  }
  // Remove fish that have finished fading out.
  int kept = 0;
  for (int i = 0; i < fishCount; i++)
    if (!fish[i].goneMs || now - fish[i].goneMs < 2500) fish[kept++] = fish[i];
  fishCount = kept;
}

// On the board WiFi and Bluetooth share one radio, and Bluetooth scanning takes
// most of it: so Bluetooth takes turns, longer while the town shows, short ones
// in the aquarium (one WiFi sweep takes about 3.5 s). Both stay fresh in every view.
uint32_t turnLength(bool ble) {
  switch (view) {
    case VIEW_TOWN: return ble ? 16000 : 5000;
    case VIEW_AQUARIUM: return ble ? 4000 : 12000;
    default: return 8000;
  }
}
void radioTurns(uint32_t now) {
  if (!SHARED_RADIO || now - turnMs < turnLength(bleOn)) return;
  bleOn = !bleOn;
  if (bleOn) bleScanAcquire();
  else bleScanRelease();
  turnMs = now;
}

// ---------------------------------------------------------------- the screen

void drawTopBar(uint32_t now) {
  frame.fillRect(0, 0, SCREEN_W, TOP, C_PANEL);
  char s[64];
  switch (view) {
    case VIEW_TOWN: snprintf(s, sizeof s, "Town   %d here, %d in town", townHere(now), residents); break;
    case VIEW_AQUARIUM: snprintf(s, sizeof s, "Aquarium   %d fish", aliveFish()); break;
    case VIEW_WEATHER: snprintf(s, sizeof s, "Weather   %s", COND[level]); break;
    default: snprintf(s, sizeof s, "Night sky   %lu stars", (unsigned long)(wifiMet + bleMet)); break;
  }
  frame.setTextFont(2);
  frame.setTextColor(C_TEXT);
  frame.setTextDatum(TL_DATUM);
  drawClipped(s, 4, 1, SCREEN_W - 94);
  char clk[8] = "--:--";  // the time of day, on every view (the owner, 2026-12-07)
  if (clockKnown()) {
    time_t t = localNow();
    struct tm tm;
    gmtime_r(&t, &tm);
    snprintf(clk, sizeof clk, "%02d:%02d", tm.tm_hour, tm.tm_min);
  }
  frame.setTextDatum(TR_DATUM);
  frame.drawString(clk, SCREEN_W - 46, 1);
  frame.setTextDatum(TL_DATUM);
  for (int i = 0; i < VIEW_COUNT; i++) {  // which view: four dots
    int x = SCREEN_W - 38 + i * 10, y = TOP / 2;
    if (i == view) frame.fillCircle(x, y, 3, VIEW_ACCENT[i]);
    else frame.drawCircle(x, y, 2, C_DIM);
  }
}

void drawCaption(uint32_t now) {
  frame.fillRoundRect(8, TOP + 4, SCREEN_W - 16, 38, 6, C_PANEL);
  frame.setTextFont(2);
  frame.setTextColor(C_GOLD);
  char s[80], ago[16];
  switch (captionView) {
    case VIEW_TOWN:
      if (!newestMs) {
        frame.drawString("Nobody has moved in yet.", 14, TOP + 6);
        return;
      }
      {
        int idx = findResident(newestH);
        fmtDuration(ago, sizeof ago, (now - newestMs) / 1000);
        snprintf(s, sizeof s, "Newest: %s, moved in %s ago", idx >= 0 ? KIND_NAME[town[idx].kind] : "someone", ago);
        drawClipped(s, 14, TOP + 6, SCREEN_W - 28);
        if (newestName[0]) snprintf(s, sizeof s, "\"%s\"%s%s, %d dBm", newestName, newestMaker ? ", " : "", newestMaker ? newestMaker : "", newestRssi);
        else snprintf(s, sizeof s, "%s, %d dBm", newestMaker ? newestMaker : "unnamed", newestRssi);
      }
      break;
    case VIEW_AQUARIUM:
      if (!newestFishMs) {
        frame.drawString("No new species yet.", 14, TOP + 6);
        return;
      }
      fmtDuration(ago, sizeof ago, (now - newestFishMs) / 1000);
      snprintf(s, sizeof s, "Newest species: arrived %s ago", ago);
      drawClipped(s, 14, TOP + 6, SCREEN_W - 28);
      if (newestFishHidden) snprintf(s, sizeof s, "a shy fish (hidden network), ch %d %s, %d dBm", newestFishCh, bandName(newestFishBand), newestFishRssi);
      else snprintf(s, sizeof s, "\"%s\", ch %d %s, %d dBm", newestSsid, newestFishCh, bandName(newestFishBand), newestFishRssi);
      break;
    case VIEW_WEATHER:
      snprintf(s, sizeof s, "Now: %s (%d WiFi + %d Bluetooth)", COND_LOG[level], heardWifi, heardBle);
      drawClipped(s, 14, TOP + 6, SCREEN_W - 28);
      if (newestStarMs) {
        fmtDuration(ago, sizeof ago, (now - newestStarMs) / 1000);
        snprintf(s, sizeof s, "Newest arrival: a %s, %s ago", (newestStarKey & 1) ? "WiFi network" : "Bluetooth device", ago);
      } else {
        snprintf(s, sizeof s, "No arrivals yet.");
      }
      break;
    default:
      if (!newestStarMs) {
        frame.drawString("No new stars yet.", 14, TOP + 6);
        return;
      }
      fmtDuration(ago, sizeof ago, (now - newestStarMs) / 1000);
      snprintf(s, sizeof s, "Newest star: a %s, met %s ago", (newestStarKey & 1) ? "WiFi network" : "Bluetooth device", ago);
      drawClipped(s, 14, TOP + 6, SCREEN_W - 28);
      snprintf(s, sizeof s, "%lu met in all: %lu WiFi, %lu Bluetooth", (unsigned long)(wifiMet + bleMet), (unsigned long)wifiMet,
               (unsigned long)bleMet);
      break;
  }
  frame.setTextColor(C_TEXT);
  drawClipped(s, 14, TOP + 22, SCREEN_W - 28);
}

void drawView(View v, uint32_t now) {
  switch (v) {
    case VIEW_TOWN: drawTown(now); break;
    case VIEW_AQUARIUM: drawAquarium(now); break;
    case VIEW_WEATHER: drawWeather(now); break;
    default: drawSky(now); break;
  }
}

// Mid-slide: the new view is drawn in the frame; move its left part to the
// right edge and fill the rest with the old view, pushed out to the left.
void composite(float p) {
  uint16_t *f = (uint16_t *)frame.getPointer();
  if (!f || !prevFrame) return;
  int s = constrain((int)(p * SCREEN_W), 0, SCREEN_W), keep = SCREEN_W - s;
  for (int y = TOP; y < SCREEN_H; y++) {
    uint16_t *row = f + y * SCREEN_W;
    if (s) memmove(row + keep, row, s * sizeof(uint16_t));
    if (keep) memcpy(row, prevFrame + y * SCREEN_W + s, keep * sizeof(uint16_t));
  }
}

void draw(uint32_t now) {
  drawView(view, now);
  if (sliding) {
    float p = (now - slideStart) / (float)SLIDE_MS;
    p = 1 - (1 - p) * (1 - p);  // ease out
    composite(p);
  }
  drawTopBar(now);
  if (!sliding && now < captionUntil && captionView == view) drawCaption(now);
  if (now < bannerUntil) {
    frame.setTextFont(2);
    int w = min(SCREEN_W - 16, frame.textWidth(banner) + 20);
    frame.fillRoundRect((SCREEN_W - w) / 2, SCREEN_H - 21, w, 19, 6, C_PANEL);
    frame.drawRoundRect((SCREEN_W - w) / 2, SCREEN_H - 21, w, 19, 6, C_GOLD);
    text(banner, SCREEN_W / 2, SCREEN_H - 20, 2, C_GOLD);
  }
  if (now < introUntil) {
    frame.fillRoundRect(30, 34, SCREEN_W - 60, 96, 8, C_PANEL);
    text("Radio City Idle", SCREEN_W / 2, 38, 4, C_GOLD);
    text("upper: next view   lower: look around", SCREEN_W / 2, 68, 2, C_TEXT);
    text("hold lower: the newest arrival", SCREEN_W / 2, 86, 2, C_TEXT);
    text("hold both: leave", SCREEN_W / 2, 104, 2, C_DIM);
  }
  pushFrame();
}

uint32_t frameGap(uint32_t now) {
  if (sliding) return 25;
  switch (view) {
    case VIEW_TOWN:
      if (fabsf(scrollTarget - scrollX) > 0.5f) return 33;
      return townHere(now) ? 50 : 150;
    case VIEW_AQUARIUM: return 40;
    case VIEW_WEATHER: return diaryOpen ? 150 : level >= 3 ? 40 : 66;
    default: return skyTurning ? 40 : 80;
  }
}

void nextView(uint32_t now) {
  uint16_t *f = (uint16_t *)frame.getPointer();
  view = (View)((view + 1) % VIEW_COUNT);
  captionUntil = 0;
  sliding = prevFrame && f && lastDrawMs && frame.width() == SCREEN_W && frame.height() == SCREEN_H;
  if (sliding) {
    memcpy(prevFrame, f, SCREEN_W * SCREEN_H * sizeof(uint16_t));  // the screen as it is now slides away
    slideStart = now;
  }
  Serial.printf("[screen] Radio City Idle: %s\n", VIEW_LOG[view]);
}

void lowerTap(uint32_t now) {
  switch (view) {
    case VIEW_TOWN:
      lastUserScrollMs = now;
      scrollTarget += SLOT_W * 6;
      if (scrollTarget > maxScroll() + SLOT_W * 3) scrollTarget = 0;  // past the end: back to the start
      else scrollTarget = min<float>(scrollTarget, maxScroll());
      break;
    case VIEW_AQUARIUM: {
      int n = min(aliveFish(), 5);
      followRank = followRank + 1 >= n ? -1 : followRank + 1;
      followKey = followRank >= 0 ? fishByRank(followRank) : 0;
      if (!followKey) followRank = -1;
      Serial.printf("[screen] Radio City Idle: aquarium, %s\n", followRank < 0 ? "looking around" : "following a fish");
      break;
    }
    case VIEW_WEATHER:
      diaryOpen = !diaryOpen;
      Serial.printf("[screen] Radio City Idle: weather diary %s\n", diaryOpen ? "open" : "closed");
      break;
    default:
      skyTurning = !skyTurning;
      Serial.printf("[screen] Radio City Idle: sky %s\n", skyTurning ? "turning" : "still");
      break;
  }
}

void lowerHold(uint32_t now) {
  captionUntil = now + CAPTION_MS;
  captionView = view;
  if (view == VIEW_TOWN) {
    int idx = findResident(newestH);
    if (idx >= 0) {  // bring the newest into view
      scrollTarget = constrain(12 + idx * SLOT_W - SCREEN_W / 2, 0, maxScroll());
      lastUserScrollMs = now;
    }
  } else if (view == VIEW_AQUARIUM && newestFishKey && findFish(newestFishKey) >= 0) {
    followRank = 0;
    followKey = newestFishKey;
  }
}

void enter() {
  loadMet();
  if (!aps) aps = new (std::nothrow) ApInfo[WIFI_MAX_APS];
  if (!devs) devs = new (std::nothrow) BleInfo[BLE_MAX_DEVICES];
  if (!aps || !devs) Serial.println("[screen] Radio City Idle: not enough memory for a scanner");
  // For sliding between views: a copy of the screen, only if there's PSRAM for it.
  if (!prevFrame) prevFrame = (uint16_t *)heap_caps_malloc(SCREEN_W * SCREEN_H * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
  uint32_t now = millis();
  wifiScanAcquire();
  wifiScanFocus(0);
  bleOn = !SHARED_RADIO || view == VIEW_TOWN;  // start with the radio of the view on screen
  if (bleOn) bleScanAcquire();
  turnMs = now;
  enterMs = lastMs = lastSaveMs = now;
  lastDrawMs = lastScanMs = 0;
  sliding = false;
  captionUntil = bannerUntil = 0;
  introUntil = now + INTRO_MS;
  metThisVisit = 0;
  Serial.printf("[screen] Radio City Idle (%s; %d in town, %d fish, %lu met in all: %lu WiFi, %lu Bluetooth%s%s)\n", VIEW_LOG[view],
                residents, aliveFish(), (unsigned long)(wifiMet + bleMet), (unsigned long)wifiMet, (unsigned long)bleMet,
                SHARED_RADIO ? "; Bluetooth takes turns with WiFi" : "", prevFrame ? "" : "; no memory for slides");
}

void leave() {
  wifiScanRelease();
  if (bleOn) bleScanRelease();
  bleOn = false;
  if (dirty) saveMet();
  delete[] aps;
  aps = nullptr;
  delete[] devs;
  devs = nullptr;
  heap_caps_free(prevFrame);
  prevFrame = nullptr;
  sliding = false;
  Serial.printf("[screen] Radio City Idle: left, %lu new this visit\n", (unsigned long)metThisVisit);
}

void tick(uint32_t now, const Input &in) {
  if (in.any()) introUntil = 0;
  if (in.upperShort) nextView(now);
  if (in.lowerShort) lowerTap(now);
  if (in.lowerLong) lowerHold(now);

  radioTurns(now);
  if (!lastScanMs || now - lastScanMs >= SCAN_MS) {
    lastScanMs = now;
    look(now);
    if (followRank >= 0 && findFish(followKey) < 0) followRank = -1, followKey = 0;  // it swam off
  }
  if (dirty && now - lastSaveMs >= SAVE_MS) lastSaveMs = now, saveMet();

  // Easing: the town's scroll, the aquarium's camera, the fish's depth, the sky's turn.
  float dt = min<uint32_t>(now - lastMs, 100) / 1000.0f;
  lastMs = now;
  scrollX += (scrollTarget - scrollX) * min(1.0f, dt * 6);
  if (fabsf(scrollTarget - scrollX) <= 0.5f) scrollX = scrollTarget;
  float camTarget;
  int fk = followRank >= 0 ? findFish(followKey) : -1;
  if (fk >= 0) {
    float x, y;
    bool right;
    fishPos(fish[fk], now / 1000.0f, x, y, right);
    camTarget = (x - SCREEN_W / 2) / fishParallax(fish[fk]);
  } else {
    camTarget = (sinf(now / 1000.0f * 0.04f) + 1) * 0.5f * (TANK_W - SCREEN_W);  // drift slowly along the tank
  }
  camTarget = constrain(camTarget, -40.0f, (float)(TANK_W - SCREEN_W + 40));
  camX += (camTarget - camX) * min(1.0f, dt * 2.5f);
  for (int i = 0; i < fishCount; i++) fish[i].depth += (depthFor(fish[i].rssi) - fish[i].depth) * min(1.0f, dt * 1.5f);
  if (skyTurning) skyRot += dt * 0.025f;

  if (sliding && now - slideStart >= SLIDE_MS) sliding = false;
  if (lastDrawMs && now - lastDrawMs < frameGap(now) && !in.any()) return;
  lastDrawMs = now;
  draw(now);
}

}  // namespace

// Long idle watching is the point: the screen stays on.
const Page radioCityPage = {"Radio City Idle", enter, leave, tick, PAGE_GAME | PAGE_STAY_AWAKE};
