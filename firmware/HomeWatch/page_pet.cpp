// Sprig: a small round sprout creature that lives on the board.
//
// Sprig grows by age: seed -> sprout -> sapling -> grown. Its age only counts
// while the board is switched on. It has three stats, each 0..100:
//   food     -10 an hour
//   joy       -8 an hour, and -4 an hour more for every fallen leaf lying about
//   energy    -6 an hour awake, +20 an hour asleep
// Now and then it drops a leaf (its "mess"); fallen leaves spoil its mood until
// you sweep them up. If any stat goes below 15 it wilts (its leaves droop and
// it looks poorly), but it never dies: look after it and it perks up again.
// It falls asleep by itself when worn out, and wakes up when fully rested.
//
// Buttons on this page:
//   lower: next action        hold lower: previous action
//   upper: do the action      hold upper: home menu (as on every page)
// Actions: Feed, Play (a game of Berry catch: what it catches feeds Sprig),
// Sleep/Wake, Clean.
//
// petService() (bottom of this file) keeps Sprig going in the background,
// whatever page is showing: it updates the stats once a second and saves them
// to flash (Preferences namespace "pet") every 5 minutes, and about 10 s after
// you do something on this page.

#include <Preferences.h>
#include <stdarg.h>
#include "games.h"
#include "display.h"
#include "settings.h"
#include "hostlink.h"  // the PC locked or asleep: Sprig naps

namespace {

// ---- tuning ------------------------------------------------------------------------------
constexpr float FOOD_PER_HOUR = -10;
constexpr float JOY_PER_HOUR = -8;
constexpr float JOY_PER_LEAF_PER_HOUR = -4;  // extra, for each fallen leaf lying about
constexpr float ENERGY_AWAKE_PER_HOUR = -6;
constexpr float ENERGY_ASLEEP_PER_HOUR = 20;
constexpr float WILT_BELOW = 15;      // any stat under this: it wilts
constexpr float RECOVER_AT = 20;      // every stat at least this: it perks up again
constexpr float NEEDY_BELOW = 35;     // under this a stat shows as a need ("Hungry", ...)
constexpr int MAX_LEAVES = 3;
constexpr long LEAF_EVERY_S = 90L * 60;  // awake, it drops a leaf about every 90 minutes on average
constexpr uint32_t SAVE_EVERY_MS = 5UL * 60 * 1000;
constexpr uint32_t SAVE_AFTER_ACTION_MS = 10 * 1000;

// Growth stages, by age (time the board has been on since the seed was planted).
struct Stage {
  const char *name;
  uint32_t fromAgeS;
};
const Stage STAGES[] = {
    {"Seed", 0},
    {"Sprout", 30UL * 60},          // after 30 minutes
    {"Sapling", 24UL * 3600},       // after 1 day
    {"Grown", 4UL * 24 * 3600},     // after 4 days
};
constexpr int STAGE_COUNT = sizeof(STAGES) / sizeof(STAGES[0]);

// ---- colours (RGB565: 5 bits red, 6 green, 5 blue) ------------------------------------
constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
constexpr uint16_t C_HEADER = rgb(120, 200, 110);
constexpr uint16_t C_SKY = rgb(16, 28, 38), C_NIGHT = rgb(6, 8, 24);
constexpr uint16_t C_SOIL = rgb(74, 52, 34), C_PEBBLE = rgb(112, 84, 56);
constexpr uint16_t C_BODY = rgb(120, 205, 95), C_BODY_SHINE = rgb(175, 235, 145);
constexpr uint16_t C_BODY_WILT = rgb(160, 150, 85), C_BODY_WILT_SHINE = rgb(190, 180, 120);
constexpr uint16_t C_SEED = rgb(185, 135, 80), C_SEED_WILT = rgb(140, 115, 90), C_CRACK = rgb(110, 70, 40);
constexpr uint16_t C_STEM = rgb(70, 140, 60);
constexpr uint16_t C_LEAF = rgb(55, 165, 70), C_LEAF_WILT = rgb(150, 125, 55), C_VEIN = rgb(30, 100, 40);
constexpr uint16_t C_DEAD_LEAF = rgb(150, 95, 45), C_DEAD_VEIN = rgb(100, 60, 30);
constexpr uint16_t C_PETAL = rgb(255, 150, 200), C_PETAL_CORE = rgb(255, 220, 90);
constexpr uint16_t C_EYE = rgb(25, 30, 25), C_CHEEK = rgb(255, 150, 150), C_MOUTH = rgb(70, 30, 30);
constexpr uint16_t C_MOON = rgb(240, 230, 170), C_ZZZ = rgb(150, 180, 255);
constexpr uint16_t C_BERRY = rgb(230, 50, 70), C_TOY = rgb(255, 210, 60), C_SPARKLE = rgb(255, 255, 200);
constexpr uint16_t C_BAR_EDGE = rgb(70, 70, 82);
constexpr uint16_t C_SELECTED = 0x1A5F;  // the same blue as the home menu's highlight

// ---- layout --------------------------------------------------------------------------------
constexpr int SCENE_W = 166;     // the creature's little scene, on the left
constexpr int GROUND_Y = 142;    // top of the soil strip
constexpr int CREATURE_X = 82;   // middle of the scene
constexpr int PANEL_X = 172;     // stats panel on the right
constexpr uint32_t FRAME_MS = 66;  // redraw ~15 times a second (enough for its little animations)

// ---- the pet itself (kept up to date by petService) --------------------------------------

// Everything that is saved to flash. If you change this struct, bump version:
// an old save with a different version is then ignored and a new seed is planted.
struct PetState {
  uint8_t version = 1;
  bool asleep = false;
  uint8_t leaves = 0;   // fallen leaves lying about (the "messes")
  uint32_t ageS = 0;    // seconds the board has been on since the seed was planted
  float food = 80, joy = 80, energy = 80;
};
PetState pet;
bool loaded = false;
bool wilted = false;    // worked out from the stats; not saved
int stage = 0;          // index into STAGES
uint32_t lastStepMs = 0, lastSaveMs = 0, actionMs = 0;
bool saveSoon = false;  // something happened; save SAVE_AFTER_ACTION_MS after actionMs
bool playNow = false;   // Play was chosen: open Berry catch

// Prints pet news to Serial, printf style: "[screen] Sprig: ..." when its page is
// showing, "[pet] Sprig: ..." when it happens in the background.
void petLog(const char *fmt, ...) {
  char buf[160];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buf, sizeof buf, fmt, args);
  va_end(args);
  Serial.printf("%s Sprig: %s\n", currentPage() == &petPage ? "[screen]" : "[pet]", buf);
}

