// HomeWatch for the LilyGO T-Display-S3
//
// Hold the board in landscape with USB-C on the right (or flip it in Settings).
//   upper button: next main page (MAIN_PAGES in apps.cpp)   hold: home menu
//   lower button: the page's own action (scroll, next view, ...)
// The home menu holds everything else: scanner tools, clock and timers, games,
// the pet, settings.
//
// Serial commands (one per line), for testing over USB:
//   u / U = upper button tap / hold      l / L = lower button tap / hold
//   hold u|l|b <ms> = keep upper, lower or both held (games)
//   menu, back, open <name>, page <n>, status
// Lines starting with "@" are data from the PC companion (see hostlink.h).
//   (n and s still work: same as u and l)

#include "board.h"
#include "display.h"
#include "input.h"
#include "pages.h"
#include "settings.h"
#include "hostlink.h"
#include "seclog.h"
#include "security_pages.h"
#include "pack.h"            // the setup pack ("pack" commands)
#include "tools.h"           // timersSave / timersRestore, usbHostActive
#include <Preferences.h>     // the "resume" record (a plug-in restart with a battery)
#if ARDUINO_USB_MODE && ARDUINO_USB_CDC_ON_BOOT
#include "hal/usb_serial_jtag_ll.h"
#endif

// Why the board (re)started, for the boot log: tells a crash apart from a replug.
// A PC's first open of the board's port after it is plugged in resets the chip: the
// ESP32-S3's built-in USB serial port does that in hardware (Windows' default line
// state at that first open reads as "reset"), and the S3 can't be told not to. The
// companion makes that first open straight away (its "prime" open), so after a
// power-on with a USB host on the line, keep the screen dark for up to 2.5 s: the
// reset then lands before anything is shown, and the board starts once, visibly.
// With no host (a charger, a power bank) the screen comes on at once.
// The backlight pin floats from power-on until the firmware runs, and the screen can
// glow with leftover pixels meanwhile: hold it off as early as anything of ours runs
// (global constructors run before setup()).
static struct EarlyBacklightOff {
  EarlyBacklightOff() {
    pinMode(PIN_LCD_BL, OUTPUT);
    digitalWrite(PIN_LCD_BL, LOW);
  }
} earlyBacklightOff;

static void waitForFirstOpen() {
#if ARDUINO_USB_MODE && ARDUINO_USB_CDC_ON_BOOT
  // Hold the backlight off: the panel isn't set up yet, and with the light on
  // it would show whatever noise its memory holds for the whole wait.
  pinMode(PIN_LCD_BL, OUTPUT);
  digitalWrite(PIN_LCD_BL, LOW);
  uint32_t start = millis();
  uint32_t lastFrame = REG_READ(USB_SERIAL_JTAG_FRAM_NUM_REG) & USB_SERIAL_JTAG_SOF_FRAME_INDEX;
  bool host = false;  // the frame counter moves: a host is sending start-of-frame packets
  while (millis() - start < 2500) {
    delay(20);
    uint32_t f = REG_READ(USB_SERIAL_JTAG_FRAM_NUM_REG) & USB_SERIAL_JTAG_SOF_FRAME_INDEX;
    if (f != lastFrame) host = true;
    lastFrame = f;
    if (!host && millis() - start > 700) return;  // nothing on the USB lines
  }
#endif
}

// ---- carrying on after a plug-in restart (with a battery) ----
// With a battery the board is still running when it's plugged into a PC, and the
// PC's first open of the USB port restarts it (above: the S3 does that in hardware).
// So the moment a PC shows up on the USB lines, save the page on screen and the
// timers (stopwatch, countdown, focus); after a restart over USB, open that page
// again and let the timers carry on. Saved in flash only on those moments.
static void saveForUsbRestart() {
  Preferences p;
  if (!p.begin("resume", false)) return;
  uint8_t buf[96];
  size_t n = timersSave(buf, sizeof buf);
  p.putUInt("boot", bootCount());
  p.putString("page", currentPage()->name);
  if (n) p.putBytes("timers", buf, n);
  p.end();
  Serial.printf("[boot] a PC appeared on the USB lines: saved \"%s\" and the timers, in case it restarts the board\n",
                currentPage()->name);
}

// After a restart over USB: the page saved just before it (true), or nothing to resume.
static bool resumeAfterUsbRestart() {
  Preferences p;
  if (!p.begin("resume", false)) return false;
  bool fresh = p.isKey("boot") && p.getUInt("boot", 0) + 1 == bootCount();  // saved by the run just before this one
  String name = p.getString("page", "");
  uint8_t buf[96];
  size_t n = p.isKey("timers") ? p.getBytesLength("timers") : 0;
  if (n > sizeof buf) n = 0;
  if (n) p.getBytes("timers", buf, n);
  p.clear();  // once only
  p.end();
  if (!fresh) return false;
  if (n) timersRestore(buf, n, 3000);  // the restart and the boot take about 3 s
  const Page *pg = nullptr;
  if (name == "Menu") pg = &menuPage;
  for (int i = 0; !pg && i < APP_COUNT; i++)
    if (name == APPS[i].page->name) pg = APPS[i].page;
  Serial.printf("[boot] back after the restart over USB: %s\n", pg ? pg->name : "(that page can't be reopened)");
  if (!pg) return false;
  openPage(pg);
  return true;
}

