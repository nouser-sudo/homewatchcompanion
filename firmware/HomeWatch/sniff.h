#pragma once
// Listen-only capture of WiFi management frames ("promiscuous mode") for the
// Attack watch and Leak watch pages, and short looks at your own access
// points' beacons for My network. The radio only RECEIVES: nothing is
// transmitted. It runs only while a page holds it, hopping over channels
// 1-13 (or staying on one), and stops the moment the page closes.
//
// It can't run at the same time as the shared scanner (scan_wifi.h): while
// it's held, the scanner starts no new sweeps. If the board has joined WiFi
// it can only listen on that network's channel.

#include <Arduino.h>

#ifdef HOMEWATCH_PC
// A PC's WiFi can't listen to raw frames (Windows offers no monitor mode), so
// the PC version never listens: pages show "needs the board", never an all-clear.
constexpr bool SNIFF_POSSIBLE = false;
#define SNIFF_PC_NOTE "Needs the board: a PC can't hear raw WiFi"
#else
constexpr bool SNIFF_POSSIBLE = true;
#endif

enum SniffWhat : uint8_t { SNIFF_DEAUTH = 1, SNIFF_PROBES = 2, SNIFF_BEACONS = 4, SNIFF_DATA = 8 };

void sniffAcquire(uint8_t what);  // what: any of SNIFF_DEAUTH, SNIFF_PROBES, SNIFF_BEACONS
void sniffRelease();
void sniffLockChannel(uint8_t ch);  // 0 = hop over 1-13
uint8_t sniffChannel();             // the channel listened to right now (0 = not running)
bool sniffBusy();                   // a page holds it (or it hasn't stopped yet): the radio is taken
bool sniffHopping();
const char *sniffNote();            // "" or why it can't do what was asked
void sniffService(uint32_t nowMs);  // called from runServices()

// ---- deauthentication / disassociation frames ----
// Normal now and then (a router dropping an idle device); a flood of them is
// an attack: someone knocking devices off a network, often to then lure them
// onto an evil twin or capture the WiFi password's handshake.
struct DeauthEvent {
  uint32_t ms;
  uint8_t ch;
  int8_t rssi;
  uint8_t src[6], dst[6], bssid[6];
  uint16_t reason;  // why, per 802.11 (not readable in protected frames)
  bool disassoc;    // disassociation rather than deauthentication
  bool prot;        // protected (802.11w): sent by a genuine access point
};
constexpr int DEAUTH_RECENT = 12;
struct DeauthStats {
  uint32_t total = 0, broadcast = 0, lastMinute = 0, last10s = 0;
  uint16_t perSecond[60];  // [0] = the current second
  uint32_t perChannel[14];
  int recentCount = 0;
  DeauthEvent recent[DEAUTH_RECENT];  // newest first
};
void sniffDeauth(DeauthStats &out);

// ---- probe requests ----
// Phones and laptops call out the names of networks they remember, looking
// for them. That tells anyone listening where they've been, and lets a fake
// access point answer to that name.
constexpr int PROBE_DEVICES = 40;
struct ProbeDevice {
  uint8_t mac[6];
  bool randomized;  // a made-up address (privacy feature), not the device's real one
  int8_t rssi;
  uint32_t firstMs, lastMs, count;
  uint8_t ssidCount, ssidTotal;  // names kept below, and names heard in all
  char ssids[4][33];
};
int sniffProbes(ProbeDevice *out, int max);  // most recently heard first
uint32_t sniffProbeFrames();
uint32_t sniffDropped();  // frames that arrived faster than they could be handled
uint32_t sniffFramesSeen();  // every frame heard since the board started (is the radio listening?)

// ---- security details from beacons (SNIFF_BEACONS) ----
// What an access point's beacon says beyond what a scan reports: which key
// exchanges it accepts (WPA2's PSK, WPA3's SAE: both at once = "transition
// mode") and whether it protects management frames (802.11w, "PMF"), which
// makes the fake disconnect frames Attack watch looks for useless.
struct BeaconSecurity {
  uint8_t bssid[6];
  uint32_t lastMs;
  bool rsn;                      // has an RSN element (WPA2 / WPA3)
  bool psk, sae, enterprise, owe;  // key management it offers
  bool capsKnown, mfpCapable, mfpRequired;
};
constexpr int BEACON_WATCH = 8;
// Only beacons from these access points are kept (up to BEACON_WATCH; n = 0 stops).
void sniffWatchBeacons(const uint8_t (*bssids)[6], int n);
bool sniffBeaconSecurity(const uint8_t bssid[6], BeaconSecurity &out);  // false: none heard yet

// ---- who is sending data, and how much (SNIFF_DATA, for Hidden cameras) ----
// Only the addresses in each data frame's header and its length are looked
// at: the contents are encrypted and never read. A device that keeps sending
// a lot (like a camera streaming video to its cloud) stands out. The radio
// dwells longer on each channel in this mode (1 s) so streams can be measured.
constexpr int STATION_MAX = 48;
struct Station {
  uint8_t mac[6], bssid[6];
  uint8_t ch;
  int8_t rssi;              // when it sent (0 = only heard being sent to)
  uint32_t upFrames, upBytes, downBytes;
  uint32_t firstMs, lastMs;
};
constexpr int SNIFF_APS = 40;
struct SniffAp {
  uint8_t bssid[6];
  uint8_t ch;
  int8_t rssi;
  char ssid[33];
};
int sniffStations(Station *out, int max);   // most bytes sent first
int sniffAps(SniffAp *out, int max);        // access points heard (from their beacons), in SNIFF_DATA mode
uint32_t sniffListenMs(uint8_t ch);         // how long the radio has listened on channel ch (1-13) since it started
uint32_t sniffDataFrames();                 // data frames heard since it started (any direction)
// Follow one transmitter's signal (any frame it sends: beacons, data...), for
// tracking it down. nullptr stops. Lock the channel to its channel meanwhile.
void sniffTrack(const uint8_t *mac);
// Its last signal strength, when it was heard (millis), and how many frames so far; false if never heard.
bool sniffTrackReading(int8_t &rssi, uint32_t &lastMs, uint32_t &frames);