int stageFor(uint32_t ageS) {
  int s = 0;
  for (int i = 0; i < STAGE_COUNT; i++)
    if (ageS >= STAGES[i].fromAgeS) s = i;
  return s;
}

float lowestStat() { return fminf(pet.food, fminf(pet.joy, pet.energy)); }

float clampStat(float v) {
  if (isnan(v)) return 50;  // a damaged save; start from the middle
  return constrain(v, 0.0f, 100.0f);
}

int pct(float v) { return (int)(v + 0.5f); }  // a stat as a whole number, for printing

void savePet(uint32_t now) {
  Preferences prefs;
  prefs.begin("pet", false);
  prefs.putBytes("state", &pet, sizeof pet);
  prefs.end();
  lastSaveMs = now;
  saveSoon = false;
}

void loadPet(uint32_t now) {
  Preferences prefs;
  prefs.begin("pet", false);
  PetState saved;
  bool ok = prefs.getBytesLength("state") == sizeof(PetState);
  if (ok) {
    prefs.getBytes("state", &saved, sizeof saved);
    ok = saved.version == PetState().version;
  }
  prefs.end();

  loaded = true;
  lastStepMs = lastSaveMs = now;
  if (ok) {
    pet = saved;
  } else {
    pet = PetState();  // a fresh seed
    saveSoon = true;
    actionMs = now;
  }
  pet.food = clampStat(pet.food);
  pet.joy = clampStat(pet.joy);
  pet.energy = clampStat(pet.energy);
  if (pet.leaves > MAX_LEAVES) pet.leaves = MAX_LEAVES;
  stage = stageFor(pet.ageS);
  wilted = lowestStat() < WILT_BELOW;
  char age[16];
  fmtDuration(age, sizeof age, pet.ageS);
  Serial.printf("[pet] Sprig: %s; %s, age %s, food %d, joy %d, energy %d, %d fallen leaves, %s\n",
                ok ? "loaded" : "no saved pet, a new seed is planted", STAGES[stage].name, age, pct(pet.food),
                pct(pet.joy), pct(pet.energy), pet.leaves, pet.asleep ? "asleep" : "awake");
}

