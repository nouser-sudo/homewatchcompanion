// Sprig's garden: plant the seeds you win in the games, water them, and pick
// the berries when they're ripe. Sprig eats the harvest (food and joy for
// the real pet, like Berry catch).
//   bottom button: next plot (hold: previous plot)
//   top button: plant a seed (empty plot) / water (growing) / pick (ripe)
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// Plants grow while the board is on (10 to 60 minutes by kind). One that
// hasn't been watered for 20 minutes grows at half speed, after 45 minutes
// it wilts and waits; water perks it right up. Nothing ever dies.
// The garden catches up on the board-on time since it was last looked at
// (time with the board off doesn't count).
// Saved in flash (Preferences "games"): "garden_seeds" (seed count, given by
// gardenAddSeeds() from the games) and "garden_plots" (the plots, 6 bytes each).

#include <Preferences.h>
#include "games.h"
#include "display.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
// Sprig's colours, as on its own page.
constexpr uint16_t C_SKY = rgb(16, 28, 38), C_SOIL = rgb(74, 52, 34), C_PEBBLE = rgb(112, 84, 56);
constexpr uint16_t C_BODY = rgb(120, 205, 95), C_SHINE = rgb(175, 235, 145), C_LEAF = rgb(55, 165, 70);
constexpr uint16_t C_STEM = rgb(70, 140, 60), C_VEIN = rgb(30, 100, 40), C_LEAF_WILT = rgb(150, 125, 55);
constexpr uint16_t C_EYE = rgb(25, 30, 25), C_MOUTH = rgb(70, 30, 30), C_SEED = rgb(185, 135, 80);
constexpr uint16_t C_TEXT = rgb(220, 225, 215), C_DIM = rgb(110, 125, 115), C_GOLD = rgb(255, 210, 60);
constexpr uint16_t C_BAR = rgb(20, 40, 30), C_WATER = rgb(90, 160, 255), C_BED = rgb(96, 66, 42);
constexpr uint16_t C_SEL = rgb(170, 145, 60), C_WET = rgb(58, 40, 28);

constexpr int PLOTS = 7, GROUND_Y = 132, PLOT_W = 38, PLOT_X0 = 50;
constexpr uint32_t STEP_MS = 10000;               // growth is counted in 10 s steps
constexpr uint16_t DRY_STEPS = 120, WILT_STEPS = 270;  // 20 and 45 minutes without water

struct Kind {
  const char *name;
  uint16_t ripe;      // growth points to ripen (2 a step when watered: 5 s each)
  uint8_t berries;    // berries at harvest
  uint16_t fruit, flower;
};
// Original plants: 10, 20, 35 and 60 minutes.
const Kind KINDS[] = {
    {"Pip shoot", 120, 3, rgb(230, 50, 70), rgb(255, 255, 255)},
    {"Ruby bush", 240, 5, rgb(200, 30, 60), rgb(255, 150, 200)},
    {"Sunbell", 420, 7, rgb(255, 200, 50), rgb(255, 240, 150)},
    {"Moon melon", 720, 10, rgb(150, 110, 230), rgb(200, 190, 255)},
};
constexpr int NUM_KINDS = sizeof(KINDS) / sizeof(KINDS[0]);
constexpr uint8_t EMPTY = 0xFF;

struct Plot {
  uint8_t kind;  // EMPTY or an index into KINDS
  uint8_t pad;
  uint16_t growth, thirst;  // growth points; steps since watered
};
Plot plots[PLOTS];

bool loaded = false;
int seeds = 0, sel = 0;
uint32_t lastStepMs = 0, lastSaveMs = 0, lastDrawMs = 0, splashMs = 0, munchMs = 0, msgMs = 0;
int splashPlot = -1;
char msg[48] = "";

void loadGarden() {
  if (loaded) return;
  loaded = true;
  Preferences p;
  p.begin("games", true);
  seeds = p.isKey("garden_seeds") ? p.getUShort("garden_seeds", 0) : 2;  // two to start with
  bool ok = p.getBytesLength("garden_plots") == sizeof plots && p.getBytes("garden_plots", plots, sizeof plots) == sizeof plots;
  p.end();
  if (!ok)
    for (auto &pl : plots) pl = {EMPTY, 0, 0, 0};
  for (auto &pl : plots)
    if (pl.kind != EMPTY && pl.kind >= NUM_KINDS) pl = {EMPTY, 0, 0, 0};
}

void saveSeeds() {
  Preferences p;
  p.begin("games", false);
  p.putUShort("garden_seeds", (uint16_t)seeds);
  p.end();
}

void savePlots(uint32_t now) {
  Preferences p;
  p.begin("games", false);
  p.putBytes("garden_plots", plots, sizeof plots);
  p.end();
  lastSaveMs = now;
}

