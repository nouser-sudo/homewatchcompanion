// Root Delve: an idle dungeon crawler. Sprig explores the depths under the
// garden on its own, floor after floor, for ever: it walks, fights the
// critters it meets, opens chests and picks up glow-moss (the money), seeds and
// berries. Time in the game only passes while its page is open (the owner,
// 2026-12-09): leave it and Sprig waits where it is until you come back.
//
// The strategy: what Sprig carries is only safe once it is banked at camp.
// Retreating banks it but starts again from the last camp; fainting loses it.
// Every 10th floor is a camp (it banks by itself there and becomes the new
// starting point). Gear Sprig finds is kept. Banked moss buys upgrades at camp,
// among them a homing whistle that makes Sprig retreat by itself when its
// health runs low.
//
// Biomes (the owner, 2026-12-09): every 10 floors, from one camp to the next,
// a new biome with its own look, five critters, a mid-boss on its 5th floor and
// a boss on its 10th, and one trait that makes it harder (an upgrade or a piece
// of gear softens it). Ten biomes, then they come round again deeper as Elder,
// Ancient and Primal versions (shifted colours, tougher). Endless: the numbers
// are doubles, and Sprig's gear tiers keep growing with the floors.
// The Bestiary view lists every critter and boss beaten so far.
//
// Ties to the rest of HomeWatch:
//   - a busy PC (the companion's CPU reading) makes the torches burn brighter:
//     Sprig delves up to twice as fast
//   - every 10 of Claude's tool steps write a scroll: a full heal and double
//     attack for 2 minutes of delving
//   - a radio nearby that the board hasn't heard before brings a wandering
//     merchant (carries the loot to camp for a 10% fee) or a shiny critter
//     (tougher, three times the loot). WiFi from the shared scanner (held while
//     this page is open) and Bluetooth when another page runs that scanner.
//   - banked seeds go to Sprig's garden, banked berries feed the real Sprig
//
//   upper tap: next view (Delve, Pack, Camp, Bestiary, Runs)
//   Delve:    lower tap: Rally (heal a quarter, hit harder for a few turns; 90 s cooldown)
//             hold lower: go back to camp and bank the loot
//             hold upper: read a scroll
//   Camp:     lower tap: next upgrade (hold: previous)   hold upper: buy it
//   Bestiary: lower tap: next biome (hold: previous)
//   Runs:     three saves. lower tap: next run   hold upper: play it
//             hold lower twice: start it over (erases it)
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// Saved in flash (Preferences "games", "delve_state", version 2; version 1
// from before the biomes is converted) every 2 minutes when it changed, on
// banking or fainting, and when leaving.

#include <Preferences.h>
#include <math.h>
#include <stdarg.h>
#include <time.h>
#include "games.h"
#include "display.h"
#include "hostlink.h"
#include "settings.h"  // tzOffsetSeconds
#include "scan_wifi.h"
#include "scan_ble.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_BODY = rgb(120, 205, 95), C_SHINE = rgb(175, 235, 145), C_LEAF = rgb(55, 165, 70);
constexpr uint16_t C_EYE = rgb(25, 30, 25), C_PANEL = rgb(28, 30, 40), C_TEXT = rgb(225, 225, 230);
constexpr uint16_t C_DIM = rgb(130, 130, 145), C_GOLD = rgb(255, 210, 60), C_RED = rgb(230, 70, 60);
constexpr uint16_t C_WOOD = rgb(120, 80, 45), C_MOSS = rgb(120, 255, 170), C_HP = rgb(90, 210, 90);
constexpr uint16_t C_SCROLL = rgb(240, 225, 180), C_CYAN = rgb(110, 210, 230), C_WHITE = rgb(240, 240, 240);

constexpr int ROOMS = 5, CAMP_EVERY = 10, BIOMES = 10;
constexpr uint32_t SAVE_EVERY_MS = 120000, RALLY_COOLDOWN_MS = 90000, RADIO_EVERY_MS = 20000;
constexpr int STEPS_PER_SCROLL = 10, MAX_SCROLLS = 9;

uint16_t mix565(uint16_t a, uint16_t b, float t) {  // a to b, t 0..1
  int ar = (a >> 11) & 31, ag = (a >> 5) & 63, ab = a & 31;
  int br = (b >> 11) & 31, bg = (b >> 5) & 63, bb = b & 31;
  return ((int)(ar + (br - ar) * t) << 11) | ((int)(ag + (bg - ag) * t) << 5) | (int)(ab + (bb - ab) * t);
}

// ---- the things down there ---------------------------------------------------
enum Shape : uint8_t { SH_SLIME, SH_GRUB, SH_BUG, SH_SPIDER, SH_MOLE, SH_BAT, SH_FISH, SH_SNAIL, SH_MOTH, SH_JELLY, SH_GOLEM };
struct Critter {
  const char *name;
  Shape shape;
  uint16_t color;
};

enum Trait : uint8_t { T_NONE, T_SPORES, T_SHELLS, T_DODGE, T_BURN, T_FROST, T_REGROW, T_HEAVY, T_TWICE, T_DARK };
enum Deco : uint8_t { D_ROOTS, D_MUSHROOMS, D_CRYSTALS, D_WATER, D_EMBERS, D_ICE, D_BONES, D_PILLARS, D_GEARS, D_STARS };
struct Biome {
  const char *name;
  uint16_t wall, wall2, floor, stone, light;
  Deco deco;
  Trait trait;
  const char *traitText;
  Critter critters[5];
  Critter boss[2];  // the mid-boss (5th floor), the boss (10th)
};

const Biome BIOME[BIOMES] = {
    {"Root tunnels", rgb(58, 40, 28), rgb(44, 30, 22), rgb(78, 56, 38), rgb(96, 84, 74), rgb(255, 170, 50), D_ROOTS, T_NONE,
     "Quiet tunnels: nothing special",
     {{"Mud slime", SH_SLIME, rgb(140, 100, 60)}, {"Grub", SH_GRUB, rgb(235, 220, 180)}, {"Ant soldier", SH_BUG, rgb(200, 60, 45)},
      {"Cave spider", SH_SPIDER, rgb(150, 90, 190)}, {"Mole", SH_MOLE, rgb(120, 110, 115)}},
     {{"Queen Ant", SH_BUG, rgb(230, 90, 40)}, {"Mole King", SH_MOLE, rgb(150, 120, 90)}}},
    {"Mushroom grotto", rgb(40, 34, 48), rgb(30, 24, 36), rgb(64, 52, 60), rgb(90, 80, 100), rgb(200, 255, 150), D_MUSHROOMS, T_SPORES,
     "Spores: Sprig loses turns (Lantern helps)",
     {{"Spore puff", SH_SLIME, rgb(240, 190, 210)}, {"Toadstool", SH_SLIME, rgb(220, 70, 70)}, {"Cave snail", SH_SNAIL, rgb(200, 160, 110)},
      {"Glow moth", SH_MOTH, rgb(190, 240, 120)}, {"Mycelium worm", SH_GRUB, rgb(240, 235, 225)}},
     {{"Puffcap Elder", SH_SLIME, rgb(170, 110, 220)}, {"Gloom Toad", SH_SLIME, rgb(90, 140, 80)}}},
    {"Crystal caves", rgb(30, 36, 56), rgb(22, 26, 42), rgb(50, 58, 84), rgb(120, 150, 200), rgb(130, 230, 255), D_CRYSTALS, T_SHELLS,
     "Hard shells soak up hits (Strength helps)",
     {{"Crystal crab", SH_SPIDER, rgb(140, 200, 240)}, {"Glass bat", SH_BAT, rgb(180, 220, 250)}, {"Shard beetle", SH_BUG, rgb(170, 120, 230)},
      {"Prism slime", SH_SLIME, rgb(230, 110, 220)}, {"Quartz golem", SH_GOLEM, rgb(225, 225, 240)}},
     {{"Geode Golem", SH_GOLEM, rgb(160, 110, 200)}, {"Crystal Wyrm", SH_GRUB, rgb(120, 230, 250)}}},
    {"Underground lake", rgb(24, 40, 46), rgb(16, 30, 36), rgb(30, 70, 110), rgb(70, 100, 110), rgb(150, 220, 255), D_WATER, T_DODGE,
     "Slippery foes dodge (Luck helps)",
     {{"Blind eel", SH_FISH, rgb(220, 215, 200)}, {"Cave frog", SH_SLIME, rgb(90, 190, 90)}, {"Crayfish", SH_SPIDER, rgb(220, 90, 60)},
      {"Pale jelly", SH_JELLY, rgb(200, 225, 255)}, {"Cave fish", SH_FISH, rgb(170, 180, 190)}},
     {{"Snapping Turtle", SH_SNAIL, rgb(80, 130, 70)}, {"Drowned Pike", SH_FISH, rgb(60, 110, 80)}}},
    {"Ember vents", rgb(52, 24, 20), rgb(38, 16, 14), rgb(70, 34, 26), rgb(90, 60, 50), rgb(255, 110, 40), D_EMBERS, T_BURN,
     "Heat burns Sprig in fights (body armour helps)",
     {{"Fire beetle", SH_BUG, rgb(255, 140, 40)}, {"Magma slug", SH_SNAIL, rgb(240, 80, 40)}, {"Ash bat", SH_BAT, rgb(130, 120, 120)},
      {"Cinder slime", SH_SLIME, rgb(170, 40, 40)}, {"Ember moth", SH_MOTH, rgb(255, 170, 60)}},
     {{"Slag Golem", SH_GOLEM, rgb(150, 50, 40)}, {"Cinder Wurm", SH_GRUB, rgb(255, 120, 40)}}},
    {"Frost hollows", rgb(46, 58, 72), rgb(34, 44, 56), rgb(150, 175, 200), rgb(170, 195, 215), rgb(200, 240, 255), D_ICE, T_FROST,
     "Cold makes Sprig miss (a helmet helps)",
     {{"Ice moth", SH_MOTH, rgb(190, 225, 255)}, {"Snow mole", SH_MOLE, rgb(235, 240, 245)}, {"Frost spider", SH_SPIDER, rgb(160, 210, 240)},
      {"Rime slime", SH_SLIME, rgb(170, 235, 240)}, {"Icicle bat", SH_BAT, rgb(140, 180, 230)}},
     {{"Yeti Mole", SH_MOLE, rgb(210, 220, 230)}, {"Frost Matriarch", SH_SPIDER, rgb(120, 190, 255)}}},
    {"Fossil beds", rgb(70, 60, 42), rgb(54, 46, 32), rgb(110, 95, 70), rgb(150, 135, 110), rgb(255, 210, 120), D_BONES, T_REGROW,
     "Old bones knit back together (Strength helps)",
     {{"Bone crawler", SH_SPIDER, rgb(230, 220, 195)}, {"Amber tick", SH_BUG, rgb(230, 150, 40)}, {"Fossil fish", SH_FISH, rgb(200, 190, 165)},
      {"Dust worm", SH_GRUB, rgb(200, 175, 130)}, {"Skull beetle", SH_BUG, rgb(235, 230, 215)}},
     {{"Raptor Bones", SH_GOLEM, rgb(225, 215, 190)}, {"Old Skull", SH_GOLEM, rgb(245, 240, 225)}}},
    {"Sunken ruins", rgb(36, 50, 46), rgb(26, 38, 34), rgb(70, 82, 76), rgb(120, 130, 120), rgb(120, 255, 200), D_PILLARS, T_HEAVY,
     "Guardians hit hard (Toughness helps)",
     {{"Golem shard", SH_GOLEM, rgb(140, 145, 140)}, {"Guard spider", SH_SPIDER, rgb(190, 140, 70)}, {"Moss slime", SH_SLIME, rgb(90, 170, 80)},
      {"Temple bat", SH_BAT, rgb(60, 120, 120)}, {"Rune snail", SH_SNAIL, rgb(90, 140, 230)}},
     {{"Gate Keeper", SH_GOLEM, rgb(70, 160, 150)}, {"Stone Warden", SH_GOLEM, rgb(150, 150, 160)}}},
    {"Clockwork depths", rgb(46, 38, 30), rgb(34, 28, 22), rgb(80, 66, 46), rgb(170, 130, 70), rgb(255, 220, 120), D_GEARS, T_TWICE,
     "Machines strike twice (Toughness helps)",
     {{"Gear bug", SH_BUG, rgb(210, 170, 70)}, {"Spring rat", SH_MOLE, rgb(200, 120, 70)}, {"Cog spider", SH_SPIDER, rgb(190, 160, 90)},
      {"Oil slime", SH_SLIME, rgb(70, 50, 90)}, {"Tin moth", SH_MOTH, rgb(200, 205, 215)}},
     {{"Steam Golem", SH_GOLEM, rgb(200, 120, 70)}, {"Brass Engine", SH_GOLEM, rgb(225, 180, 70)}}},
    {"Starlit abyss", rgb(16, 12, 34), rgb(10, 8, 24), rgb(30, 24, 60), rgb(60, 50, 100), rgb(190, 140, 255), D_STARS, T_DARK,
     "Darkness: Sprig heals slowly (Lantern helps)",
     {{"Void jelly", SH_JELLY, rgb(170, 90, 240)}, {"Comet bat", SH_BAT, rgb(220, 230, 255)}, {"Star moth", SH_MOTH, rgb(255, 230, 150)},
      {"Shadow mole", SH_MOLE, rgb(80, 60, 120)}, {"Nebula slime", SH_SLIME, rgb(230, 110, 200)}},
     {{"Lantern Fish", SH_FISH, rgb(60, 50, 110)}, {"Night Eater", SH_JELLY, rgb(60, 30, 110)}}},
};