// Moves the pet's life on by secs seconds (normally 1).
void stepPet(uint32_t secs) {
  float hours = secs / 3600.0f;
  pet.ageS += secs;
  pet.food = clampStat(pet.food + FOOD_PER_HOUR * hours);
  pet.joy = clampStat(pet.joy + (JOY_PER_HOUR + JOY_PER_LEAF_PER_HOUR * pet.leaves) * hours);
  pet.energy = clampStat(pet.energy + (pet.asleep ? ENERGY_ASLEEP_PER_HOUR : ENERGY_AWAKE_PER_HOUR) * hours);

  // Now and then (only while awake) it drops a leaf.
  if (!pet.asleep && pet.leaves < MAX_LEAVES && random(LEAF_EVERY_S) < (long)secs) {
    pet.leaves++;
    petLog("dropped a leaf (%d on the ground; they spoil its mood until swept up)", pet.leaves);
  }

  // It nods off by itself when worn out, and wakes up when fully rested.
  if (!pet.asleep && pet.energy < 5) {
    pet.asleep = true;
    petLog("was worn out and fell asleep");
  } else if (pet.asleep && pet.energy >= 100) {
    pet.asleep = false;
    petLog("woke up, fully rested");
  }

  int s = stageFor(pet.ageS);
  if (s != stage) {
    stage = s;
    char age[16];
    fmtDuration(age, sizeof age, pet.ageS);
    petLog("grew! It is now at the %s stage (age %s)", STAGES[stage].name, age);
    saveSoon = true;
    actionMs = millis();
  }

  float low = lowestStat();
  if (!wilted && low < WILT_BELOW) {
    wilted = true;
    petLog("is wilting (food %d, joy %d, energy %d): it needs looking after", pct(pet.food), pct(pet.joy),
           pct(pet.energy));
  } else if (wilted && low >= RECOVER_AT) {
    wilted = false;
    petLog("perked up again");
  }
}

// ---- the page: state ------------------------------------------------------------------

enum Action : uint8_t { FEED, PLAY, SLEEP, CLEAN, ACTION_COUNT };
enum Anim : uint8_t { ANIM_NONE, ANIM_EAT, ANIM_PLAY, ANIM_SWEEP, ANIM_CHEER };
enum Mood : uint8_t { ASLEEP, WILTED, NERVOUS, SAD, CONTENT, HAPPY };

int selected = FEED;
Anim anim = ANIM_NONE;
uint32_t animStartMs = 0, animLenMs = 0;
uint8_t sweptLeaves = 0;   // how many sparkles the sweep animation shows
char message[40] = "";     // its reply to your last action
uint32_t messageMs = 0;
uint32_t lastDrawMs = 0;
bool dirty = true;

// Reactions to what goes on around it (petNotify, and the PC's sleep in petService).
constexpr uint32_t NERVOUS_MS = 10UL * 60 * 1000;
uint32_t nervousUntilMs = 0;   // after a warning in the Security log
uint32_t cheerAtMs = 0;        // a Claude session finished: cheer (now, or when its page opens within 2 min)
bool napForPc = false;         // it dozed off because the PC went to sleep / locked
bool nervous(uint32_t now) { return nervousUntilMs && (int32_t)(nervousUntilMs - now) > 0; }

// Where fallen leaves lie, left and right of the creature.
const int8_t LEAF_SPOT_X[MAX_LEAVES] = {-60, 54, -38};

const char *actionLabel(int a) {
  switch (a) {
    case FEED: return "Feed";
    case PLAY: return "Play";
    case SLEEP: return pet.asleep ? "Wake" : "Sleep";
    default: return "Clean";
  }
}

Mood mood() {
  if (pet.asleep) return ASLEEP;
  if (wilted) return WILTED;
  if (nervous(millis())) return NERVOUS;
  if (lowestStat() < NEEDY_BELOW) return SAD;
  if (lowestStat() >= 70 && pet.leaves == 0) return HAPPY;
  return CONTENT;
}

// One line saying how it feels, and the colour to show it in.
const char *moodText(uint16_t &color) {
  if (pet.asleep) { color = C_ZZZ; return napForPc ? "Napping with the PC" : "Asleep... zzz"; }
  if (wilted) { color = TFT_RED; return "Wilting! Needs care"; }
  if (anim == ANIM_CHEER) { color = TFT_GREEN; return "Claude's done!"; }
  if (nervous(millis())) { color = TFT_ORANGE; return "Nervous: see the log"; }
  if (pet.food < NEEDY_BELOW) { color = TFT_ORANGE; return "Hungry"; }
  if (pet.energy < NEEDY_BELOW) { color = TFT_ORANGE; return "Sleepy"; }
  if (pet.joy < NEEDY_BELOW) { color = TFT_ORANGE; return "Bored"; }
  if (pet.leaves) { color = TFT_YELLOW; return "Wants a tidy-up"; }
  if (mood() == HAPPY) { color = TFT_GREEN; return "Happy!"; }
  color = TFT_LIGHTGREY;
  return "Content";
}