bool ripe(const Plot &pl) { return pl.kind != EMPTY && pl.growth >= KINDS[pl.kind].ripe; }

// Catch up on board-on time: one pass per whole 10 s step.
void grow(uint32_t now) {
  while (now - lastStepMs >= STEP_MS) {
    lastStepMs += STEP_MS;
    for (auto &pl : plots) {
      if (pl.kind == EMPTY || ripe(pl)) continue;
      if (pl.thirst < 60000) pl.thirst++;
      pl.growth += pl.thirst < DRY_STEPS ? 2 : pl.thirst < WILT_STEPS ? 1 : 0;
    }
  }
}

int stage(const Plot &pl) {  // 0 seed, 1 sprout, 2 leafy, 3 flowering, 4 ripe
  if (pl.kind == EMPTY) return -1;
  if (ripe(pl)) return 4;
  return min(3, pl.growth * 4 / KINDS[pl.kind].ripe);
}

void say(const char *s, uint32_t now) {
  snprintf(msg, sizeof msg, "%s", s);
  msgMs = now;
}

void act(uint32_t now) {
  Plot &pl = plots[sel];
  char s[48];
  if (pl.kind == EMPTY) {
    if (seeds <= 0) {
      say("no seeds: win some in the games", now);
      return;
    }
    // Rarer plants are slower and give more.
    int r = random(100);
    pl.kind = r < 35 ? 0 : r < 70 ? 1 : r < 90 ? 2 : 3;
    pl.growth = pl.thirst = 0;
    seeds--;
    saveSeeds();
    snprintf(s, sizeof s, "planted a %s", KINDS[pl.kind].name);
    say(s, now);
    splashPlot = sel, splashMs = now;
  } else if (ripe(pl)) {
    int b = KINDS[pl.kind].berries;
    petTreat(b * 2.0f, 3.0f + b);
    snprintf(s, sizeof s, "picked %d berries: Sprig munches", b);
    say(s, now);
    munchMs = now;
    Serial.printf("[screen] Sprig's garden: picked a %s, %d berries for Sprig\n", KINDS[pl.kind].name, b);
    pl = {EMPTY, 0, 0, 0};
  } else {
    bool wilted = pl.thirst >= WILT_STEPS;
    pl.thirst = 0;
    say(wilted ? "watered: it perks up" : "watered", now);
    splashPlot = sel, splashMs = now;
  }
  savePlots(now);
}

// ---- drawing ----
void drawLeaf(int x, int y, int dir, int len, bool droop, uint16_t c) {
  int tipY = droop ? y + len / 2 : y - len / 2;
  frame.fillTriangle(x, y, x + dir * len, tipY, x + dir * len / 2, y + 3, c);
  frame.fillTriangle(x, y, x + dir * len, tipY, x + dir * len / 2, y - 2 + (droop ? 3 : 0), c);
  frame.drawLine(x, y, x + dir * len, tipY, droop ? C_PEBBLE : C_VEIN);
}

void drawFruit(int x, int y, int kind, uint32_t now) {
  const Kind &k = KINDS[kind];
  switch (kind) {
    case 0:  // pip shoot: one round berry
    case 1:  // ruby bush: clusters
      frame.fillCircle(x, y, 3, k.fruit);
      frame.drawPixel(x - 1, y - 1, TFT_WHITE);
      break;
    case 2:  // sunbell: a hanging bell
      frame.fillTriangle(x, y - 4, x - 4, y + 3, x + 4, y + 3, k.fruit);
      frame.fillCircle(x, y + 3, 1, rgb(200, 140, 30));
      break;
    default: {  // moon melon: a striped melon that glows a little
      frame.fillEllipse(x, y, 6, 4, k.fruit);
      frame.drawFastHLine(x - 4, y, 9, rgb(110, 80, 190));
      if ((now / 600) % 2) frame.drawPixel(x - 2, y - 2, rgb(240, 235, 255));
    }
  }
}