// Deeper rounds: the same biomes, tougher, in shifted colours.
const char *const ROUND_NAME[4] = {"", "Elder ", "Ancient ", "Primal "};
const uint16_t ROUND_TINT[4] = {0, rgb(150, 80, 210), rgb(230, 160, 40), rgb(60, 220, 230)};

// Gear: one family per biome, in step with how deep Sprig finds it.
const char *const GEAR[4][BIOMES] = {
    {"Twig sword", "Spore staff", "Crystal dagger", "Coral spear", "Ember blade", "Frost lance", "Bone club", "Rune sword", "Gear hammer", "Star blade"},
    {"Acorn helmet", "Mushroom cap", "Geode helm", "Shell hood", "Obsidian helm", "Fur hat", "Skull helm", "Warden mask", "Brass goggles", "Comet crown"},
    {"Leaf cloak", "Mycelium robe", "Quartz mail", "Scale coat", "Ash cloak", "Snow cloak", "Fossil plate", "Ruin armour", "Clockwork plate", "Nebula robe"},
    {"Pebble charm", "Spore charm", "Prism charm", "Pearl charm", "Ember charm", "Snowflake charm", "Amber charm", "Rune stone", "Cog charm", "Star charm"},
};
const char *const SLOT[4] = {"Weapon", "Head", "Body", "Charm"};

struct Upgrade {
  const char *name, *what;
  double cost, grow;
  uint8_t max;
};
const Upgrade UPS[] = {
    {"Vitality", "+8% health", 20, 1.4, 250},
    {"Strength", "+8% attack", 25, 1.4, 250},
    {"Toughness", "takes less harm", 30, 1.45, 250},
    {"Luck", "+3% loot and crits", 40, 1.7, 20},
    {"Lantern", "+8% delving speed", 60, 1.8, 15},
    {"Homing whistle", "retreats by itself at low health", 150, 2.5, 5},
};
constexpr int NUM_UPS = sizeof UPS / sizeof UPS[0];
enum { UP_VIT, UP_STR, UP_TOUGH, UP_LUCK, UP_LANTERN, UP_WHISTLE };

enum RoomKind : uint8_t { R_WALK, R_FIGHT, R_TREASURE, R_MERCHANT, R_BOSS };

// ---- the saved state ------------------------------------------------------------
struct SaveV1 {  // before the biomes (2026-12-07): read once and converted
  uint8_t ver;
  uint8_t started;
  uint16_t floor, best, camp;
  uint8_t room, roomKind, roomT;
  uint8_t up[NUM_UPS];
  uint8_t gear[4];
  uint8_t scrolls, merchant, shiny;
  uint8_t foeIdx, foeFlags;
  float hp, foeHp, foeMax;
  double banked, carried, mossAll;
  uint16_t carriedSeeds, carriedBerries;
  uint32_t kills, bosses, faints, retreats, furyTurns, rallyTurns;
};

struct Save {
  uint8_t ver;  // 2
  uint8_t started;
  uint8_t room, roomKind, roomT;
  uint8_t up[NUM_UPS];
  uint8_t scrolls, merchant, shiny;
  uint8_t foeId, foeFlags;  // foeId: biome * 5 + critter, or biome * 2 + boss; foeFlags: 1 boss, 2 shiny
  uint32_t floor, best, camp;  // floor now (1 = the first), deepest reached, last camp (0: the garden)
  uint16_t gear[4];            // tier per slot, 0: nothing
  double hp, foeHp, foeMax;
  double banked, carried, mossAll;
  uint16_t carriedSeeds, carriedBerries;
  uint32_t kills, bosses, faints, retreats, furyTurns, rallyTurns;
  uint64_t seenCritters;  // bestiary: biome * 5 + critter
  uint32_t seenBosses;    // biome * 2 + boss
};
Save sv;

bool loaded = false, dirty = false, onPage = false;
uint32_t lastStepMs = 0, lastSaveMs = 0, lastDrawMs = 0, lastRadioMs = 0, rallyReadyMs = 0;
uint32_t stepsSeen = 0, bannerUntil = 0;
bool stepsPrimed = false;
float turnAcc = 0;
uint32_t rng = 0x2545F491;
int clockTurn = 0;  // Clockwork: every 3rd fight turn the foe strikes twice

uint32_t rnd() {
  rng ^= rng << 13;
  rng ^= rng >> 17;
  rng ^= rng << 5;
  return rng;
}
float frand() { return (rnd() & 0xFFFFFF) / 16777216.0f; }
int rndInt(int lo, int hi) { return lo + (int)(rnd() % (uint32_t)(hi - lo + 1)); }

// ---- where Sprig is ------------------------------------------------------------------
int biomeOf(uint32_t floor) { return (int)(((floor - 1) / CAMP_EVERY) % BIOMES); }
int roundOf(uint32_t floor) { return (int)((floor - 1) / (CAMP_EVERY * BIOMES)); }
const Biome &biome() { return BIOME[biomeOf(sv.floor)]; }
uint16_t tinted(uint16_t c) {  // deeper rounds shift the colours
  int r = roundOf(sv.floor);
  if (!r) return c;
  return mix565(c, ROUND_TINT[1 + (r - 1) % 3], 0.3f);
}
const char *roundName(uint32_t floor) {
  int r = roundOf(floor);
  return ROUND_NAME[r ? 1 + (r - 1) % 3 : 0];
}
void biomeName(char *out, size_t n, uint32_t floor) {
  int r = roundOf(floor);
  if (r > 3) snprintf(out, n, "%s%s %d", roundName(floor), BIOME[biomeOf(floor)].name, r);
  else snprintf(out, n, "%s%s", roundName(floor), BIOME[biomeOf(floor)].name);
}

// ---- the log ----------------------------------------------------------------------
constexpr int LOG_N = 4;
char logLine[LOG_N][64];
uint32_t logMs[LOG_N];
int logHead = 0;
void say(uint32_t now, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  logHead = (logHead + 1) % LOG_N;
  vsnprintf(logLine[logHead], sizeof logLine[0], fmt, ap);
  va_end(ap);
  logMs[logHead] = now;
  Serial.printf("[screen] Root Delve: %s\n", logLine[logHead]);
}

// What happened while the page wasn't showing (for the summary on opening).
// (The game itself pauses; scrolls and new radios still arrive meanwhile.)
struct Away {
  uint32_t scrolls, radios;
} away;

// Little numbers that float up from a hit.
struct Pop {
  char t[12];
  int x;
  uint16_t c;
  uint32_t at;
};
Pop pops[4];
int popHead = 0;

void fmtNum(char *out, size_t n, double v) {
  if (v < 10000) snprintf(out, n, "%d", (int)v);
  else if (v < 1e6) snprintf(out, n, "%.1fk", v / 1e3);
  else if (v < 1e9) snprintf(out, n, "%.2fM", v / 1e6);
  else if (v < 1e12) snprintf(out, n, "%.2fB", v / 1e9);
  else if (v < 1e15) snprintf(out, n, "%.2fT", v / 1e12);
  else snprintf(out, n, "%.2e", v);
}