void say(const char *text, uint32_t now) {
  snprintf(message, sizeof message, "%s", text);
  messageMs = now;
}

void startAnim(Anim a, uint32_t lenMs, uint32_t now) {
  anim = a;
  animStartMs = now;
  animLenMs = lenMs;
}

void doAction(uint32_t now) {
  const char *name = actionLabel(selected);  // before Sleep/Wake flips it
  switch (selected) {
    case FEED:
      if (pet.asleep) say("Shh... it's asleep", now);
      else if (pet.food >= 95) say("Not hungry", now);
      else {
        pet.food = clampStat(pet.food + 25);
        pet.joy = clampStat(pet.joy + 3);
        startAnim(ANIM_EAT, 1400, now);
        say("Yum!", now);
      }
      break;
    case PLAY:
      if (pet.asleep) say("Shh... it's asleep", now);
      else if (pet.energy < 10) say("Too tired to play", now);
      else {
        pet.joy = clampStat(pet.joy + 20);
        pet.energy = clampStat(pet.energy - 8);
        pet.food = clampStat(pet.food - 4);
        startAnim(ANIM_PLAY, 2500, now);
        say("Wheee!", now);
        playNow = true;  // the game: Berry catch (after this action is logged and saved)
      }
      break;
    case SLEEP:
      pet.asleep = !pet.asleep;
      napForPc = false;  // you decide now, not the PC
      anim = ANIM_NONE;
      say(pet.asleep ? "Good night" : "Good morning!", now);
      break;
    case CLEAN:
      if (!pet.leaves) say("Already tidy", now);
      else {
        sweptLeaves = pet.leaves;
        pet.leaves = 0;
        pet.joy = clampStat(pet.joy + 5);
        startAnim(ANIM_SWEEP, 1000, now);
        say("All swept up", now);
      }
      break;
  }
  saveSoon = true;  // petService saves it about 10 s from now
  actionMs = now;
  Serial.printf("[screen] Sprig: %s -> \"%s\" (food %d, joy %d, energy %d, %d leaves, %s)\n", name, message,
                pct(pet.food), pct(pet.joy), pct(pet.energy), pet.leaves, pet.asleep ? "asleep" : "awake");
}

// ---- drawing ----------------------------------------------------------------------------

// A leaf, drawn as a kite shape from its base (bx, by) toward angleDeg
// (0 = straight up, 90 = right, -90 = left, 180 = down), len pixels long.
void drawLeaf(float bx, float by, float angleDeg, float len, float halfW, uint16_t color, uint16_t vein) {
  float a = angleDeg * DEG_TO_RAD;
  float dx = sinf(a), dy = -cosf(a);  // along the leaf
  float px = cosf(a), py = sinf(a);   // across the leaf
  int x0 = (int)bx, y0 = (int)by;
  int tipX = (int)(bx + dx * len), tipY = (int)(by + dy * len);
  float midX = bx + dx * len * 0.45f, midY = by + dy * len * 0.45f;  // the widest point
  int lx = (int)(midX + px * halfW), ly = (int)(midY + py * halfW);
  int rx = (int)(midX - px * halfW), ry = (int)(midY - py * halfW);
  frame.fillTriangle(x0, y0, lx, ly, tipX, tipY, color);
  frame.fillTriangle(x0, y0, rx, ry, tipX, tipY, color);
  frame.drawLine(x0, y0, tipX, tipY, vein);
}

// A mouth line: a smile when bend > 0 (middle lower than the ends), a frown when bend < 0.
void drawCurve(int cx, int my, int halfW, int bend) {
  int px = cx - halfW, py = my;
  for (int i = -halfW + 1; i <= halfW; i++) {
    float t = (float)i / halfW;
    int y = my + (int)lroundf(bend * (1 - t * t));
    frame.drawLine(px, py, cx + i, y, C_MOUTH);
    frame.drawLine(px, py + 1, cx + i, y + 1, C_MOUTH);  // two pixels thick
    px = cx + i;
    py = y;
  }
}

void drawSparkle(int x, int y, int size) {
  frame.drawFastHLine(x - size, y, 2 * size + 1, C_SPARKLE);
  frame.drawFastVLine(x, y - size, 2 * size + 1, C_SPARKLE);
}

