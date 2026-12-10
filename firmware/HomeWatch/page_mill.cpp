// Seed mill: Sprig runs a little windmill that grinds flour while the board is
// on. Flour buys upgrades (a bigger millstone, more sails, a helper beetle, a
// flour cart, a water wheel, a bakery shed) that make it grind faster; each
// level costs more than the last. A gentle incremental game: nothing is lost.
//   bottom button: next upgrade (hold: previous, keep holding: on back)
//   top button: buy the chosen upgrade; can't afford it yet: tap the mill for
//               a pinch of flour
//   hold top button: a honey cake for the crew: costs 3 minutes of flour,
//               grinds twice as fast for 5 minutes
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// Every so often (100, 200, 400, 800... flour ground in all) Sprig bakes a
// loaf: food and joy for the real Sprig, and a seed for Sprig's garden.
// The mill keeps grinding while other pages show and catches up when opened
// (board-on time only: a restart loses the gap, like the garden).
// Saved in flash (Preferences "games"): "mill_state" (flour, flour ground in
// all, upgrade levels, loaves baked), every 2 minutes, on a purchase and on leaving.

#include <Preferences.h>
#include <math.h>
#include "games.h"
#include "display.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
// Sprig's colours, as on its own page.
constexpr uint16_t C_BODY = rgb(120, 205, 95), C_SHINE = rgb(175, 235, 145), C_LEAF = rgb(55, 165, 70);
constexpr uint16_t C_EYE = rgb(25, 30, 25), C_MOUTH = rgb(70, 30, 30);
constexpr uint16_t C_SKY = rgb(70, 120, 175), C_SKY2 = rgb(120, 165, 205), C_HILL = rgb(80, 150, 70);
constexpr uint16_t C_HILL2 = rgb(60, 125, 55), C_PATH = rgb(170, 140, 95), C_PANEL = rgb(28, 30, 40);
constexpr uint16_t C_WALL = rgb(225, 205, 170), C_WALL2 = rgb(190, 165, 130), C_ROOF = rgb(170, 70, 55);
constexpr uint16_t C_WOOD = rgb(120, 80, 45), C_CLOTH = rgb(245, 240, 225), C_STONE = rgb(150, 150, 160);
constexpr uint16_t C_FLOUR = rgb(250, 248, 240), C_BEETLE = rgb(60, 70, 160), C_SACK = rgb(215, 190, 140);
constexpr uint16_t C_WATER = rgb(70, 140, 220), C_LOAF = rgb(205, 140, 60), C_CAKE = rgb(255, 200, 70);
constexpr uint16_t C_TEXT = rgb(225, 225, 230), C_DIM = rgb(130, 130, 145), C_GOLD = rgb(255, 210, 60);
constexpr uint16_t C_SMOKE = rgb(200, 205, 215);

constexpr int GROUND_Y = 122, MILL_X = 112, HUB_Y = 46;
constexpr uint32_t SAVE_EVERY_MS = 120000, BOOST_MS = 5UL * 60 * 1000;
constexpr double BASE_RATE = 1.0;  // flour a minute, Sprig on its own

struct Upgrade {
  const char *name, *what;
  double cost, grow, rate;  // first cost, cost x this per level, flour/min per level
};
const Upgrade UPS[] = {
    {"Bigger millstone", "+1 flour/min", 15, 1.45, 1},
    {"More sails", "+4 flour/min", 80, 1.55, 4},
    {"Helper beetle", "+12 flour/min", 450, 1.65, 12},
    {"Flour cart", "+40 flour/min", 2600, 1.75, 40},
    {"Water wheel", "+150 flour/min", 16000, 1.85, 150},
    {"Bakery shed", "+500 flour/min", 110000, 2.0, 500},
};
constexpr int NUM_UPS = sizeof(UPS) / sizeof(UPS[0]);
constexpr uint8_t MAX_LEVEL = 99;

struct Save {
  uint8_t ver;
  uint8_t level[NUM_UPS];
  uint8_t loaves;
  double flour, total;
};
Save sv;

