#include "input.h"
#include "board.h"
#include "settings.h"

namespace {

struct Btn {
  int pin;
  bool down = false;
  uint32_t changedAt = 0, downAt = 0, repeatAt = 0, releasedAt = 0;
  bool longFired = false, swallow = false, swallowedHold = false;
  explicit Btn(int p) : pin(p) {}
};
// Let go of a long hold and pressed again within this: the same hold carries
// on (a thumb easing off, or a case's button cap rocking), instead of the
// release-and-press counting as taps that move the other way.
constexpr uint32_t HOLD_GRACE_MS = 250;
Btn gpio0(PIN_BUTTON_1), gpio14(PIN_BUTTON_2);
uint32_t bothSince = 0;
volatile uint8_t simQueue = 0;  // bit per SimEvent
uint32_t simHoldUntil = 0, simLowerSince = 0, simLowerRepeatAt = 0;
bool simHoldUpper = false, simHoldLower = false, simLowerLongFired = false;

// Returns +1 on a short press, +2 on a long press, +3 for each repeat while
// still held after that, 0 otherwise. Sets pressed on a down edge.
int update(Btn &b, uint32_t now, bool &pressed) {
  bool d = digitalRead(b.pin) == LOW;
  int ev = 0;
  if (d != b.down && now - b.changedAt > 25) {  // 25 ms debounce
    b.down = d;
    b.changedAt = now;
    if (d) {
      if (b.longFired && now - b.releasedAt < HOLD_GRACE_MS) {
        b.swallow = b.swallowedHold;  // the same hold again: no new press, repeats carry on
      } else {
        b.downAt = now;
        b.longFired = false;
        pressed = true;
      }
    } else {
      if (!b.longFired && !b.swallow) ev = 1;
      b.releasedAt = now;
      b.swallowedHold = b.swallow;
      b.swallow = false;
    }
  }
  if (b.down && !b.longFired && now - b.downAt >= LONG_PRESS_MS) {
    b.longFired = true;
    b.repeatAt = now + REPEAT_MS;
    if (!b.swallow) ev = 2;
  } else if (b.down && b.longFired && (int32_t)(now - b.repeatAt) >= 0) {
    b.repeatAt += REPEAT_MS;
    if ((int32_t)(now - b.repeatAt) >= 0) b.repeatAt = now + REPEAT_MS;  // the loop was slow: don't catch up in a burst
    if (!b.swallow) ev = 3;
  }
  return ev;
}

}  // namespace

void inputBegin() {
  for (Btn *b : {&gpio0, &gpio14}) {
    pinMode(b->pin, INPUT_PULLUP);
    delay(2);
    b->down = digitalRead(b->pin) == LOW;  // a button held at boot doesn't count
    b->swallow = b->down;
  }
}

Input inputRead(uint32_t now) {
  Input in;
  // With USB-C on the right, GPIO14 is the upper button; flipped, GPIO0 is.
  Btn &up = settings.flip ? gpio0 : gpio14;
  Btn &lo = settings.flip ? gpio14 : gpio0;
  int eu = update(up, now, in.pressed), el = update(lo, now, in.pressed);
  in.upperShort = eu == 1;
  in.upperLong = eu == 2;
  in.lowerShort = el == 1;
  in.lowerLong = el == 2;
  in.lowerRepeat = el == 3;
  in.upperHeld = up.down && !up.swallow;
  in.lowerHeld = lo.down && !lo.swallow;

  uint8_t q = simQueue;
  simQueue = 0;
  if (q) {
    in.upperShort |= q & (1 << SIM_UPPER_SHORT);
    in.upperLong |= q & (1 << SIM_UPPER_LONG);
    in.lowerShort |= q & (1 << SIM_LOWER_SHORT);
    in.lowerLong |= q & (1 << SIM_LOWER_LONG);
    in.pressed = true;
  }
  if (now < simHoldUntil) {
    in.upperHeld |= simHoldUpper;
    in.lowerHeld |= simHoldLower;
  }
  // A simulated hold of the lower button alone ("hold l <ms>") behaves like a
  // real one: a long press after LONG_PRESS_MS, then repeats.
  if (now < simHoldUntil && simHoldLower && !simHoldUpper) {
    if (!simLowerSince) {
      simLowerSince = now ? now : 1;
      simLowerLongFired = false;
    }
    if (!simLowerLongFired && now - simLowerSince >= LONG_PRESS_MS) {
      simLowerLongFired = true;
      simLowerRepeatAt = now + REPEAT_MS;
      in.lowerLong = true;
    } else if (simLowerLongFired && (int32_t)(now - simLowerRepeatAt) >= 0) {
      simLowerRepeatAt = now + REPEAT_MS;
      in.lowerRepeat = true;
    }
  } else {
    simLowerSince = 0;
  }

  if (in.upperHeld && in.lowerHeld) {
    if (!bothSince) bothSince = now ? now : 1;
    in.bothHeldMs = now - bothSince;
  } else {
    bothSince = 0;
  }
  return in;
}

void inputSwallow() {
  for (Btn *b : {&gpio0, &gpio14})
    if (b->down) b->swallow = true;
  simHoldUntil = 0;
}

void inputSimulate(SimEvent e) { simQueue |= 1 << e; }

void inputSimulateHold(bool upper, bool lower, uint32_t ms) {
  simHoldUpper = upper;
  simHoldLower = lower;
  simHoldUntil = millis() + ms;
}
