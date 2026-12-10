// The list of apps in the home menu, the main-page cycle, background
// services, and page switching.

#include "pages.h"
#include "display.h"
#include "settings.h"
#include "wifi_link.h"
#include "tools.h"
#include "games.h"
#include "scan_wifi.h"
#include "scan_ble.h"
#include "scanner_pages.h"
#include "security_pages.h"
#include "sniff.h"
#include "seclog.h"
#include "backup.h"
#include "pack.h"

// ---- the registry ---------------------------------------------------------------
// Add a page here and it appears in the home menu under its section; the
// sections show in the order they first appear here.
const AppEntry APPS[] = {
    // Games come first (the owner, 2026-12-06), in sub-groups (the menu opens a group
    // like a section). The new games went to the board after the owner tried them in the PC version.
    {"Games", &petPage, "Sprig"},
    {"Games", &berriesPage, "Sprig"},
    {"Games", &gardenPage, "Sprig"},
    {"Games", &slingPage, "Sprig"},
    {"Games", &radioCityPage, "Idle"},  // town, aquarium, weather and night sky (replaces Bluetooth crowd)
    {"Games", &millPage, "Idle"},
    {"Games", &mossPage, "Idle"},
    {"Games", &pebblePage, "Idle"},
    {"Games", &delvePage, "Idle"},  // Root Delve: an idle dungeon crawler
    {"Games", &safariPage, "Radio"},  // Radio safari: hold its page open while you walk around
    {"Games", &signalHuntPage, "Radio"},
    {"Games", &surferPage, "Radio"},
    {"Games", &paddlePage, "Arcade"},
    {"Games", &shooterPage, "Arcade"},
    {"Games", &snakePage, "Arcade"},
    {"Games", &bricksPage, "Arcade"},
    {"Games", &cavePage, "Arcade"},
    {"Games", &lanternPage, "Arcade"},
    {"Games", &landerPage, "Arcade"},
    {"Games", &stackerPage, "Puzzle & timing"},
    {"Games", &routerGamePage, "Puzzle & timing"},
    {"Games", &quickDrawPage, "Puzzle & timing"},
    {"Games", &towerPage, "Puzzle & timing"},
    {"Games", &sweeperPage, "Puzzle & timing"},
    {"Games", &rhythmPage, "Puzzle & timing"},
    {"Games", &duelPage, "Puzzle & timing"},
    {"Pages", &wifiPage},
    {"Pages", &blePage},
    {"Pages", &radarPage},
    {"Pages", &pcPage},
    {"Pages", &sessionsPage},  // "Claude": the overview; a session's detail (claudePage) opens from it
    {"Pages", &phonePage},     // the iPhone: battery, distance, music, AirPods (a paired Bluetooth link)
    {"Scanners", &finderPage},
    {"Scanners", &walkerPage},
    {"Scanners", &channelsPage},
    {"Scanners", &trackersPage},
    {"Scanners", &historyPage},
    {"Security", &secLogPage},      // what happened, kept in flash; the menu badges unseen warnings
    {"Security", &myNetPage},       // passive, like the scanners
    {"Security", &attackPage},     // listen-only: WiFi disconnect floods and Bluetooth spam
    {"Security", &probePage},
    {"Security", &camerasPage},     // listen-only, like Attack/Leak watch
    {"Security", &pcSecPage},
    {"Security", &connsPage},      // from the companion: programs talking to the internet
    {"Security", &tamperPage},      // these talk to public sites only: fine on any network
    {"Security", &exposePage},
    {"Security", &vpnPage},
    {"Active scans", &lanPage},     // these SEND traffic: kept in their own list
    {"Active scans", &routerPage},
    {"Active scans", &portsPage},
    {"Active scans", &guestPage},
    {"Active scans", &karmaPage},   // the board itself transmits (probe requests for a made-up name)
    // Network info, Internet health and Data use are pages of the PC dashboard now (after the desk plant).
    {"Tools", &clockPage},
    {"Tools", &timerPage},
    {"Tools", &stopwatchPage},
    {"Tools", &focusPage},
    {"Tools", &batteryPage},
    {"Tools", &flashlightPage},
    {"Tools", &dicePage},
    {"System", &settingsPage},
    {"System", &aboutPage},
};
const int APP_COUNT = sizeof(APPS) / sizeof(APPS[0]);