void drawFace(int cx, int cy, int r, uint16_t body, uint32_t now) {
  int ex = r * 38 / 100, ey = cy - r / 10, er = max(2, r / 7);  // eyes: offset, height, size
  int my = cy + r * 38 / 100, mw = max(3, r / 4);               // mouth: height, half width
  Mood m = mood();
  if (anim == ANIM_PLAY || anim == ANIM_SWEEP || anim == ANIM_CHEER) m = HAPPY;

  // Eyes.
  for (int side = -1; side <= 1; side += 2) {
    int x = cx + side * ex;
    if (m == ASLEEP) {
      frame.fillRect(x - er, ey, 2 * er + 1, 2, C_EYE);  // closed
    } else if (m == NERVOUS) {
      // wide open, small pupils darting left and right
      frame.fillCircle(x, ey, er + 1, TFT_WHITE);
      frame.fillCircle(x + ((now / 700) % 2 ? 1 : -1), ey, max(1, er / 2), C_EYE);
    } else if (m == HAPPY) {
      // happy eyes: little upside-down Vs
      frame.drawLine(x - er, ey + 1, x, ey - er + 1, C_EYE);
      frame.drawLine(x, ey - er + 1, x + er, ey + 1, C_EYE);
      frame.drawLine(x - er, ey + 2, x, ey - er + 2, C_EYE);
      frame.drawLine(x, ey - er + 2, x + er, ey + 2, C_EYE);
    } else if (now % 3700 < 130) {
      frame.fillRect(x - er, ey, 2 * er + 1, 2, C_EYE);  // a blink every few seconds
    } else {
      frame.fillCircle(x, ey, er, C_EYE);
      frame.drawPixel(x - er / 2, ey - er / 2, TFT_WHITE);  // a glint
      if (m == WILTED) frame.fillRect(x - er, ey - er, 2 * er + 1, er, body);  // heavy eyelids
    }
  }
  if (m == HAPPY)  // rosy cheeks
    for (int side = -1; side <= 1; side += 2) frame.fillCircle(cx + side * (ex + er + 2), my - 3, max(1, r / 9), C_CHEEK);

  // Mouth.
  if (anim == ANIM_EAT) {
    uint32_t t = now - animStartMs;
    bool open = t < 600 || ((t - 600) / 160) % 2 == 0;  // open for the berry, then chomp chomp
    if (open) frame.fillCircle(cx, my, mw / 2 + 1, C_MOUTH);
    else frame.drawFastHLine(cx - mw / 2, my, mw, C_MOUTH);
    return;
  }
  switch (m) {
    case ASLEEP:
      frame.drawCircle(cx, my, 2, C_MOUTH);
      break;
    case HAPPY:  // an open grin: the lower half of a disc
      frame.fillCircle(cx, my - 1, mw, C_MOUTH);
      frame.fillRect(cx - mw, my - 1 - mw, 2 * mw + 1, mw + 1, body);
      break;
    case CONTENT:
      drawCurve(cx, my, mw, 2);
      break;
    case SAD:
      drawCurve(cx, my + 2, mw, -2);
      break;
    case NERVOUS:   // a wobbly line, and a drop of sweat on its brow
      frame.fillCircle(cx + r * 2 / 3, cy - r / 2, 2, C_ZZZ);
      frame.fillTriangle(cx + r * 2 / 3 - 2, cy - r / 2, cx + r * 2 / 3 + 2, cy - r / 2, cx + r * 2 / 3, cy - r / 2 - 5, C_ZZZ);
      // fall through
    case WILTED: {  // a wobbly line
      int px = cx - mw, py = my;
      for (int k = 1; px < cx + mw; k++) {
        int nx = px + 2, ny = my + (k % 2 ? 1 : -1);
        frame.drawLine(px, py, nx, ny, C_MOUTH);
        px = nx;
        py = ny;
      }
      break;
    }
  }
}

