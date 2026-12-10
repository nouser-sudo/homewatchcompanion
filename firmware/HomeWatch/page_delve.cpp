// Root Delve: an idle dungeon crawler. Sprig explores the tunnels under the
// garden on its own, floor after floor: it walks, fights the critters it meets,
// opens chests and picks up glow-moss (the money), seeds and berries. The
// adventure goes on in the background while the board is on, whatever page
// shows (delveService, from runServices), once the game has been opened.
//
// The strategy: what Sprig carries is only safe once it is banked at camp.
// Retreating banks it but starts again from the last camp; fainting loses it.
// Every 10th floor is a camp (it banks by itself there and becomes the new
// starting point); every 5th floor ends with a boss. Gear Sprig finds is kept.
// Banked moss buys upgrades at camp, among them a homing whistle that makes
// Sprig retreat by itself when its health runs low (for while you're away).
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
//   upper tap: next view (Delve, Pack, Camp)
//   Delve:  lower tap: Rally (heal a quarter, hit harder for a few turns; 90 s cooldown)
//           hold lower: go back to camp and bank the loot
//           hold upper: read a scroll
//   Camp:   lower tap: next upgrade (hold: previous)   hold upper: buy it
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// Saved in flash (Preferences "games", "delve_state") every 2 minutes when it
// changed, on banking or fainting, and when leaving.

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
constexpr uint16_t C_EARTH = rgb(58, 40, 28), C_EARTH2 = rgb(44, 30, 22), C_FLOOR = rgb(78, 56, 38);
constexpr uint16_t C_STONE = rgb(96, 84, 74), C_ROOT = rgb(110, 78, 50), C_WOOD = rgb(120, 80, 45);
constexpr uint16_t C_FLAME = rgb(255, 170, 50), C_MOSS = rgb(120, 255, 170), C_HP = rgb(90, 210, 90);
constexpr uint16_t C_SCROLL = rgb(240, 225, 180), C_CYAN = rgb(110, 210, 230);

constexpr int ROOMS = 5, CAMP_EVERY = 10, BOSS_EVERY = 5;
constexpr uint32_t SAVE_EVERY_MS = 120000, RALLY_COOLDOWN_MS = 90000, RADIO_EVERY_MS = 20000;
constexpr int STEPS_PER_SCROLL = 10, MAX_SCROLLS = 9;

// ---- the things down there ---------------------------------------------------
enum Shape : uint8_t { SH_SLIME, SH_GRUB, SH_BUG, SH_SPIDER, SH_MOLE, SH_BAT };
struct Critter {
  const char *name;
  Shape shape;
  uint16_t color;
};
const Critter CRITTERS[] = {
    {"Mud slime", SH_SLIME, rgb(140, 100, 60)},    {"Grub", SH_GRUB, rgb(235, 220, 180)},
    {"Ant soldier", SH_BUG, rgb(200, 60, 45)},     {"Cave spider", SH_SPIDER, rgb(150, 90, 190)},
    {"Mole", SH_MOLE, rgb(120, 110, 115)},         {"Root worm", SH_GRUB, rgb(230, 130, 150)},
    {"Bat", SH_BAT, rgb(90, 80, 110)},             {"Stone beetle", SH_BUG, rgb(120, 130, 150)},
    {"Glow slime", SH_SLIME, rgb(110, 230, 200)},  {"Toadstool", SH_SLIME, rgb(220, 70, 70)},
    {"Crystal crab", SH_SPIDER, rgb(140, 200, 240)}, {"Shadow mole", SH_MOLE, rgb(80, 60, 120)},
};
constexpr int NUM_CRITTERS = sizeof CRITTERS / sizeof CRITTERS[0];
const Critter BOSSES[] = {
    {"Mole King", SH_MOLE, rgb(150, 120, 90)},  {"Queen Ant", SH_BUG, rgb(230, 90, 40)},
    {"Old Root", SH_GRUB, rgb(130, 95, 60)},    {"Gloom Toad", SH_SLIME, rgb(90, 140, 80)},
    {"Crystal Wyrm", SH_SPIDER, rgb(170, 220, 255)},
};
constexpr int NUM_BOSSES = sizeof BOSSES / sizeof BOSSES[0];