void drawPlant(int cx, const Plot &pl, uint32_t now) {
  int st = stage(pl);
  bool droop = pl.thirst >= WILT_STEPS && st < 4, dry = pl.thirst >= DRY_STEPS && st < 4;
  uint16_t leaf = droop ? C_LEAF_WILT : C_LEAF, stem = droop ? C_LEAF_WILT : C_STEM;
  int sway = (now / 900 + cx) % 2 && !droop ? 1 : 0;
  const Kind &k = KINDS[pl.kind];
  if (st == 0) {  // a seed peeking out of the soil
    frame.fillEllipse(cx, GROUND_Y - 1, 3, 2, C_SEED);
    if (pl.growth > k.ripe / 8) frame.drawFastVLine(cx, GROUND_Y - 5, 3, C_STEM);
    return;
  }
  int h = st == 1 ? 12 : st == 2 ? 30 : st == 3 ? 44 : 50;
  if (pl.kind == 3) h = h * 2 / 3;  // the melon is a low, spreading vine
  int top = GROUND_Y - h, tx = cx + sway;
  frame.drawLine(cx, GROUND_Y, tx, top, stem);
  frame.drawLine(cx + 1, GROUND_Y, tx + 1, top, stem);
  // leaves up the stem
  int pairs = st == 1 ? 1 : st == 2 ? 2 : 3;
  for (int i = 0; i < pairs; i++) {
    int y = GROUND_Y - (i + 1) * h / (pairs + 1);
    int len = st == 1 ? 6 : 9 - i;
    drawLeaf(cx, y, -1, len, droop, leaf);
    drawLeaf(cx + 1, y - 3, 1, len, droop, leaf);
  }
  if (st == 3) {  // flowers
    for (int i = -1; i <= 1; i += 2) {
      int fx = tx + i * 6, fy = top + 4;
      frame.fillCircle(fx - 2, fy, 2, k.flower), frame.fillCircle(fx + 2, fy, 2, k.flower);
      frame.fillCircle(fx, fy - 2, 2, k.flower), frame.fillCircle(fx, fy + 2, 2, k.flower);
      frame.fillCircle(fx, fy, 1, C_GOLD);
    }
  } else if (st == 4) {  // fruit
    switch (pl.kind) {
      case 0: drawFruit(tx, top - 2, 0, now); break;
      case 1:
        drawFruit(tx - 5, top + 3, 1, now), drawFruit(tx + 4, top + 1, 1, now);
        drawFruit(tx, top - 3, 1, now), drawFruit(tx + 6, top + 10, 1, now), drawFruit(tx - 6, top + 12, 1, now);
        break;
      case 2:
        frame.drawLine(tx, top, tx - 7, top + 4, stem), frame.drawLine(tx, top, tx + 7, top + 4, stem);
        drawFruit(tx - 7, top + 8, 2, now), drawFruit(tx + 7, top + 8, 2, now), drawFruit(tx, top + 2, 2, now);
        break;
      default: drawFruit(cx + 7, GROUND_Y - 5, 3, now); drawFruit(cx - 8, GROUND_Y - 4, 3, now); break;
    }
    if ((now / 400) % 3 == 0) frame.drawPixel(tx + 8, top - 4, TFT_WHITE);  // a twinkle: ready
  }
  if (dry) {  // a little water drop asks for a drink
    int dx = cx + 12, dy = top - 6;
    frame.fillCircle(dx, dy + 2, 3, C_WATER);
    frame.fillTriangle(dx - 3, dy + 1, dx + 3, dy + 1, dx, dy - 4, C_WATER);
  }
}

void drawSprig(uint32_t now) {
  constexpr int r = 12;
  int x = 22, y = GROUND_Y - r;
  bool munch = now - munchMs < 1500 && munchMs;
  if (munch) y -= (now / 150) % 2 * 3;
  frame.fillRect(x - 1, y - r - 6, 3, 8, C_LEAF);
  frame.fillTriangle(x, y - r - 4, x - 11, y - r - 9, x - 3, y - r, C_LEAF);
  frame.fillTriangle(x, y - r - 4, x + 11, y - r - 9, x + 3, y - r, C_LEAF);
  frame.fillCircle(x, y, r, C_BODY);
  frame.fillCircle(x - 4, y - 4, 3, C_SHINE);
  for (int s = -1; s <= 1; s += 2) {
    if (munch) frame.drawLine(x + s * 5 - 2, y - 1, x + s * 5, y - 3, C_EYE), frame.drawLine(x + s * 5, y - 3, x + s * 5 + 2, y - 1, C_EYE);
    else frame.fillCircle(x + s * 4 + 1, y - 1, 2, C_EYE);  // looking at the garden
  }
  if (munch) frame.fillCircle(x, y + 5, (now / 120) % 2 ? 3 : 1, C_MOUTH);
  else frame.drawFastHLine(x - 3, y + 5, 7, C_MOUTH);
}