void pop(int x, uint16_t c, uint32_t now, const char *prefix, double v, const char *suffix = "") {
  if (!onPage) return;
  popHead = (popHead + 1) % 4;
  char n[10] = "";
  if (prefix) fmtNum(n, sizeof n, v);  // no prefix: just the word ("miss")
  snprintf(pops[popHead].t, sizeof pops[0].t, "%s%s%s", prefix ? prefix : "", n, suffix);
  pops[popHead].x = x;
  pops[popHead].c = c;
  pops[popHead].at = now;
}

// ---- stats ------------------------------------------------------------------------
// Balance (the owner asked for harder, 2026-12-09; tuned with a simulation of a
// player who banks when hurt): gear alone falls behind the critters, so the
// bosses are walls that take banking and upgrades. Roughly floor 10 in 15-60
// minutes of play, 30 in 2 hours, 50 in 5-8, 100 in a day and more.
// Gear and upgrades both multiply, so it stays playable however deep.
double maxHp() { return 40 * pow(1.08, sv.up[UP_VIT]) * pow(1.06, sv.gear[1] + sv.gear[2]); }
double attack() { return 5 * pow(1.08, sv.up[UP_STR]) * pow(1.12, sv.gear[0]); }
float defencePts() { return 1.5f * sv.up[UP_TOUGH] + 1.2f * sv.gear[1] + 0.8f * sv.gear[2]; }
float harmCut() { float d = defencePts(); return min(0.85f, d / (d + 25)); }  // the share of harm armour takes away
float luckPct() { return 3.0f * sv.up[UP_LUCK] + 2.0f * sv.gear[3]; }
float critPct() { return min(50.0f, 5 + luckPct() / 2); }
float whistleAt() { return sv.up[UP_WHISTLE] ? 0.15f + 0.05f * sv.up[UP_WHISTLE] : 0; }
double upCost(int i) { return floor(UPS[i].cost * pow(UPS[i].grow, sv.up[i])); }
float soften(int level) { return 8.0f / (8 + level); }  // a trait's strength left after its counter
bool pcBusy(uint32_t now) { return hostLinkAlive(now) && hostStats().valid && hostStats().cpu >= 20; }
float speed(uint32_t now) {
  float s = 1 + 0.08f * sv.up[UP_LANTERN];
  if (hostLinkAlive(now) && hostStats().valid) s *= 1 + constrain(hostStats().cpu, 0.0f, 100.0f) / 100;
  return s;
}
double foeHpAt(uint32_t f) { return 12 * pow(1.075, f - 1.0) * (1 + 0.02 * (f - 1.0)); }
double foeAtkAt(uint32_t f) { return 3.5 * pow(1.07, f - 1.0) * (1 + 0.01 * (f - 1.0)); }
double mossAt(uint32_t f) { return (3 + 1.5 * f) * pow(1.09, f - 1.0); }

const Critter &foe() {
  int b = sv.foeFlags & 1 ? sv.foeId / 2 : sv.foeId / 5;
  return sv.foeFlags & 1 ? BIOME[b % BIOMES].boss[sv.foeId % 2] : BIOME[b % BIOMES].critters[sv.foeId % 5];
}
void foeName(char *out, size_t n) {
  snprintf(out, n, "%s%s%s", sv.foeFlags & 2 ? "Shiny " : "", roundName(sv.floor), foe().name);
}
void gearName(char *out, size_t n, int slot) {
  int t = sv.gear[slot];
  if (!t) {
    snprintf(out, n, "(nothing yet)");
    return;
  }
  int fam = (t - 1) / 3;
  int r = fam / BIOMES;
  snprintf(out, n, "%s%s +%d", ROUND_NAME[r ? 1 + (r - 1) % 3 : 0], GEAR[slot][fam % BIOMES], t);
}

// ---- saving -----------------------------------------------------------------------
// Three runs (the owner, 2026-12-09), each its own save; "delve_slot" is the
// one being played. Run 1 keeps the old key, so a save from before carries on.
constexpr int RUNS = 3;
const char *const RUN_KEY[RUNS] = {"delve_state", "delve_run2", "delve_run3"};
int run = 0;

void blank(Save &s) {
  memset(&s, 0, sizeof s);
  s.ver = 2;
  s.floor = 1;
}
void fresh() { blank(sv); }

// Reads a run's save into out; false: that run is empty.
bool readRun(int i, Save &out) {
  Preferences p;
  p.begin("games", true);
  size_t len = p.isKey(RUN_KEY[i]) ? p.getBytesLength(RUN_KEY[i]) : 0;
  bool ok = false;
  if (len == sizeof out) {
    ok = p.getBytes(RUN_KEY[i], &out, sizeof out) == sizeof out && out.ver == 2;
  } else if (len == sizeof(SaveV1)) {  // from before the biomes: keep the progress
    SaveV1 o;
    if (p.getBytes(RUN_KEY[i], &o, sizeof o) == sizeof o && o.ver == 1) {
      Save &sv = out;
      blank(sv);
      sv.started = o.started;
      sv.floor = max<uint32_t>(1, o.floor);
      sv.best = o.best;
      sv.camp = o.camp;
      sv.room = 0;
      sv.roomKind = R_WALK;
      memcpy(sv.up, o.up, sizeof sv.up);
      for (int i = 0; i < 4; i++) sv.gear[i] = o.gear[i];
      sv.scrolls = o.scrolls;
      sv.merchant = o.merchant;
      sv.shiny = o.shiny;
      sv.hp = o.hp;
      sv.banked = o.banked;
      sv.carried = o.carried;
      sv.mossAll = o.mossAll;
      sv.carriedSeeds = o.carriedSeeds;
      sv.carriedBerries = o.carriedBerries;
      sv.kills = o.kills;
      sv.bosses = o.bosses;
      sv.faints = o.faints;
      sv.retreats = o.retreats;
      ok = true;
      Serial.println("[screen] Root Delve: the save from before the biomes was converted");
    }
  }
  p.end();
  if (!ok || !(out.hp >= 0) || !(out.banked >= 0) || !(out.carried >= 0)) {
    blank(out);
    return false;
  }
  if (out.floor < 1) out.floor = 1;
  return out.started;
}

void loadRun(int i) {
  run = i;
  if (!readRun(i, sv)) fresh();
  sv.hp = constrain(sv.hp, 1.0, maxHp());
  lastStepMs = millis();
  turnAcc = 0;
  rng ^= millis() * 2654435761u + sv.kills;
}

void load() {
  if (loaded) return;
  loaded = true;
  Preferences p;
  p.begin("games", true);
  int i = p.getUChar("delve_slot", 0);
  p.end();
  loadRun(i < RUNS ? i : 0);
}

void save(uint32_t now) {
  Preferences p;
  p.begin("games", false);
  p.putBytes(RUN_KEY[run], &sv, sizeof sv);
  p.putUChar("delve_slot", run);
  p.end();
  lastSaveMs = now;
  dirty = false;
}

// ---- the adventure ------------------------------------------------------------------
void newRoom(uint32_t now) {
  sv.roomT = 0;
  clockTurn = 0;
  int b = biomeOf(sv.floor);
  int inBiome = (sv.floor - 1) % CAMP_EVERY;  // 0..9
  if (sv.room == ROOMS - 1 && (inBiome == 4 || inBiome == 9)) {
    int which = inBiome == 9 ? 1 : 0;
    sv.roomKind = R_BOSS;
    sv.foeId = b * 2 + which;
    sv.foeFlags = 1;
    sv.foeMax = sv.foeHp = foeHpAt(sv.floor) * (which ? 8 : 5);
    char n[40];
    foeName(n, sizeof n);
    say(now, "Floor %lu: the %s blocks the way!", (unsigned long)sv.floor, n);
    return;
  }
  if (sv.merchant && sv.carried > 0 && sv.room > 0) {
    sv.roomKind = R_MERCHANT;
    sv.merchant = 0;
    return;
  }
  int r = rndInt(0, 99);
  if (r < 55) {
    sv.roomKind = R_FIGHT;
    sv.foeId = b * 5 + rndInt(0, min(4, 1 + inBiome / 2));  // the later floors of a biome bring all five
    sv.foeFlags = 0;
    if (sv.shiny) sv.shiny--, sv.foeFlags = 2;
    sv.foeMax = sv.foeHp = foeHpAt(sv.floor) * (sv.foeFlags & 2 ? 2 : 1);
  } else if (r < 72) {
    sv.roomKind = R_TREASURE;
  } else {
    sv.roomKind = R_WALK;
  }
}

// Go back to the start: the floor after the last camp, healed.
void restart(uint32_t now) {
  sv.floor = sv.camp + 1;
  sv.room = 0;
  sv.hp = maxHp();
  sv.furyTurns = sv.rallyTurns = 0;
  newRoom(now);
  dirty = true;
}

void bank(uint32_t now, const char *how, double feePct) {
  double fee = floor(sv.carried * feePct);
  double got = sv.carried - fee;
  sv.banked += got;
  if (sv.carriedSeeds) gardenAddSeeds(sv.carriedSeeds);
  if (sv.carriedBerries) petTreat(min(40, sv.carriedBerries * 5), min(30, sv.carriedBerries * 4));
  char m[12];
  fmtNum(m, sizeof m, got);
  say(now, "%s: banked %s moss%s%s", how, m, sv.carriedSeeds ? ", seeds to the garden" : "",
      sv.carriedBerries ? ", berries for Sprig" : "");
  sv.carried = 0;
  sv.carriedSeeds = sv.carriedBerries = 0;
  dirty = true;
  save(now);
}

void retreat(uint32_t now, bool byWhistle) {
  if (sv.carried > 0 || sv.carriedSeeds || sv.carriedBerries)
    bank(now, byWhistle ? "Whistle! Back at camp" : "Back at camp", 0);
  else say(now, "Back at camp (nothing to bank)");
  sv.retreats++;
  restart(now);
}

void faint(uint32_t now) {
  char m[12];
  fmtNum(m, sizeof m, sv.carried);
  say(now, "Sprig fainted on floor %lu! Lost %s moss", (unsigned long)sv.floor, m);
  sv.carried = 0;
  sv.carriedSeeds = sv.carriedBerries = 0;
  sv.faints++;
  restart(now);
  save(now);
}