static const char *resetText(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON: return "power-on (plugged in, or the side reset button)";
    case ESP_RST_SW: return "restart by the firmware";
    case ESP_RST_PANIC: return "CRASH (panic)";
    case ESP_RST_INT_WDT: return "CRASH (interrupt watchdog)";
    case ESP_RST_TASK_WDT: return "CRASH (task watchdog: something hung)";
    case ESP_RST_WDT: return "CRASH (watchdog)";
    case ESP_RST_BROWNOUT: return "brownout (the power dipped: cable or USB port?)";
    case ESP_RST_DEEPSLEEP: return "wake from deep sleep";
    default: return "reset over USB (flashing / monitor tools), or unknown";
  }
}

static bool asleep = false;
static uint32_t lastActivityMs = 0, startedMs = 0;

static void sleepScreen() {
  asleep = true;
  currentPage()->leave();  // stops scanning and fetching while the screen is off
  setBacklightLevel(0);
  Serial.println("[ui] screen off (idle); any button wakes it");
}

// byYou: a button press (not an alert that wants to show its own page).
static void wakeScreen(bool byYou = true) {
  asleep = false;
  // Waking counts as activity: otherwise the idle timer still dates from
  // before the screen went off and switches it straight back off.
  lastActivityMs = millis();
  inputSwallow();  // the waking press does nothing else
  setBacklightLevel(shownBrightness());
  Serial.println("[ui] screen on");
  currentPage()->enter();
  // Unseen warnings no longer pop up here: the menu's Security heading shows
  // a badge until the Security log is opened (the owner, 2026-12-06).
  (void)byYou;
}

void alertOpen(const Page *p) {
  lastActivityMs = millis();
  if (asleep) wakeScreen(false);
  openPage(p);
}

static void printStatus() {
  Serial.printf("[status] page %s; brightness %u; flip %d; pages 0x%X; uptime %lus; total runtime %lus; boots %lu\n",
                currentPage()->name, settings.brightness, settings.flip, settings.mainPages,
                (unsigned long)(millis() / 1000), (unsigned long)totalRuntimeS(), (unsigned long)bootCount());
  logMemory("now");
}

static void handleCommand(char *cmd) {
  while (*cmd == ' ') cmd++;
  char *arg = strchr(cmd, ' ');
  if (arg) *arg++ = 0;
  if (!strcmp(cmd, "u") || !strcmp(cmd, "n")) inputSimulate(SIM_UPPER_SHORT);
  else if (!strcmp(cmd, "U")) inputSimulate(SIM_UPPER_LONG);
  else if (!strcmp(cmd, "l") || !strcmp(cmd, "s")) inputSimulate(SIM_LOWER_SHORT);
  else if (!strcmp(cmd, "L")) inputSimulate(SIM_LOWER_LONG);
  else if (!strcmp(cmd, "hold") && arg) {
    char which = arg[0];
    uint32_t ms = arg[1] ? strtoul(arg + 1, nullptr, 10) : 500;
    inputSimulateHold(which == 'u' || which == 'b', which == 'l' || which == 'b', ms);
#ifdef HOMEWATCH_PC
  } else if (!strcmp(cmd, "delvefloor") && arg) {  // tests: Root Delve on any floor
    void delveTestFloor(uint32_t floor);
    delveTestFloor(strtoul(arg, nullptr, 10));
#endif
  } else if (!strcmp(cmd, "menu")) goHome();
  else if (!strcmp(cmd, "back")) goBack();
  else if (!strcmp(cmd, "page") && arg) {
    int i = atoi(arg) - 1;
    if (i >= 0 && i < MAIN_PAGE_COUNT) openPage(MAIN_PAGES[i]);
  } else if (!strcmp(cmd, "open") && arg) {
    const Page *p = findPage(arg);
    if (p) openPage(p);
    else Serial.printf("[ui] no page called \"%s\"\n", arg);
  } else if (!strcmp(cmd, "status")) printStatus();
  else if (!strcmp(cmd, "pack")) packCommand(arg);
  else if (!strcmp(cmd, "pcappeared")) saveForUsbRestart();  // test: what a PC showing up does (battery plug-in)
  else if (*cmd) Serial.printf("[ui] unknown command \"%s\"\n", cmd);
  lastActivityMs = millis();
  if (asleep) wakeScreen();
}

static void pollSerial() {
  static char buf[512];
  static size_t len = 0;
  while (Serial.available()) {
    int c = Serial.read();
    if (c == '\n' || c == '\r') {
      if (len) {
        buf[len] = 0;
        // "@..." lines are data from the PC companion: they don't count as
        // button activity, so they neither wake the screen nor keep it on.
        if (!hostLinkHandleLine(buf)) handleCommand(buf);
        len = 0;
      }
    } else if (len < sizeof buf - 1) {
      buf[len++] = (char)c;
    }
  }
}

