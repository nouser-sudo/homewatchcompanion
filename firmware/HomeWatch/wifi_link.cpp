#include "wifi_link.h"
#include <WiFi.h>
#include <atomic>

#if __has_include("homewatch_config.h")
#include "homewatch_config.h"
#else
#include "homewatch_config.example.h"
#endif

namespace {
std::atomic<int> users{0};
uint32_t lastTryMs = 0;
bool announced = false;
}  // namespace

bool wifiLinkConfigured() {
#ifdef HOMEWATCH_CONFIG_IS_EXAMPLE
  return false;
#else
  return strlen(WIFI_SSID) > 0 && strlen(WIFI_PASSWORD) > 0;
#endif
}

void wifiLinkAcquire() { users++; }
void wifiLinkRelease() {
  if (users > 0) users--;
}
bool wifiLinkUp() { return WiFi.status() == WL_CONNECTED; }
bool wifiLinkWanted() { return users > 0; }
const char *wifiLinkSsid() { return WIFI_SSID; }

const char *wifiLinkStatusText() {
  static char buf[64];
  if (!wifiLinkConfigured()) return "no WiFi details in homewatch_config.h";
  switch (WiFi.status()) {
    case WL_CONNECTED: snprintf(buf, sizeof buf, "joined \"%s\"", WIFI_SSID); break;
    case WL_NO_SSID_AVAIL: snprintf(buf, sizeof buf, "\"%s\" not found on 2.4 GHz", WIFI_SSID); break;
    case WL_CONNECT_FAILED: snprintf(buf, sizeof buf, "couldn't join \"%s\" (password?)", WIFI_SSID); break;
    case WL_CONNECTION_LOST: snprintf(buf, sizeof buf, "lost \"%s\"", WIFI_SSID); break;
    default: snprintf(buf, sizeof buf, users > 0 ? "joining \"%s\"..." : "not joined", WIFI_SSID); break;
  }
  return buf;
}

void wifiLinkService(uint32_t now) {
  if (users <= 0 || !wifiLinkConfigured()) return;
  if (WiFi.status() == WL_CONNECTED) {
    if (!announced) {
      announced = true;
      Serial.printf("[net] joined \"%s\": IP %s, gateway %s, mask %s, signal %d dBm, channel %d\n", WIFI_SSID,
                    WiFi.localIP().toString().c_str(), WiFi.gatewayIP().toString().c_str(),
                    WiFi.subnetMask().toString().c_str(), WiFi.RSSI(), WiFi.channel());
    }
    return;
  }
  announced = false;
  if (!lastTryMs || now - lastTryMs > 20000) {
    lastTryMs = now ? now : 1;
    Serial.printf("[net] joining WiFi \"%s\"\n", WIFI_SSID);  // never print the password
    WiFi.persistent(false);                                   // don't store the password in flash
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  }
}