void gainMoss(double m, uint32_t now) {
  m = floor(m * (1 + luckPct() / 100));
  sv.carried += m;
  sv.mossAll += m;
  pop(188, C_MOSS, now, "+", m);
}

void maybeGear(uint32_t now, bool sure) {
  if (!sure && frand() * 100 > min(30.0f, 4 + luckPct() / 4)) return;
  int slot = rndInt(0, 3);
  int tier = max(1, (int)(sv.floor / 3) + rndInt(-1, 1) + (sure ? 1 : 0));
  tier = min(tier, 60000);
  if (tier <= sv.gear[slot]) return;
  double hpBefore = maxHp();
  sv.gear[slot] = tier;
  sv.hp += max(0.0, maxHp() - hpBefore);
  char g[40];
  gearName(g, sizeof g, slot);
  say(now, "Found %s! (%s)", g, SLOT[slot]);
}

void winFight(uint32_t now) {
  bool boss = sv.foeFlags & 1, shiny = sv.foeFlags & 2;
  double m = mossAt(sv.floor) * (boss ? 5 : 1) * (shiny ? 3 : 1);
  gainMoss(m, now);
  sv.kills++;
  bool first;
  if (boss) {
    first = !(sv.seenBosses & (1UL << sv.foeId));
    sv.seenBosses |= 1UL << sv.foeId;
  } else {
    first = !(sv.seenCritters & (1ULL << sv.foeId));
    sv.seenCritters |= 1ULL << sv.foeId;
  }
  char n[40];
  foeName(n, sizeof n);
  if (boss) {
    sv.bosses++;
    sv.carriedSeeds++;
    say(now, "Beat the %s! A seed and lots of moss", n);
  } else {
    if (frand() < 0.03f + luckPct() / 400) sv.carriedSeeds++;
    if (first) say(now, "New in the bestiary: %s", foe().name);
  }
  maybeGear(now, boss);
  sv.roomT = 255;  // done: walk on
}

void sprigHurt(double hurt, uint32_t now, const char *suffix = "") {
  sv.hp -= hurt;
  pop(70, C_RED, now, "-", hurt, suffix);
}

void turnFight(uint32_t now) {
  const Biome &b = biome();
  bool boss = sv.foeFlags & 1, shiny = sv.foeFlags & 2;
  // Sprig's turn
  bool lost = b.trait == T_SPORES && frand() < 0.25f * soften(sv.up[UP_LANTERN]);
  bool missed = !lost && b.trait == T_FROST && frand() < 0.2f * soften(sv.gear[1]);
  bool dodged = !lost && !missed && b.trait == T_DODGE && frand() < 0.2f * soften(sv.up[UP_LUCK] * 2);
  if (lost) pop(80, rgb(200, 255, 150), now, nullptr, 0, "spores");
  else if (missed) pop(188, C_CYAN, now, nullptr, 0, "miss");
  else if (dodged) pop(188, C_CYAN, now, nullptr, 0, "dodge");
  else {
    double atk = attack() * (sv.furyTurns ? 2 : 1) * (sv.rallyTurns ? 1.5 : 1);
    bool crit = frand() * 100 < critPct();
    double dmg = atk * (0.8 + 0.4 * frand()) * (crit ? 2 : 1);
    if (b.trait == T_SHELLS) dmg *= 1 - 0.4 * soften(sv.up[UP_STR]);
    dmg = max(1.0, dmg);
    sv.foeHp -= dmg;
    pop(188, crit ? C_GOLD : C_TEXT, now, "", dmg, crit ? "!" : "");
    if (sv.foeHp <= 0) {
      winFight(now);
      return;
    }
  }
  if (b.trait == T_REGROW) sv.foeHp = min(sv.foeMax, sv.foeHp + sv.foeMax * 0.03 * soften(sv.up[UP_STR]));
  // the foe's turn
  double fatk = foeAtkAt(sv.floor) * (boss ? 1.6 : 1) * (shiny ? 1.3 : 1);
  if (b.trait == T_HEAVY) fatk *= 1 + 0.3 * soften(sv.up[UP_TOUGH]);
  int strikes = 1;
  if (b.trait == T_TWICE && ++clockTurn % 3 == 0 && frand() < soften(sv.up[UP_TOUGH])) strikes = 2;
  for (int i = 0; i < strikes; i++) sprigHurt(fatk * (0.8 + 0.4 * frand()) * (1 - harmCut()), now, strikes == 2 ? " x2" : "");
  if (b.trait == T_BURN) sv.hp -= maxHp() * 0.015 * soften(sv.gear[2]);
  if (sv.hp <= 0) faint(now);
}

void nextRoom(uint32_t now) {
  sv.room++;
  if (sv.room >= ROOMS) {
    sv.room = 0;
    if (sv.floor % CAMP_EVERY == 0) {
      sv.camp = sv.floor;
      sv.hp = maxHp();
      char how[40];
      snprintf(how, sizeof how, "Camp on floor %lu", (unsigned long)sv.floor);
      bank(now, how, 0);
    }
    sv.floor++;
    if (sv.floor > sv.best) sv.best = sv.floor;
    if ((sv.floor - 1) % CAMP_EVERY == 0) {  // a new biome
      char n[48];
      biomeName(n, sizeof n, sv.floor);
      say(now, "Entering the %s", n);
      if (onPage) bannerUntil = now + 4000;
    }
  }
  newRoom(now);
}

// One turn of the adventure (about a second at normal speed).
void turn(uint32_t now) {
  if (sv.furyTurns) sv.furyTurns--;
  if (sv.rallyTurns) sv.rallyTurns--;
  float w = whistleAt();
  if (w > 0 && sv.hp < maxHp() * w && sv.carried > 0 && sv.roomKind != R_WALK) {
    retreat(now, true);
    return;
  }
  double regen = biome().trait == T_DARK ? 1 - 0.5 * soften(sv.up[UP_LANTERN]) : 1;
  switch (sv.roomKind) {
    case R_FIGHT:
    case R_BOSS:
      if (sv.roomT == 255) {  // the fight is over: walk out
        sv.hp = min(maxHp(), sv.hp + maxHp() * 0.03 * regen);
        nextRoom(now);
      } else {
        turnFight(now);
      }
      break;
    case R_TREASURE:
      if (++sv.roomT >= 2) {
        gainMoss(mossAt(sv.floor) * 2.5, now);
        if (frand() < 0.3f) sv.carriedBerries++;
        if (frand() < 0.1f) sv.carriedSeeds++;
        maybeGear(now, false);
        nextRoom(now);
      }
      break;
    case R_MERCHANT:
      if (++sv.roomT >= 3) {
        bank(now, "A merchant carried the loot to camp (10% fee)", 0.10);
        nextRoom(now);
      }
      break;
    default:
      sv.hp = min(maxHp(), sv.hp + maxHp() * 0.04 * regen);
      if (++sv.roomT >= 4) nextRoom(now);
      break;
  }
  dirty = true;
}

// A new radio nearby: a merchant on the way or a shiny critter.
constexpr int SEEN_N = 256;
uint32_t seen[SEEN_N];
int seenHead = 0, seenCount = 0;
bool radioPrimed = false;
uint32_t wifiSweepsSeen = 0, bleAdvSeen = 0;

bool remember(uint32_t h) {  // true: new
  for (int i = 0; i < seenCount; i++)
    if (seen[i] == h) return false;
  seen[seenHead] = h;
  seenHead = (seenHead + 1) % SEEN_N;
  seenCount = min(seenCount + 1, SEEN_N);
  return true;
}
uint32_t hashMac(const uint8_t m[6], uint32_t salt) {
  uint32_t h = 2166136261u ^ salt;
  for (int i = 0; i < 6; i++) h = (h ^ m[i]) * 16777619u;
  return h;
}

void newcomer(uint32_t now) {
  if (!onPage) away.radios++;
  if (!sv.merchant && rndInt(0, 3) == 0) {
    sv.merchant = 1;
    say(now, "A new radio nearby: a merchant is on the way");
  } else if (sv.shiny < 3) {
    sv.shiny++;
    say(now, "A new radio nearby: something shiny stirs below");
  }
}

void radioCheck(uint32_t now) {
  if (now - lastRadioMs < RADIO_EVERY_MS && lastRadioMs) return;
  lastRadioMs = now;
  int fresh = 0;
  if (wifiScanSweeps() != wifiSweepsSeen) {
    wifiSweepsSeen = wifiScanSweeps();
    ApInfo *aps = (ApInfo *)malloc(sizeof(ApInfo) * 64);
    if (aps) {
      int n = wifiScanSnapshot(aps, 64, 60000, false);
      for (int i = 0; i < n; i++) fresh += remember(hashMac(aps[i].bssid, 1));
      free(aps);
    }
  }
  if (bleScanAdverts() != bleAdvSeen) {
    bleAdvSeen = bleScanAdverts();
    BleInfo *d = (BleInfo *)malloc(sizeof(BleInfo) * 64);
    if (d) {
      int n = bleScanSnapshot(d, 64, 30000, false);
      for (int i = 0; i < n; i++) fresh += remember(hashMac(d[i].addr, 2));
      free(d);
    }
  }
  if (!radioPrimed) {  // what's already around when the board starts doesn't count
    radioPrimed = seenCount > 0;
    return;
  }
  for (int i = 0; i < min(fresh, 3); i++) newcomer(now);
}

void claudeCheck(uint32_t now) {
  uint32_t s = claudeToolSteps();
  if (!stepsPrimed) {
    stepsPrimed = true;
    stepsSeen = s - s % STEPS_PER_SCROLL;
    return;
  }
  while (s - stepsSeen >= STEPS_PER_SCROLL) {
    stepsSeen += STEPS_PER_SCROLL;
    if (sv.scrolls < MAX_SCROLLS) {
      sv.scrolls++;
      if (!onPage) away.scrolls++;
      say(now, "Claude's work wrote a scroll (%d)", sv.scrolls);
      dirty = true;
    }
  }
}

void step(uint32_t now) {
  uint32_t dt = now - lastStepMs;
  if (dt < 200) return;
  lastStepMs = now;
  turnAcc += min<uint32_t>(dt, 60000) / 1000.0f * speed(now);
  int n = 0;
  while (turnAcc >= 1 && n++ < 300) {
    turnAcc -= 1;
    turn(now);
  }
}

