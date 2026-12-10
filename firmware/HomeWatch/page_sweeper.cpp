// Field sweeper: a 10 x 5 garden plot hides 8 old roots. Dig up every patch of
// soil without striking a root. A dug patch shows how many roots touch it
// (sideways or corners); a patch with none opens up its neighbours too. The
// first dig is never a root. Mark a patch you think hides one with a stake.
// The clock starts at the first dig.
//   lower button: next patch (skips dug ones)   hold lower: step back (repeats)
//   upper button: dig        hold upper: put in / pull out a stake
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// Fastest clear in flash (Preferences "games", key "sweep_best", tenths of a second).

#include <Preferences.h>
#include "games.h"
#include "display.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_BG = rgb(30, 44, 26), C_TEXT = rgb(225, 225, 210), C_DIM = rgb(130, 140, 115), C_GOLD = rgb(255, 210, 60);
constexpr uint16_t C_SOIL = rgb(110, 78, 50), C_SOIL_HI = rgb(130, 95, 62), C_GRASS = rgb(90, 160, 70), C_DUG = rgb(176, 140, 100);
constexpr uint16_t C_STONE = rgb(150, 150, 140), C_ROOT = rgb(200, 120, 60), C_STAKE = rgb(170, 120, 70), C_RIBBON = rgb(230, 60, 60);
constexpr uint16_t C_BAR = rgb(20, 30, 18);

constexpr int COLS = 10, ROWS = 5, CELLS = COLS * ROWS, ROOTS = 8;
constexpr int CELL = 28, GX = (SCREEN_W - COLS * CELL) / 2, GY = 24, BAR_H = 20;

enum State : uint8_t { TITLE, PLAYING, GAME_OVER, PAUSED };
enum : uint8_t { F_ROOT = 1, F_DUG = 2, F_STAKE = 4 };
State state = TITLE;
uint32_t stateMs = 0, lastMs = 0, lastDrawMs = 0;
uint8_t cell[CELLS];   // F_ flags
uint8_t near_[CELLS];  // roots touching each patch
uint8_t look[CELLS];   // a random number per patch for its stones and grass
int cursor = 0, dugCount = 0, stakes = 0, struck = -1;
bool planted = false, won = false;  // roots placed yet (after the first dig)
uint32_t playMs = 0;                // time on the clock
uint32_t best = 0;                  // tenths of a second, 0 = none yet

void loadBest() {
  Preferences p;
  p.begin("games", true);
  best = p.getUInt("sweep_best", 0);
  p.end();
}
void saveBest() {
  Preferences p;
  p.begin("games", false);
  p.putUInt("sweep_best", best);
  p.end();
}

bool neighbour(int i, int dc, int dr, int &j) {
  int c = i % COLS + dc, r = i / COLS + dr;
  if (c < 0 || c >= COLS || r < 0 || r >= ROWS) return false;
  j = r * COLS + c;
  return true;
}

// Roots go anywhere except the first patch dug and the ones around it.
void plantRoots(int safe) {
  int placed = 0;
  while (placed < ROOTS) {
    int i = random(CELLS);
    int dc = abs(i % COLS - safe % COLS), dr = abs(i / COLS - safe / COLS);
    if ((cell[i] & F_ROOT) || (dc <= 1 && dr <= 1)) continue;
    cell[i] |= F_ROOT;
    placed++;
  }
  for (int i = 0; i < CELLS; i++) {
    int n = 0, j;
    for (int dr = -1; dr <= 1; dr++)
      for (int dc = -1; dc <= 1; dc++)
        if ((dc || dr) && neighbour(i, dc, dr, j) && (cell[j] & F_ROOT)) n++;
    near_[i] = (uint8_t)n;
  }
  planted = true;
}

void startGame(uint32_t now) {
  for (int i = 0; i < CELLS; i++) cell[i] = 0, near_[i] = 0, look[i] = (uint8_t)random(256);
  cursor = 0;
  dugCount = stakes = 0;
  struck = -1;
  planted = won = false;
  playMs = 0;
  state = PLAYING;
  stateMs = now;
  Serial.println("[screen] Field sweeper: new plot");
}

void finish(uint32_t now, bool win) {
  state = GAME_OVER;
  stateMs = now;
  won = win;
  uint32_t tenths = playMs / 100;
  bool record = false;
  if (win) {
    record = best == 0 || tenths < best;
    if (record) best = tenths, saveBest();
    uint32_t sec = tenths / 10;
    gardenAddSeeds(sec < 60 ? 5 : sec < 90 ? 4 : sec < 150 ? 3 : sec < 240 ? 2 : 1);
  } else if (dugCount >= 15) {
    gardenAddSeeds(1);
  }
  Serial.printf("[screen] Field sweeper: %s after %lu.%lu s, %d patches dug%s\n", win ? "cleared" : "struck a root",
                (unsigned long)(tenths / 10), (unsigned long)(tenths % 10), dugCount, record ? " (new best!)" : "");
}