const char *const GEAR[4][4] = {
    {"Twig sword", "Thorn rapier", "Acorn mace", "Amber spear"},
    {"Acorn helmet", "Walnut helm", "Beetle-shell helm", "Crystal crown"},
    {"Leaf cloak", "Moss cloak", "Bark mail", "Shell armour"},
    {"Pebble charm", "Dewdrop charm", "Amber charm", "Star charm"},
};
const char *const SLOT[4] = {"Weapon", "Head", "Body", "Charm"};

struct Upgrade {
  const char *name, *what;
  double cost, grow;
  uint8_t max;
};
const Upgrade UPS[] = {
    {"Vitality", "+12 health", 20, 1.55, 99},
    {"Strength", "+2 attack", 25, 1.6, 99},
    {"Toughness", "+1.5 defence", 30, 1.6, 99},
    {"Luck", "+3% loot and crits", 40, 1.7, 20},
    {"Lantern", "+8% delving speed", 60, 1.8, 15},
    {"Homing whistle", "retreats by itself at low health", 150, 2.5, 5},
};
constexpr int NUM_UPS = sizeof UPS / sizeof UPS[0];
enum { UP_VIT, UP_STR, UP_TOUGH, UP_LUCK, UP_LANTERN, UP_WHISTLE };

enum RoomKind : uint8_t { R_WALK, R_FIGHT, R_TREASURE, R_MERCHANT, R_BOSS };

// ---- the saved state ------------------------------------------------------------
struct Save {
  uint8_t ver;
  uint8_t started;
  uint16_t floor, best, camp;   // floor now (1 = the first), deepest reached, last camp (0: the garden)
  uint8_t room, roomKind, roomT;
  uint8_t up[NUM_UPS];
  uint8_t gear[4];              // tier per slot, 0: nothing
  uint8_t scrolls, merchant, shiny;
  uint8_t foeIdx, foeFlags;     // foeFlags: 1 boss, 2 shiny
  float hp, foeHp, foeMax;
  double banked, carried, mossAll;
  uint16_t carriedSeeds, carriedBerries;
  uint32_t kills, bosses, faints, retreats, furyTurns, rallyTurns;
};
Save sv;

bool loaded = false, dirty = false, onPage = false;
uint32_t lastStepMs = 0, lastSaveMs = 0, lastDrawMs = 0, lastRadioMs = 0, rallyReadyMs = 0;
uint32_t stepsSeen = 0;
bool stepsPrimed = false;
float turnAcc = 0;
uint32_t rng = 0x2545F491;

uint32_t rnd() {
  rng ^= rng << 13;
  rng ^= rng >> 17;
  rng ^= rng << 5;
  return rng;
}
float frand() { return (rnd() & 0xFFFFFF) / 16777216.0f; }
int rndInt(int lo, int hi) { return lo + (int)(rnd() % (uint32_t)(hi - lo + 1)); }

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
struct Away {
  uint32_t kills, faints, floors, scrolls, merchants;
  double moss;
} away;

// Little numbers that float up from a hit.
struct Pop {
  char t[10];
  int x;
  uint16_t c;
  uint32_t at;
};
Pop pops[4];
int popHead = 0;
void pop(int x, uint16_t c, uint32_t now, const char *fmt, float v) {
  if (!onPage) return;
  popHead = (popHead + 1) % 4;
  snprintf(pops[popHead].t, sizeof pops[0].t, fmt, v);
  pops[popHead].x = x;
  pops[popHead].c = c;
  pops[popHead].at = now;
}

void fmtNum(char *out, size_t n, double v) {
  if (v < 10000) snprintf(out, n, "%d", (int)v);
  else if (v < 1e6) snprintf(out, n, "%.1fk", v / 1e3);
  else if (v < 1e9) snprintf(out, n, "%.2fM", v / 1e6);
  else snprintf(out, n, "%.2fB", v / 1e9);
}