void setup() {
  Serial.setTxBufferSize(16384);  // room for a whole scan's worth of output
  Serial.setRxBufferSize(4096);   // and for the companion's bursts (session replay, LAN scan results)
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);       // never stall when nobody is reading the USB serial
  uint32_t staleBytes = 0;
#if ARDUINO_USB_MODE && ARDUINO_USB_CDC_ON_BOOT
  // A packet the PC sent while we were booting (the companion retries every few
  // seconds) is already sitting in the USB receive FIFO, and Serial.begin() above
  // cleared its "packet received" interrupt (core 2.0.14 HWCDC). Nothing would
  // ever read it, and a full FIFO refuses all later input: the PC's writes time
  // out while our output still gets through. Throw that packet away. The receive
  // interrupt is masked meanwhile so the ISR can't read the FIFO at the same
  // time; a packet that lands now raises it again once unmasked.
  usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);
  uint8_t staleInput[64];
  while (usb_serial_jtag_ll_rxfifo_data_available())
    staleBytes += usb_serial_jtag_ll_read_rxfifo(staleInput, sizeof staleInput);
  usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);
#endif
  if (esp_reset_reason() == ESP_RST_POWERON) waitForFirstOpen();  // before anything is counted or shown
  settingsBegin();
  secLogBegin();  // mounts the flash for the Security log in the background
  inputBegin();
  bool ok = displayBegin();
  const char *build = "standard build";
  Serial.printf("[boot] HomeWatch, %s. frame buffer %s in %s\n", build, ok ? "ok" : "FAILED",
                frameInPsram() ? "PSRAM" : "internal RAM");
  esp_reset_reason_t why = esp_reset_reason();
  Serial.printf("[boot] started by: %s (reason %d)\n", resetText(why), (int)why);
  if (why == ESP_RST_PANIC || why == ESP_RST_INT_WDT || why == ESP_RST_TASK_WDT || why == ESP_RST_WDT)
    secLogAdd(2, "board", 0, "The board restarted after a %s.", resetText(why));
  else if (why == ESP_RST_BROWNOUT)
    secLogAdd(4, "board", 0, "The board restarted: its power dipped (cable, USB port or battery).");
  if (staleBytes) Serial.printf("[boot] dropped %u bytes of USB input that arrived while booting\n", (unsigned)staleBytes);
  logMemory("boot");
  lastActivityMs = startedMs = millis();
  if (why == ESP_RST_UNKNOWN && resumeAfterUsbRestart()) return;  // a restart over USB (a PC's first open): carry on
  if (settings.startPage == 0) goHome();
  else if (settings.mainPages & (1 << (settings.startPage - 1))) openPage(MAIN_PAGES[settings.startPage - 1]);
  else nextMainPage();
}

void loop() {
  pollSerial();  // before reading the clock: commands count as activity
  uint32_t now = millis();
  Input in = inputRead(now);
  runServices(now);
  // A PC showing up on the USB lines while the board runs (on its battery) will restart
  // it when it first opens the port: save what's on screen first (also while asleep).
  static bool hostWas = true;  // whatever is there at start-up doesn't count
  bool host = usbHostActive();
  if (host && !hostWas && now > 5000) saveForUsbRestart();
  hostWas = host;

  if (asleep) {
    if (in.pressed) wakeScreen();
    delay(10);
    return;
  }
  if (in.pressed || in.upperHeld || in.lowerHeld) lastActivityMs = now;
  // Starting on WiFi (the default): when the PC companion answers within 30 s
  // of start-up, the PC dashboard takes over, unless you've pressed a button.
  static bool startPcDone = false;
  if (!startPcDone) {
    if (now > 30000 || lastActivityMs > startedMs || currentPage() != MAIN_PAGES[0]) startPcDone = true;
    else if (hostLinkAlive(now)) {
      startPcDone = true;
      Serial.println("[ui] the PC companion is here: PC dashboard");
      openPage(&pcPage);
    }
  }
  const Page *p = currentPage();
  uint32_t timeout = screenTimeoutMs();
  if (timeout && (int32_t)(now - lastActivityMs) > (int32_t)timeout && !(p->flags & PAGE_STAY_AWAKE)) {
    sleepScreen();
    return;
  }

  // Global navigation, before the page sees the buttons.
  if (p->flags & PAGE_GAME) {
    if (in.bothHeldMs >= BOTH_HELD_EXIT_MS && !gameBothButtonsBusy()) {
      if ((p->flags & PAGE_EXIT_BACK) && previousPage()) openPage(previousPage());
      else goHome();
      return;
    }
  } else if (p != &menuPage) {
    if (in.upperLong) {
      goHome();
      return;
    }
    if ((p->flags & PAGE_MAIN) && in.upperShort) {
      nextMainPage();
      return;
    }
  }
  p->tick(now, in);
  delay(1);
}
