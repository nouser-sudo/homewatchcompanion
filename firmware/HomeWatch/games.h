#pragma once
// The "Games" section of the home menu: two games and a virtual pet.
//
//   paddlePage   "Rally Bot"    a paddle-and-ball duel against the board  (page_paddle.cpp)
//   shooterPage  "Starfence"    a sideways shooter against waves of raiders (page_shooter.cpp)
//   petPage      "Sprig (pet)"  a sprout creature that grows while the board is on (page_pet.cpp)
//   snakePage    "Snake"        steer a growing snake to the berries (page_snake.cpp)
//   bricksPage   "Brickfall"    knock down a wall of bricks with a ball (page_bricks.cpp)
//   safariPage   "Radio safari" catch the creatures nearby radios hatch (page_safari.cpp)
//   berriesPage  "Berry catch"  Sprig catches falling berries; feeds the real Sprig (page_berries.cpp)
//   quickDrawPage "Quick draw"  a two-player reaction duel (page_quickdraw.cpp)
//   cavePage     "Cave flyer"   fly a glider through a narrowing cave (page_cave.cpp)
//   stackerPage  "Stacker"      drop sliding blocks into a tower (page_stacker.cpp)
//   routerGamePage "Router defense"  zap bad packets before they reach the router (page_router.cpp)
//
// The games use PAGE_GAME: both buttons are controls, and holding both for 1 s
// goes back to the home menu. The pet is a normal page.
// Saved in flash (Preferences): game records in namespace "games", the pet in "pet".

#include "pages.h"

extern const Page paddlePage, shooterPage, petPage, snakePage, bricksPage;
extern const Page safariPage, berriesPage, quickDrawPage, cavePage, stackerPage, routerGamePage;

// Keeps the pet alive in the background, whatever page is showing: updates
// its stats once a second and saves it now and then. Call it every loop from
// runServices() in apps.cpp. It is cheap (it does real work once a second).
void petService(uint32_t nowMs);

// Things Sprig reacts to: a Claude session on the PC just finished (it
// cheers), or a warning or problem just went into the Security log (it gets
// nervous for 10 minutes). It also dozes off while the PC is locked or asleep.
enum PetNews : uint8_t { PET_CLAUDE_DONE, PET_ALARM };
void petNotify(PetNews news);
uint32_t petAgeS();  // how long Sprig has been growing (board-on time since its seed was planted)
void petTreat(float food, float joy);  // berries caught in its game: food and joy for Sprig
