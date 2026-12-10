#pragma once
// Every screen of the device is a Page. The main loop calls enter() when it
// becomes visible, tick() continuously while it is visible (draw and push a
// frame there), and leave() before switching away.
//
// Buttons (see input.h): on PAGE_MAIN pages a short press of the upper button
// goes to the next main page. On every page except games, holding the upper
// button opens the home menu. Games get both buttons; holding both leaves.

#include <Arduino.h>
#include "input.h"

enum PageFlags : uint8_t {
  PAGE_MAIN = 1,        // in the upper-button cycle (MAIN_PAGES)
  PAGE_GAME = 2,        // both buttons are game controls; hold both 1 s to leave
  PAGE_STAY_AWAKE = 4,  // the screen never times out on this page
  PAGE_NO_NIGHT = 8,    // keeps its colours and brightness in night mode (the flashlight)
  PAGE_EXIT_BACK = 16,  // a game opened from another page: "hold both" goes back there, not to the menu
};

struct Page {
  const char *name;
  void (*enter)();
  void (*leave)();
  void (*tick)(uint32_t nowMs, const Input &in);
  uint8_t flags;
};

// ---- navigation (apps.cpp) ----
void openPage(const Page *p);
void goHome();       // the home menu, remembering where we came from
void goBack();       // from the home menu back to where we came from
void nextMainPage();
void alertOpen(const Page *p);  // for background jobs (a timer going off): wake the screen and show p
const Page *currentPage();
const Page *previousPage();  // the page before the home menu was opened
const Page *findPage(const char *name);  // case-insensitive prefix match
// A game that needs both buttons held together (Moon hopper's boost) turns the
// "hold both for 1 s: quit" off while it does; opening another page turns it on again.
void gameUsesBothButtons(bool on);
bool gameBothButtonsBusy();

// ---- the registry (apps.cpp): one line per app ----
struct AppEntry {
  const char *section;
  const Page *page;
  const char *group;  // a sub-group inside the section (Games), or nullptr; one group's entries sit together
};
extern const AppEntry APPS[];
extern const int APP_COUNT;
extern const Page *const MAIN_PAGES[];   // the upper-button cycle, in order (MAIN_PAGE_COUNT, apps.cpp)
void runServices(uint32_t nowMs);        // background jobs: runtime counter, pet, timers...

// ---- pages ----
extern const Page menuPage, settingsPage, aboutPage;
extern const Page wifiPage, blePage, radarPage;
// Claude: sessionsPage is the main page (the overview of all sessions);
// claudePage is one session's detail, opened from it, and goes back to it.
extern const Page netInfoPage, pcPage, claudePage, sessionsPage;
void pcPlantService(uint32_t nowMs);         // the PC dashboard's desk plant grows in the background (page_pc.cpp)
uint32_t claudeToolSteps();  // Claude tool steps counted since the board started (page_sessions.cpp)
void claudeWorkshopService(uint32_t nowMs);  // Claude's workshop counts tool steps in the background (page_sessions.cpp)
// Internet health, Data use and Network info are shown inside the PC dashboard (after the desk plant).
bool netInfoAtEnd();         // Network info shows its last screen (page_netinfo.cpp)
bool pcShowingDataUse();     // the dashboard shows Data use now
void pcOpenDataUse();        // open the dashboard on Data use (the hotspot warning)
// Point the detail page at one session (its 6-character id) before opening it.
void claudePageFollow(const char *sid);
// Highlight this session on the overview (when coming back from its detail).
void sessionsPageHighlight(const char *sid);
// The overview with only one session listed shows that session in full instead.
void claudeDrawSingle(uint32_t nowMs);