void dig(uint32_t now, int start) {
  if (cell[start] & (F_DUG | F_STAKE)) return;
  if (!planted) plantRoots(start);
  if (cell[start] & F_ROOT) {
    struck = start;
    finish(now, false);
    return;
  }
  // Open it, and spread through patches with no roots around.
  uint8_t stack[CELLS];
  int top = 0;
  stack[top++] = (uint8_t)start;
  cell[start] |= F_DUG;
  dugCount++;
  while (top) {
    int i = stack[--top];
    if (near_[i]) continue;
    for (int dr = -1; dr <= 1; dr++)
      for (int dc = -1; dc <= 1; dc++) {
        int j;
        if ((!dc && !dr) || !neighbour(i, dc, dr, j)) continue;
        if (cell[j] & (F_DUG | F_ROOT)) continue;
        if (cell[j] & F_STAKE) cell[j] &= ~F_STAKE, stakes--;  // a wrong stake gets pulled
        cell[j] |= F_DUG;
        dugCount++;
        stack[top++] = (uint8_t)j;
      }
  }
  if (dugCount == CELLS - ROOTS) finish(now, true);
}

// Move the cursor by one patch (dir +1 / -1), skipping dug patches if any are left.
void step(int dir) {
  for (int k = 0; k < CELLS; k++) {
    cursor = (cursor + dir + CELLS) % CELLS;
    if (!(cell[cursor] & F_DUG)) return;
  }
}

void text(const char *t, int y, int font, uint16_t c) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(TC_DATUM);
  frame.drawString(t, SCREEN_W / 2, y);
  frame.setTextDatum(TL_DATUM);
}

void drawRoot(int x, int y) {
  // A gnarled root: a thick curve with a few side shoots.
  frame.drawLine(x + 4, y + 6, x + 12, y + 12, C_ROOT);
  frame.drawLine(x + 5, y + 6, x + 13, y + 12, C_ROOT);
  frame.drawLine(x + 12, y + 12, x + 18, y + 20, C_ROOT);
  frame.drawLine(x + 13, y + 12, x + 19, y + 20, C_ROOT);
  frame.drawLine(x + 18, y + 20, x + 23, y + 22, C_ROOT);
  frame.drawLine(x + 12, y + 12, x + 20, y + 8, C_ROOT);
  frame.drawLine(x + 16, y + 17, x + 10, y + 22, C_ROOT);
  frame.fillCircle(x + 5, y + 5, 2, C_ROOT);
}

void drawStake(int x, int y) {
  frame.fillRect(x + 12, y + 7, 3, 16, C_STAKE);
  frame.fillTriangle(x + 12, y + 23, x + 14, y + 23, x + 13, y + 26, C_STAKE);
  frame.fillTriangle(x + 15, y + 7, x + 23, y + 10, x + 15, y + 13, C_RIBBON);
}

void drawCell(int i, bool reveal) {
  int x = GX + (i % COLS) * CELL, y = GY + (i / COLS) * CELL;
  uint8_t f = cell[i], l = look[i];
  if (f & F_DUG) {
    frame.fillRect(x, y, CELL - 1, CELL - 1, C_DUG);
    if (near_[i]) {
      static const uint16_t ink[] = {0, rgb(40, 70, 170), rgb(30, 110, 40), rgb(170, 40, 40), rgb(90, 30, 130),
                                     rgb(120, 50, 20), rgb(20, 110, 110), rgb(30, 30, 30), rgb(90, 90, 90)};
      char s[2] = {(char)('0' + near_[i]), 0};
      frame.setTextFont(4);
      frame.setTextColor(ink[near_[i]]);
      frame.setTextDatum(MC_DATUM);
      frame.drawString(s, x + CELL / 2, y + CELL / 2 + 1);
      frame.setTextDatum(TL_DATUM);
    }
    return;
  }
  // Untouched soil: furrows, a tuft of grass and maybe a stone.
  frame.fillRect(x, y, CELL - 1, CELL - 1, C_SOIL);
  frame.drawFastHLine(x + 2, y + 9, CELL - 5, C_SOIL_HI);
  frame.drawFastHLine(x + 2, y + 18, CELL - 5, C_SOIL_HI);
  int gx = x + 3 + (l % 18);
  frame.drawLine(gx, y + 25, gx - 2, y + 20, C_GRASS);
  frame.drawLine(gx + 1, y + 25, gx + 1, y + 19, C_GRASS);
  frame.drawLine(gx + 2, y + 25, gx + 4, y + 21, C_GRASS);
  if (l & 0x40) frame.fillEllipse(x + 6 + ((l >> 2) % 14), y + 5 + ((l >> 3) % 6), 3, 2, C_STONE);
  if (reveal && (f & F_ROOT)) {
    if (i == struck) frame.fillRect(x, y, CELL - 1, CELL - 1, rgb(120, 30, 30));
    drawRoot(x, y);
  }
  if (f & F_STAKE) {
    drawStake(x, y);
    if (reveal && !(f & F_ROOT)) frame.drawLine(x + 4, y + 4, x + CELL - 6, y + CELL - 6, C_RIBBON);  // a wrong stake
  }
}

