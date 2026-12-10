// Moss tiles: a path of 16 x 8 stepping stones where moss slowly spreads while
// the board is on (a few stones a minute). Three mosses (fern, sun and frost)
// creep from stone to stone, grow thick with age, and old moss blooms with
// little flowers. Where two old mosses meet they slowly nudge each other
// back and forth, so the pattern keeps changing. Very relaxing: nothing is
// ever lost, and now and then a spore drifts in on its own.
//   bottom button: move the cursor to the next stone (hold: back, keep holding: on back)
//   top button: plant a spore on a bare stone / clear the moss off it
//   hold top button: pick the next moss for your spores
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// The moss keeps growing while other pages show and catches up when opened
// (board-on time only: a restart loses the gap, like the garden). Each moss
// that covers 32 more stones over time drops a seed for Sprig's garden.
// Saved in flash (Preferences "games"): "moss_grid" (3 bits a stone, 48 bytes)
// and "moss_grown" (stones grown over in all), at most once a minute while it
// changes, and on leaving.

#include <Preferences.h>
#include "games.h"
#include "display.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_BG = rgb(30, 26, 22), C_GAP = rgb(44, 38, 30), C_BAR = rgb(22, 30, 24);
constexpr uint16_t C_TEXT = rgb(220, 225, 210), C_DIM = rgb(120, 130, 115), C_GOLD = rgb(255, 210, 60);
constexpr uint16_t C_CURSOR = rgb(255, 245, 200), C_SPARK = rgb(255, 255, 220), C_PANEL = rgb(24, 28, 24);

constexpr int COLS = 16, ROWS = 8, CELLS = COLS * ROWS;
constexpr int CELL_W = 20, CELL_H = 16, GRID_Y = 20;
constexpr uint32_t STEP_MS = 15000;        // a growth step every 15 s
constexpr uint32_t MAX_CATCHUP = 5760;     // at most a day of steps at once
constexpr uint32_t SAVE_GAP_MS = 60000;

struct Moss {
  const char *name;
  uint16_t young, old, dot, flower;
};
const Moss MOSS[4] = {
    {"", 0, 0, 0, 0},
    {"Fern moss", rgb(120, 195, 85), rgb(50, 140, 55), rgb(85, 175, 70), rgb(250, 250, 245)},
    {"Sun moss", rgb(215, 195, 80), rgb(165, 135, 40), rgb(200, 170, 60), rgb(255, 110, 120)},
    {"Frost moss", rgb(110, 200, 190), rgb(40, 125, 135), rgb(80, 170, 170), rgb(190, 150, 255)},
};

// A stone: 0 bare, else bits 0-1 the moss (1..3) and bit 2 "old" (thick, may bloom).
uint8_t cells[CELLS];
uint32_t grown = 0;  // stones moss has grown over, in all

enum State : uint8_t { ST_TITLE, ST_RUN };
State state = ST_TITLE;
bool loaded = false, dirty = false;
int cursor = 0, spore = 1, awayGrown = 0, lastCell = -1;
uint32_t lastStepMs = 0, lastSaveMs = 0, lastDrawMs = 0, animUntil = 0, cellMs = 0, msgMs = 0;
char msg[40] = "";

int kindOf(uint8_t v) { return v & 3; }
bool isOld(uint8_t v) { return v & 4; }
uint32_t mixHash(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7feb352dU;
  x ^= x >> 15;
  x *= 0x846ca68bU;
  return x ^ (x >> 16);
}
bool blooms(int i) { return isOld(cells[i]) && mixHash(i * 4 + kindOf(cells[i])) % 3 == 0; }

void pack(uint8_t *out) {
  memset(out, 0, CELLS * 3 / 8);
  for (int i = 0; i < CELLS; i++) {
    int bit = i * 3;
    uint16_t v = (uint16_t)(cells[i] & 7) << (bit % 8);
    out[bit / 8] |= v & 0xFF;
    if (bit % 8 > 5) out[bit / 8 + 1] |= v >> 8;
  }
}
void unpack(const uint8_t *in) {
  for (int i = 0; i < CELLS; i++) {
    int bit = i * 3;
    uint16_t w = in[bit / 8] | (bit / 8 + 1 < CELLS * 3 / 8 ? in[bit / 8 + 1] << 8 : 0);
    uint8_t v = (w >> (bit % 8)) & 7;
    cells[i] = kindOf(v) ? v : 0;
  }
}

void seedStart() {  // a fresh path: a couple of spores of each moss
  memset(cells, 0, sizeof cells);
  for (int k = 1; k <= 3; k++)
    for (int n = 0; n < 2; n++) cells[random(CELLS)] = k;
}

void loadMoss() {
  if (loaded) return;
  loaded = true;
  uint8_t buf[CELLS * 3 / 8];
  Preferences p;
  p.begin("games", true);
  bool ok = p.getBytesLength("moss_grid") == sizeof buf && p.getBytes("moss_grid", buf, sizeof buf) == sizeof buf;
  grown = p.getUInt("moss_grown", 0);
  p.end();
  if (ok) unpack(buf);
  else seedStart();
  lastStepMs = millis();
}