enum State : uint8_t { ST_TITLE, ST_RUN };
State state = ST_TITLE;
bool loaded = false, dirty = false;
int sel = 0;
uint32_t lastStepMs = 0, lastSaveMs = 0, lastDrawMs = 0, boostUntil = 0, animUntil = 0;
uint32_t tapMs = 0, loafMs = 0, buyMs = 0, msgMs = 0;
double awayGain = 0;
float sailAngle = 0, wheelAngle = 0;
char msg[48] = "";

void loadMill() {
  if (loaded) return;
  loaded = true;
  Preferences p;
  p.begin("games", true);
  bool ok = p.getBytesLength("mill_state") == sizeof sv && p.getBytes("mill_state", &sv, sizeof sv) == sizeof sv;
  p.end();
  if (!ok || sv.ver != 1 || !(sv.flour >= 0) || !(sv.total >= 0)) {
    memset(&sv, 0, sizeof sv);
    sv.ver = 1;
  }
  for (auto &l : sv.level) l = min(l, MAX_LEVEL);
  lastStepMs = millis();
}

void saveMill(uint32_t now) {
  Preferences p;
  p.begin("games", false);
  p.putBytes("mill_state", &sv, sizeof sv);
  p.end();
  lastSaveMs = now;
  dirty = false;
}

double ratePerMin() {
  double r = BASE_RATE;
  for (int i = 0; i < NUM_UPS; i++) r += sv.level[i] * UPS[i].rate;
  return r;
}
double costOf(int i) { return floor(UPS[i].cost * pow(UPS[i].grow, sv.level[i])); }
bool boosted(uint32_t now) { return (int32_t)(boostUntil - now) > 0; }
double nextLoafAt() { return 100.0 * pow(2.0, sv.loaves); }
double cakeCost() { return max(5.0, floor(ratePerMin() * 3)); }

void say(const char *s, uint32_t now) {
  snprintf(msg, sizeof msg, "%s", s);
  msgMs = now;
}

// 12, 1234, 12.3k, 4.56M, 7.8B
void fmtNum(char *out, size_t n, double v) {
  if (v < 10000) snprintf(out, n, "%d", (int)v);
  else if (v < 1e6) snprintf(out, n, "%.1fk", v / 1e3);
  else if (v < 1e9) snprintf(out, n, "%.2fM", v / 1e6);
  else snprintf(out, n, "%.2fB", v / 1e9);
}

void addFlour(double f, uint32_t now) {
  sv.flour += f;
  sv.total += f;
  dirty = true;
  // Milestones: a loaf for Sprig (at most a few per catch-up).
  for (int k = 0; k < 4 && sv.loaves < 250 && sv.total >= nextLoafAt(); k++) {
    sv.loaves++;
    petTreat(10, 8);
    gardenAddSeeds(1);
    loafMs = now;
    animUntil = now + 2000;
    char s[48];
    snprintf(s, sizeof s, "loaf #%d baked: Sprig munches", sv.loaves);
    say(s, now);
    Serial.printf("[screen] Seed mill: loaf %d baked (%.0f flour ground in all), +1 seed\n", sv.loaves, sv.total);
    saveMill(now);
  }
}

// Grind for the board-on time since the last step (and catch up after a visit away).
void step(uint32_t now) {
  uint32_t dt = now - lastStepMs;
  if (dt < 100) return;
  uint32_t from = lastStepMs;
  lastStepMs = now;
  uint32_t fast = 0;  // the part of dt with the honey cake on
  if ((int32_t)(boostUntil - from) > 0) fast = min(dt, boostUntil - from);
  addFlour(ratePerMin() * (dt + fast) / 60000.0, now);
}

void buy(uint32_t now) {
  double c = costOf(sel);
  char s[48];
  if (sv.level[sel] < MAX_LEVEL && sv.flour >= c) {
    sv.flour -= c;
    sv.level[sel]++;
    buyMs = now;
    animUntil = now + 1500;
    snprintf(s, sizeof s, "%s: level %d!", UPS[sel].name, sv.level[sel]);
    say(s, now);
    Serial.printf("[screen] Seed mill: bought %s level %d, now %.0f flour/min\n", UPS[sel].name, sv.level[sel], ratePerMin());
    if (sv.level[sel] % 10 == 0) gardenAddSeeds(1);  // a round level: a seed too
    saveMill(now);
  } else {  // tap the mill: a pinch of flour
    double pinch = max(1.0, floor(ratePerMin() / 20));
    addFlour(pinch, now);
    tapMs = now;
    animUntil = now + 800;
  }
}