void rally(uint32_t now) {
  if ((int32_t)(rallyReadyMs - now) > 0) {
    say(now, "Rally ready in %lu s", (unsigned long)((rallyReadyMs - now + 999) / 1000));
    return;
  }
  rallyReadyMs = now + RALLY_COOLDOWN_MS;
  sv.hp = min(maxHp(), sv.hp + maxHp() * 0.25);
  sv.rallyTurns = 8;
  say(now, "Rally! Sprig feels braver");
  dirty = true;
}

void readScroll(uint32_t now) {
  if (!sv.scrolls) {
    say(now, "No scrolls: Claude's tool steps write them");
    return;
  }
  sv.scrolls--;
  sv.hp = maxHp();
  sv.furyTurns = 120;
  say(now, "Read a scroll: healed, double attack");
  dirty = true;
}

// ---- the screen ------------------------------------------------------------------------
enum View : uint8_t { V_DELVE, V_PACK, V_CAMP, V_BESTIARY, V_RUNS, V_COUNT };
View view = V_DELVE;
int sel = 0, bestiarySel = 0;
uint32_t introUntil = 0, buyFlashMs = 0;
float scrollX = 0;
bool showAway = false;

bool clockKnown() { return time(nullptr) > 1767225600; }

void text(const char *s, int x, int y, int font, uint16_t c, uint8_t datum = TL_DATUM) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(datum);
  frame.drawString(s, x, y);
  frame.setTextDatum(TL_DATUM);
}

void topBar(const char *title) {
  frame.fillRect(0, 0, SCREEN_W, 18, C_PANEL);
  frame.setTextFont(2);
  frame.setTextColor(C_TEXT);
  frame.setTextDatum(TL_DATUM);
  drawClipped(title, 4, 1, SCREEN_W - 110);
  char clk[8] = "--:--";
  if (clockKnown()) {
    time_t t = time(nullptr) + tzOffsetSeconds();
    struct tm tm;
    gmtime_r(&t, &tm);
    snprintf(clk, sizeof clk, "%02d:%02d", tm.tm_hour, tm.tm_min);
  }
  text(clk, SCREEN_W - 60, 1, 2, C_TEXT, TR_DATUM);
  for (int i = 0; i < V_COUNT; i++) {
    int x = SCREEN_W - 48 + i * 10, y = 9;
    if (i == view) frame.fillCircle(x, y, 3, C_GOLD);
    else frame.drawCircle(x, y, 2, C_DIM);
  }
}

// Sprig, standing on the ground at (x, gy); lunge: leaning into a hit.
void drawSprig(int x, int gy, int bob, int lunge, bool hurt, uint16_t shadow) {
  int y = gy - 12 + bob;
  x += lunge;
  frame.fillEllipse(x, gy, 12, 3, shadow);
  frame.fillEllipse(x, y, 12, 11, hurt ? rgb(230, 150, 120) : C_BODY);
  frame.fillEllipse(x - 4, y - 4, 4, 3, C_SHINE);
  frame.fillCircle(x + 3, y - 1, 2, C_EYE);
  frame.fillCircle(x + 8, y - 1, 2, C_EYE);
  frame.drawFastVLine(x, y - 15, 5, C_LEAF);
  frame.fillEllipse(x + 4, y - 15, 4, 2, C_LEAF);
  frame.fillEllipse(x - 4, y - 14, 3, 2, C_LEAF);
  // the weapon: a little blade that gets fancier with the tier
  uint16_t bc = sv.gear[0] >= 27 ? C_GOLD : sv.gear[0] >= 9 ? rgb(200, 200, 210) : C_WOOD;
  frame.drawLine(x + 10, y + 4, x + 20, y - 8, bc);
  frame.drawLine(x + 11, y + 4, x + 21, y - 8, bc);
  if (sv.gear[1]) frame.fillEllipse(x, y - 9, 8, 3, sv.gear[1] >= 27 ? C_CYAN : rgb(150, 105, 55));  // a helmet
  if (sv.furyTurns) frame.drawEllipse(x, y, 15, 14, C_SCROLL);
}

void drawCritter(const Critter &c, int x, int gy, uint32_t now, bool big, bool shiny, uint16_t shadow) {
  int s = big ? 2 : 1;
  uint16_t col = shiny ? C_GOLD : tinted(c.color);
  uint16_t dark = mix565(col, 0, 0.4f);
  int wob = (now / 250) % 2;
  frame.fillEllipse(x, gy, 12 * s, 3, shadow);
  switch (c.shape) {
    case SH_SLIME:
      frame.fillEllipse(x, gy - 8 * s, 13 * s, 9 * s - wob, col);
      frame.fillEllipse(x - 5 * s, gy - 12 * s, 3 * s, 2 * s, mix565(col, C_WHITE, 0.4f));
      frame.fillCircle(x - 4 * s, gy - 9 * s, 2 * s, C_EYE);
      frame.fillCircle(x + 2 * s, gy - 9 * s, 2 * s, C_EYE);
      break;
    case SH_GRUB:
      for (int i = 0; i < 4; i++) frame.fillCircle(x + (i * 7 - 10) * s, gy - (6 + (i == 0 ? 3 : 0)) * s + (i % 2 ? wob : 0), 6 * s, i % 2 ? dark : col);
      frame.fillCircle(x - 12 * s, gy - 10 * s, s + 1, C_EYE);
      break;
    case SH_BUG:
      for (int i = -1; i <= 1; i++) frame.drawLine(x + i * 6 * s, gy - 4 * s, x + i * 9 * s, gy, C_EYE);
      frame.fillEllipse(x + 2 * s, gy - 9 * s, 11 * s, 7 * s, col);
      frame.drawFastVLine(x + 2 * s, gy - 16 * s, 14 * s, dark);
      frame.fillCircle(x - 9 * s, gy - 10 * s, 5 * s, dark);
      frame.drawLine(x - 12 * s, gy - 14 * s, x - 16 * s, gy - 20 * s, col);
      frame.fillCircle(x - 11 * s, gy - 11 * s, s + 1, C_WHITE);
      break;
    case SH_SPIDER:
      for (int i = 0; i < 4; i++) {
        int lx = x + (i - 2) * 6 * s + 3;
        frame.drawLine(lx, gy - 8 * s, lx - 4 * s, gy - wob, col);
        frame.drawLine(lx, gy - 8 * s, lx + 4 * s, gy - wob, col);
      }
      frame.fillEllipse(x, gy - 11 * s, 10 * s, 7 * s, col);
      frame.fillEllipse(x + 4 * s, gy - 12 * s, 4 * s, 3 * s, dark);
      frame.fillCircle(x - 4 * s, gy - 12 * s, s + 1, C_RED);
      frame.fillCircle(x + 0 * s, gy - 12 * s, s + 1, C_RED);
      break;
    case SH_MOLE:
      frame.fillEllipse(x, gy - 10 * s, 13 * s, 10 * s, col);
      frame.fillEllipse(x - 12 * s, gy - 8 * s, 4 * s, 3 * s, rgb(240, 150, 170));
      frame.fillRect(x - 10 * s, gy - 3 * s, 6 * s, 3 * s, rgb(240, 200, 190));
      frame.fillCircle(x - 6 * s, gy - 13 * s, s + 1, C_EYE);
      if (big) frame.fillTriangle(x - 6, gy - 40, x + 6, gy - 40, x, gy - 48, C_GOLD);  // a crown
      break;
    case SH_BAT: {  // flapping in the air
      int fy = gy - 30 - wob * 3;
      frame.fillTriangle(x - 3 * s, fy, x - 18 * s, fy - (wob ? 8 : -4) * s, x - 6 * s, fy + 6 * s, dark);
      frame.fillTriangle(x + 3 * s, fy, x + 18 * s, fy - (wob ? 8 : -4) * s, x + 6 * s, fy + 6 * s, dark);
      frame.fillCircle(x, fy, 6 * s, col);
      frame.fillCircle(x - 2 * s, fy - 1, s, C_RED);
      frame.fillCircle(x + 2 * s, fy - 1, s, C_RED);
      break;
    }
    case SH_FISH: {  // swimming in the air (or water), facing Sprig
      int fy = gy - 16 * s + ((now / 300) % 3) - 1;
      frame.fillEllipse(x, fy, 14 * s, 7 * s, col);
      frame.fillTriangle(x + 12 * s, fy, x + 22 * s, fy - 8 * s, x + 22 * s, fy + 8 * s, dark);
      frame.fillTriangle(x - 2 * s, fy - 6 * s, x + 6 * s, fy - 6 * s, x + 4 * s, fy - 12 * s, dark);
      frame.fillCircle(x - 8 * s, fy - 2 * s, s + 1, C_EYE);
      frame.drawFastHLine(x - 13 * s, fy + 2 * s, 5 * s, dark);
      break;
    }
    case SH_SNAIL:
      frame.fillEllipse(x - 2 * s, gy - 3 * s, 16 * s, 4 * s, mix565(col, C_WHITE, 0.3f));
      frame.fillCircle(x + 4 * s, gy - 12 * s, 9 * s, col);
      frame.drawCircle(x + 4 * s, gy - 12 * s, 5 * s, dark);
      frame.drawCircle(x + 4 * s, gy - 12 * s, 2 * s, dark);
      frame.drawLine(x - 12 * s, gy - 5 * s, x - 15 * s, gy - 14 * s - wob, mix565(col, C_WHITE, 0.3f));
      frame.fillCircle(x - 15 * s, gy - 14 * s - wob, s + 1, C_EYE);
      break;
    case SH_MOTH: {
      int fy = gy - 34 - wob * 2;
      int span = wob ? 14 : 10;
      frame.fillEllipse(x - 8 * s, fy - 4 * s, span * s / 2 + 3, 8 * s, col);
      frame.fillEllipse(x + 8 * s, fy - 4 * s, span * s / 2 + 3, 8 * s, col);
      frame.fillCircle(x - 8 * s, fy - 4 * s, 2 * s, dark);
      frame.fillCircle(x + 8 * s, fy - 4 * s, 2 * s, dark);
      frame.fillEllipse(x, fy, 3 * s, 8 * s, dark);
      frame.drawLine(x - 1, fy - 8 * s, x - 5 * s, fy - 14 * s, dark);
      frame.drawLine(x + 1, fy - 8 * s, x + 5 * s, fy - 14 * s, dark);
      break;
    }
    case SH_JELLY: {
      int fy = gy - 30 - ((now / 400) % 2) * 2;
      for (int i = -2; i <= 2; i++) {
        int tx = x + i * 4 * s;
        int sway = ((now / 200 + i) % 3) - 1;
        frame.drawLine(tx, fy, tx + sway * 2, fy + 14 * s, dark);
      }
      for (int dy = 0; dy <= 9 * s; dy++) {  // the dome, flat underneath
        int hw = (int)(12 * s * sqrtf(1 - (float)(dy * dy) / (81 * s * s)));
        frame.drawFastHLine(x - hw, fy - dy, hw * 2 + 1, col);
      }
      frame.drawFastHLine(x - 12 * s, fy, 24 * s, dark);
      frame.fillCircle(x - 3 * s, fy - 4 * s, s + 1, C_WHITE);
      frame.fillCircle(x + 3 * s, fy - 4 * s, s + 1, C_WHITE);
      break;
    }
    default: {  // a golem: stacked stone blocks with glowing eyes
      frame.fillRect(x - 10 * s, gy - 18 * s, 20 * s, 18 * s, col);
      frame.drawRect(x - 10 * s, gy - 18 * s, 20 * s, 18 * s, dark);
      frame.fillRect(x - 7 * s, gy - 28 * s, 14 * s, 10 * s, col);
      frame.drawRect(x - 7 * s, gy - 28 * s, 14 * s, 10 * s, dark);
      frame.fillRect(x - 16 * s, gy - 17 * s + wob, 6 * s, 12 * s, dark);
      frame.fillRect(x + 10 * s, gy - 17 * s - wob, 6 * s, 12 * s, dark);
      frame.fillRect(x - 5 * s, gy - 25 * s, 3 * s, 2 * s, C_CYAN);
      frame.fillRect(x + 2 * s, gy - 25 * s, 3 * s, 2 * s, C_CYAN);
    }
  }
}