void drawCreature(uint32_t now) {
  int cx = CREATURE_X;
  bool droop = wilted;
  // It bobs gently as it breathes (slower asleep), and hops while playing.
  float bob = sinf(now / (pet.asleep ? 900.0f : 500.0f)) * 1.5f;
  if (anim == ANIM_PLAY) bob = -fabsf(sinf((now - animStartMs) / 1000.0f * 2 * PI)) * 16;
  if (anim == ANIM_CHEER) bob = -fabsf(sinf((now - animStartMs) / 1000.0f * 3 * PI)) * 12;  // quick little jumps
  if (anim == ANIM_NONE && !pet.asleep && nervous(now)) bob = sinf(now / 60.0f) * 1.0f;      // trembling

  int r;  // body radius; ry is its height for the seed, which is an oval
  switch (stage) {
    case 0: r = 13; break;
    case 1: r = 18; break;
    case 2: r = 23; break;
    default: r = 28; break;
  }
  int ry = stage == 0 ? 16 : r;
  int cy = GROUND_Y - ry + (int)bob;  // sitting on the ground
  uint16_t leaf = droop ? C_LEAF_WILT : C_LEAF;
  uint16_t body;

  if (stage == 0) {
    // Seed: an oval shell, cracked at the top, with a tiny shoot peeking out.
    body = droop ? C_SEED_WILT : C_SEED;
    drawLeaf(cx + 1, cy - ry + 3, droop ? 110 : 20, 9, 3, leaf, C_VEIN);
    frame.fillEllipse(cx, cy, r, ry, body);
    frame.drawLine(cx - 6, cy - 12, cx - 2, cy - 9, C_CRACK);
    frame.drawLine(cx - 2, cy - 9, cx + 1, cy - 13, C_CRACK);
    frame.drawLine(cx + 1, cy - 13, cx + 5, cy - 10, C_CRACK);
  } else {
    // Stem and leaves first, so the round body covers their bottom ends.
    body = droop ? C_BODY_WILT : C_BODY;
    int top = cy - r;
    int stemLen = stage == 1 ? 7 : stage == 2 ? 10 : 13;
    if (droop) stemLen = stemLen * 2 / 3;
    int sy = top - stemLen;  // where the leaves grow from
    frame.fillRect(cx - 1, sy, 3, stemLen + 3, droop ? C_LEAF_WILT : C_STEM);
    float sway = sinf(now / 700.0f) * 6;  // the leaves sway a little (degrees)
    float hang = droop ? 75 : 0;          // wilting: the leaves hang down
    if (stage == 1) {
      drawLeaf(cx, sy + 2, 45 + hang + sway, 15, 5, leaf, C_VEIN);
    } else {
      float len = stage == 2 ? 17 : 21, w = stage == 2 ? 6 : 7;
      drawLeaf(cx, sy + 2, -50 - hang + sway, len, w, leaf, C_VEIN);
      drawLeaf(cx, sy + 2, 50 + hang + sway, len, w, leaf, C_VEIN);
    }
    if (stage == 3) {  // grown: a flower on top (it nods over when wilting)
      int fx = cx + (droop ? 7 : 0), fy = sy - 3 + (droop ? 5 : 0);
      uint16_t petal = droop ? C_DEAD_LEAF : C_PETAL;
      for (int i = 0; i < 5; i++) {
        float a = i * 72 * DEG_TO_RAD;
        frame.fillCircle(fx + (int)(cosf(a) * 5), fy + (int)(sinf(a) * 5), 3, petal);
      }
      frame.fillCircle(fx, fy, 3, C_PETAL_CORE);
    }
    frame.fillCircle(cx, cy, r, body);
    frame.fillCircle(cx - r / 3, cy - r / 3, r / 4, droop ? C_BODY_WILT_SHINE : C_BODY_SHINE);  // a shine
  }
  drawFace(cx, cy, r, body, now);

  // Extras for what it's doing.
  uint32_t t = now - animStartMs;
  if (pet.asleep) {  // z's floating up
    frame.setTextFont(2);
    frame.setTextColor(C_ZZZ);
    for (int k = 0; k < 2; k++) {
      int rise = (now / 50 + k * 25) % 50;
      frame.drawString("z", cx + r / 2 + 6 + rise / 5 + k * 6, cy - ry - 6 - rise * 2 / 3);
    }
  }
  if (anim == ANIM_EAT && t < 600) {  // a berry flies into its mouth
    float k = t / 600.0f;
    int mouthY = cy + r * 38 / 100;
    int bx = cx + (int)(45 * (1 - k)), by = (cy - 45) + (int)((mouthY - (cy - 45)) * k);
    frame.fillCircle(bx, by, 4, C_BERRY);
    frame.fillRect(bx, by - 6, 2, 3, C_LEAF);
  }
  if (anim == ANIM_CHEER) {  // sparkles bursting around it
    for (int k = 0; k < 6; k++) {
      float a = k * 60 * DEG_TO_RAD + t / 400.0f;
      int dist = r + 8 + (int)((t % 700) / 70);
      drawSparkle(cx + (int)(cosf(a) * dist), cy - 4 + (int)(sinf(a) * dist * 0.7f), 2 + (k + t / 150) % 3);
    }
  }
  if (anim == ANIM_PLAY) {  // a little ball circling over its head
    float k = t / 1000.0f;
    int tx = cx + (int)(cosf(k * 5) * (r + 12)), ty = cy - ry - 10 + (int)(sinf(k * 5) * 8);
    frame.fillCircle(tx, ty, 4, C_TOY);
    frame.drawPixel(tx - 1, ty - 1, TFT_WHITE);
  }
}