void cake(uint32_t now) {
  char s[48];
  if (boosted(now)) {
    snprintf(s, sizeof s, "the crew is still full: %d min left", (int)((boostUntil - now) / 60000 + 1));
    say(s, now);
    return;
  }
  double c = cakeCost();
  if (sv.flour < c) {
    char n[16];
    fmtNum(n, sizeof n, c);
    snprintf(s, sizeof s, "a honey cake needs %s flour", n);
    say(s, now);
    return;
  }
  step(now);
  sv.flour -= c;
  boostUntil = now + BOOST_MS;
  animUntil = now + 1500;
  say("honey cake! twice as fast for 5 min", now);
  Serial.printf("[screen] Seed mill: honey cake for %.0f flour, double speed for 5 min\n", c);
  saveMill(now);
}

// ---- drawing ----
void text(const char *t, int x, int y, int font, uint16_t c, uint8_t datum = TL_DATUM) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(datum);
  frame.drawString(t, x, y);
  frame.setTextDatum(TL_DATUM);
}

void drawSprig(int x, uint32_t now) {  // as in Sprig's garden
  constexpr int r = 11;
  int y = GROUND_Y - r;
  bool happy = (loafMs && now - loafMs < 2000) || (tapMs && now - tapMs < 500) || (buyMs && now - buyMs < 1200);
  if (happy) y -= (now / 150) % 2 * 3;
  frame.fillRect(x - 1, y - r - 6, 3, 8, C_LEAF);
  frame.fillTriangle(x, y - r - 4, x - 10, y - r - 9, x - 3, y - r, C_LEAF);
  frame.fillTriangle(x, y - r - 4, x + 10, y - r - 9, x + 3, y - r, C_LEAF);
  frame.fillCircle(x, y, r, C_BODY);
  frame.fillCircle(x - 4, y - 4, 3, C_SHINE);
  for (int s = -1; s <= 1; s += 2) {
    if (happy) frame.drawLine(x + s * 4 - 2, y - 1, x + s * 4, y - 3, C_EYE), frame.drawLine(x + s * 4, y - 3, x + s * 4 + 2, y - 1, C_EYE);
    else frame.fillCircle(x + s * 4 + 1, y - 1, 2, C_EYE);  // looking at the mill
  }
  if (loafMs && now - loafMs < 2000) frame.fillCircle(x, y + 5, (now / 120) % 2 ? 3 : 1, C_MOUTH);
  else frame.drawFastHLine(x - 3, y + 5, 7, C_MOUTH);
  if (loafMs && now - loafMs < 2000) {  // the loaf
    frame.fillEllipse(x + 15, y + 6, 7, 4, C_LOAF);
    frame.drawLine(x + 11, y + 4, x + 13, y + 7, C_WOOD), frame.drawLine(x + 16, y + 3, x + 18, y + 6, C_WOOD);
  }
}

void drawSails(int n) {
  for (int i = 0; i < n; i++) {
    float a = sailAngle + i * 6.2832f / n;
    float ca = cosf(a), sa = sinf(a), px = -sa, py = ca;  // along and across the arm
    int tx = MILL_X + (int)(ca * 40), ty = HUB_Y + (int)(sa * 40);
    frame.drawLine(MILL_X, HUB_Y, tx, ty, C_WOOD);
    // the cloth: a strip along the outer part of the arm
    float x0 = MILL_X + ca * 12, y0 = HUB_Y + sa * 12;
    float x1 = MILL_X + ca * 38, y1 = HUB_Y + sa * 38;
    int ax = (int)x0, ay = (int)y0, bx = (int)x1, by = (int)y1;
    int cx = (int)(x1 + px * 8), cy = (int)(y1 + py * 8), dx = (int)(x0 + px * 8), dy = (int)(y0 + py * 8);
    frame.fillTriangle(ax, ay, bx, by, cx, cy, C_CLOTH);
    frame.fillTriangle(ax, ay, cx, cy, dx, dy, C_CLOTH);
    frame.drawLine(dx, dy, cx, cy, C_WALL2);
  }
  frame.fillCircle(MILL_X, HUB_Y, 4, C_WOOD);
}