void draw(uint32_t now) {
  frame.fillSprite(C_BG);
  bool reveal = state == GAME_OVER;
  for (int i = 0; i < CELLS; i++) drawCell(i, reveal);
  if (state == PLAYING && (now / 300) % 3) {
    int x = GX + (cursor % COLS) * CELL, y = GY + (cursor / COLS) * CELL;
    frame.drawRect(x - 1, y - 1, CELL + 1, CELL + 1, C_GOLD);
    frame.drawRect(x, y, CELL - 1, CELL - 1, C_GOLD);
  }
  frame.fillRect(0, 0, SCREEN_W, BAR_H, C_BAR);
  char s[40];
  frame.setTextFont(2);
  frame.setTextColor(C_TEXT);
  uint32_t t = playMs / 100;
  snprintf(s, sizeof s, "Field sweeper  %lu.%lus", (unsigned long)(t / 10), (unsigned long)(t % 10));
  frame.drawString(s, 4, 2);
  snprintf(s, sizeof s, "roots %d", ROOTS - stakes);
  frame.drawString(s, 168, 2);
  frame.setTextDatum(TR_DATUM);
  if (best) snprintf(s, sizeof s, "best %lu.%lus", (unsigned long)(best / 10), (unsigned long)(best % 10));
  else snprintf(s, sizeof s, "best -");
  frame.drawString(s, SCREEN_W - 4, 2);
  frame.setTextDatum(TL_DATUM);
  bool blink = (now / 500) % 2;
  if (state == TITLE) {
    frame.fillRoundRect(24, 28, SCREEN_W - 48, 134, 8, C_BAR);
    text("Field sweeper", 32, 4, C_GOLD);
    text("dig every patch, but not the 8 roots", 58, 2, C_TEXT);
    text("bottom: next patch   hold bottom: back", 78, 2, C_TEXT);
    text("top: dig   hold top: stake / unstake", 94, 2, C_TEXT);
    text("numbers = roots touching that patch", 112, 2, C_DIM);
    if (blink) text("press a button to start", 136, 2, C_GOLD);
  } else if (state == GAME_OVER && now - stateMs > 1200) {
    frame.fillRoundRect(60, 50, SCREEN_W - 120, 76, 8, C_BAR);
    t = playMs / 100;
    bool record = won && best == t;
    text(won ? (record ? "New best!" : "Plot cleared!") : "Struck a root!", 56, 4, C_GOLD);
    if (won) snprintf(s, sizeof s, "%lu.%lu seconds", (unsigned long)(t / 10), (unsigned long)(t % 10));
    else snprintf(s, sizeof s, "%d of %d patches dug", dugCount, CELLS - ROOTS);
    text(s, 84, 2, C_TEXT);
    if (blink) text("press a button", 104, 2, C_GOLD);
  } else if (state == PAUSED) {
    frame.fillRoundRect(60, 50, SCREEN_W - 120, 76, 8, C_BAR);
    text("Paused", 56, 4, C_TEXT);
    text("bottom button: new plot", 84, 2, C_DIM);
    if (blink) text("top button: carry on", 104, 2, C_GOLD);
  }
  pushFrame();
}

void enter() {
  loadBest();
  if (state == PLAYING) state = PAUSED;
  lastMs = millis();
  lastDrawMs = 0;
  Serial.printf("[screen] Field sweeper (best %lu.%lu s)\n", (unsigned long)(best / 10), (unsigned long)(best % 10));
}

void leave() {
  if (state == PLAYING) state = PAUSED;
}

void tick(uint32_t now, const Input &in) {
  uint32_t dt = now - lastMs;
  lastMs = now;
  bool pressed = in.upperShort || in.lowerShort;
  bool changed = false;
  switch (state) {
    case TITLE:
      if (pressed) startGame(now), changed = true;
      break;
    case PLAYING:
      if (planted) playMs = min<uint32_t>(playMs + min<uint32_t>(dt, 200), 5999000);
      if (in.lowerShort) step(1), changed = true;
      if (in.lowerLong || in.lowerRepeat) step(-1), changed = true;
      if (in.upperShort) dig(now, cursor), changed = true;
      if (in.upperLong && !(cell[cursor] & F_DUG)) {
        cell[cursor] ^= F_STAKE;
        stakes += (cell[cursor] & F_STAKE) ? 1 : -1;
        changed = true;
      }
      break;
    case GAME_OVER:
      if (pressed && now - stateMs >= 1200) startGame(now), changed = true;
      break;
    case PAUSED:
      if (in.upperShort) state = PLAYING, changed = true, Serial.println("[screen] Field sweeper: carry on");
      else if (in.lowerShort) startGame(now), changed = true;
      break;
  }
  // Nothing moves fast here: ~10 fps for the clock and the blinking cursor, at once after a press.
  if (!changed && now - lastDrawMs < 100u) return;
  lastDrawMs = now;
  draw(now);
}

}  // namespace

const Page sweeperPage = {"Field sweeper", enter, leave, tick, PAGE_GAME};