void drawScene(uint32_t now) {
  uint16_t sky = pet.asleep ? C_NIGHT : C_SKY;
  frame.fillRect(0, 18, SCENE_W, GROUND_Y - 18, sky);
  if (pet.asleep) {  // night: a crescent moon and a few stars
    frame.fillCircle(22, 36, 9, C_MOON);
    frame.fillCircle(27, 32, 8, sky);
    static const uint8_t STAR_XY[5][2] = {{50, 28}, {120, 34}, {148, 60}, {12, 70}, {96, 24}};
    for (const auto &s : STAR_XY) frame.drawPixel(s[0], s[1], C_MOON);
  }
  frame.fillRect(0, GROUND_Y, SCENE_W, 8, C_SOIL);
  for (int x = 6; x < SCENE_W; x += 23) frame.fillRect(x, GROUND_Y + 3 + (x / 23) % 3, 2, 2, C_PEBBLE);

  // Fallen leaves lying on the ground.
  for (int i = 0; i < pet.leaves; i++)
    drawLeaf(CREATURE_X + LEAF_SPOT_X[i], GROUND_Y - 1, LEAF_SPOT_X[i] > 0 ? 80 : -80, 12, 4, C_DEAD_LEAF, C_DEAD_VEIN);

  drawCreature(now);

  if (anim == ANIM_SWEEP) {  // sparkles where the leaves were
    float k = (now - animStartMs) / (float)animLenMs;  // 0 .. 1
    int size = (int)(sinf(k * PI) * 6);
    for (int i = 0; i < sweptLeaves; i++) drawSparkle(CREATURE_X + LEAF_SPOT_X[i], GROUND_Y - 6, size);
  }
}

void drawStatBar(int y, const char *label, float v, uint16_t color) {
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);
  frame.setTextColor(TFT_LIGHTGREY);
  frame.drawString(label, PANEL_X, y);
  const int bx = PANEL_X + 50, bw = 68, bh = 10, by = y + 3;
  frame.drawRect(bx, by, bw, bh, C_BAR_EDGE);
  frame.fillRect(bx + 1, by + 1, (int)(v * (bw - 2) / 100), bh - 2, v < WILT_BELOW ? TFT_RED : color);
  char num[6];
  snprintf(num, sizeof num, "%d", pct(v));
  frame.setTextDatum(TR_DATUM);
  frame.drawString(num, SCREEN_W - 2, y);
  frame.setTextDatum(TL_DATUM);
}

void drawPanel(uint32_t now) {
  drawStatBar(22, "Food", pet.food, TFT_ORANGE);
  drawStatBar(40, "Joy", pet.joy, rgb(255, 120, 190));
  drawStatBar(58, "Energy", pet.energy, TFT_SKYBLUE);

  char line[40], age[16];
  fmtDuration(age, sizeof age, pet.ageS);
  snprintf(line, sizeof line, "%s, age %s", STAGES[stage].name, age);
  frame.setTextFont(2);
  frame.setTextColor(TFT_LIGHTGREY);
  frame.drawString(line, PANEL_X, 80);

  uint16_t color;
  const char *text = moodText(color);
  frame.setTextColor(color);
  frame.drawString(text, PANEL_X, 98);

  if (message[0] && now - messageMs < 4000) {  // its reply to your last action
    frame.setTextColor(TFT_WHITE);
    char quoted[sizeof message + 2];
    snprintf(quoted, sizeof quoted, "\"%s\"", message);
    drawClipped(quoted, PANEL_X, 118, SCREEN_W - PANEL_X - 2);
  }
}

void drawActions() {
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);
  int x = 6, y = SCREEN_H - 16;
  for (int a = 0; a < ACTION_COUNT; a++) {
    const char *t = actionLabel(a);
    int w = frame.textWidth(t);
    if (a == selected) {
      frame.fillRoundRect(x - 4, y - 1, w + 8, 17, 3, C_SELECTED);
      frame.setTextColor(TFT_WHITE);
    } else {
      frame.setTextColor(TFT_LIGHTGREY);
    }
    frame.drawString(t, x, y);
    x += w + 14;
  }
  drawHints("do it", "next");
}

void draw(uint32_t now) {
  frame.fillSprite(TFT_BLACK);
  char right[40], dur[16];
  fmtDuration(dur, sizeof dur, totalRuntimeS());
  snprintf(right, sizeof right, "board on %s in total", dur);
  drawHeader("Sprig", right, C_HEADER);
  drawScene(now);
  drawPanel(now);
  drawActions();
  pushFrame();
}

// ---- the page ----------------------------------------------------------------------------