void drawScene(uint32_t now) {
  frame.fillRect(0, 18, SCREEN_W, 50, C_SKY);
  frame.fillRect(0, 68, SCREEN_W, GROUND_Y - 68, C_SKY2);
  // clouds drifting
  for (int i = 0; i < 3; i++) {
    int x = (int)((now / (120 + i * 40) + i * 130) % (SCREEN_W + 80)) - 40, y = 28 + i * 12;
    frame.fillEllipse(x, y, 16, 5, C_SKY2), frame.fillEllipse(x + 9, y - 3, 9, 5, C_SKY2);
  }
  frame.fillEllipse(70, GROUND_Y + 8, 120, 34, C_HILL2);
  frame.fillEllipse(250, GROUND_Y + 10, 140, 30, C_HILL2);
  frame.fillRect(0, GROUND_Y, SCREEN_W, 6, C_HILL);
  frame.fillRect(MILL_X - 6, GROUND_Y, 110, 3, C_PATH);
  // water wheel and stream (right)
  if (sv.level[4]) {
    frame.fillRect(228, GROUND_Y - 2, 92, 6, C_WATER);
    frame.drawCircle(250, GROUND_Y - 14, 13, C_WOOD);
    for (int k = 0; k < 8; k++) {
      float a = wheelAngle + k * 0.785f;
      frame.drawLine(250, GROUND_Y - 14, 250 + (int)(cosf(a) * 14), GROUND_Y - 14 + (int)(sinf(a) * 14), C_WOOD);
    }
    frame.fillCircle(250, GROUND_Y - 14, 2, C_WALL2);
  }
  // bakery shed (far right), smoke from its chimney
  if (sv.level[5]) {
    int x = 282;
    frame.fillRect(x, GROUND_Y - 22, 30, 22, C_WALL2);
    frame.fillTriangle(x - 3, GROUND_Y - 22, x + 33, GROUND_Y - 22, x + 15, GROUND_Y - 36, C_ROOF);
    frame.fillRect(x + 22, GROUND_Y - 38, 5, 10, C_WOOD);
    frame.fillRect(x + 11, GROUND_Y - 12, 8, 12, C_WOOD);
    for (int k = 0; k < 3; k++) {
      int t = (now / 60 + k * 20) % 60;
      frame.fillCircle(x + 24 + t / 8, GROUND_Y - 40 - t / 2, 2 + t / 25, C_SMOKE);
    }
  }
  // the mill
  frame.fillTriangle(MILL_X - 20, GROUND_Y, MILL_X + 20, GROUND_Y, MILL_X - 13, HUB_Y + 4, C_WALL);
  frame.fillTriangle(MILL_X + 20, GROUND_Y, MILL_X + 13, HUB_Y + 4, MILL_X - 13, HUB_Y + 4, C_WALL);
  frame.drawLine(MILL_X + 13, HUB_Y + 4, MILL_X + 20, GROUND_Y, C_WALL2);
  frame.fillTriangle(MILL_X - 17, HUB_Y + 6, MILL_X + 17, HUB_Y + 6, MILL_X, HUB_Y - 12, C_ROOF);
  frame.fillRoundRect(MILL_X - 5, GROUND_Y - 16, 10, 16, 4, C_WOOD);
  frame.fillCircle(MILL_X, HUB_Y + 22, 3, C_WOOD);  // a window
  drawSails(4 + min<int>(sv.level[1], 4));
  // the millstone beside the door: bigger with its level, turning
  int sr = 4 + min<int>(sv.level[0], 7);
  int sx = MILL_X - 24 - sr, sy = GROUND_Y - sr;
  frame.fillCircle(sx, sy, sr, C_STONE);
  frame.drawCircle(sx, sy, sr, C_WALL2);
  frame.drawLine(sx, sy, sx + (int)(cosf(sailAngle * 2) * (sr - 1)), sy + (int)(sinf(sailAngle * 2) * (sr - 1)), C_WALL2);
  // flour cart, with sacks
  if (sv.level[3]) {
    int x = 186;
    for (int k = 0; k < min<int>(sv.level[3], 4); k++) frame.fillRoundRect(x + 2 + k * 7, GROUND_Y - 17, 7, 9, 2, C_SACK);
    frame.fillRect(x, GROUND_Y - 10, 34, 6, C_WOOD);
    frame.fillCircle(x + 7, GROUND_Y - 3, 4, C_WALL2), frame.fillCircle(x + 27, GROUND_Y - 3, 4, C_WALL2);
    frame.drawLine(x + 34, GROUND_Y - 8, x + 42, GROUND_Y - 4, C_WOOD);
  }
  // the helper beetle trots between the door and the cart with a sack
  if (sv.level[2]) {
    int span = 60, t = (now / 40) % (2 * span), off = t < span ? t : 2 * span - t;
    bool out = t < span;
    int bx = MILL_X + 10 + off, by = GROUND_Y - 4;
    frame.fillEllipse(bx, by, 6, 4, C_BEETLE);
    frame.drawFastVLine(bx, by - 4, 8, C_EYE);
    frame.fillCircle(bx + (out ? 6 : -6), by, 2, C_EYE);
    if ((now / 120) % 2) frame.drawLine(bx - 3, by + 3, bx - 5, by + 5, C_EYE), frame.drawLine(bx + 3, by + 3, bx + 5, by + 5, C_EYE);
    else frame.drawLine(bx - 3, by + 3, bx - 1, by + 5, C_EYE), frame.drawLine(bx + 3, by + 3, bx + 1, by + 5, C_EYE);
    if (out) frame.fillRoundRect(bx - 4, by - 11, 8, 7, 2, C_SACK);
  }
  // flour puffs from the door
  uint32_t puff = max(tapMs, buyMs);
  if (puff && now - puff < 700) {
    int t = (now - puff) / 30;
    for (int k = 0; k < 6; k++) frame.fillCircle(MILL_X - 8 + k * 3 + (k - 3) * t / 3, GROUND_Y - 6 - t - (k % 3) * 3, 1 + (k % 2), C_FLOUR);
  }
  drawSprig(MILL_X - 62, now);
  if (boosted(now)) {  // a honey cake by the door
    frame.fillRoundRect(MILL_X + 8, GROUND_Y - 7, 11, 7, 2, C_CAKE);
    frame.drawFastHLine(MILL_X + 8, GROUND_Y - 5, 11, C_LOAF);
  }
}