void saveMoss(uint32_t now) {
  uint8_t buf[CELLS * 3 / 8];
  pack(buf);
  Preferences p;
  p.begin("games", false);
  p.putBytes("moss_grid", buf, sizeof buf);
  p.putUInt("moss_grown", grown);
  p.end();
  lastSaveMs = now;
  dirty = false;
}

int neighbour(int i, int dir) {
  int x = i % COLS, y = i / COLS;
  switch (dir) {
    case 0: x++; break;
    case 1: x--; break;
    case 2: y++; break;
    default: y--; break;
  }
  if (x < 0 || x >= COLS || y < 0 || y >= ROWS) return -1;
  return y * COLS + x;
}

void spreadTo(int n, int kind) {
  cells[n] = kind;
  lastCell = n;
  grown++;
  if (grown % 32 == 0) gardenAddSeeds(1);
}

// One growth step: a few tries at aging, spreading, and nudging at the borders.
void growStep() {
  for (int a = 0; a < 3; a++) {
    int i = random(CELLS);
    uint8_t v = cells[i];
    if (!v) continue;
    int k = kindOf(v);
    if (!isOld(v) && random(3) == 0) {  // thickens with age
      cells[i] = v | 4;
      continue;
    }
    int n = neighbour(i, random(4));
    if (n < 0) continue;
    if (!cells[n]) {
      if (random(isOld(v) ? 2 : 4) == 0) spreadTo(n, k);
    } else if (isOld(v) && isOld(cells[n]) && kindOf(cells[n]) != k && random(10) == 0) {
      spreadTo(n, k);  // old mosses nudge each other at the borders
    }
  }
  if (random(40) == 0) {  // a spore drifts in on the breeze
    int i = random(CELLS);
    if (!cells[i]) spreadTo(i, 1 + random(3));
  }
}

int grow(uint32_t now) {  // catch up on whole steps; returns stones grown over
  uint32_t before = grown, steps = (now - lastStepMs) / STEP_MS;
  if (!steps) return 0;
  lastStepMs += steps * STEP_MS;
  steps = min(steps, MAX_CATCHUP);
  while (steps--) growStep();
  if (grown != before) dirty = true, cellMs = now;
  return grown - before;
}

int covered() {
  int c = 0;
  for (uint8_t v : cells) c += v != 0;
  return c;
}

void say(const char *s, uint32_t now) {
  snprintf(msg, sizeof msg, "%s", s);
  msgMs = now;
}

void act(uint32_t now) {
  char s[40];
  if (cells[cursor]) {
    snprintf(s, sizeof s, "cleared the %s", MOSS[kindOf(cells[cursor])].name);
    cells[cursor] = 0;
  } else {
    cells[cursor] = spore;
    snprintf(s, sizeof s, "planted a %s spore", MOSS[spore].name);
  }
  say(s, now);
  lastCell = cursor, cellMs = now;
  dirty = true;
  Serial.printf("[screen] Moss tiles: %s on stone %d (%d covered)\n", s, cursor, covered());
}

// ---- drawing ----
void text(const char *t, int x, int y, int font, uint16_t c, uint8_t datum = TL_DATUM) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(datum);
  frame.drawString(t, x, y);
  frame.setTextDatum(TL_DATUM);
}

void drawFlower(int x, int y, uint16_t c) {
  frame.drawPixel(x - 1, y, c), frame.drawPixel(x + 1, y, c);
  frame.drawPixel(x, y - 1, c), frame.drawPixel(x, y + 1, c);
  frame.drawPixel(x, y, C_GOLD);
}

void drawCell(int i, uint32_t now) {
  int x = (i % COLS) * CELL_W, y = GRID_Y + (i / COLS) * CELL_H;
  uint32_t h = mixHash(i + 77);
  uint8_t g = 92 + h % 30;
  frame.fillRoundRect(x + 1, y + 1, CELL_W - 2, CELL_H - 2, 4, rgb(g, g - 4, g - 12));  // the stone
  frame.drawFastHLine(x + 4, y + 2, CELL_W - 8, rgb(g + 25, g + 21, g + 12));
  uint8_t v = cells[i];
  if (!v) return;
  const Moss &m = MOSS[kindOf(v)];
  if (!isOld(v)) {  // young: a few soft tufts
    for (int t = 0; t < 4; t++) {
      uint32_t r = mixHash(i * 13 + t);
      frame.fillCircle(x + 4 + r % 12, y + 4 + (r >> 8) % 8, 2 + (r >> 16) % 2, m.young);
    }
  } else {  // old: a thick cushion, dotted, maybe in bloom
    frame.fillRoundRect(x + 1, y + 1, CELL_W - 2, CELL_H - 2, 5, m.old);
    for (int t = 0; t < 6; t++) {
      uint32_t r = mixHash(i * 31 + t);
      frame.drawPixel(x + 3 + r % 14, y + 3 + (r >> 8) % 10, m.dot);
    }
    frame.drawFastHLine(x + 5, y + 2, CELL_W - 10, m.young);
    if (blooms(i)) {
      uint32_t r = mixHash(i * 7 + 3);
      drawFlower(x + 5 + r % 10, y + 5 + (r >> 8) % 6, m.flower);
      if (r & 0x10000) drawFlower(x + 4 + (r >> 4) % 12, y + 4 + (r >> 12) % 8, m.flower);
    }
  }
  if (i == lastCell && now - cellMs < 900) {  // a little sparkle where it just changed
    int t = (now - cellMs) / 150;
    frame.drawPixel(x + 3 + t * 2, y + 3, C_SPARK), frame.drawPixel(x + CELL_W - 4 - t, y + CELL_H - 4 - t, C_SPARK);
  }
}