void drawChest(int x, int gy, bool open) {
  frame.fillRect(x - 12, gy - 14, 24, 14, C_WOOD);
  frame.drawRect(x - 12, gy - 14, 24, 14, rgb(80, 50, 25));
  if (open) {
    frame.fillRect(x - 12, gy - 22, 24, 5, rgb(140, 95, 55));
    frame.fillCircle(x, gy - 14, 4, C_MOSS);
  } else {
    frame.fillRect(x - 12, gy - 19, 24, 6, rgb(140, 95, 55));
    frame.fillRect(x - 2, gy - 15, 4, 5, C_GOLD);
  }
}

void drawMerchant(int x, int gy, uint32_t now) {  // a beetle with a big pack
  int b = (now / 400) % 2;
  frame.fillEllipse(x + 6, gy - 22 - b, 10, 12, C_WOOD);  // the pack
  frame.fillEllipse(x, gy - 9, 12, 8, rgb(60, 70, 160));
  frame.fillCircle(x - 11, gy - 11, 5, rgb(60, 70, 160));
  frame.fillCircle(x - 12, gy - 12, 1, C_TEXT);
  text("$", x + 6, gy - 30 - b, 2, C_GOLD, TC_DATUM);
}

// The wall's decorations, one per cell, by biome.
void drawDeco(Deco d, int x, int y, uint32_t h, uint16_t stone, uint16_t light, uint32_t now) {
  switch (d) {
    case D_ROOTS:
      frame.fillEllipse(x, y, 6 + (h % 5), 4 + (h >> 4) % 3, stone);
      if (h & 0x100) frame.drawLine(x + 10, 36, x + 16 + (h >> 20) % 12, 56 + (h >> 12) % 30, mix565(stone, rgb(110, 78, 50), 0.6f));
      break;
    case D_MUSHROOMS: {  // glowing caps on the wall and the floor
      int fy = 128 - (h >> 6) % 3;
      frame.fillRect(x - 1, fy - 8, 3, 8, rgb(220, 210, 200));
      frame.fillEllipse(x, fy - 9, 7, 4, (h & 1) ? light : rgb(220, 90, 120));
      frame.fillEllipse(x + 14, y, 4, 2, light);
      break;
    }
    case D_CRYSTALS: {
      int ch = 10 + (h >> 3) % 14;
      frame.fillTriangle(x - 5, y + 8, x + 5, y + 8, x + (h % 5) - 2, y + 8 - ch, light);
      frame.fillTriangle(x + 4, y + 8, x + 12, y + 8, x + 9, y + 8 - ch / 2, mix565(light, rgb(200, 120, 255), 0.5f));
      break;
    }
    case D_WATER:
      frame.fillEllipse(x, y, 7, 4, stone);
      if (h & 2) frame.drawFastVLine(x + 12, 36, 4 + (now / 120 + h) % 20, light);  // a drip
      break;
    case D_EMBERS:
      frame.drawLine(x - 8, y, x + 2, y + 6, rgb(255, 90, 30));
      frame.drawLine(x + 2, y + 6, x + 10, y + 2, rgb(255, 90, 30));
      if ((now / 150 + h) % 4 == 0) frame.fillCircle(x + 4, y - ((now / 40 + h) % 30), 1, rgb(255, 200, 80));
      break;
    case D_ICE:
      frame.fillTriangle(x - 4, 36, x + 4, 36, x, 36 + 8 + (h % 16), rgb(210, 240, 255));
      frame.fillEllipse(x + 14, y, 6, 3, stone);
      break;
    case D_BONES:
      frame.drawLine(x - 7, y, x + 7, y + 3, rgb(230, 220, 195));
      frame.fillCircle(x - 7, y, 2, rgb(230, 220, 195));
      frame.fillCircle(x + 7, y + 3, 2, rgb(230, 220, 195));
      if (h & 4) frame.fillCircle(x + 18, y + 10, 5, rgb(220, 210, 185)), frame.fillCircle(x + 16, y + 9, 1, 0), frame.fillCircle(x + 20, y + 9, 1, 0);
      break;
    case D_PILLARS:
      if (h & 1) {
        frame.fillRect(x - 6, 36, 12, 92, mix565(stone, 0, 0.2f));
        frame.drawFastVLine(x - 2, 36, 92, mix565(stone, 0, 0.4f));
        frame.fillRect(x - 9, 36, 18, 5, stone);
      } else {
        frame.fillRect(x - 3, y, 6, 4, light);  // a glowing rune
      }
      break;
    case D_GEARS: {
      int r = 6 + h % 6;
      float a = (now / 600.0f) * ((h & 1) ? 1 : -1);
      for (int k = 0; k < 6; k++) {
        float t = a + k * 1.047f;
        frame.fillCircle(x + (int)(cosf(t) * (r + 2)), y + (int)(sinf(t) * (r + 2)), 2, stone);
      }
      frame.fillCircle(x, y, r, stone);
      frame.fillCircle(x, y, r / 3, mix565(stone, 0, 0.5f));
      break;
    }
    default:  // stars twinkling in the dark
      frame.drawPixel(x, y, ((now / 300 + h) % 3) ? C_WHITE : light);
      frame.drawPixel(x + 17, y + 23, light);
      if (h & 8) frame.fillCircle(x + 9, y - 9, 1, C_WHITE);
  }
}

void drawTunnel(uint32_t now) {
  const Biome &b = biome();
  uint16_t wall = tinted(b.wall), wall2 = tinted(b.wall2), floorC = tinted(b.floor), stone = tinted(b.stone), light = b.light;
  bool bright = pcBusy(now);
  frame.fillRect(0, 36, SCREEN_W, 116, wall);
  int off = (int)scrollX;
  for (int i = -1; i < 9; i++) {  // the wall's decorations, scrolling past
    int cell = (off / 48) + i;
    uint32_t h = (uint32_t)cell * 2654435761u;
    int x = cell * 48 - off + (h >> 8) % 30;
    int y = 50 + (h >> 16) % 50;
    drawDeco(b.deco, x, y, h, stone, light, now);
  }
  for (int i = -1; i < 4; i++) {  // torches, in the biome's light
    int cell = off / 130 + i;
    int x = cell * 130 - off + 40;
    float flick = 0.7f + 0.3f * sinf(now / 90.0f + cell);
    int r = (int)((bright ? 22 : 13) * flick);
    frame.fillCircle(x, 64, r, mix565(wall, light, bright ? 0.45f : 0.3f));
    frame.fillRect(x - 2, 66, 4, 12, C_WOOD);
    frame.fillCircle(x, 63, 3 + (int)(2 * flick), light);
  }
  frame.fillRect(0, 128, SCREEN_W, 24, floorC);
  if (b.deco == D_WATER) {  // the lake: ripples
    for (int x = -(off % 32); x < SCREEN_W; x += 32) frame.drawFastHLine(x + (now / 200) % 8, 134 + (x / 32 % 2) * 7, 12, mix565(floorC, C_WHITE, 0.35f));
  } else {
    for (int x = -(off % 24); x < SCREEN_W; x += 24) frame.drawFastHLine(x, 132 + (x / 24 % 2) * 6, 10, wall2);
  }
}

void drawBar(int x, int y, int w, double v, double max, uint16_t c) {
  frame.drawRect(x, y, w, 5, C_DIM);
  frame.fillRect(x + 1, y + 1, (int)((w - 2) * constrain(v / max, 0.0, 1.0)), 3, c);
}