void draw(uint32_t now) {
  frame.fillSprite(C_PANEL);
  drawScene(now);
  char s[64], a[16], b[16];
  // header
  frame.fillRect(0, 0, SCREEN_W, 18, C_PANEL);
  text("Seed mill", 4, 1, 2, C_BODY);
  fmtNum(a, sizeof a, sv.flour);
  snprintf(s, sizeof s, "%s flour", a);
  text(s, SCREEN_W - 4, 1, 2, C_GOLD, TR_DATUM);
  double r = ratePerMin() * (boosted(now) ? 2 : 1);
  fmtNum(b, sizeof b, r);
  snprintf(s, sizeof s, "%s/min%s", b, boosted(now) ? " x2" : "");
  text(s, 170, 1, 2, boosted(now) ? C_CAKE : C_DIM, TC_DATUM);
  if (state == ST_TITLE) {
    frame.fillRoundRect(30, 26, SCREEN_W - 60, 118, 8, C_PANEL);
    text("Seed mill", SCREEN_W / 2, 30, 4, C_GOLD, TC_DATUM);
    text("bottom: pick an upgrade (hold: back)", SCREEN_W / 2, 58, 2, C_TEXT, TC_DATUM);
    text("top: buy it, or tap the mill for flour", SCREEN_W / 2, 74, 2, C_TEXT, TC_DATUM);
    text("hold top: honey cake (twice as fast)", SCREEN_W / 2, 90, 2, C_TEXT, TC_DATUM);
    fmtNum(a, sizeof a, awayGain);
    if (awayGain >= 1) snprintf(s, sizeof s, "ground while you were away: %s", a);
    else snprintf(s, sizeof s, "it grinds while the board is on");
    text(s, SCREEN_W / 2, 108, 2, C_DIM, TC_DATUM);
    if ((now / 500) % 2) text("press a button", SCREEN_W / 2, 124, 2, C_GOLD, TC_DATUM);
    pushFrame();
    return;
  }
  // the chosen upgrade
  const Upgrade &u = UPS[sel];
  double c = costOf(sel);
  bool maxed = sv.level[sel] >= MAX_LEVEL, can = !maxed && sv.flour >= c;
  snprintf(s, sizeof s, "%d/%d %s  lv %d", sel + 1, NUM_UPS, u.name, sv.level[sel]);
  text(s, 4, 130, 2, C_TEXT);
  fmtNum(a, sizeof a, c);
  if (maxed) snprintf(s, sizeof s, "fully built");
  else snprintf(s, sizeof s, "%s  cost %s", u.what, a);
  text(s, 4, 149, 2, can ? C_GOLD : C_DIM);
  if (now - msgMs < 3000 && msg[0]) {
    int w = frame.textWidth(msg) + 12;
    frame.fillRoundRect(SCREEN_W / 2 - w / 2, 21, w, 18, 5, C_PANEL);
    text(msg, SCREEN_W / 2, 22, 2, C_GOLD, TC_DATUM);
  } else {  // progress to the next loaf, small, top right
    double prev = sv.loaves ? 100.0 * pow(2.0, sv.loaves - 1) : 0, next = nextLoafAt();
    int w = (int)(60 * (sv.total - prev) / (next - prev));
    frame.drawRect(SCREEN_W - 70, 23, 62, 6, C_PANEL);
    frame.fillRect(SCREEN_W - 69, 24, constrain(w, 0, 60), 4, C_LOAF);
  }
  drawHints(can ? "buy" : "tap", "next");
  pushFrame();
}

