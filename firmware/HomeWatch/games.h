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

// New games (2026-12-06), tried in the PC version first:
//   signalHuntPage "Signal hunt"     find a hidden nearby device by its signal (page_signalhunt.cpp)
//   surferPage     "Channel surfer"  a runner whose walls are the WiFi channels around you (page_surfer.cpp)
//   buildRacePage  "Build race"      bet whether a Claude session finishes in time (page_buildrace.cpp)
//   rhythmPage     "Rhythm tap"      hit notes on the beat; the PC's load sets the tempo (page_rhythm.cpp)
//   duelPage       "Duel"            two players, best of 5 reaction rounds (page_duel.cpp)
//   lanternPage    "Lantern dive"    sink down a dark well, keep your light alive (page_lantern.cpp)
//   towerPage      "Tower drop"      a swinging crane drops floors onto a swaying tower (page_tower.cpp)
//   sweeperPage    "Field sweeper"     clear a small grid without digging up a hidden snag (page_sweeper.cpp)
//   slingPage      "Seed sling"      fling Sprig's seeds at crate towers with a slingshot (page_sling.cpp)
//   landerPage     "Moon hopper"     land a little pod gently on a pad, fuel running low (page_lander.cpp)
//   gardenPage     "Sprig's garden"  plant the seeds won in games; grown plants feed Sprig (page_garden.cpp)
extern const Page signalHuntPage, surferPage, buildRacePage, rhythmPage, duelPage;
extern const Page lanternPage, towerPage, sweeperPage, slingPage, gardenPage, landerPage;
// Idle games (2026-12-06):
//   radioCityPage "Radio City Idle"  one place, four views of the radios nearby: town (Bluetooth),
//                                 aquarium (WiFi), weather (how busy the air is), night sky
//                                 (every device ever met) (page_radiocity.cpp; replaces Bluetooth crowd)
//   millPage       "Seed mill"    Sprig grinds seeds into flour; upgrades make it faster (page_mill.cpp)
//   mossPage       "Moss tiles"   moss slowly spreads over stones; nudge where it grows (page_moss.cpp)
//   pebblePage     "Pebble tower" a pebble added every few minutes the board is on (page_pebble.cpp)
//   delvePage      "Root Delve"   an idle dungeon crawler: Sprig delves, fights and loots on its own (page_delve.cpp)
extern const Page radioCityPage, millPage, mossPage, pebblePage, delvePage;
void delveService(uint32_t nowMs);  // Root Delve, while closed: Claude scrolls and new radios (runServices)
// Seeds for Sprig's garden: the new games give some at game over (page_garden.cpp keeps the count).
void gardenAddSeeds(int n);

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
