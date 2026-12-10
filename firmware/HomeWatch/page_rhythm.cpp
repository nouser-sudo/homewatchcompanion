// Rhythm tap: notes glide from right to left in two lanes towards the hit
// line on the left; press the lane's button just as a note crosses it.
// Within 45 ms is Perfect, within 110 ms Good, later (or not at all) a Miss.
// Hits build a combo that multiplies the score. Misses drain the energy bar
// (hits refill it a little, a press with no note near costs a sliver); empty
// bar, game over. The patterns are made up as you play: each 4-bar phrase
// repeats its first bar in its third, and they get busier as you go.
// The tempo follows the PC's CPU load when the companion is connected (80 BPM
// idle up to 160 BPM flat out, eased a little at every bar), otherwise 100 BPM.
// No sound on the board, so hits flash and throw sparks instead.
//   upper button: hit a note in the top lane
//   lower button: hit a note in the bottom lane
//   hold both buttons for 1 s: quit (the main loop does this for PAGE_GAME pages)
// Best score in flash (Preferences "games", key "rhy_best").

#include <Preferences.h>
#include "games.h"
#include "display.h"
#include "hostlink.h"

namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_BG = rgb(10, 8, 22), C_BAR = rgb(26, 20, 48), C_TEXT = rgb(225, 220, 240), C_DIM = rgb(110, 100, 140);
constexpr uint16_t C_GOLD = rgb(255, 215, 80), C_UP = rgb(255, 110, 170), C_LO = rgb(90, 200, 255), C_MISS = rgb(200, 60, 60);
constexpr uint16_t C_LANE = rgb(22, 18, 40), C_GRID = rgb(40, 34, 66), C_GOOD = rgb(140, 230, 140);

constexpr int TOP = 20, HIT_X = 46, PX_PER_BEAT = 70;
constexpr int LANE_Y[2] = {66, 124};  // lane centres
constexpr int NOTE_R = 10;
constexpr float PERFECT_MS = 45, GOOD_MS = 110;
constexpr int MAX_NOTES = 48, MAX_SPARKS = 28;

enum State : uint8_t { TITLE, PLAYING, GAME_OVER, PAUSED };
enum Judge : uint8_t { J_NONE, J_PERFECT, J_GOOD, J_MISS };

struct Note {
  float beat;
  uint8_t lane, done;  // done: 0 waiting, else the Judge it got
};
struct Spark {
  float x, y, vx, vy;
  uint16_t c;
  uint8_t life;  // frames left
};

State state = TITLE;
uint32_t stateMs = 0, lastMs = 0, lastDrawMs = 0;
Note notes[MAX_NOTES];
int noteCount = 0;  // kept in beat order; old ones are dropped from the front
Spark sparks[MAX_SPARKS];
float beatPos = 0, bpm = 100, targetBpm = 100;
int nextBar = 0;           // the next bar to generate
int lastBarSeen = -1;      // tempo eases at each bar line
uint8_t phraseBar[8];      // the phrase's first bar, repeated in its third (eighth-note slots)
uint32_t rng = 1;
int score = 0, best = 0, combo = 0, maxCombo = 0, perfects = 0, goods = 0, misses = 0;
float energy = 100;
Judge lastJudge = J_NONE;
uint32_t judgeMs = 0, laneFlashMs[2] = {0, 0};
bool upWas = true, lowWas = true;

uint32_t rnd() {  // xorshift: the patterns are our own, not Arduino's random()
  rng ^= rng << 13;
  rng ^= rng >> 17;
  rng ^= rng << 5;
  return rng;
}
int rndN(int n) { return rnd() % n; }

void loadBest() {
  Preferences p;
  p.begin("games", true);
  best = p.getUInt("rhy_best", 0);
  p.end();
}
void saveBest() {
  Preferences p;
  p.begin("games", false);
  p.putUInt("rhy_best", best);
  p.end();
}

float wantedBpm(uint32_t now) {
  const HostStats &h = hostStats();
  if (!hostLinkAlive(now) || !h.valid || isnan(h.cpu)) return 100;
  return 80 + constrain(h.cpu, 0.0f, 100.0f) * 0.8f;
}
bool pcTempo(uint32_t now) { return hostLinkAlive(now) && hostStats().valid && !isnan(hostStats().cpu); }