void enter() {
  loadMill();
  double before = sv.total;
  step(millis());
  awayGain = sv.total - before;
  state = ST_TITLE;
  lastDrawMs = 0;
  msg[0] = 0;
  Serial.printf("[screen] Seed mill: %.0f flour, %.1f flour/min, %d loaves, +%.0f while away\n", sv.flour, ratePerMin(),
                sv.loaves, awayGain);
}

void leave() {
  step(millis());
  saveMill(millis());
}

void tick(uint32_t now, const Input &in) {
  uint32_t frameDt = now - lastDrawMs;
  step(now);
  if (state == ST_TITLE) {
    if (in.upperShort || in.lowerShort) {
      state = ST_RUN;
      Serial.println("[screen] Seed mill: running");
    }
  } else {
    if (in.lowerShort) sel = (sel + 1) % NUM_UPS, msg[0] = 0;
    if (in.lowerLong || in.lowerRepeat) sel = (sel + NUM_UPS - 1) % NUM_UPS, msg[0] = 0;
    if (in.upperShort) buy(now);
    if (in.upperLong) cake(now);
  }
  if (in.any()) animUntil = max(animUntil, now + 500);
  if (dirty && now - lastSaveMs > SAVE_EVERY_MS) saveMill(now);
  bool anim = (int32_t)(animUntil - now) > 0;
  if (frameDt < (anim ? 33u : 100u)) return;
  // the sails turn faster as the mill grinds faster (and with a cake)
  float spd = 0.6f + 0.5f * log10f((float)(ratePerMin() * (boosted(now) ? 2 : 1)));
  float dt = min<uint32_t>(frameDt, 200) / 1000.0f;
  sailAngle = fmodf(sailAngle + spd * dt, 6.2832f);
  wheelAngle = fmodf(wheelAngle + 0.9f * dt, 6.2832f);
  lastDrawMs = now;
  draw(now);
}

}  // namespace

const Page millPage = {"Seed mill", enter, leave, tick, PAGE_GAME};