// ---- stats ------------------------------------------------------------------------
float maxHp() { return 40 + 12 * sv.up[UP_VIT] + 4 * sv.gear[1] + 6 * sv.gear[2]; }
float attack() { return 5 + 2 * sv.up[UP_STR] + 2.5f * sv.gear[0]; }
float defence() { return 1.5f * sv.up[UP_TOUGH] + 1.2f * sv.gear[1] + 0.8f * sv.gear[2]; }
float luckPct() { return 3 * sv.up[UP_LUCK] + 2 * sv.gear[3]; }
float whistleAt() { return sv.up[UP_WHISTLE] ? 0.15f + 0.05f * sv.up[UP_WHISTLE] : 0; }
double upCost(int i) { return floor(UPS[i].cost * pow(UPS[i].grow, sv.up[i])); }
bool pcBusy(uint32_t now) { return hostLinkAlive(now) && hostStats().valid && hostStats().cpu >= 20; }
float speed(uint32_t now) {
  float s = 1 + 0.08f * sv.up[UP_LANTERN];
  if (hostLinkAlive(now) && hostStats().valid) s *= 1 + constrain(hostStats().cpu, 0.0f, 100.0f) / 100;
  return s;
}
const Critter &foe() { return (sv.foeFlags & 1) ? BOSSES[sv.foeIdx % NUM_BOSSES] : CRITTERS[sv.foeIdx % NUM_CRITTERS]; }
void gearName(char *out, size_t n, int slot) {
  int t = sv.gear[slot];
  if (!t) snprintf(out, n, "(nothing yet)");
  else snprintf(out, n, "%s +%d", GEAR[slot][min(3, (t - 1) / 4)], t);
}

// ---- saving -----------------------------------------------------------------------
void load() {
  if (loaded) return;
  loaded = true;
  Preferences p;
  p.begin("games", true);
  bool ok = p.getBytesLength("delve_state") == sizeof sv && p.getBytes("delve_state", &sv, sizeof sv) == sizeof sv;
  p.end();
  if (!ok || sv.ver != 1 || !(sv.hp >= 0) || !(sv.banked >= 0) || !(sv.carried >= 0)) {
    memset(&sv, 0, sizeof sv);
    sv.ver = 1;
    sv.floor = 1;
  }
  if (sv.floor < 1) sv.floor = 1;
  sv.hp = constrain(sv.hp, 1.0f, maxHp());
  lastStepMs = millis();
  rng ^= millis() * 2654435761u + sv.kills;
}

void save(uint32_t now) {
  Preferences p;
  p.begin("games", false);
  p.putBytes("delve_state", &sv, sizeof sv);
  p.end();
  lastSaveMs = now;
  dirty = false;
}