// New main pages go at the END: settings store them by position (a bitmask and a number).
const Page *const MAIN_PAGES[MAIN_PAGE_COUNT] = {&wifiPage, &blePage, &radarPage,
                                                   &pcPage, &sessionsPage, &phonePage};

// Background jobs that run whatever page is showing. Keep each one tiny.
void runServices(uint32_t now) {
  powerService(now);    // a PC on the USB lines? (before the battery and display checks use it)
  settingsService(now);
  displayService(now);  // night mode and battery: dims / tints the screen when they change
  secLogService(now);   // loads / saves the Security log once the flash is mounted
  backupService(now);   // sends the board's saved state to the companion when it changes
  packService(now);     // the setup pack: sends it on request; says it's here when no companion is around
  wifiLinkService(now);
  wifiScanService(now);
  sniffService(now);    // listen-only frame capture, only while Attack/Leak watch is open
  bleScanService(now);
  btSpamService(now);   // Bluetooth spam floods, whenever the Bluetooth scanner runs
  historyService(now);  // counts what the scanners heard each minute; never starts them
  timersService(now);
  batteryService(now);
  phoneService(now);    // the link to a paired iPhone (nothing until one is paired)
  petService(now);
  pcPlantService(now);         // cheap: works only when a new PC reading or Claude event came in
  claudeWorkshopService(now);
  delveService(now);    // Root Delve: pauses while closed; notices Claude scrolls and new radios meanwhile
}

// ---- navigation -----------------------------------------------------------------

namespace {
const Page *current = nullptr;
const Page *previous = nullptr;  // where the home menu goes back to

int mainIndex(const Page *p) {
  for (int i = 0; i < MAIN_PAGE_COUNT; i++)
    if (MAIN_PAGES[i] == p) return i;
  return -1;
}
}  // namespace

const Page *currentPage() { return current; }
static bool bothBusy = false;
void gameUsesBothButtons(bool on) { bothBusy = on; }
bool gameBothButtonsBusy() { return bothBusy; }
const Page *previousPage() { return previous; }

void openPage(const Page *p) {
  if (!p || p == current) return;
  bothBusy = false;
  if (current) {
    current->leave();
    if (current != &menuPage) previous = current;
  }
  current = p;
  int mi = mainIndex(p);
  if (mi >= 0) {  // "2/4" in the header: position among the enabled main pages
    int pos = 0, count = 0;
    for (int i = 0; i < MAIN_PAGE_COUNT; i++)
      if (settings.mainPages & (1 << i)) {
        count++;
        if (i <= mi) pos++;
      }
    snprintf(pageLabel, sizeof pageLabel, "%d/%d", max(pos, 1), max(count, 1));
  } else {
    pageLabel[0] = 0;
  }
  Serial.printf("[ui] open %s\n", p->name);
  inputSwallow();  // the press that got us here doesn't count on the new page
  p->enter();
}

void goHome() { openPage(&menuPage); }

void goBack() {
  if (previous) openPage(previous);
  else nextMainPage();
}

void nextMainPage() {
  int start = mainIndex(current);
  for (int k = 1; k <= MAIN_PAGE_COUNT; k++) {
    int i = ((start < 0 ? -1 : start) + k + MAIN_PAGE_COUNT) % MAIN_PAGE_COUNT;
    if (settings.mainPages & (1 << i)) {
      openPage(MAIN_PAGES[i]);
      return;
    }
  }
}

const Page *findPage(const char *name) {
  size_t n = strlen(name);
  if (!n) return nullptr;
  if (!strncasecmp(name, "menu", n)) return &menuPage;
  for (int i = 0; i < APP_COUNT; i++)
    if (!strncasecmp(APPS[i].page->name, name, n)) return APPS[i].page;
  return nullptr;
}