void drawDelve(uint32_t now) {
  const Biome &b = biome();
  bool walking = sv.roomKind == R_WALK || sv.roomT == 255 || (sv.roomKind == R_TREASURE && sv.roomT == 0);
  if (walking) scrollX += 1.6f * speed(now);
  drawTunnel(now);
  char t[64];
  snprintf(t, sizeof t, "Floor %lu  room %d/%d", (unsigned long)sv.floor, sv.room + 1, ROOMS);
  topBar(t);
  // the log: the newest line, gold while fresh
  frame.fillRect(0, 18, SCREEN_W, 17, rgb(20, 16, 12));
  frame.setTextFont(2);
  frame.setTextColor(now - logMs[logHead] < 5000 ? C_GOLD : C_DIM);
  drawClipped(logLine[logHead], 4, 19, SCREEN_W - 8);
  // the biome's trait, and status on the right
  frame.setTextColor(b.trait == T_NONE ? C_DIM : b.light);
  int ix = SCREEN_W - 6;
  auto icon = [&](const char *s, uint16_t c) {
    frame.setTextFont(2);
    ix -= frame.textWidth(s);
    text(s, ix, 38, 2, c);
    ix -= 8;
  };
  if (sv.scrolls) snprintf(t, sizeof t, "%d scroll%s", sv.scrolls, sv.scrolls == 1 ? "" : "s"), icon(t, C_SCROLL);
  if (sv.furyTurns) icon("fury", C_SCROLL);
  if (pcBusy(now)) icon("PC torches", rgb(255, 170, 50));
  if (sv.merchant) icon("merchant", C_CYAN);
  if (sv.shiny) icon("shiny", C_GOLD);
  if ((int32_t)(rallyReadyMs - now) <= 0) icon("rally", C_DIM);
  frame.setTextFont(2);
  frame.setTextColor(b.trait == T_NONE ? C_DIM : mix565(b.light, C_WHITE, 0.3f));
  drawClipped(b.traitText, 4, 38, max(40, ix - 8));

  int gy = 140;
  uint16_t shadow = tinted(b.wall2);
  bool fighting = (sv.roomKind == R_FIGHT || sv.roomKind == R_BOSS) && sv.roomT != 255;
  int bob = walking ? ((now / 160) % 2) : 0;
  int lunge = fighting && (now / 300) % 3 == 0 ? 5 : 0;
  bool hurt = false;
  for (auto &p : pops)
    if (p.x < 100 && now - p.at < 250) hurt = true;
  drawSprig(80, gy, bob, lunge, hurt, shadow);
  drawBar(62, 104, 36, sv.hp, maxHp(), sv.hp < maxHp() * 0.3 ? C_RED : C_HP);

  if (fighting) {
    const Critter &c = foe();
    bool big = sv.foeFlags & 1;
    drawCritter(c, 236, gy, now, big, sv.foeFlags & 2, shadow);
    int by = big ? 80 : 98;  // the name and health bar sit above it, clear of the trait line
    drawBar(206, by, 60, sv.foeHp, sv.foeMax, C_RED);
    foeName(t, sizeof t);
    frame.setTextFont(2);
    int w = min(SCREEN_W - 150, (int)frame.textWidth(t));
    frame.setTextColor(sv.foeFlags & 2 ? C_GOLD : big ? rgb(255, 150, 120) : C_TEXT);
    drawClipped(t, min(SCREEN_W - 4 - w, 236 - w / 2), by - 16, SCREEN_W - 150);
  } else if (sv.roomKind == R_TREASURE) {
    drawChest(236, gy, sv.roomT > 0);
  } else if (sv.roomKind == R_MERCHANT) {
    drawMerchant(236, gy, now);
  }
  for (auto &p : pops) {  // damage and loot numbers float up
    uint32_t a = now - p.at;
    if (!p.at || a > 900) continue;
    text(p.t, p.x, (p.x < 100 ? 84 : 110) - a / 30, 2, p.c, TC_DATUM);  // Sprig's above it, the foe's between them
  }
  // what Sprig carries (not safe yet) and the bank
  frame.fillRect(0, 152, SCREEN_W, 18, C_PANEL);
  char m[12], bk[12];
  fmtNum(m, sizeof m, sv.carried);
  fmtNum(bk, sizeof bk, sv.banked);
  snprintf(t, sizeof t, "Carrying %s moss", m);
  if (sv.carriedSeeds) snprintf(t + strlen(t), sizeof t - strlen(t), ", %d seed%s", sv.carriedSeeds, sv.carriedSeeds == 1 ? "" : "s");
  if (sv.carriedBerries) snprintf(t + strlen(t), sizeof t - strlen(t), ", %d berr%s", sv.carriedBerries, sv.carriedBerries == 1 ? "y" : "ies");
  text(t, 4, 153, 2, sv.carried > 0 ? C_GOLD : C_DIM);
  snprintf(t, sizeof t, "bank %s", bk);
  text(t, SCREEN_W - 4, 153, 2, C_MOSS, TR_DATUM);
  // a new biome: its name across the middle for a few seconds
  if ((int32_t)(bannerUntil - now) > 0) {
    char n[48];
    biomeName(n, sizeof n, sv.floor);
    frame.setTextFont(4);
    int w = min(SCREEN_W - 20, (int)frame.textWidth(n) + 24);
    frame.fillRoundRect((SCREEN_W - w) / 2, 62, w, 34, 8, C_PANEL);
    frame.drawRoundRect((SCREEN_W - w) / 2, 62, w, 34, 8, b.light);
    text(n, SCREEN_W / 2, 67, 4, b.light, TC_DATUM);
  }
}

void drawPack(uint32_t now) {
  frame.fillSprite(rgb(16, 14, 12));
  topBar("Pack");
  char t[72], g[40];
  for (int s = 0; s < 4; s++) {
    gearName(g, sizeof g, s);
    text(SLOT[s], 6, 22 + s * 17, 2, C_DIM);
    text(g, 70, 22 + s * 17, 2, sv.gear[s] ? C_TEXT : C_DIM);
  }
  char hp[12], mh[12], at[12];
  fmtNum(hp, sizeof hp, sv.hp);
  fmtNum(mh, sizeof mh, maxHp());
  fmtNum(at, sizeof at, attack());
  snprintf(t, sizeof t, "Health %s/%s  Attack %s  Armour %.0f%%  Luck %.0f%%", hp, mh, at, harmCut() * 100, luckPct());
  frame.setTextFont(2);
  frame.setTextColor(C_HP);
  drawClipped(t, 6, 94, SCREEN_W - 12);
  char b[12], all[12];
  fmtNum(b, sizeof b, sv.banked);
  fmtNum(all, sizeof all, sv.mossAll);
  snprintf(t, sizeof t, "Bank %s moss (%s found in all)  Scrolls %d", b, all, sv.scrolls);
  frame.setTextColor(C_MOSS);
  drawClipped(t, 6, 112, SCREEN_W - 12);
  snprintf(t, sizeof t, "Deepest floor %lu  camp at %lu  speed x%.1f", (unsigned long)max<uint32_t>(sv.best, 1),
           (unsigned long)sv.camp, speed(now));
  frame.setTextColor(C_TEXT);
  drawClipped(t, 6, 130, SCREEN_W - 12);
  snprintf(t, sizeof t, "%lu beaten, %lu bosses, %lu faints, %lu retreats", (unsigned long)sv.kills, (unsigned long)sv.bosses,
           (unsigned long)sv.faints, (unsigned long)sv.retreats);
  frame.setTextColor(C_DIM);
  drawClipped(t, 6, 148, SCREEN_W - 12);
}

void drawCamp(uint32_t now) {
  frame.fillSprite(rgb(16, 20, 16));
  char b[12], t[64];
  fmtNum(b, sizeof b, sv.banked);
  snprintf(t, sizeof t, "Camp  %s moss banked", b);
  topBar(t);
  for (int i = 0; i < NUM_UPS; i++) {
    int y = 22 + i * 20;
    bool on = i == sel;
    if (on) frame.fillRoundRect(2, y - 1, SCREEN_W - 4, 19, 4, (now - buyFlashMs < 400) ? rgb(60, 110, 50) : rgb(30, 60, 110));
    bool maxed = sv.up[i] >= UPS[i].max;
    double c = upCost(i);
    snprintf(t, sizeof t, "%s %d", UPS[i].name, sv.up[i]);
    text(t, 8, y, 2, on ? C_TEXT : C_DIM);
    frame.setTextFont(2);
    frame.setTextColor(on ? C_DIM : rgb(90, 90, 100));
    if (on) drawClipped(UPS[i].what, 128, y, 120);
    if (maxed) snprintf(t, sizeof t, "max");
    else fmtNum(t, sizeof t, c);
    text(t, SCREEN_W - 8, y, 2, maxed ? C_DIM : sv.banked >= c ? C_MOSS : C_RED, TR_DATUM);
  }
  drawHints("hold: buy", "next");
}

int countBits(uint64_t v) {
  int n = 0;
  for (; v; v &= v - 1) n++;
  return n;
}

void drawBestiary(uint32_t now) {
  const Biome &b = BIOME[bestiarySel];
  frame.fillSprite(mix565(b.wall2, 0, 0.3f));
  char t[64];
  int total = countBits(sv.seenCritters) + countBits(sv.seenBosses);
  snprintf(t, sizeof t, "Bestiary  %d/%d", total, BIOMES * 7);
  topBar(t);
  bool reached = sv.best >= (uint32_t)bestiarySel * CAMP_EVERY + 1;
  snprintf(t, sizeof t, "%d. %s  (floors %d-%d)", bestiarySel + 1, reached ? b.name : "???", bestiarySel * 10 + 1, bestiarySel * 10 + 10);
  text(t, 6, 21, 2, reached ? b.light : C_DIM);
  frame.setTextFont(2);
  frame.setTextColor(C_DIM);
  drawClipped(reached ? b.traitText : "Not reached yet", 6, 37, SCREEN_W - 12);
  for (int i = 0; i < 5; i++) {
    bool got = sv.seenCritters & (1ULL << (bestiarySel * 5 + i));
    text(got ? b.critters[i].name : "???", 20, 58 + i * 18, 2, got ? C_TEXT : rgb(80, 80, 90));
    if (got) frame.fillCircle(10, 66 + i * 18, 4, b.critters[i].color);
  }
  for (int i = 0; i < 2; i++) {
    bool got = sv.seenBosses & (1UL << (bestiarySel * 2 + i));
    text(i ? "Boss" : "Mid-boss", 176, 58 + i * 38, 2, C_DIM);
    text(got ? b.boss[i].name : "???", 176, 74 + i * 38, 2, got ? rgb(255, 150, 120) : rgb(80, 80, 90));
  }
  drawHints(nullptr, "next biome");
}

// The Runs view: the three saves.
struct RunSum {
  bool used;
  uint32_t floor, best;
  double banked;
} sums[RUNS];
int runSel = 0;
uint32_t eraseArmedUntil = 0;

void readSums() {
  for (int i = 0; i < RUNS; i++) {
    if (i == run) {
      sums[i] = {(bool)sv.started, sv.floor, sv.best, sv.banked};
      continue;
    }
    Save s;
    bool used = readRun(i, s);
    sums[i] = {used, s.floor, s.best, s.banked};
  }
}

