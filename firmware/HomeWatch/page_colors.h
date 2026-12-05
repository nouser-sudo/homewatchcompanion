#pragma once
// Colours the owner picked in the colour editor (the claude.ai artifact, 3 December
// 2026), in RGB565: 5 bits red, 6 bits green, 5 bits blue in one 16-bit number.
// Everything that stands for the same thing uses the same colour: WiFi is the WiFi
// page's colour on the Radar, in Device history and in Finder too.

#include <stdint.h>

constexpr uint16_t COLOR_WIFI = 0x07E0;       // #00ff00 (was TFT_GREENYELLOW, #b5ff00)
constexpr uint16_t COLOR_BLUETOOTH = 0x867D;  // #84ceef (TFT_SKYBLUE: kept)
constexpr uint16_t COLOR_RADAR = 0x1143;      // #102819, the Radar's top bar (was TFT_GREEN); dark, so its title is white