void draw(uint32_t now) {
  frame.fillSprite(C_SKY);
  frame.fillRect(0, GROUND_Y, SCREEN_W, SCREEN_H - GROUND_Y, C_SOIL);
  for (int i = 0; i < 24; i++) frame.drawPixel((i * 53) % SCREEN_W, GROUND_Y + 6 + (i * 7) % 16, C_PEBBLE);
  char s[56];
  // header
  frame.fillRect(0, 0, SCREEN_W, 18, C_BAR);
  frame.setTextFont(2);
  frame.setTextColor(C_BODY);
  frame.drawString("Sprig's garden", 4, 1);
  frame.setTextDatum(TR_DATUM);
  frame.setTextColor(seeds ? C_GOLD : C_DIM);
  snprintf(s, sizeof s, "%d seed%s", seeds, seeds == 1 ? "" : "s");
  frame.drawString(s, SCREEN_W - 18, 1);
  frame.setTextDatum(TL_DATUM);
  frame.fillEllipse(SCREEN_W - 10, 9, 3, 4, C_SEED);
  // plots
  for (int i = 0; i < PLOTS; i++) {
    int x = PLOT_X0 + i * PLOT_W, cx = x + PLOT_W / 2;
    const Plot &pl = plots[i];
    bool wet = pl.kind != EMPTY && pl.thirst < DRY_STEPS && !ripe(pl);
    frame.fillRoundRect(x + 3, GROUND_Y - 2, PLOT_W - 6, 8, 3, wet ? C_WET : C_BED);
    if (pl.kind != EMPTY) drawPlant(cx, pl, now);
    if (i == sel) {  // a marker under the chosen plot
      frame.drawRoundRect(x + 1, 40, PLOT_W - 2, GROUND_Y - 38, 4, C_SEL);
    }
  }
  // watering splash
  if (splashPlot >= 0 && now - splashMs < 700) {
    int cx = PLOT_X0 + splashPlot * PLOT_W + PLOT_W / 2, t = (now - splashMs) / 25;
    for (int d = 0; d < 4; d++) frame.fillCircle(cx - 9 + d * 6, 34 + (t + d * 9) % 50 + (d % 2) * 10, 1, C_WATER);
  }
  drawSprig(now);
  // about the chosen plot
  const Plot &pl = plots[sel];
  const char *action;
  if (pl.kind == EMPTY) {
    snprintf(s, sizeof s, "plot %d: empty", sel + 1);
    action = seeds ? "plant" : nullptr;
  } else if (ripe(pl)) {
    snprintf(s, sizeof s, "%s: ripe, %d berries!", KINDS[pl.kind].name, KINDS[pl.kind].berries);
    action = "pick";
  } else {
    int mins = ((KINDS[pl.kind].ripe - pl.growth) * 5 + 59) / 60;  // at full speed
    snprintf(s, sizeof s, "%s: %d%%, ~%d min%s", KINDS[pl.kind].name, pl.growth * 100 / KINDS[pl.kind].ripe, mins,
             pl.thirst >= WILT_STEPS ? ", wilting" : pl.thirst >= DRY_STEPS ? ", thirsty" : "");
    action = "water";
  }
  frame.setTextFont(2);
  frame.setTextColor(C_TEXT);
  frame.drawString(s, 4, 136);
  frame.setTextColor(C_DIM);
  frame.drawString("win seeds in the games", 4, SCREEN_H - 16);
  if (now - msgMs < 3000 && msg[0]) {
    frame.setTextColor(C_GOLD);
    frame.setTextDatum(TC_DATUM);
    frame.drawString(msg, SCREEN_W / 2 + 20, 22);
    frame.setTextDatum(TL_DATUM);
  }
  drawHints(action, "next");
  pushFrame();
}

void enter() {
  loadGarden();
  grow(millis());
  lastDrawMs = 0;
  msg[0] = 0;
  int growing = 0, ready = 0;
  for (auto &p : plots) growing += p.kind != EMPTY, ready += ripe(p);
  Serial.printf("[screen] Sprig's garden: %d seeds, %d plants (%d ripe)\n", seeds, growing, ready);
}

void leave() {
  grow(millis());
  savePlots(millis());
}

void tick(uint32_t now, const Input &in) {
  grow(now);
  if (in.lowerShort) sel = (sel + 1) % PLOTS, msg[0] = 0;
  if (in.lowerLong) sel = (sel + PLOTS - 1) % PLOTS, msg[0] = 0;
  if (in.upperShort) act(now);
  if (now - lastSaveMs > 120000) savePlots(now);
  bool anim = now - splashMs < 700 || now - munchMs < 1500 || in.any();
  if (now - lastDrawMs < (anim ? 33u : 200u)) return;
  lastDrawMs = now;
  draw(now);
}

}  // namespace

// Called by the games at game over: cheap (one small flash write).
void gardenAddSeeds(int n) {
  if (n <= 0) return;
  loadGarden();
  seeds = min(999, seeds + n);
  saveSeeds();
  Serial.printf("[screen] Sprig's garden: +%d seed%s (%d now)\n", n, n == 1 ? "" : "s", seeds);
}

const Page gardenPage = {"Sprig's garden", enter, leave, tick, PAGE_GAME};
