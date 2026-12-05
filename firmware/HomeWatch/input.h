#pragma once
// The two buttons, named by where they are rather than by GPIO, so they keep
// their jobs when the screen is flipped (Settings > Screen flip).
//   upper: next page / open / confirm       hold 0.7 s: home menu
//   lower: move / scroll / page action      hold 0.7 s: move back / page action;
//                                           keep holding: back again every 0.3 s (lists)
// A hold survives letting go for under 0.25 s (input.cpp): it carries on
// instead of the wobble counting as taps.
// In games both buttons are live controls; holding both for 1 s leaves.

#include <Arduino.h>

constexpr uint32_t LONG_PRESS_MS = 700;
constexpr uint32_t REPEAT_MS = 300;  // keep holding the lower button: another step this often
constexpr uint32_t BOTH_HELD_EXIT_MS = 1000;

struct Input {
  bool upperShort = false, upperLong = false;  // events this loop
  bool lowerShort = false, lowerLong = false;
  // Still holding the lower button after its long press: true every REPEAT_MS.
  // Lists step on with it, so a hold goes back (or on) one line at a time.
  bool lowerRepeat = false;
  bool upperHeld = false, lowerHeld = false;   // held right now
  bool pressed = false;                        // a button went down this loop
  uint32_t bothHeldMs = 0;                     // how long both have been held
  bool any() const { return upperShort || upperLong || lowerShort || lowerLong; }
};

void inputBegin();
Input inputRead(uint32_t nowMs);  // call once per loop
void inputSwallow();              // ignore the presses in progress until released

// Serial test hooks: queue an event or hold a button for a while.
enum SimEvent : uint8_t { SIM_UPPER_SHORT, SIM_UPPER_LONG, SIM_LOWER_SHORT, SIM_LOWER_LONG };
void inputSimulate(SimEvent e);
void inputSimulateHold(bool upper, bool lower, uint32_t ms);
