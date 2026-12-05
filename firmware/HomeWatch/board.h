#pragma once
// LilyGO T-Display-S3 pins.
// Checked against LilyGO's examples/factory/pin_config.h and the
// arduino-esp32 2.0.14 variant file (variants/lilygo_t_display_s3/pins_arduino.h).

#define PIN_POWER_ON   15  // Peripheral power. Must be HIGH or the LCD stays dark on battery.
#define PIN_LCD_BL     38  // LCD backlight (TFT_eSPI also drives this as TFT_BL).
#define PIN_BUTTON_1    0  // "BOOT" button. Also selects download mode when held at reset.
#define PIN_BUTTON_2   14  // The other button ("KEY").
#define PIN_BAT_VOLT    4  // Battery ADC (only reads the battery when USB is unplugged).