// One bar as 8 eighth-note slots: bit 0 top lane, bit 1 bottom lane.
void makeBar(uint8_t *slot, int bar) {
  int level = min(bar / 4, 6);  // a little busier every phrase
  int lane = rndN(2);
  for (int i = 0; i < 8; i++) {
    slot[i] = 0;
    bool onBeat = i % 2 == 0;
    int chance = onBeat ? 55 + level * 5 : 8 + level * 7;  // off-beats come in slowly
    if (i == 0) chance = 90;                               // bars start with a note
    if (rndN(100) >= chance) continue;
    if (rndN(100) < (onBeat ? 30 : 55)) lane ^= 1;          // switching lanes on off-beats feels like a roll
    slot[i] = 1 << lane;
    if (onBeat && level >= 3 && rndN(100) < 6 + level * 2) slot[i] = 3;  // both at once
  }
  // No three eighths in a row in the same lane before level 4: too much for one thumb.
  for (int i = 2; i < 8 && level < 4; i++)
    if (slot[i] && slot[i] == slot[i - 1] && slot[i] == slot[i - 2]) slot[i] = 0;
}

void addNote(float beat, uint8_t lane) {
  if (noteCount >= MAX_NOTES) return;
  notes[noteCount++] = {beat, lane, 0};
}

// Keep about two bars of notes ahead of the hit line.
void generate() {
  while (nextBar * 4 < beatPos + 9 && noteCount <= MAX_NOTES - 8) {
    uint8_t slot[8];
    int inPhrase = nextBar % 4;
    if (inPhrase == 2) memcpy(slot, phraseBar, 8);
    else {
      makeBar(slot, nextBar);
      if (inPhrase == 0) memcpy(phraseBar, slot, 8);
      if (inPhrase == 3) slot[7] = 0;  // a breath at the end of the phrase
    }
    for (int i = 0; i < 8; i++)
      for (int l = 0; l < 2; l++)
        if (slot[i] & (1 << l)) addNote(nextBar * 4 + i * 0.5f, l);
    nextBar++;
  }
}

void dropOld() {
  int k = 0;
  while (k < noteCount && notes[k].done && notes[k].beat < beatPos - 2) k++;
  if (!k) return;
  memmove(notes, notes + k, (noteCount - k) * sizeof(Note));
  noteCount -= k;
}

float msPerBeat() { return 60000.0f / bpm; }
int noteX(float beat) { return HIT_X + (int)((beat - beatPos) * PX_PER_BEAT); }

void burst(int x, int y, uint16_t c, int n) {
  for (int i = 0, s = 0; i < MAX_SPARKS && s < n; i++) {
    if (sparks[i].life) continue;
    float a = random(628) / 100.0f, v = 40 + random(120);
    sparks[i] = {(float)x, (float)y, cosf(a) * v, sinf(a) * v, c, (uint8_t)(10 + random(10))};
    s++;
  }
}

void judge(Judge j, int lane, uint32_t now) {
  lastJudge = j;
  judgeMs = now;
  if (j == J_MISS) {
    misses++;
    combo = 0;
    energy -= 12;
    return;
  }
  combo++;
  maxCombo = max(maxCombo, combo);
  int mult = 1 + min(combo / 10, 4);
  score += (j == J_PERFECT ? 300 : 100) * mult;
  if (j == J_PERFECT) perfects++, energy += 3;
  else goods++, energy += 1;
  energy = min(energy, 100.0f);
  laneFlashMs[lane] = now;
  burst(HIT_X, LANE_Y[lane], j == J_PERFECT ? C_GOLD : (lane ? C_LO : C_UP), j == J_PERFECT ? 12 : 6);
}

void press(int lane, uint32_t now) {
  int bestI = -1;
  float bestMs = GOOD_MS + 1;
  for (int i = 0; i < noteCount; i++) {
    if (notes[i].done || notes[i].lane != lane) continue;
    float d = fabsf(notes[i].beat - beatPos) * msPerBeat();
    if (d < bestMs) bestMs = d, bestI = i;
  }
  if (bestI < 0) {
    energy -= 2;  // a press with nothing to hit
    laneFlashMs[lane] = now;
    return;
  }
  Judge j = bestMs <= PERFECT_MS ? J_PERFECT : J_GOOD;
  notes[bestI].done = j;
  judge(j, lane, now);
}

void startGame(uint32_t now) {
  rng = (micros() ^ (now << 7)) | 1;
  noteCount = 0;
  memset(sparks, 0, sizeof sparks);
  bpm = targetBpm = wantedBpm(now);
  beatPos = -4;  // a bar to get ready
  nextBar = 0;
  lastBarSeen = -1;
  score = combo = maxCombo = perfects = goods = misses = 0;
  energy = 100;
  lastJudge = J_NONE;
  state = PLAYING;
  stateMs = now;
  Serial.printf("[screen] Rhythm tap: new game at %d BPM%s\n", (int)bpm, pcTempo(now) ? " (from the PC's load)" : "");
}

