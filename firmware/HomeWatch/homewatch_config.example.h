#pragma once
// Template for homewatch_config.h. The firmware uses homewatch_config.h when
// it exists, and this file otherwise (then WiFi features say it isn't set up).
// homewatch_config.h holds your WiFi password. It's listed in .gitignore, so
// don't commit it or paste it anywhere.

#define WIFI_SSID      ""   // your home network's name (it must offer 2.4 GHz)
#define WIFI_PASSWORD  ""
#define HOMEWATCH_CONFIG_IS_EXAMPLE 1
