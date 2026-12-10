#pragma once
#include <TFT_eSPI.h>

// Fail the build early, with a useful message, if TFT_eSPI is still on its
// default setup instead of LilyGO's Setup206 (8-bit parallel ST7789 170x320).
#if !defined(TFT_PARALLEL_8_BIT) || !defined(ST7789_DRIVER) || (TFT_WIDTH != 170) || (TFT_HEIGHT != 320)
#error "TFT_eSPI is not set up for the T-Display-S3. Run tools\\hw.ps1 setup-tft (enables Setup206_LilyGo_T_Display_S3.h in User_Setup_Select.h)."
#endif

constexpr int SCREEN_W = 320;  // landscape, USB-C on the right
constexpr int SCREEN_H = 170;

extern TFT_eSPI tft;
// Full-screen off-screen buffer. Every page draws into this, then the whole
// frame is pushed to the LCD at once, so nothing flickers.
extern TFT_eSprite frame;
// While >= 0, every header bar is this colour (the PC dashboard keeps its pages the PC colour).
extern int headerColorOverride;
extern char pageLabel[12];  // "1/3" etc, drawn at the right of every header

bool displayBegin();      // powers the LCD, inits TFT_eSPI, allocates the frame buffer
void pushFrame();         // copies the frame buffer to the LCD
bool frameInPsram();      // true when the frame buffer landed in PSRAM
void setBacklightLevel(uint8_t level);  // 0 = off, 1..10
void setBacklightDuty(uint8_t duty);    // 0..255, for the flashlight and alarms
void applyRotation();                   // follows settings.flip
int batteryMillivolts();  // battery voltage; over ~4500 means USB power (battery unreadable then)

// Night mode (Settings > Night mode): at night by the clock the screen is
// dimmed and every frame is shown in shades of red, easy on the eyes in the
// dark. Battery saver caps the brightness while running from the battery.
// displayService() (every loop) notices the changes and re-applies the backlight.
bool nightActive();
bool onBattery();            // USB unplugged, running from the battery (checked every 2 s)
uint8_t shownBrightness();   // the brightness to use now: Settings', capped at night / on battery
void displayService(uint32_t nowMs);

// Bottom-right hints: a small up/down triangle for the upper/lower button and
// what it does here, e.g. drawHints("open", "next"). Either may be nullptr.
void drawHints(const char *upperText, const char *lowerText);
// "45s", "12m 03s", "3h 12m", "4d 02h"
void fmtDuration(char *out, size_t n, uint32_t seconds);
// Line graph of n values (oldest first) in the box; NAN values leave gaps.
void drawGraph(int x, int y, int w, int h, const float *vals, int n, float lo, float hi, uint16_t color);

// Shared drawing helpers.
void drawHeader(const char *title, const char *right, uint16_t color);
void drawSignalBars(int x, int y, int rssi);
// Draws s at (x,y) in the current font, trimmed with ".." to fit maxW pixels.
void drawClipped(const char *s, int x, int y, int maxW);
// Copies s into out, replacing anything the built-in fonts can't draw with '?'.
void printableCopy(char *out, size_t outSize, const char *s);

// One row of a signal-strength list (WiFi and Bluetooth pages).
struct ListRow {
  int rssi;
  char mid[8];     // short middle column, e.g. "ch 6" (may be empty)
  char text[48];   // name / SSID / address
  uint16_t color;  // colour of text
};
constexpr int LIST_ROWS = 9;  // rows that fit under the header in font 2
// Draws header + rows [first, first+LIST_ROWS) + a scrollbar into the frame buffer.
void drawList(const char *title, const char *right, uint16_t headerColor, const ListRow *rows,
              int count, int first, int textX, const char *emptyMsg);