void drawRuns(uint32_t now) {
  frame.fillSprite(rgb(14, 16, 24));
  topBar("Runs");
  char t[72], b[12], n[48];
  for (int i = 0; i < RUNS; i++) {
    int y = 22 + i * 38;
    bool on = i == runSel;
    if (on) frame.fillRoundRect(2, y - 2, SCREEN_W - 4, 36, 4, (int32_t)(eraseArmedUntil - now) > 0 ? rgb(110, 40, 35) : rgb(30, 60, 110));
    snprintf(t, sizeof t, "Run %d%s", i + 1, i == run ? "  (playing)" : "");
    text(t, 8, y, 2, i == run ? C_GOLD : on ? C_TEXT : C_DIM);
    if (sums[i].used) {
      fmtNum(b, sizeof b, sums[i].banked);
      biomeName(n, sizeof n, sums[i].floor);
      snprintf(t, sizeof t, "Floor %lu, %s; deepest %lu; bank %s", (unsigned long)sums[i].floor, n, (unsigned long)sums[i].best, b);
    } else {
      snprintf(t, sizeof t, "Empty: a new run starts here");
    }
    frame.setTextFont(2);
    frame.setTextColor(sums[i].used ? (on ? C_TEXT : C_DIM) : rgb(90, 90, 100));
    drawClipped(t, 8, y + 16, SCREEN_W - 16);
  }
  const char *hint = (int32_t)(eraseArmedUntil - now) > 0 ? "Hold lower again to erase it for good"
                     : runSel == run                       ? "hold lower: start this run over"
                     : !sums[runSel].used                  ? "hold upper: start a new run here"
                                                           : "hold upper: play   hold lower: start over";
  text(hint, SCREEN_W / 2, 137, 2, (int32_t)(eraseArmedUntil - now) > 0 ? C_RED : C_DIM, TC_DATUM);
  drawHints(nullptr, "next run");
}

void beginRun(uint32_t now) {
  sv.started = 1;
  sv.best = max<uint32_t>(sv.best, 1);
  sv.hp = maxHp();
  newRoom(now);
  say(now, "Run %d: Sprig climbs down into the roots...", run + 1);
  dirty = true;
}

void playRun(int i, uint32_t now) {
  if (i == run) return;
  save(now);
  loadRun(i);
  rallyReadyMs = 0;
  if (!sv.started) beginRun(now);
  else say(now, "Run %d: back on floor %lu", run + 1, (unsigned long)sv.floor);
  save(now);
  bestiarySel = biomeOf(sv.floor);
  readSums();
}

void startOver(int i, uint32_t now) {
  if (!sums[i].used) {
    say(now, "Run %d is empty: hold upper to start it", i + 1);
    return;
  }
  if ((int32_t)(eraseArmedUntil - now) <= 0) {  // the first hold only asks
    eraseArmedUntil = now + 5000;
    say(now, "Hold lower again to start Run %d over", i + 1);
    return;
  }
  eraseArmedUntil = 0;
  if (i == run) {
    fresh();
    rallyReadyMs = 0;
    beginRun(now);
    save(now);
    bestiarySel = 0;
  } else {
    Preferences p;
    p.begin("games", false);
    p.remove(RUN_KEY[i]);
    p.end();
    say(now, "Run %d erased", i + 1);
  }
  readSums();
}

void drawIntro() {
  frame.fillRoundRect(24, 26, SCREEN_W - 48, 120, 8, C_PANEL);
  frame.drawRoundRect(24, 26, SCREEN_W - 48, 120, 8, C_GOLD);
  text("Root Delve", SCREEN_W / 2, 30, 4, C_GOLD, TC_DATUM);
  if (showAway) {
    char t[64];
    text("Sprig waited for you. Meanwhile:", SCREEN_W / 2, 58, 2, C_TEXT, TC_DATUM);
    snprintf(t, sizeof t, "Claude's work wrote %lu scroll%s", (unsigned long)away.scrolls, away.scrolls == 1 ? "" : "s");
    if (away.scrolls) text(t, SCREEN_W / 2, 78, 2, C_SCROLL, TC_DATUM);
    snprintf(t, sizeof t, "%lu new radio%s nearby: visitors below", (unsigned long)away.radios, away.radios == 1 ? "" : "s");
    if (away.radios) text(t, SCREEN_W / 2, away.scrolls ? 96 : 78, 2, C_CYAN, TC_DATUM);
    text("upper: next view   lower: rally", SCREEN_W / 2, 120, 2, C_DIM, TC_DATUM);
    return;
  }
  text("upper: next view (last: Runs, 3 saves)", SCREEN_W / 2, 60, 2, C_TEXT, TC_DATUM);
  text("lower: rally   hold lower: bank at camp", SCREEN_W / 2, 78, 2, C_TEXT, TC_DATUM);
  text("hold upper: read a scroll", SCREEN_W / 2, 96, 2, C_TEXT, TC_DATUM);
  text("Fainting loses what isn't banked", SCREEN_W / 2, 120, 2, C_GOLD, TC_DATUM);
}

void draw(uint32_t now) {
  if (view == V_DELVE) drawDelve(now);
  else if (view == V_PACK) drawPack(now);
  else if (view == V_CAMP) drawCamp(now);
  else if (view == V_BESTIARY) drawBestiary(now);
  else drawRuns(now);
  if ((int32_t)(introUntil - now) > 0) drawIntro();
  pushFrame();
}

void buy(uint32_t now) {
  if (sv.up[sel] >= UPS[sel].max) {
    say(now, "%s is at its best already", UPS[sel].name);
    return;
  }
  double c = upCost(sel);
  if (sv.banked < c) {
    char m[12];
    fmtNum(m, sizeof m, c - sv.banked);
    say(now, "%s needs %s more banked moss", UPS[sel].name, m);
    return;
  }
  double hpBefore = maxHp();
  sv.banked -= c;
  sv.up[sel]++;
  sv.hp += maxHp() - hpBefore;
  buyFlashMs = now;
  say(now, "%s now level %d", UPS[sel].name, sv.up[sel]);
  save(now);
}

void enter() {
  load();
  onPage = true;
  uint32_t now = millis();
  if (!sv.started) beginRun(now);
  lastStepMs = now;  // the game was paused while closed: carry on from here
  turnAcc = 0;
  showAway = away.scrolls || away.radios;
  introUntil = now + (showAway ? 6000 : 4000);
  view = V_DELVE;
  bestiarySel = biomeOf(sv.floor);
  runSel = run;
  lastDrawMs = 0;
  wifiScanAcquire();  // new radios bring merchants and shiny critters
  char b[12], n[48];
  fmtNum(b, sizeof b, sv.banked);
  biomeName(n, sizeof n, sv.floor);
  Serial.printf("[screen] Root Delve: run %d, floor %lu (%s; deepest %lu, camp %lu), health %.0f/%.0f, carrying %.0f moss, bank %s, "
                "scrolls %d; meanwhile %lu scrolls, %lu new radios\n",
                run + 1, (unsigned long)sv.floor, n, (unsigned long)sv.best, (unsigned long)sv.camp, sv.hp, maxHp(), sv.carried, b,
                sv.scrolls, (unsigned long)away.scrolls, (unsigned long)away.radios);
}

void leave() {
  step(millis());
  save(millis());
  wifiScanRelease();
  onPage = false;
  memset(&away, 0, sizeof away);
}

void tick(uint32_t now, const Input &in) {
  step(now);
  if (in.any() && (int32_t)(introUntil - now) > 0) {
    introUntil = 0;  // any press closes the intro
  } else {
    if (in.upperShort) {
      view = (View)((view + 1) % V_COUNT);
      static const char *const NAMES[V_COUNT] = {"delve", "pack", "camp", "bestiary", "runs"};
      Serial.printf("[screen] Root Delve: %s view\n", NAMES[view]);
      if (view == V_RUNS) readSums(), runSel = run, eraseArmedUntil = 0;
    }
    if (view == V_DELVE) {
      if (in.lowerShort) rally(now);
      if (in.lowerLong) retreat(now, false);
      if (in.upperLong) readScroll(now);
    } else if (view == V_CAMP) {
      if (in.lowerShort) sel = (sel + 1) % NUM_UPS;
      if (in.lowerLong || in.lowerRepeat) sel = (sel + NUM_UPS - 1) % NUM_UPS;
      if (in.upperLong) buy(now);
    } else if (view == V_BESTIARY) {
      if (in.lowerShort) bestiarySel = (bestiarySel + 1) % BIOMES;
      if (in.lowerLong || in.lowerRepeat) bestiarySel = (bestiarySel + BIOMES - 1) % BIOMES;
    } else if (view == V_RUNS) {
      if (in.lowerShort) runSel = (runSel + 1) % RUNS, eraseArmedUntil = 0;
      if (in.upperLong) playRun(runSel, now);
      if (in.lowerLong) startOver(runSel, now);
    }
  }
  if (now - lastDrawMs < 50) return;
  lastDrawMs = now;
  draw(now);
}

}  // namespace

const Page delvePage = {"Root Delve", enter, leave, tick, PAGE_GAME};

// While other pages show the game is paused; this only notices Claude's
// scrolls and new radios meanwhile, and saves.
void delveService(uint32_t now) {
  static uint32_t lastMs = 0;
  if (now - lastMs < 1000 && lastMs) return;
  lastMs = now;
  if (!loaded) load();
  if (!sv.started) return;
  claudeCheck(now);
  radioCheck(now);
  if (dirty && now - lastSaveMs > SAVE_EVERY_MS) save(now);
}

#ifdef HOMEWATCH_PC
// Tests only: start Root Delve on any floor (serial "delvefloor N").
void delveTestFloor(uint32_t floor) {
  load();
  sv.started = 1;
  sv.floor = sv.best = max<uint32_t>(1, floor);
  sv.camp = (sv.floor - 1) / CAMP_EVERY * CAMP_EVERY;
  for (int i = 0; i < 4; i++) sv.gear[i] = sv.floor / 3;
  for (int i = 0; i < 3; i++) sv.up[i] = sv.floor / 4;
  sv.hp = maxHp();
  sv.room = ROOMS - 1;
  newRoom(millis());
  dirty = true;
}
#endif
