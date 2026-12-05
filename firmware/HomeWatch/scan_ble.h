#pragma once
// One shared, PASSIVE Bluetooth LE scanner for every page that wants nearby
// devices (Bluetooth list, radar, finder, tracker detector, history).
// It only listens to advertising packets devices broadcast on their own: no
// scan requests, it never advertises and never connects. Pages call
// bleScanAcquire() on enter and bleScanRelease() on leave; the scan runs
// continuously while someone holds it, updating a shared table.

#include <Arduino.h>

constexpr int BLE_MAX_DEVICES = 256;  // busy places easily have 150+ devices around

enum TrackerKind : uint8_t {
  TRACKER_NONE,
  TRACKER_FINDMY,            // Apple Find My network, near its owner
  TRACKER_FINDMY_SEPARATED,  // Apple Find My network, away from its owner (AirTag-style)
  TRACKER_TILE,
  TRACKER_SMARTTAG,          // Samsung
  TRACKER_GOOGLE,            // Google Find My Device network
};

struct BleInfo {
  uint8_t addr[6];
  uint8_t addrType;   // 0 public, 1 random
  char name[24];      // "" if it never broadcast one
  int8_t rssi;        // last heard
  float rssiAvg;      // smoothed
  uint16_t company;   // Bluetooth SIG company id from manufacturer data, 0xFFFF if none
  TrackerKind tracker;
  uint32_t firstSeenMs, lastSeenMs, adverts;
  bool ownPhone;      // the iPhone paired on the iPhone page (its changing private address, recognised)
};

// The paired phone's identity key (IRK, from pairing, least significant byte first):
// lets the scanner recognise the phone's changing private addresses (page_phone.cpp); nullptr forgets.
void bleSetOwnPhone(const uint8_t irk[16]);

// AirPods (and Beats) battery, from the "proximity pairing" adverts they broadcast
// openly (no pairing): 0-100 %, -1 not known (in the case, or not reported).
struct AirPodsInfo {
  uint16_t model;  // e.g. 0x1420 AirPods Pro 2
  int8_t left, right, box;
  bool chargingLeft, chargingRight, chargingBox;
  int8_t rssi;
  uint32_t lastMs;
};
// The strongest AirPods heard within maxAgeMs and stronger than minRssi (yours, close by).
bool airpodsNearby(AirPodsInfo &out, uint32_t maxAgeMs, int minRssi);
const char *airpodsModelName(uint16_t model);

void bleScanAcquire();
void bleScanRelease();
void bleScanService(uint32_t nowMs);  // starts/stops the radio scan; called from runServices()

// Devices heard within maxAgeMs, strongest (smoothed) first. filtered applies
// the Settings filter "hide weaker than".
int bleScanSnapshot(BleInfo *out, int max, uint32_t maxAgeMs, bool filtered);
bool bleScanFind(const uint8_t addr[6], BleInfo &out);
uint32_t bleScanAdverts();  // advertisements heard so far; changes when there's new data
bool bleScanRunning();

// "Pair with me" pop-up requests (what Bluetooth spam gadgets fake by the
// dozen, each from a new made-up address): how many devices not heard before
// asked for one, since the board started. A few is normal (someone's new
// earbuds); dozens in seconds is a spam attack (page_btspam.cpp).
enum BlePopup : uint8_t { POPUP_NONE, POPUP_APPLE, POPUP_ANDROID, POPUP_SAMSUNG, POPUP_WINDOWS, POPUP_KINDS };
uint32_t blePopupNew(BlePopup kind);
const char *bleMakerName(uint16_t company);  // "Apple", "Microsoft", ... or nullptr
const char *trackerName(TrackerKind k);
void fmtAddr(char *out, size_t n, const uint8_t addr[6]);