void gameOver(uint32_t now) {
  state = GAME_OVER;
  stateMs = now;
  bool record = score > best;
  if (record) best = score, saveBest();
  int seeds = 1 + (score >= 5000) + (score >= 15000) + (score >= 30000) + (score >= 60000);
  gardenAddSeeds(seeds);
  Serial.printf("[screen] Rhythm tap: game over, score %d, best combo %d, %d perfect %d good %d missed%s\n", score,
                maxCombo, perfects, goods, misses, record ? " (new best!)" : "");
}

void update(uint32_t now, float dt) {
  beatPos += dt * bpm / 60.0f;
  int bar = (int)floorf(beatPos / 4);
  if (bar != lastBarSeen) {  // a bar line: ease the tempo towards the PC's load
    lastBarSeen = bar;
    targetBpm = wantedBpm(now);
    bpm += constrain(targetBpm - bpm, -6.0f, 6.0f);
  }
  generate();
  float late = GOOD_MS / msPerBeat();
  for (int i = 0; i < noteCount; i++)
    if (!notes[i].done && notes[i].beat < beatPos - late) {
      notes[i].done = J_MISS;
      judge(J_MISS, notes[i].lane, now);
    }
  dropOld();
  if (energy <= 0) energy = 0, gameOver(now);
}

void updateSparks(float dt) {
  for (auto &s : sparks) {
    if (!s.life) continue;
    s.x += s.vx * dt, s.y += s.vy * dt;
    s.vy += 200 * dt;
    s.life--;
  }
}

void text(const char *t, int x, int y, int font, uint16_t c, uint8_t datum = TC_DATUM) {
  frame.setTextFont(font);
  frame.setTextColor(c);
  frame.setTextDatum(datum);
  frame.drawString(t, x, y);
  frame.setTextDatum(TL_DATUM);
}

void drawNote(int x, int y, uint16_t c, bool both) {
  // A little gem: a diamond with a bright core.
  frame.fillTriangle(x - NOTE_R, y, x, y - NOTE_R, x + NOTE_R, y, c);
  frame.fillTriangle(x - NOTE_R, y, x, y + NOTE_R, x + NOTE_R, y, c);
  frame.fillCircle(x, y, 3, both ? C_GOLD : C_TEXT);
}