void draw(uint32_t now) {
  frame.fillSprite(C_BG);
  frame.fillRect(0, GRID_Y, SCREEN_W, ROWS * CELL_H, C_GAP);
  for (int i = 0; i < CELLS; i++) drawCell(i, now);
  char s[48];
  frame.fillRect(0, 0, SCREEN_W, 18, C_BAR);
  text("Moss tiles", 4, 1, 2, MOSS[1].young);
  snprintf(s, sizeof s, "%d%% mossy", covered() * 100 / CELLS);
  text(s, SCREEN_W - 4, 1, 2, C_TEXT, TR_DATUM);
  if (state == ST_TITLE) {
    frame.fillRoundRect(26, 26, SCREEN_W - 52, 122, 8, C_PANEL);
    text("Moss tiles", SCREEN_W / 2, 30, 4, C_GOLD, TC_DATUM);
    text("moss spreads while the board is on", SCREEN_W / 2, 56, 2, C_DIM, TC_DATUM);
    text("bottom: move (hold: back)", SCREEN_W / 2, 74, 2, C_TEXT, TC_DATUM);
    text("top: plant a spore / clear a stone", SCREEN_W / 2, 90, 2, C_TEXT, TC_DATUM);
    text("hold top: pick the next moss", SCREEN_W / 2, 106, 2, C_TEXT, TC_DATUM);
    if (awayGrown) snprintf(s, sizeof s, "%d stones grew while you were away", awayGrown);
    if ((now / 500) % 2 || !awayGrown) text("press a button", SCREEN_W / 2, 126, 2, C_GOLD, TC_DATUM);
    else text(s, SCREEN_W / 2, 126, 2, C_TEXT, TC_DATUM);
    pushFrame();
    return;
  }
  // cursor
  int cx = (cursor % COLS) * CELL_W, cy = GRID_Y + (cursor / COLS) * CELL_H;
  uint16_t cc = (now / 400) % 2 ? C_CURSOR : C_GOLD;
  frame.drawRoundRect(cx, cy, CELL_W, CELL_H, 4, cc);
  frame.drawRoundRect(cx + 1, cy + 1, CELL_W - 2, CELL_H - 2, 4, cc);
  // bottom line: the spore in hand, or news
  int by = GRID_Y + ROWS * CELL_H + 2;
  if (now - msgMs < 2500 && msg[0]) {
    text(msg, 4, by + 2, 2, C_GOLD);
  } else {
    frame.fillRoundRect(4, by + 4, 12, 10, 3, MOSS[spore].old);
    frame.fillCircle(10, by + 9, 2, MOSS[spore].young);
    text(MOSS[spore].name, 20, by + 2, 2, C_TEXT);
  }
  drawHints(cells[cursor] ? "clear" : "plant", "move");
  pushFrame();
}

void enter() {
  loadMoss();
  awayGrown = grow(millis());
  state = ST_TITLE;
  lastDrawMs = 0;
  msg[0] = 0;
  Serial.printf("[screen] Moss tiles: %d of %d stones mossy, %d grew while away, %lu grown in all\n", covered(), CELLS,
                awayGrown, (unsigned long)grown);
}

void leave() {
  grow(millis());
  saveMoss(millis());
}

void tick(uint32_t now, const Input &in) {
  grow(now);
  if (state == ST_TITLE) {
    if (in.upperShort || in.lowerShort) {
      state = ST_RUN;
      Serial.println("[screen] Moss tiles: tending");
    }
  } else {
    if (in.lowerShort) cursor = (cursor + 1) % CELLS, msg[0] = 0;
    if (in.lowerLong || in.lowerRepeat) cursor = (cursor + CELLS - 1) % CELLS, msg[0] = 0;
    if (in.upperShort) act(now);
    if (in.upperLong) {
      spore = spore % 3 + 1;
      msg[0] = 0;
      Serial.printf("[screen] Moss tiles: spores of %s\n", MOSS[spore].name);
    }
  }
  if (in.any() || in.lowerRepeat) animUntil = now + 600;
  if (dirty && now - lastSaveMs >= SAVE_GAP_MS) saveMoss(now);
  bool anim = (int32_t)(animUntil - now) > 0 || now - cellMs < 900;
  if (now - lastDrawMs < (anim ? 33u : 125u)) return;
  lastDrawMs = now;
  draw(now);
}

}  // namespace

const Page mossPage = {"Moss tiles", enter, leave, tick, PAGE_GAME};