void enter() {
  petService(millis());  // makes sure the pet has been loaded
  anim = ANIM_NONE;
  message[0] = 0;
  dirty = true;
  if (cheerAtMs && millis() - cheerAtMs < 120000 && !pet.asleep) {  // a Claude session finished just now
    startAnim(ANIM_CHEER, 2500, millis());
    say("Yay, Claude's done!", millis());
  }
  cheerAtMs = 0;
  char age[16], on[16];
  fmtDuration(age, sizeof age, pet.ageS);
  fmtDuration(on, sizeof on, totalRuntimeS());
  Serial.printf("[screen] Sprig: %s, age %s, food %d, joy %d, energy %d, %d fallen leaves, %s%s; "
                "board on %s in total; > %s\n",
                STAGES[stage].name, age, pct(pet.food), pct(pet.joy), pct(pet.energy), pet.leaves,
                pet.asleep ? "asleep" : "awake", wilted ? ", wilting" : "", on, actionLabel(selected));
}

void tick(uint32_t now, const Input &in) {
  if (in.lowerShort || in.lowerLong || in.lowerRepeat) {  // hold: back, one action at a time
    int step = in.lowerShort ? 1 : ACTION_COUNT - 1;  // adding COUNT-1 = going back one
    selected = (selected + step) % ACTION_COUNT;
    Serial.printf("[screen] Sprig: > %s\n", actionLabel(selected));
    dirty = true;
  }
  if (in.upperShort) {
    doAction(now);
    if (playNow) {  // Play is a game of Berry catch (it feeds Sprig what it catches)
      playNow = false;
      Serial.println("[screen] Sprig: Play -> Berry catch");
      openPage(&berriesPage);
      return;
    }
    dirty = true;
  }
  if (anim != ANIM_NONE && now - animStartMs >= animLenMs) anim = ANIM_NONE;
  if (dirty || now - lastDrawMs >= FRAME_MS) {
    draw(now);
    lastDrawMs = now;
    dirty = false;
  }
}

}  // namespace

const Page petPage = {"Sprig (pet)", enter, [] {}, tick, 0};

// Runs every loop, whatever page is showing (see runServices in apps.cpp).
void petService(uint32_t now) {
  if (!loaded) loadPet(now);
  if (now - lastStepMs >= 1000) {
    uint32_t secs = (now - lastStepMs) / 1000;
    lastStepMs += secs * 1000;  // keep the leftover milliseconds, so no time is lost
    stepPet(secs);
    // It dozes off while the PC is locked, or asleep (the board still on USB
    // power but the companion silent), and wakes up with it.
    static bool pcResting = false;
    const HostStats &h = hostStats();
    bool alive = hostLinkAlive(now);
    bool resting = pcResting;  // a short silence (the companion restarting) changes nothing
    if (alive) resting = h.locked;
    else if (h.valid && now - h.receivedMs > 60000) resting = batteryMillivolts() > 4500;  // on battery: unplugged, not asleep
    if (resting != pcResting) {
      pcResting = resting;
      if (resting && !pet.asleep) {
        pet.asleep = true;
        napForPc = true;
        anim = ANIM_NONE;
        petLog("dozed off: the PC is %s", alive ? "locked" : "asleep");
      } else if (!resting && napForPc) {
        if (pet.asleep) {
          pet.asleep = false;
          petLog("woke up with the PC");
        }
        napForPc = false;
      }
      saveSoon = true;
      actionMs = now;
    }
  }
  bool actionSaveDue = saveSoon && now - actionMs >= SAVE_AFTER_ACTION_MS;
  if (actionSaveDue || now - lastSaveMs >= SAVE_EVERY_MS) savePet(now);
}

void petNotify(PetNews news) {
  uint32_t now = millis();
  if (!loaded) loadPet(now);
  if (news == PET_CLAUDE_DONE) {
    if (pet.asleep) return;
    pet.joy = clampStat(pet.joy + 5);
    cheerAtMs = now;
    if (currentPage() == &petPage) {
      startAnim(ANIM_CHEER, 2500, now);
      say("Yay, Claude's done!", now);
      cheerAtMs = 0;
    }
    petLog("cheered: a Claude session finished");
  } else {
    nervousUntilMs = now + NERVOUS_MS;
    pet.joy = clampStat(pet.joy - 3);
    petLog("got nervous: a warning went into the Security log");
  }
  dirty = true;
}

uint32_t petAgeS() {
  if (!loaded) loadPet(millis());
  return pet.ageS;
}

void petTreat(float food, float joy) {
  if (!loaded) loadPet(millis());
  pet.food = clampStat(pet.food + food);
  pet.joy = clampStat(pet.joy + joy);
  saveSoon = true;
  actionMs = millis();
  petLog("got a treat from a game (food +%d, joy +%d)", (int)food, (int)joy);
}