// ---- the adventure ------------------------------------------------------------------
void newRoom(uint32_t now) {
  sv.roomT = 0;
  bool last = sv.room == ROOMS - 1;
  if (last && sv.floor % BOSS_EVERY == 0) {
    sv.roomKind = R_BOSS;
    sv.foeIdx = (sv.floor / BOSS_EVERY - 1) % NUM_BOSSES;
    sv.foeFlags = 1;
    sv.foeMax = sv.foeHp = 40 * powf(1.15f, sv.floor - 1);
    say(now, "Floor %d: the %s blocks the way!", sv.floor, BOSSES[sv.foeIdx].name);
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
    sv.foeIdx = constrain((sv.floor - 1) / 3 + rndInt(-1, 1), 0, NUM_CRITTERS - 1);
    sv.foeFlags = 0;
    if (sv.shiny) sv.shiny--, sv.foeFlags = 2;
    sv.foeMax = sv.foeHp = 8 * powf(1.15f, sv.floor - 1) * (sv.foeFlags & 2 ? 2 : 1);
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
  say(now, "Sprig fainted on floor %d! Lost %s moss", sv.floor, m);
  sv.carried = 0;
  sv.carriedSeeds = sv.carriedBerries = 0;
  sv.faints++;
  if (!onPage) away.faints++;
  restart(now);
  save(now);
}

void gainMoss(double m, uint32_t now) {
  m = floor(m * (1 + luckPct() / 100));
  sv.carried += m;
  sv.mossAll += m;
  if (!onPage) away.moss += m;
  pop(232, C_MOSS, now, "+%.0f", (float)m);
}

void maybeGear(uint32_t now, bool sure) {
  if (!sure && frand() * 100 > 4 + luckPct() / 4) return;
  int slot = rndInt(0, 3);
  int tier = max(1, (int)sv.floor / 3 + rndInt(-1, 1) + (sure ? 1 : 0));
  tier = min(tier, 99);
  if (tier <= sv.gear[slot]) return;
  sv.gear[slot] = tier;
  char g[32];
  gearName(g, sizeof g, slot);
  say(now, "Found %s! (%s)", g, SLOT[slot]);
}

void winFight(uint32_t now) {
  bool boss = sv.foeFlags & 1, shiny = sv.foeFlags & 2;
  double m = (3 + 1.5 * sv.floor) * (boss ? 5 : 1) * (shiny ? 3 : 1);
  gainMoss(m, now);
  sv.kills++;
  if (!onPage) away.kills++;
  if (boss) {
    sv.bosses++;
    sv.carriedSeeds++;
    say(now, "Beat the %s! A seed and lots of moss", foe().name);
  } else if (frand() < 0.03f + luckPct() / 400) {
    sv.carriedSeeds++;
  }
  maybeGear(now, boss);
  sv.roomT = 255;  // done: walk on
}

void turnFight(uint32_t now) {
  float atk = attack() * (sv.furyTurns ? 2 : 1) * (sv.rallyTurns ? 1.5f : 1);
  bool crit = frand() * 100 < 5 + luckPct() / 2;
  float fdef = sv.floor * 0.4f;
  float dmg = max(1.0f, atk * (0.8f + 0.4f * frand()) - fdef) * (crit ? 2 : 1);
  sv.foeHp -= dmg;
  pop(222, crit ? C_GOLD : C_TEXT, now, crit ? "%.0f!" : "%.0f", dmg);
  if (sv.foeHp <= 0) {
    winFight(now);
    return;
  }
  bool boss = sv.foeFlags & 1, shiny = sv.foeFlags & 2;
  float fatk = 2.2f * powf(1.12f, sv.floor - 1) * (boss ? 1.6f : 1) * (shiny ? 1.3f : 1);
  float hurt = max(0.5f, fatk * (0.8f + 0.4f * frand()) - defence() * 0.6f);
  sv.hp -= hurt;
  pop(70, C_RED, now, "-%.0f", hurt);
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
      snprintf(how, sizeof how, "Camp on floor %d", sv.floor);
      bank(now, how, 0);
    }
    sv.floor++;
    if (sv.floor > sv.best) sv.best = sv.floor;
    if (!onPage) away.floors++;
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
  switch (sv.roomKind) {
    case R_FIGHT:
    case R_BOSS:
      if (sv.roomT == 255) {  // the fight is over: walk out
        sv.hp = min(maxHp(), sv.hp + maxHp() * 0.03f);
        nextRoom(now);
      } else {
        turnFight(now);
      }
      break;
    case R_TREASURE:
      if (++sv.roomT >= 2) {
        gainMoss(8 + 3.0 * sv.floor, now);
        if (frand() < 0.3f) sv.carriedBerries++;
        if (frand() < 0.1f) sv.carriedSeeds++;
        maybeGear(now, false);
        nextRoom(now);
      }
      break;
    case R_MERCHANT:
      if (++sv.roomT >= 3) {
        if (!onPage) away.merchants++;
        bank(now, "A merchant carried the loot to camp (10% fee)", 0.10);
        nextRoom(now);
      }
      break;
    default:
      sv.hp = min(maxHp(), sv.hp + maxHp() * 0.04f);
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
  sv.hp = min(maxHp(), sv.hp + maxHp() * 0.25f);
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
enum View : uint8_t { V_DELVE, V_PACK, V_CAMP, V_COUNT };
View view = V_DELVE;
int sel = 0;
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
  drawClipped(title, 4, 1, SCREEN_W - 94);
  char clk[8] = "--:--";
  if (clockKnown()) {
    time_t t = time(nullptr) + tzOffsetSeconds();
    struct tm tm;
    gmtime_r(&t, &tm);
    snprintf(clk, sizeof clk, "%02d:%02d", tm.tm_hour, tm.tm_min);
  }
  text(clk, SCREEN_W - 46, 1, 2, C_TEXT, TR_DATUM);
  for (int i = 0; i < V_COUNT; i++) {
    int x = SCREEN_W - 30 + i * 10, y = 9;
    if (i == view) frame.fillCircle(x, y, 3, C_GOLD);
    else frame.drawCircle(x, y, 2, C_DIM);
  }
}

// Sprig, standing on the ground at (x, gy); lunge: leaning into a hit.
void drawSprig(int x, int gy, int bob, int lunge, bool hurt) {
  int y = gy - 12 + bob;
  x += lunge;
  frame.fillEllipse(x, gy, 12, 3, C_EARTH2);
  frame.fillEllipse(x, y, 12, 11, hurt ? rgb(230, 150, 120) : C_BODY);
  frame.fillEllipse(x - 4, y - 4, 4, 3, C_SHINE);
  frame.fillCircle(x + 3, y - 1, 2, C_EYE);
  frame.fillCircle(x + 8, y - 1, 2, C_EYE);
  frame.drawFastVLine(x, y - 15, 5, C_LEAF);
  frame.fillEllipse(x + 4, y - 15, 4, 2, C_LEAF);
  frame.fillEllipse(x - 4, y - 14, 3, 2, C_LEAF);
  // the weapon: a little blade that gets fancier with the tier
  uint16_t bc = sv.gear[0] >= 9 ? C_GOLD : sv.gear[0] >= 5 ? rgb(200, 200, 210) : C_WOOD;
  frame.drawLine(x + 10, y + 4, x + 20, y - 8, bc);
  frame.drawLine(x + 11, y + 4, x + 21, y - 8, bc);
  if (sv.gear[1]) frame.fillEllipse(x, y - 9, 8, 3, sv.gear[1] >= 9 ? C_CYAN : rgb(150, 105, 55));  // a helmet
  if (sv.furyTurns) frame.drawEllipse(x, y, 15, 14, C_SCROLL);
}

void drawCritter(const Critter &c, int x, int gy, uint32_t now, bool big, bool shiny) {
  int s = big ? 2 : 1;
  uint16_t col = shiny ? C_GOLD : c.color;
  int wob = (now / 250) % 2;
  frame.fillEllipse(x, gy, 12 * s, 3, C_EARTH2);
  switch (c.shape) {
    case SH_SLIME:
      frame.fillEllipse(x, gy - 8 * s, 13 * s, 9 * s - wob, col);
      frame.fillCircle(x - 4 * s, gy - 10 * s, 2 * s, C_EYE);
      frame.fillCircle(x + 2 * s, gy - 10 * s, 2 * s, C_EYE);
      break;
    case SH_GRUB:
      for (int i = 0; i < 4; i++) frame.fillCircle(x + (i * 7 - 10) * s, gy - (6 + (i == 0 ? 3 : 0)) * s + (i % 2 ? wob : 0), 6 * s, col);
      frame.fillCircle(x - 12 * s, gy - 10 * s, s + 1, C_EYE);
      break;
    case SH_BUG:
      for (int i = -1; i <= 1; i++) frame.drawLine(x + i * 6 * s, gy - 4 * s, x + i * 9 * s, gy, C_EYE);
      frame.fillEllipse(x + 2 * s, gy - 9 * s, 11 * s, 7 * s, col);
      frame.fillCircle(x - 9 * s, gy - 10 * s, 5 * s, col);
      frame.drawLine(x - 12 * s, gy - 14 * s, x - 16 * s, gy - 20 * s, col);
      frame.fillCircle(x - 11 * s, gy - 11 * s, s + 1, C_EYE);
      break;
    case SH_SPIDER:
      for (int i = 0; i < 4; i++) {
        int lx = x + (i - 2) * 6 * s + 3;
        frame.drawLine(lx, gy - 8 * s, lx - 4 * s, gy - wob, col);
        frame.drawLine(lx, gy - 8 * s, lx + 4 * s, gy - wob, col);
      }
      frame.fillEllipse(x, gy - 11 * s, 10 * s, 7 * s, col);
      frame.fillCircle(x - 4 * s, gy - 12 * s, s + 1, C_RED);
      frame.fillCircle(x + 1 * s, gy - 12 * s, s + 1, C_RED);
      break;
    case SH_MOLE:
      frame.fillEllipse(x, gy - 10 * s, 13 * s, 10 * s, col);
      frame.fillEllipse(x - 12 * s, gy - 8 * s, 4 * s, 3 * s, rgb(240, 150, 170));
      frame.fillRect(x - 10 * s, gy - 3 * s, 6 * s, 3 * s, rgb(240, 200, 190));
      frame.fillCircle(x - 6 * s, gy - 13 * s, s + 1, C_EYE);
      if (big) frame.fillTriangle(x - 6, gy - 40, x + 6, gy - 40, x, gy - 48, C_GOLD);  // a crown
      break;
    default: {  // a bat, flapping in the air
      int fy = gy - 30 - wob * 3;
      frame.fillTriangle(x - 3 * s, fy, x - 18 * s, fy - (wob ? 8 : -4) * s, x - 6 * s, fy + 6 * s, col);
      frame.fillTriangle(x + 3 * s, fy, x + 18 * s, fy - (wob ? 8 : -4) * s, x + 6 * s, fy + 6 * s, col);
      frame.fillCircle(x, fy, 6 * s, col);
      frame.fillCircle(x - 2 * s, fy - 1, s, C_RED);
      frame.fillCircle(x + 2 * s, fy - 1, s, C_RED);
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

void drawTunnel(uint32_t now) {
  bool bright = pcBusy(now);
  frame.fillRect(0, 18, SCREEN_W, 134, C_EARTH);
  int off = (int)scrollX;
  for (int i = -1; i < 9; i++) {  // stones and roots in the wall, scrolling past
    int cell = (off / 48) + i;
    uint32_t h = (uint32_t)cell * 2654435761u;
    int x = cell * 48 - off + (h >> 8) % 30;
    int y = 34 + (h >> 16) % 60;
    frame.fillEllipse(x, y, 6 + (h % 5), 4 + (h >> 4) % 3, C_STONE);
    if (h & 0x100) frame.drawLine(x + 10, 20, x + 16 + (h >> 20) % 12, 40 + (h >> 12) % 30, C_ROOT);
  }
  for (int i = -1; i < 4; i++) {  // torches
    int cell = off / 130 + i;
    int x = cell * 130 - off + 40;
    float flick = 0.7f + 0.3f * sinf(now / 90.0f + cell);
    int r = (int)((bright ? 22 : 13) * flick);
    frame.fillCircle(x, 60, r, rgb(bright ? 120 : 90, bright ? 80 : 60, 35));
    frame.fillRect(x - 2, 62, 4, 12, C_WOOD);
    frame.fillCircle(x, 59, 3 + (int)(2 * flick), C_FLAME);
  }
  frame.fillRect(0, 128, SCREEN_W, 24, C_FLOOR);
  for (int x = -(off % 24); x < SCREEN_W; x += 24) frame.drawFastHLine(x, 132 + (x / 24 % 2) * 6, 10, C_EARTH2);
}

void drawBar(int x, int y, int w, float v, float max, uint16_t c) {
  frame.drawRect(x, y, w, 5, C_DIM);
  frame.fillRect(x + 1, y + 1, (int)((w - 2) * constrain(v / max, 0.0f, 1.0f)), 3, c);
}

void drawDelve(uint32_t now) {
  bool walking = sv.roomKind == R_WALK || sv.roomT == 255 || (sv.roomKind == R_TREASURE && sv.roomT == 0);
  if (walking) scrollX += 1.6f * speed(now);
  drawTunnel(now);
  char t[48];
  snprintf(t, sizeof t, "Floor %d  room %d/%d", sv.floor, sv.room + 1, ROOMS);
  topBar(t);
  // the log: the newest line, gold while fresh
  frame.fillRect(0, 18, SCREEN_W, 17, rgb(20, 16, 12));
  text(logLine[logHead], 4, 19, 2, now - logMs[logHead] < 5000 ? C_GOLD : C_DIM);

  int gy = 140;
  bool fighting = (sv.roomKind == R_FIGHT || sv.roomKind == R_BOSS) && sv.roomT != 255;
  int bob = walking ? ((now / 160) % 2) : 0;
  int lunge = fighting && (now / 300) % 3 == 0 ? 5 : 0;
  bool hurt = false;
  for (auto &p : pops)
    if (p.x < 100 && now - p.at < 250) hurt = true;
  drawSprig(80, gy, bob, lunge, hurt);
  drawBar(62, 104, 36, sv.hp, maxHp(), sv.hp < maxHp() * 0.3f ? C_RED : C_HP);

  if (fighting) {
    const Critter &c = foe();
    bool big = sv.foeFlags & 1;
    drawCritter(c, 230, gy, now, big, sv.foeFlags & 2);
    int by = big ? 70 : 96;
    drawBar(200, by, 60, sv.foeHp, sv.foeMax, C_RED);
    snprintf(t, sizeof t, "%s%s", sv.foeFlags & 2 ? "Shiny " : "", c.name);
    text(t, 230, by - 16, 2, sv.foeFlags & 2 ? C_GOLD : C_TEXT, TC_DATUM);
  } else if (sv.roomKind == R_TREASURE) {
    drawChest(230, gy, sv.roomT > 0);
  } else if (sv.roomKind == R_MERCHANT) {
    drawMerchant(230, gy, now);
  }
  for (auto &p : pops) {  // damage and loot numbers float up
    uint32_t a = now - p.at;
    if (!p.at || a > 900) continue;
    text(p.t, p.x, 84 - a / 30, 2, p.c, TC_DATUM);
  }
  // what Sprig carries (not safe yet) and the bank
  frame.fillRect(0, 152, SCREEN_W, 18, C_PANEL);
  char m[12], b[12];
  fmtNum(m, sizeof m, sv.carried);
  fmtNum(b, sizeof b, sv.banked);
  snprintf(t, sizeof t, "Carrying %s moss", m);
  if (sv.carriedSeeds) snprintf(t + strlen(t), sizeof t - strlen(t), ", %d seed%s", sv.carriedSeeds, sv.carriedSeeds == 1 ? "" : "s");
  if (sv.carriedBerries) snprintf(t + strlen(t), sizeof t - strlen(t), ", %d berr%s", sv.carriedBerries, sv.carriedBerries == 1 ? "y" : "ies");
  text(t, 4, 153, 2, sv.carried > 0 ? C_GOLD : C_DIM);
  snprintf(t, sizeof t, "bank %s", b);
  text(t, SCREEN_W - 4, 153, 2, C_MOSS, TR_DATUM);
  // status icons: scrolls, rally, PC torches, merchant / shiny on the way
  int ix = SCREEN_W - 6;
  auto icon = [&](const char *s, uint16_t c) {
    frame.setTextFont(2);
    int w = frame.textWidth(s);
    ix -= w;
    text(s, ix, 38, 2, c);
    ix -= 8;
  };
  if (sv.scrolls) snprintf(t, sizeof t, "%d scroll%s", sv.scrolls, sv.scrolls == 1 ? "" : "s"), icon(t, C_SCROLL);
  if (sv.furyTurns) icon("fury", C_SCROLL);
  if (pcBusy(now)) icon("PC torches", C_FLAME);
  if (sv.merchant) icon("merchant", C_CYAN);
  if (sv.shiny) icon("shiny", C_GOLD);
  if ((int32_t)(rallyReadyMs - now) <= 0) text("rally ready", 4, 38, 2, C_DIM);
}

void drawPack(uint32_t now) {
  frame.fillSprite(rgb(16, 14, 12));
  topBar("Pack");
  char t[64], g[32];
  for (int s = 0; s < 4; s++) {
    gearName(g, sizeof g, s);
    text(SLOT[s], 6, 22 + s * 17, 2, C_DIM);
    text(g, 70, 22 + s * 17, 2, sv.gear[s] ? C_TEXT : C_DIM);
  }
  snprintf(t, sizeof t, "Health %.0f/%.0f  Attack %.0f  Defence %.1f  Luck %.0f%%", sv.hp, maxHp(), attack(), defence(), luckPct());
  frame.setTextFont(2);
  frame.setTextColor(C_HP);
  drawClipped(t, 6, 94, SCREEN_W - 12);
  char b[12], all[12];
  fmtNum(b, sizeof b, sv.banked);
  fmtNum(all, sizeof all, sv.mossAll);
  snprintf(t, sizeof t, "Bank %s moss (%s found in all)  Scrolls %d", b, all, sv.scrolls);
  frame.setTextColor(C_MOSS);
  drawClipped(t, 6, 112, SCREEN_W - 12);
  snprintf(t, sizeof t, "Deepest floor %d  camp at %d  speed x%.1f", sv.best ? sv.best : 1, sv.camp, speed(now));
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

void drawIntro() {
  frame.fillRoundRect(24, 26, SCREEN_W - 48, 120, 8, C_PANEL);
  frame.drawRoundRect(24, 26, SCREEN_W - 48, 120, 8, C_GOLD);
  text("Root Delve", SCREEN_W / 2, 30, 4, C_GOLD, TC_DATUM);
  if (showAway && (away.kills || away.faints || away.floors || away.scrolls)) {
    char t[64], m[12];
    fmtNum(m, sizeof m, away.moss);
    text("While you were away:", SCREEN_W / 2, 58, 2, C_TEXT, TC_DATUM);
    snprintf(t, sizeof t, "%lu beaten, %lu floors, %s moss found", (unsigned long)away.kills, (unsigned long)away.floors, m);
    text(t, SCREEN_W / 2, 76, 2, C_TEXT, TC_DATUM);
    snprintf(t, sizeof t, "%lu faint%s, %lu scroll%s, %lu merchant%s", (unsigned long)away.faints, away.faints == 1 ? "" : "s",
             (unsigned long)away.scrolls, away.scrolls == 1 ? "" : "s", (unsigned long)away.merchants, away.merchants == 1 ? "" : "s");
    text(t, SCREEN_W / 2, 94, 2, away.faints ? C_RED : C_DIM, TC_DATUM);
    text("Bank your loot before it's lost!", SCREEN_W / 2, 118, 2, C_GOLD, TC_DATUM);
    return;
  }
  text("upper: next view (Delve, Pack, Camp)", SCREEN_W / 2, 60, 2, C_TEXT, TC_DATUM);
  text("lower: rally   hold lower: bank at camp", SCREEN_W / 2, 78, 2, C_TEXT, TC_DATUM);
  text("hold upper: read a scroll", SCREEN_W / 2, 96, 2, C_TEXT, TC_DATUM);
  text("Fainting loses what isn't banked", SCREEN_W / 2, 120, 2, C_GOLD, TC_DATUM);
}

void draw(uint32_t now) {
  if (view == V_DELVE) drawDelve(now);
  else if (view == V_PACK) drawPack(now);
  else drawCamp(now);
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
  float hpBefore = maxHp();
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
  if (!sv.started) {
    sv.started = 1;
    sv.hp = maxHp();
    newRoom(now);
    say(now, "Sprig climbs down into the roots...");
    dirty = true;
  }
  step(now);
  showAway = away.kills || away.faints || away.floors || away.scrolls;
  introUntil = now + (showAway ? 6000 : 4000);
  view = V_DELVE;
  lastDrawMs = 0;
  wifiScanAcquire();  // new radios bring merchants and shiny critters
  char b[12];
  fmtNum(b, sizeof b, sv.banked);
  Serial.printf("[screen] Root Delve: floor %d (deepest %d, camp %d), health %.0f/%.0f, carrying %.0f moss, bank %s, "
                "scrolls %d; away: %lu beaten, %lu floors, %lu faints\n",
                sv.floor, sv.best, sv.camp, sv.hp, maxHp(), sv.carried, b, sv.scrolls, (unsigned long)away.kills,
                (unsigned long)away.floors, (unsigned long)away.faints);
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
      static const char *const NAMES[V_COUNT] = {"delve", "pack", "camp"};
      Serial.printf("[screen] Root Delve: %s view\n", NAMES[view]);
    }
    if (view == V_DELVE) {
      if (in.lowerShort) rally(now);
      if (in.lowerLong) retreat(now, false);
      if (in.upperLong) readScroll(now);
    } else if (view == V_CAMP) {
      if (in.lowerShort) sel = (sel + 1) % NUM_UPS;
      if (in.lowerLong || in.lowerRepeat) sel = (sel + NUM_UPS - 1) % NUM_UPS;
      if (in.upperLong) buy(now);
    }
  }
  if (now - lastDrawMs < 50) return;
  lastDrawMs = now;
  draw(now);
}

}  // namespace

const Page delvePage = {"Root Delve", enter, leave, tick, PAGE_GAME};

// Sprig delves on while other pages show (once the game has been opened).
void delveService(uint32_t now) {
  static uint32_t lastMs = 0;
  if (now - lastMs < 1000 && lastMs) return;
  lastMs = now;
  if (!loaded) load();
  if (!sv.started) return;
  claudeCheck(now);
  radioCheck(now);
  if (!onPage) step(now);
  if (dirty && now - lastSaveMs > SAVE_EVERY_MS) save(now);
}