void draw(uint32_t now) {
  frame.fillSprite(C_BG);
  bool playing = state == PLAYING || state == PAUSED || state == GAME_OVER;
  // Lanes, beat lines and the hit line.
  for (int l = 0; l < 2; l++) {
    bool lit = playing && now - laneFlashMs[l] < 120;
    frame.fillRect(0, LANE_Y[l] - 20, SCREEN_W, 40, lit ? (l ? rgb(20, 40, 60) : rgb(56, 22, 44)) : C_LANE);
  }
  if (playing) {
    for (int b = (int)ceilf(beatPos - 1); b <= beatPos + 5; b++) {
      int x = noteX(b);
      if (x < 0 || x >= SCREEN_W) continue;
      frame.drawFastVLine(x, LANE_Y[0] - 20, LANE_Y[1] - LANE_Y[0] + 40, b % 4 == 0 ? C_DIM : C_GRID);
    }
  }
  for (int l = 0; l < 2; l++) {
    uint16_t c = l ? C_LO : C_UP;
    bool lit = playing && now - laneFlashMs[l] < 120;
    frame.drawCircle(HIT_X, LANE_Y[l], NOTE_R + 3, c);
    if (lit) frame.fillCircle(HIT_X, LANE_Y[l], NOTE_R + 1, c);
    frame.fillTriangle(8, LANE_Y[l] + (l ? -5 : 5), 20, LANE_Y[l] + (l ? -5 : 5), 14, LANE_Y[l] + (l ? 5 : -5), c);
  }
  frame.drawFastVLine(HIT_X, LANE_Y[0] - 20, LANE_Y[1] - LANE_Y[0] + 40, C_TEXT);
  if (playing) {
    for (int i = 0; i < noteCount; i++) {
      const Note &n = notes[i];
      if (n.done && n.done != J_MISS) continue;
      int x = noteX(n.beat);
      if (x < -NOTE_R || x > SCREEN_W + NOTE_R) continue;
      bool both = false;
      for (int k = max(0, i - 1); k < min(noteCount, i + 2); k++)
        if (k != i && notes[k].beat == n.beat) both = true;
      drawNote(x, LANE_Y[n.lane], n.done == J_MISS ? C_MISS : (n.lane ? C_LO : C_UP), both);
    }
    for (auto &s : sparks)
      if (s.life) frame.fillRect((int)s.x, (int)s.y, 2 + s.life / 8, 2 + s.life / 8, s.c);
  }
  // Header: score, combo, BPM; energy bar under it.
  frame.fillRect(0, 0, SCREEN_W, TOP, C_BAR);
  char s[48];
  snprintf(s, sizeof s, "Rhythm tap  %d", score);
  text(s, 4, 2, 2, C_TEXT, TL_DATUM);
  snprintf(s, sizeof s, "%d BPM%s  best %d", (int)(bpm + 0.5f), pcTempo(now) ? " (PC)" : "", best);
  text(s, SCREEN_W - 4, 2, 2, C_DIM, TR_DATUM);
  frame.fillRect(0, TOP, SCREEN_W, 4, rgb(30, 26, 40));
  frame.fillRect(0, TOP, (int)(SCREEN_W * energy / 100), 4, energy > 30 ? C_GOOD : C_MISS);
  if (state == PLAYING) {
    if (combo >= 2) {
      snprintf(s, sizeof s, "%d combo", combo);
      text(s, SCREEN_W / 2, SCREEN_H - 18, 2, combo >= 10 ? C_GOLD : C_TEXT);
    }
    if (lastJudge != J_NONE && now - judgeMs < 450) {
      const char *w = lastJudge == J_PERFECT ? "Perfect!" : lastJudge == J_GOOD ? "Good" : "Miss";
      text(w, HIT_X + 60, LANE_Y[0] + 17, 4, lastJudge == J_PERFECT ? C_GOLD : lastJudge == J_GOOD ? C_GOOD : C_MISS, TL_DATUM);
    }
    if (beatPos < 0) {  // count-in
      snprintf(s, sizeof s, "%d", (int)ceilf(-beatPos));
      text(s, SCREEN_W / 2 + 40, LANE_Y[0] + 17, 4, C_TEXT);
    }
  } else {
    frame.fillRoundRect(40, 34, SCREEN_W - 80, 112, 8, C_BAR);
    bool blink = (now / 500) % 2;
    if (state == TITLE) {
      text("Rhythm tap", SCREEN_W / 2, 42, 4, C_GOLD);
      text("press as a note reaches the line:", SCREEN_W / 2, 72, 2, C_TEXT);
      text("upper button = top lane", SCREEN_W / 2, 90, 2, C_UP);
      text("lower button = bottom lane", SCREEN_W / 2, 106, 2, C_LO);
      if (blink) text("press a button to start", SCREEN_W / 2, 126, 2, C_GOLD);
    } else if (state == GAME_OVER) {
      text(score >= best && score ? "New best!" : "Out of energy", SCREEN_W / 2, 42, 4, C_GOLD);
      snprintf(s, sizeof s, "score %d   best %d", score, best);
      text(s, SCREEN_W / 2, 74, 2, C_TEXT);
      snprintf(s, sizeof s, "%d perfect  %d good  combo %d", perfects, goods, maxCombo);
      text(s, SCREEN_W / 2, 92, 2, C_DIM);
      if (blink && now - stateMs > 1000) text("press a button", SCREEN_W / 2, 122, 2, C_GOLD);
    } else {
      text("Paused", SCREEN_W / 2, 42, 4, C_TEXT);
      text("bottom button: new game", SCREEN_W / 2, 78, 2, C_DIM);
      if (blink) text("top button: carry on", SCREEN_W / 2, 100, 2, C_GOLD);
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
  Serial.printf("[screen] Rhythm tap (best %d)\n", best);
}

void leave() {
  if (state == PLAYING) state = PAUSED;
}

void tick(uint32_t now, const Input &in) {
  float dt = min<uint32_t>(now - lastMs, 50) / 1000.0f;
  lastMs = now;
  bool upDown = in.upperHeld && !upWas, lowDown = in.lowerHeld && !lowWas;  // the moment a button goes down
  upWas = in.upperHeld;
  lowWas = in.lowerHeld;
  updateSparks(dt);
  switch (state) {
    case TITLE:
      if (in.upperShort || in.lowerShort) startGame(now);
      break;
    case PLAYING:
      update(now, dt);
      if (state != PLAYING) break;
      if (upDown) press(0, now);
      if (lowDown) press(1, now);
      break;
    case GAME_OVER:
      if ((in.upperShort || in.lowerShort) && now - stateMs >= 1000) startGame(now);
      break;
    case PAUSED:
      if (in.upperShort) {
        state = PLAYING, stateMs = now;
        // A bar to find the beat again: the notes still to come move a bar later.
        for (int i = 0; i < noteCount; i++)
          if (!notes[i].done) notes[i].beat += 4;
        nextBar++;
        Serial.println("[screen] Rhythm tap: carry on");
      } else if (in.lowerShort) startGame(now);
      break;
  }
  if (now - lastDrawMs < (state == PLAYING ? 33u : 100u)) return;
  lastDrawMs = now;
  draw(now);
}

}  // namespace

const Page rhythmPage = {"Rhythm tap", enter, leave, tick, PAGE_GAME};
