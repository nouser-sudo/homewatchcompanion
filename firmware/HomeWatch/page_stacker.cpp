// Stacker: a block slides back and forth above your tower; press to drop it.
// Whatever hangs over the edge of the layer below breaks off, so the tower
// gets thinner; miss completely and it's over. A drop within 2 pixels of
// perfect grows the block back a little. It speeds up as the tower grows.
//   press either button: drop
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// Best height in flash (Preferences "games", key "stack_best").

#include <Preferences.h>
#include "games.h"
#include "display.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_BG = rgb(12, 14, 30), C_TEXT = rgb(220, 220, 235), C_DIM = rgb(115, 115, 140), C_GOLD = rgb(255, 210, 60);

constexpr int TOP = 20, LAYER_H = 8, MAX_LAYERS = 200, SHOWN = 15;  // layers on screen before it scrolls
constexpr int BASE_W = 120;

enum State : uint8_t { TITLE, PLAYING, GAME_OVER, PAUSED };
State state = TITLE;
uint32_t stateMs = 0, lastMs = 0, lastDrawMs = 0, perfectUntil = 0;
int16_t layerX[MAX_LAYERS], layerW[MAX_LAYERS];
int layers = 0, best = 0;
float bx = 0, bdir = 1, bspeed = 90;  // the sliding block
int bw = BASE_W;
// The piece that broke off, falling.
float fallX = 0, fallY = 0, fallVy = 0;
int fallW = 0;
uint16_t fallC = 0;
bool upWas = true, lowWas = true;

void loadBest() {
  Preferences p;
  p.begin("games", true);
  best = p.getUInt("stack_best", 0);
  p.end();
}
void saveBest() {
  Preferences p;
  p.begin("games", false);
  p.putUInt("stack_best", best);
  p.end();
}

uint16_t colourFor(int i) {  // a slow walk around the colour wheel
  float h = fmodf(i * 0.045f, 1.0f) * 6;
  int k = (int)h;
  float f = h - k;
  uint8_t a = 230, b = (uint8_t)(230 * (1 - f)), c = (uint8_t)(230 * f), lo = 60;
  switch (k) {
    case 0: return rgb(a, c, lo);
    case 1: return rgb(b, a, lo);
    case 2: return rgb(lo, a, c);
    case 3: return rgb(lo, b, a);
    case 4: return rgb(c, lo, a);
    default: return rgb(a, lo, b);
  }
}

int height() { return layers - 1; }  // the base doesn't count

void startGame(uint32_t now) {
  layers = 1;
  layerW[0] = BASE_W;
  layerX[0] = (SCREEN_W - BASE_W) / 2;
  bw = BASE_W;
  bx = 0;
  bdir = 1;
  bspeed = 90;
  fallW = 0;
  state = PLAYING;
  stateMs = now;
  Serial.println("[screen] Stacker: new game");
}

void gameOver(uint32_t now) {
  state = GAME_OVER;
  stateMs = now;
  bool record = height() > best;
  if (record) best = height(), saveBest();
  Serial.printf("[screen] Stacker: game over at %d layers%s\n", height(), record ? " (new best!)" : "");
}

// Screen y of layer i's top, scrolled so the newest layers stay in view.
int layerY(int i) {
  int scroll = max(0, layers - SHOWN);
  return SCREEN_H - (i - scroll + 1) * LAYER_H;
}

void dropBlock(uint32_t now) {
  int below = layers - 1;
  int x0 = (int)bx, x1 = x0 + bw;
  int lx0 = layerX[below], lx1 = lx0 + layerW[below];
  int ox0 = max(x0, lx0), ox1 = min(x1, lx1);
  if (ox1 <= ox0) {  // missed the tower
    fallX = x0, fallW = bw, fallY = layerY(layers), fallVy = 0, fallC = colourFor(layers);
    gameOver(now);
    return;
  }
  // The overhang breaks off and falls.
  if (x0 < ox0) fallX = x0, fallW = ox0 - x0;
  else if (x1 > ox1) fallX = ox1, fallW = x1 - ox1;
  else fallW = 0;
  fallY = layerY(layers);
  fallVy = 0;
  fallC = colourFor(layers);
  int w = ox1 - ox0, x = ox0;
  if (abs(x0 - lx0) <= 2) {  // (almost) perfect: snap, and grow back a little
    x = lx0;
    w = min(BASE_W, layerW[below] + 4);
    fallW = 0;
    perfectUntil = now + 600;
  }
  if (layers < MAX_LAYERS) {
    layerX[layers] = x;
    layerW[layers] = w;
    layers++;
  }
  bw = w;
  bx = bdir > 0 ? 0 : SCREEN_W - bw;  // the next block comes from a side
  bspeed = min(320.0f, bspeed * 1.045f);
}

void text(const char *t, int y, int font, uint16_t c) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(TC_DATUM);
  frame.drawString(t, SCREEN_W / 2, y);
  frame.setTextDatum(TL_DATUM);
}

void draw(uint32_t now) {
  frame.fillSprite(C_BG);
  for (int i = max(0, layers - SHOWN - 1); i < layers; i++) {
    int y = layerY(i);
    if (y > SCREEN_H || y < TOP - LAYER_H) continue;
    frame.fillRect(layerX[i], y, layerW[i], LAYER_H - 1, i == 0 ? rgb(90, 90, 110) : colourFor(i));
  }
  if (state == PLAYING) frame.fillRect((int)bx, layerY(layers), bw, LAYER_H - 1, colourFor(layers));
  if (fallW > 0 && fallY < SCREEN_H) frame.fillRect((int)fallX, (int)fallY, fallW, LAYER_H - 1, fallC);
  frame.fillRect(0, 0, SCREEN_W, TOP, rgb(24, 26, 50));
  char s[40];
  frame.setTextFont(2);
  frame.setTextColor(C_TEXT);
  snprintf(s, sizeof s, "Stacker   %d", max(0, height()));
  frame.drawString(s, 4, 2);
  frame.setTextDatum(TR_DATUM);
  snprintf(s, sizeof s, "best %d", best);
  frame.drawString(s, SCREEN_W - 4, 2);
  frame.setTextDatum(TL_DATUM);
  if ((int32_t)(perfectUntil - now) > 0) text("Perfect!", 30, 4, C_GOLD);
  if (state != PLAYING) {
    frame.fillRoundRect(60, 40, SCREEN_W - 120, 86, 8, rgb(24, 26, 50));
    bool blink = (now / 500) % 2;
    if (state == TITLE) {
      text("Stacker", 48, 4, C_GOLD);
      text("press a button to drop the block", 80, 2, C_TEXT);
      if (blink) text("press a button to start", 102, 2, C_GOLD);
    } else if (state == GAME_OVER) {
      text(height() >= best && height() ? "New best!" : "Toppled!", 48, 4, C_GOLD);
      snprintf(s, sizeof s, "%d layers, best %d", height(), best);
      text(s, 80, 2, C_TEXT);
      if (blink && now - stateMs > 1000) text("press a button", 102, 2, C_GOLD);
    } else {
      text("Paused", 48, 4, C_TEXT);
      text("bottom button: new game", 78, 2, C_DIM);
      if (blink) text("top button: carry on", 100, 2, C_GOLD);
    }
  }
  pushFrame();
}

void enter() {
  loadBest();
  upWas = lowWas = true;
  if (state == PLAYING) state = PAUSED;
  lastMs = millis();
  lastDrawMs = 0;
  Serial.printf("[screen] Stacker (best %d)\n", best);
}

void leave() {
  if (state == PLAYING) state = PAUSED;
}

void tick(uint32_t now, const Input &in) {
  float dt = min<uint32_t>(now - lastMs, 50) / 1000.0f;
  lastMs = now;
  bool down = (in.upperHeld && !upWas) || (in.lowerHeld && !lowWas);  // drop the moment a button goes down
  upWas = in.upperHeld;
  lowWas = in.lowerHeld;
  bool pressed = in.upperShort || in.lowerShort;
  if (fallW > 0) fallVy += 400 * dt, fallY += fallVy * dt;
  switch (state) {
    case TITLE:
      if (pressed) startGame(now);
      break;
    case PLAYING:
      bx += bdir * bspeed * dt;
      if (bx <= 0) bx = 0, bdir = 1;
      if (bx >= SCREEN_W - bw) bx = SCREEN_W - bw, bdir = -1;
      if (down && now - stateMs > 300) dropBlock(now);
      break;
    case GAME_OVER:
      if (pressed && now - stateMs >= 1000) startGame(now);
      break;
    case PAUSED:
      if (in.upperShort) state = PLAYING, stateMs = now;
      else if (in.lowerShort) startGame(now);
      break;
  }
  if (now - lastDrawMs < (state == PLAYING || fallW ? 30u : 100u)) return;
  lastDrawMs = now;
  draw(now);
}

}  // namespace

const Page stackerPage = {"Stacker", enter, leave, tick, PAGE_GAME};
