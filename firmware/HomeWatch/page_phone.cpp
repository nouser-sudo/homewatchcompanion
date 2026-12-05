// iPhone (menu "Tools"): your iPhone's battery, model and clock, over a Bluetooth
// link paired once (iPhone Settings > Bluetooth > HomeWatch > Pair). No app.
//
// How: the board is a Bluetooth accessory that asks for Apple's notification
// service (ANCS, "service solicitation" in its advert). iOS lists accessories like
// that in Settings > Bluetooth and, once they're paired, reconnects to them by
// itself. Over that link the board reads standard services every iPhone offers its
// paired accessories: Battery (0x180F), Device Information (0x180A: the model,
// e.g. "iPhone16,1") and Current Time (0x1805: the phone's clock and time zone,
// which also sets the board's clock). iOS doesn't share more than that with any
// accessory: no battery health, storage, temperature or memory.
//
// Radio: the board advertises (sends) only while this page waits for a phone to
// pair (2 minutes), and, once a phone is paired, once a second while the link is
// down so the phone can come back. Nothing is sent to anything else. All of it
// starts only after you pair: until then this costs no memory and sends nothing.
//
//   lower hold: pair a phone / stop waiting; with a phone paired: forget it
//   (upper button: back, like every tool page)

#include "tools.h"
#include "display.h"
#include "settings.h"
#include "scan_ble.h"  // AirPods battery (from their broadcasts)
#include <Preferences.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEClient.h>
#include <BLESecurity.h>
#include <esp_gap_ble_api.h>
#include <sys/time.h>

namespace {

constexpr uint32_t PAIR_WINDOW_MS = 120000;  // how long the board waits for a phone to pair
constexpr uint32_t REREAD_MS = 300000;       // read the battery again every 5 minutes (besides its notifications)
constexpr uint16_t HEADER_COLOR = TFT_SKYBLUE;

// ANCS: 7905F431-B5CE-4E99-A40F-4B1E122D00D0, least significant byte first (as adverts carry it).
const uint8_t ANCS_UUID_LE[16] = {0xD0, 0x00, 0x2D, 0x12, 0x1E, 0x4B, 0x0F, 0xA4,
                                  0x99, 0x4E, 0xCE, 0xB5, 0x31, 0xF4, 0x05, 0x79};

// ---- what the link task found (written by it, read by the page) ----
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
struct Info {
  int battery = -1;         // % (-1 unknown)
  uint32_t batteryAtMs = 0; // when it was last read or notified
  char model[24] = "";      // "iPhone16,1"
  char clock[24] = "";      // "set the board's clock at 14:05" (empty: not read)
  char problem[64] = "";    // why something couldn't be read
  char app[24] = "", artist[40] = "", title[48] = "";  // now playing (Apple Media Service)
  int8_t playing = -1;      // 0 paused, 1 playing, 2-3 seeking, -1 unknown
  uint32_t mediaAtMs = 0;
};
Info info;

// ---- link state ----
volatile bool started = false;      // the BLE server and the link task exist
volatile bool connected = false;    // the phone is connected to us
volatile bool connectPending = false;
volatile bool secured = false;      // encryption up (paired)
volatile bool advertising = false;
volatile bool restartAdvertising = false;
// The stack maps the phone's services by itself when the link opens. Asking for a
// service before that's done got the answer from deep inside the mapping, and that
// overflowed the stack's own 4 KB task (a crash on every connection): so wait for
// "mapping done" (ESP_GATTC_DIS_SRVC_CMPL_EVT) before asking anything.
volatile bool discovered = false;
bool linkHeld = false;              // the last connection crashed the board: don't reconnect until asked
esp_bd_addr_t peer;
bool paired = false;                // a phone has paired (kept in flash: "phone" / "paired")
uint32_t pairUntilMs = 0;           // waiting for a new phone until then (0: not waiting)
BLEServer *server = nullptr;
BLEClient *client = nullptr;
uint32_t drawnMs = 0;
bool dirty = true;

// The page's views (lower tap): the phone, its battery over 6 hours, finding it.
enum View : uint8_t { VIEW_MAIN, VIEW_GRAPH, VIEW_FIND, VIEW_COUNT };
View view = VIEW_MAIN;
volatile bool findMode = false;   // the Find view is open: read the link's signal twice a second
volatile bool wantToggle = false; // play / pause the phone's media (Find view, hold)

// The phone's battery over the last 6 hours: one reading every 5 minutes (-1: none).
constexpr int HIST_LEN = 72;
constexpr uint32_t HIST_EVERY_MS = 300000;
int8_t hist[HIST_LEN];
int histNext = 0, histCount = 0;
uint32_t histAtMs = 0;

volatile uint16_t remoteHandle = 0;  // Apple Media Service's Remote Command (play / pause ...)
char identity[18] = "";              // the phone's Bluetooth identity address, from pairing

void setProblem(const char *s) {
  portENTER_CRITICAL(&mux);
  strlcpy(info.problem, s, sizeof info.problem);
  portEXIT_CRITICAL(&mux);
}

// "iPhone16,1" -> "iPhone 15 Pro" for the models we know; else the identifier itself.
const char *modelName(const char *id) {
  static const char *const MAP[][2] = {
      {"iPhone12,1", "iPhone 11"},         {"iPhone12,3", "iPhone 11 Pro"},     {"iPhone12,5", "iPhone 11 Pro Max"},
      {"iPhone12,8", "iPhone SE (2nd)"},   {"iPhone13,1", "iPhone 12 mini"},    {"iPhone13,2", "iPhone 12"},
      {"iPhone13,3", "iPhone 12 Pro"},     {"iPhone13,4", "iPhone 12 Pro Max"}, {"iPhone14,4", "iPhone 13 mini"},
      {"iPhone14,5", "iPhone 13"},         {"iPhone14,2", "iPhone 13 Pro"},     {"iPhone14,3", "iPhone 13 Pro Max"},
      {"iPhone14,6", "iPhone SE (3rd)"},   {"iPhone14,7", "iPhone 14"},         {"iPhone14,8", "iPhone 14 Plus"},
      {"iPhone15,2", "iPhone 14 Pro"},     {"iPhone15,3", "iPhone 14 Pro Max"}, {"iPhone15,4", "iPhone 15"},
      {"iPhone15,5", "iPhone 15 Plus"},    {"iPhone16,1", "iPhone 15 Pro"},     {"iPhone16,2", "iPhone 15 Pro Max"},
      {"iPhone17,1", "iPhone 16 Pro"},     {"iPhone17,2", "iPhone 16 Pro Max"}, {"iPhone17,3", "iPhone 16"},
      {"iPhone17,4", "iPhone 16 Plus"},    {"iPhone17,5", "iPhone 16e"}};
  for (auto &m : MAP)
    if (!strcmp(m[0], id)) return m[1];
  return id;
}

// ---- callbacks (they run in the Bluetooth task: only set flags here) ----
struct ServerCb : BLEServerCallbacks {
  void onConnect(BLEServer *, esp_ble_gatts_cb_param_t *param) override {
    memcpy(peer, param->connect.remote_bda, sizeof peer);
    connected = true;
    secured = false;
    discovered = false;
    advertising = false;  // the stack stops advertising on a connection
    connectPending = true;
  }
  void onDisconnect(BLEServer *) override {
    connected = false;
    secured = false;
    restartAdvertising = true;
  }
} serverCb;

struct SecurityCb : BLESecurityCallbacks {
  uint32_t onPassKeyRequest() override { return 0; }
  void onPassKeyNotify(uint32_t) override {}
  bool onSecurityRequest() override { return true; }
  bool onConfirmPIN(uint32_t) override { return true; }
  void onAuthenticationComplete(esp_ble_auth_cmpl_t r) override {
    secured = r.success;
    if (!r.success) setProblem("pairing didn't complete (tap Pair on the phone)");
  }
} securityCb;

// ---- talking to the phone: plain GATT calls, every wait with a time limit ----
// (The Arduino library's getService() waits for ever if one event goes missing,
// which left the page on "Reading the phone..." after a reconnect.)
esp_bt_uuid_t wantSvc;
volatile uint16_t svcStart = 0, svcEnd = 0, mediaHandle = 0;
volatile bool searchDone = false, readDone = false, writeDone = false;
volatile uint8_t readStatus = 0, readLen = 0, writeStatus = 0;
uint8_t readBuf[32];

bool sameUuid(const esp_bt_uuid_t &a, const esp_bt_uuid_t &b) {
  if (a.len != b.len) return false;
  if (a.len == ESP_UUID_LEN_16) return a.uuid.uuid16 == b.uuid.uuid16;
  if (a.len == ESP_UUID_LEN_128) return !memcmp(a.uuid.uuid128, b.uuid.uuid128, 16);
  return false;
}
esp_bt_uuid_t uuid16(uint16_t v) {
  esp_bt_uuid_t u;
  u.len = ESP_UUID_LEN_16;
  u.uuid.uuid16 = v;
  return u;
}
esp_bt_uuid_t uuid128(const uint8_t *le) {  // least significant byte first
  esp_bt_uuid_t u;
  u.len = ESP_UUID_LEN_128;
  memcpy(u.uuid.uuid128, le, 16);
  return u;
}

// Apple Media Service: the phone's now playing (89D3502B-0F36-433A-8EF4-C502AD55F8DC)
// and its Entity Update characteristic (2F7CABCE-808D-411F-9A0C-BB92BA96C102).
const uint8_t AMS_UUID_LE[16] = {0xDC, 0xF8, 0x55, 0xAD, 0x02, 0xC5, 0xF4, 0x8E,
                                 0x3A, 0x43, 0x36, 0x0F, 0x2B, 0x50, 0xD3, 0x89};
const uint8_t AMS_ENTITY_UPDATE_LE[16] = {0x02, 0xC1, 0x96, 0xBA, 0x92, 0xBB, 0x0C, 0x9A,
                                          0x1F, 0x41, 0x8D, 0x80, 0xCE, 0xAB, 0x7C, 0x2F};
// Its Remote Command characteristic (9B3C81D8-57B1-4A8A-B8DF-0E56F7CA51C2): write 2 = play/pause.
const uint8_t AMS_REMOTE_LE[16] = {0xC2, 0x51, 0xCA, 0xF7, 0x56, 0x0E, 0xDF, 0xB8,
                                   0x8A, 0x4A, 0xB1, 0x57, 0xD8, 0x81, 0x3C, 0x9B};

// An Entity Update notification: entity, attribute, flags, then the value (UTF-8).
void onMedia(const uint8_t *v, size_t n) {
  if (n < 3) return;
  char text[48];
  size_t len = n - 3 < sizeof text - 1 ? n - 3 : sizeof text - 1;
  memcpy(text, v + 3, len);
  text[len] = 0;
  portENTER_CRITICAL(&mux);
  if (v[0] == 0 && v[1] == 0) strlcpy(info.app, text, sizeof info.app);          // player: its name
  else if (v[0] == 0 && v[1] == 1) info.playing = text[0] ? text[0] - '0' : -1;  // "state,rate,elapsed"
  else if (v[0] == 2 && v[1] == 0) strlcpy(info.artist, text, sizeof info.artist);
  else if (v[0] == 2 && v[1] == 2) strlcpy(info.title, text, sizeof info.title);
  info.mediaAtMs = millis();
  portEXIT_CRITICAL(&mux);
}

void onGattc(esp_gattc_cb_event_t event, esp_gatt_if_t, esp_ble_gattc_cb_param_t *p) {
  switch (event) {
    case ESP_GATTC_DIS_SRVC_CMPL_EVT: discovered = true; break;
    case ESP_GATTC_SEARCH_RES_EVT:
      if (sameUuid(p->search_res.srvc_id.uuid, wantSvc)) {
        svcStart = p->search_res.start_handle;
        svcEnd = p->search_res.end_handle;
      }
      break;
    case ESP_GATTC_SEARCH_CMPL_EVT: searchDone = true; break;
    case ESP_GATTC_READ_CHAR_EVT:
      readStatus = p->read.status;
      readLen = p->read.value_len < sizeof readBuf ? p->read.value_len : sizeof readBuf;
      if (readLen) memcpy(readBuf, p->read.value, readLen);
      readDone = true;
      break;
    case ESP_GATTC_WRITE_CHAR_EVT:
    case ESP_GATTC_WRITE_DESCR_EVT:
      writeStatus = p->write.status;
      writeDone = true;
      break;
    case ESP_GATTC_NOTIFY_EVT:
      if (mediaHandle && p->notify.handle == mediaHandle) onMedia(p->notify.value, p->notify.value_len);
      break;
    default: break;
  }
}

// The link's signal strength (asked for every 2 s while connected).
volatile int8_t linkRssi = 0;
volatile uint32_t linkRssiMs = 0;
void onGap(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *p) {
  if (event == ESP_GAP_BLE_READ_RSSI_COMPLETE_EVT && p->read_rssi_cmpl.status == ESP_BT_STATUS_SUCCESS) {
    linkRssi = p->read_rssi_cmpl.rssi;
    linkRssiMs = millis();
  }
}

// While the board talks to the phone, a flag in flash says so: if it crashes then,
// the next start sees the flag and doesn't reconnect by itself (no crash loop).
void markLinking(bool on) {
  Preferences p;
  if (!p.begin("phone", false)) return;
  if (on) p.putBool("linking", true);
  else p.remove("linking");
  p.end();
}

bool waitFor(volatile bool &flag, int ms) {
  for (int t = 0; t < ms && !flag && connected; t += 100) vTaskDelay(pdMS_TO_TICKS(100));
  return flag;
}

// The handle of characteristic chr in service svc, 0 if the phone doesn't offer it.
uint16_t findChar(const esp_bt_uuid_t &svc, const esp_bt_uuid_t &chr, const char *what) {
  esp_gatt_if_t gif = client->getGattcIf();
  uint16_t cid = client->getConnId();
  esp_bt_uuid_t s = svc;
  wantSvc = svc;
  svcStart = svcEnd = 0;
  searchDone = false;
  if (esp_ble_gattc_search_service(gif, cid, &s) != ESP_OK || !waitFor(searchDone, 5000)) {
    Serial.printf("[phone] %s: no answer to the search\n", what);
    return 0;
  }
  if (!svcStart) {
    Serial.printf("[phone] %s: the phone doesn't offer it\n", what);
    return 0;
  }
  esp_gattc_char_elem_t el;
  uint16_t count = 1;
  if (esp_ble_gattc_get_char_by_uuid(gif, cid, svcStart, svcEnd, chr, &el, &count) != ESP_GATT_OK || !count) {
    Serial.printf("[phone] %s: not there\n", what);
    return 0;
  }
  return el.char_handle;
}

// Reads characteristic chr of service svc (16-bit ids). len: room in, bytes read out.
bool readChar16(uint16_t svc, uint16_t chr, uint8_t *out, size_t &len) {
  char what[16];
  snprintf(what, sizeof what, "%04X/%04X", svc, chr);
  uint16_t h = findChar(uuid16(svc), uuid16(chr), what);
  if (!h) return false;
  readDone = false;
  if (esp_ble_gattc_read_char(client->getGattcIf(), client->getConnId(), h, ESP_GATT_AUTH_REQ_NONE) != ESP_OK ||
      !waitFor(readDone, 5000)) {
    Serial.printf("[phone] %s: no answer to the read\n", what);
    return false;
  }
  if (readStatus != ESP_GATT_OK) {
    Serial.printf("[phone] %s: read refused (status 0x%02X)\n", what, readStatus);
    return false;
  }
  len = readLen < len ? readLen : len;
  memcpy(out, readBuf, len);
  return true;
}

bool writeAndWait(uint16_t handle, const uint8_t *v, size_t n, bool descriptor) {
  esp_gatt_if_t gif = client->getGattcIf();
  uint16_t cid = client->getConnId();
  writeDone = false;
  esp_err_t e = descriptor ? esp_ble_gattc_write_char_descr(gif, cid, handle, n, (uint8_t *)v, ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NONE)
                           : esp_ble_gattc_write_char(gif, cid, handle, n, (uint8_t *)v, ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NONE);
  return e == ESP_OK && waitFor(writeDone, 5000) && writeStatus == ESP_GATT_OK;
}

// The paired phone's identity address and identity key (IRK), from the stored pairing:
// the address for the page, the key so the scanner can recognise the phone's changing
// private addresses ("Your iPhone" in the Bluetooth, Radar and Finder lists).
void learnIdentity() {
  int n = esp_ble_get_bond_device_num();
  if (n <= 0) return;
  esp_ble_bond_dev_t *list = (esp_ble_bond_dev_t *)malloc(sizeof(esp_ble_bond_dev_t) * n);
  if (list && esp_ble_get_bond_device_list(&n, list) == ESP_OK && n > 0) {
    const esp_ble_bond_dev_t &d = list[n - 1];
    bool pid = d.bond_key.key_mask & ESP_LE_KEY_PID;
    const uint8_t *a = pid ? d.bond_key.pid_key.static_addr : d.bd_addr;
    snprintf(identity, sizeof identity, "%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
    if (pid) bleSetOwnPhone(d.bond_key.pid_key.irk);
    Serial.printf("[phone] identity address %s%s\n", identity, pid ? " (its private addresses will be recognised)" : "");
  }
  free(list);
}

// Now playing: subscribe to the player's name and state and the track's artist and title.
void setupMedia() {
  mediaHandle = 0;
  remoteHandle = findChar(uuid128(AMS_UUID_LE), uuid128(AMS_REMOTE_LE), "AMS remote command");
  uint16_t h = findChar(uuid128(AMS_UUID_LE), uuid128(AMS_ENTITY_UPDATE_LE), "Apple Media Service");
  if (!h) return;
  esp_ble_gattc_register_for_notify(client->getGattcIf(), peer, h);
  esp_gattc_descr_elem_t d;
  uint16_t count = 1;
  if (esp_ble_gattc_get_descr_by_char_handle(client->getGattcIf(), client->getConnId(), h, uuid16(0x2902), &d, &count) !=
          ESP_GATT_OK || !count) {
    Serial.println("[phone] now playing: no notification switch");
    return;
  }
  const uint8_t on[2] = {0x01, 0x00};
  mediaHandle = h;
  const uint8_t player[] = {0, 0, 1}, track[] = {2, 0, 2};  // player: name, playback info; track: artist, title
  bool ok = writeAndWait(d.handle, on, 2, true) && writeAndWait(h, player, sizeof player, false) &&
            writeAndWait(h, track, sizeof track, false);
  Serial.printf("[phone] now playing: %s\n", ok ? "subscribed" : "the phone refused");
  if (!ok) mediaHandle = 0;
}

// Days since 1970-01-01 for a calendar date (no time zone involved).
long daysFromCivil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const long era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097L + (long)doe - 719468L;
}

// The phone's clock (Current Time + Local Time Information) sets the board's clock.
void readClock() {
  uint8_t b[10];
  size_t n = sizeof b;
  if (!readChar16(0x1805, 0x2A2B, b, n) || n < 7) return;
  int year = b[0] | (b[1] << 8);
  if (year < 2024) return;
  long long localS = daysFromCivil(year, b[2], b[3]) * 86400LL + b[4] * 3600 + b[5] * 60 + b[6];
  long tzS = 0;  // the phone's offset from UTC, if it says
  uint8_t t[2];
  size_t tn = sizeof t;
  if (readChar16(0x1805, 0x2A0F, t, tn) && tn >= 2) {
    int8_t zone = (int8_t)t[0];  // 15-minute steps
    uint8_t dst = t[1];          // 15-minute steps, 255 unknown
    if (zone != -128) tzS = zone * 900L + (dst != 255 ? dst * 900L : 0);
  }
  clockSetFrom((localS - tzS) * 1000LL, tzS, "from the iPhone");
  portENTER_CRITICAL(&mux);
  snprintf(info.clock, sizeof info.clock, "%02u:%02u", b[4], b[5]);
  portEXIT_CRITICAL(&mux);
}

bool readBattery() {
  uint8_t level;
  size_t n = 1;
  if (!readChar16(0x180F, 0x2A19, &level, n) || n < 1) return false;
  portENTER_CRITICAL(&mux);
  info.battery = level;
  info.batteryAtMs = millis();
  portEXIT_CRITICAL(&mux);
  Serial.printf("[phone] battery %u%%\n", level);
  return true;
}

volatile bool rereadSoon = false;  // the page asks for a fresh battery reading when it opens

// The link task: talks to the phone without stopping the screen or the buttons
// (each read can take a moment).
void linkTask(void *) {
  uint32_t lastReadMs = 0;
  bool ready = false;  // this connection got through the set-up
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(200));
    if (!connected) ready = false;
    if (connectPending) {
      connectPending = false;
      ready = false;
      setProblem("");
      markLinking(true);
      Serial.println("[phone] the phone connected: opening our side of the link");
      if (!client) client = BLEDevice::createClient();
      // A client on the link the phone opened (Bluedroid reuses it).
      if (!client->connect(BLEAddress(peer)) && !client->connect(BLEAddress(peer), BLE_ADDR_TYPE_RANDOM)) {
        setProblem("couldn't open the link back to the phone");
        Serial.println("[phone] couldn't open the link back to the phone");
        markLinking(false);
        continue;
      }
      // A phone that knows us encrypts the link by itself; a new one gets asked to
      // pair (it shows "Pair"). Asking while the phone is already at it only
      // confuses the stack, so give it 3 s first.
      if (!waitFor(secured, 3000)) {
        Serial.println("[phone] asking the phone to secure the link (pairing)");
        esp_ble_set_encryption(peer, ESP_BLE_SEC_ENCRYPT);
        waitFor(secured, 30000);  // time to tap Pair
      }
      if (!secured) {
        setProblem("not paired: tap Pair on the phone");
        Serial.println("[phone] the link isn't secured (not paired)");
        markLinking(false);
        continue;
      }
      Serial.println("[phone] link secured; waiting for the stack to map the phone's services");
      learnIdentity();
      waitFor(discovered, 20000);
      vTaskDelay(pdMS_TO_TICKS(300));
      if (!connected) continue;
      if (!discovered) {
        setProblem("the phone's services didn't come through");
        Serial.println("[phone] the phone's services didn't come through");
        markLinking(false);
        continue;
      }
      if (!paired) {
        paired = true;
        Preferences p;
        if (p.begin("phone", false)) {
          p.putBool("paired", true);
          p.end();
        }
        pairUntilMs = 0;
        Serial.println("[phone] paired with the iPhone");
      }
      uint8_t m[24];
      size_t mn = sizeof m - 1;
      if (readChar16(0x180A, 0x2A24, m, mn)) {
        m[mn] = 0;
        portENTER_CRITICAL(&mux);
        strlcpy(info.model, (const char *)m, sizeof info.model);
        portEXIT_CRITICAL(&mux);
      }
      bool gotBattery = readBattery();
      if (!gotBattery) setProblem("the phone didn't give its battery level");
      readClock();
      setupMedia();
      markLinking(false);  // got through it: reconnecting by itself is safe
      ready = true;
      lastReadMs = millis();
      Serial.printf("[phone] connected: %s, battery %s\n", info.model[0] ? info.model : "(model unknown)",
                    gotBattery ? "read" : "not readable");
    }
    if (ready && connected && (rereadSoon || millis() - lastReadMs >= REREAD_MS)) {
      rereadSoon = false;
      lastReadMs = millis();
      readBattery();
    }
    static uint32_t lastRssiAsk = 0;
    if (connected && secured && millis() - lastRssiAsk >= (findMode ? 500u : 2000u)) {  // how far the phone is
      lastRssiAsk = millis();
      esp_ble_gap_read_rssi(peer);
    }
    if (wantToggle) {  // play / pause on the phone (Find view): something to listen for
      wantToggle = false;
      const uint8_t toggle = 2;
      bool ok = ready && connected && remoteHandle && writeAndWait(remoteHandle, &toggle, 1, false);
      Serial.printf("[phone] play/pause on the phone: %s\n", ok ? "sent" : "not available");
      if (!ok) setProblem("the phone didn't take play/pause");
    }
  }
}

void advertise(bool fast) {
  BLEAdvertising *adv = server->getAdvertising();
  BLEAdvertisementData data, scanResponse;
  data.setFlags(ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT);
  std::string sol;  // "please let me use ANCS": what makes iOS list the board under Bluetooth
  sol += (char)17;
  sol += (char)0x15;  // 128-bit service solicitation
  sol.append((const char *)ANCS_UUID_LE, 16);
  data.addData(sol);
  scanResponse.setName("HomeWatch");
  adv->setAdvertisementData(data);
  adv->setScanResponseData(scanResponse);
  adv->setMinInterval(fast ? 0x30 : 0x640);  // 30 ms while pairing, 1 s to let a paired phone reconnect
  adv->setMaxInterval(fast ? 0x60 : 0x800);
  adv->start();
  advertising = true;
}

void startLink() {
  if (started) return;
  if (!BLEDevice::getInitialized()) BLEDevice::init("HomeWatch");
  esp_ble_gap_set_device_name("HomeWatch");
  // No BLEDevice::setEncryptionLevel: the library would then ask for encryption the
  // moment our client side opens, while a known phone is already encrypting ("earlier
  // enc was not done"). The link task asks itself, only when the phone hasn't.
  BLEDevice::setSecurityCallbacks(&securityCb);
  BLEDevice::setCustomGattcHandler(onGattc);  // to hear "the phone's services are mapped", reads, notifications
  BLEDevice::setCustomGapHandler(onGap);       // the link's signal strength
  BLEDevice::setMTU(185);                      // room for whole song titles in one notification
  learnIdentity();                             // a paired phone: label it in the lists from the start
  static BLESecurity security;
  security.setAuthenticationMode(ESP_LE_AUTH_REQ_SC_BOND);
  security.setCapability(ESP_IO_CAP_NONE);  // "Just works": the phone asks you to tap Pair
  security.setInitEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
  server = BLEDevice::createServer();
  server->setCallbacks(&serverCb);
  xTaskCreatePinnedToCore(linkTask, "phone", 8192, nullptr, 1, nullptr, 0);
  started = true;
  Serial.printf("[phone] Bluetooth link ready, internal heap free %u\n", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

void stopAdvertising() {
  if (server && advertising) server->getAdvertising()->stop();
  advertising = false;
}

void forgetPhone() {
  int n = esp_ble_get_bond_device_num();
  if (n > 0) {
    esp_ble_bond_dev_t *list = (esp_ble_bond_dev_t *)malloc(sizeof(esp_ble_bond_dev_t) * n);
    if (list && esp_ble_get_bond_device_list(&n, list) == ESP_OK)
      for (int i = 0; i < n; i++) esp_ble_remove_bond_device(list[i].bd_addr);
    free(list);
  }
  if (connected) esp_ble_gap_disconnect(peer);
  stopAdvertising();
  paired = false;
  Preferences p;
  if (p.begin("phone", false)) {
    p.remove("paired");
    p.end();
  }
  portENTER_CRITICAL(&mux);
  info = Info();
  portEXIT_CRITICAL(&mux);
  identity[0] = 0;
  bleSetOwnPhone(nullptr);  // stop labelling it in the lists
  view = VIEW_MAIN;
  findMode = false;
  histCount = 0;
  Serial.println("[phone] forgot the iPhone (removed the pairing)");
}

void line(const char *s, int y, int font, uint16_t color) {
  frame.setTextFont(font);
  frame.setTextColor(color);
  frame.setTextDatum(TL_DATUM);
  drawClipped(s, 8, y, SCREEN_W - 16);
}

// The battery over the last 6 hours, and a rough rate from the last hour.
void drawGraph(uint32_t now, const Info &i) {
  const int gx = 34, gy = 26, gw = SCREEN_W - gx - 8, gh = 100;
  frame.setTextFont(1);
  frame.setTextColor(TFT_DARKGREY);
  frame.setTextDatum(TR_DATUM);
  for (int p = 0; p <= 100; p += 50) {
    int y = gy + gh - gh * p / 100;
    frame.drawFastHLine(gx, y, gw, 0x2104);
    char s[6];
    snprintf(s, sizeof s, "%d%%", p);
    frame.drawString(s, gx - 4, y - 3);
  }
  frame.setTextDatum(TL_DATUM);
  frame.drawString("6 h ago", gx, gy + gh + 4);
  frame.setTextDatum(TR_DATUM);
  frame.drawString("now", gx + gw, gy + gh + 4);
  frame.setTextDatum(TL_DATUM);
  int px = -1, py = -1, n = 0;
  for (int k = 0; k < histCount; k++) {  // oldest first, the newest at the right edge
    int idx = (histNext - histCount + k + HIST_LEN) % HIST_LEN;
    int x = gx + gw - (histCount - 1 - k) * gw / (HIST_LEN - 1);
    if (hist[idx] < 0) {
      px = -1;
      continue;
    }
    int y = gy + gh - gh * hist[idx] / 100;
    uint16_t c = hist[idx] <= 20 ? TFT_ORANGE : TFT_GREEN;
    if (px >= 0) frame.drawLine(px, py, x, y, c);
    frame.fillCircle(x, y, 1, c);
    px = x;
    py = y;
    n++;
  }
  char buf[64];
  if (n < 2) {
    snprintf(buf, sizeof buf, "Collecting: one reading every 5 minutes (%d so far).", n);
  } else {
    // The rate: the newest reading against the one about an hour (12 readings) before.
    int newest = -1, older = -1, steps = 0;
    for (int k = 0; k < histCount && k <= 12; k++) {
      int v = hist[(histNext - 1 - k + HIST_LEN) % HIST_LEN];
      if (v < 0) continue;
      if (newest < 0) newest = v;
      older = v;
      steps = k;
    }
    float perHour = steps ? (newest - older) * 12.0f / steps : 0;
    if (perHour < -0.5f) snprintf(buf, sizeof buf, "Now %d%%, %.0f%%/h: about %.0f h left at this rate.", newest, perHour, newest / -perHour);
    else if (perHour > 0.5f) snprintf(buf, sizeof buf, "Now %d%%, charging %+.0f%%/h: full in about %.1f h.", newest, perHour, (100 - newest) / perHour);
    else snprintf(buf, sizeof buf, "Now %d%%, steady over the last hour.", newest);
  }
  line(buf, gy + gh + 16, 1, TFT_LIGHTGREY);
  drawHints(nullptr, "view");
}

// Hot / cold: the link's signal, twice a second. Walk around: the bar grows as you
// get closer. Hold the bottom button to play / pause the phone's media, to listen for it.
void drawFind(uint32_t now, const Info &i) {
  static float smooth = 0, best = -127, past[8];
  static int pastN = 0;
  static uint32_t pastMs = 0;
  bool fresh = connected && linkRssiMs && now - linkRssiMs < 3000;
  if (!fresh) {
    line("The phone is out of reach.", 30, 4, TFT_ORANGE);
    line("Bluetooth on? Within about 10-30 m?", 62, 2, TFT_LIGHTGREY);
    line("Walk around with the board until it connects again.", 82, 2, TFT_LIGHTGREY);
    drawHints(nullptr, "view");
    return;
  }
  smooth = smooth ? smooth + (linkRssi - smooth) * 0.4f : linkRssi;
  if (smooth > best) best = smooth;
  if (now - pastMs >= 500) {  // a reading every half second, the last 4 s kept
    pastMs = now;
    past[pastN % 8] = smooth;
    pastN++;
  }
  float then = pastN >= 8 ? past[pastN % 8] : smooth;  // 4 s ago
  const char *trend = smooth - then >= 3 ? "warmer" : then - smooth >= 3 ? "colder" : "steady";
  int pct = constrain((int)lroundf((smooth + 95) * 100 / 55), 0, 100);  // -95 dBm empty, -40 dBm full
  uint16_t c = pct >= 70 ? TFT_RED : pct >= 40 ? TFT_ORANGE : TFT_SKYBLUE;
  frame.drawRect(8, 26, SCREEN_W - 16, 34, TFT_LIGHTGREY);
  frame.fillRect(10, 28, (SCREEN_W - 20) * pct / 100, 30, c);
  char buf[64];
  float m = powf(10.0f, (-59.0f - smooth) / 25.0f);
  if (m < 0.7f) snprintf(buf, sizeof buf, "Right here (%d dBm)", (int)lroundf(smooth));
  else snprintf(buf, sizeof buf, "About %.0f m (%d dBm)", m < 1.5f ? 1.0f : m, (int)lroundf(smooth));
  line(buf, 68, 4, TFT_WHITE);
  line(trend, 96, 4, strcmp(trend, "warmer") == 0 ? TFT_RED : strcmp(trend, "colder") == 0 ? TFT_SKYBLUE : TFT_LIGHTGREY);
  snprintf(buf, sizeof buf, "strongest so far %d dBm; hold: play/pause on the phone", (int)lroundf(best));
  line(buf, 126, 1, TFT_DARKGREY);
  if (i.problem[0]) line(i.problem, 138, 1, TFT_ORANGE);
  drawHints(nullptr, "view, hold: sound");
}

void draw(uint32_t now) {
  Info i;
  portENTER_CRITICAL(&mux);
  i = info;
  portEXIT_CRITICAL(&mux);
  frame.fillSprite(TFT_BLACK);
  bool waiting = pairUntilMs && (int32_t)(pairUntilMs - now) > 0;
  const char *state = connected && secured ? "connected" : waiting ? "waiting to pair" : paired ? "not connected" : "not paired";
  drawHeader("iPhone", state, HEADER_COLOR);
  char buf[64];
  if (linkHeld) {
    line("The last connection to the phone crashed", 26, 2, TFT_ORANGE);
    line("the board, so it won't reconnect by itself.", 44, 2, TFT_ORANGE);
    line("Hold the bottom button to try again.", 70, 2, TFT_LIGHTGREY);
    drawHints(nullptr, "hold: retry");
    pushFrame();
    return;
  }
  if (!paired && !waiting) {
    line("Pair your iPhone once:", 26, 2, TFT_WHITE);
    line("1. Hold the bottom button here.", 48, 2, TFT_LIGHTGREY);
    line("2. On the phone: Settings > Bluetooth, tap", 66, 2, TFT_LIGHTGREY);
    line("   HomeWatch (under Other devices), then Pair.", 84, 2, TFT_LIGHTGREY);
    line("Then: its battery, model and clock, no app.", 110, 2, TFT_DARKGREY);
    drawHints(nullptr, "hold: pair");
  } else if (waiting && !(connected && secured)) {
    snprintf(buf, sizeof buf, "Waiting for your iPhone (%lus)...", (unsigned long)((pairUntilMs - now) / 1000));
    line(buf, 26, 2, TFT_WHITE);
    line("On the phone: Settings > Bluetooth, tap", 52, 2, TFT_LIGHTGREY);
    line("HomeWatch under Other devices, then Pair.", 70, 2, TFT_LIGHTGREY);
    if (i.problem[0]) line(i.problem, 100, 2, TFT_ORANGE);
    drawHints(nullptr, "hold: stop");
  } else if (view == VIEW_GRAPH) {
    drawGraph(now, i);
  } else if (view == VIEW_FIND) {
    drawFind(now, i);
  } else {
    if (i.battery >= 0) {
      snprintf(buf, sizeof buf, "%d", i.battery);
      frame.setTextFont(7);  // the big digits (this font has no % sign: that comes next, smaller)
      frame.setTextColor(i.battery <= 20 ? TFT_ORANGE : TFT_GREEN);
      frame.setTextDatum(TL_DATUM);
      int numW = frame.drawString(buf, 8, 22);
      frame.setTextFont(4);
      frame.drawString("%", 8 + numW + 4, 22);
      int w = 140, x = SCREEN_W - w - 10, y = 30;
      frame.drawRect(x, y, w, 30, TFT_LIGHTGREY);
      frame.fillRect(x + w, y + 9, 4, 12, TFT_LIGHTGREY);
      frame.fillRect(x + 2, y + 2, (w - 4) * constrain(i.battery, 0, 100) / 100, 26, i.battery <= 20 ? TFT_ORANGE : TFT_GREEN);
      snprintf(buf, sizeof buf, "battery, read %lus ago", (unsigned long)((now - i.batteryAtMs) / 1000));
      frame.setTextFont(1);
      frame.setTextColor(TFT_DARKGREY);
      frame.drawString(buf, x, y + 36);
    } else {
      line(connected ? "Reading the phone..." : "Paired. Waiting for the phone to come back", 30, 2, TFT_WHITE);
      if (!connected) line("(Bluetooth on, phone nearby).", 48, 2, TFT_LIGHTGREY);
    }
    // The model and how far the phone is: from the link's signal, smoothed. Rough:
    // a hand or a wall in between moves it a lot (about -59 dBm at 1 m, path loss 2.5).
    static float smooth = 0;
    char dist[40] = "";
    if (connected && linkRssiMs && now - linkRssiMs < 6000) {
      smooth = smooth ? smooth + (linkRssi - smooth) * 0.3f : linkRssi;
      float m = powf(10.0f, (-59.0f - smooth) / 25.0f);
      if (m < 0.7f) snprintf(dist, sizeof dist, "right here (%d dBm)", (int)lroundf(smooth));
      else snprintf(dist, sizeof dist, "about %.0f m away (%d dBm)", m < 1.5f ? 1.0f : m, (int)lroundf(smooth));
    }
    snprintf(buf, sizeof buf, "%s%s%s", i.model[0] ? modelName(i.model) : "", i.model[0] && dist[0] ? " | " : "", dist);
    line(buf, 76, 2, TFT_WHITE);
    // Now playing (Apple Media Service).
    if (connected && i.title[0]) {
      snprintf(buf, sizeof buf, "%s %s%s%s", i.playing == 1 ? ">" : "||", i.title, i.artist[0] ? " - " : "", i.artist);
      line(buf, 96, 2, TFT_SKYBLUE);
    } else if (connected) {
      line("Nothing playing", 96, 2, TFT_DARKGREY);
    }
    // AirPods: from their own broadcasts (the nearest pair, close by), in steps of 10 %.
    AirPodsInfo ap;
    if (airpodsNearby(ap, 30000, -75)) {
      char l[8] = "-", r[8] = "-", c[8] = "-";
      if (ap.left >= 0) snprintf(l, sizeof l, "%d%%%s", ap.left, ap.chargingLeft ? "+" : "");
      if (ap.right >= 0) snprintf(r, sizeof r, "%d%%%s", ap.right, ap.chargingRight ? "+" : "");
      if (ap.box >= 0) snprintf(c, sizeof c, "%d%%%s", ap.box, ap.chargingBox ? "+" : "");
      snprintf(buf, sizeof buf, "%s: L %s  R %s  case %s", airpodsModelName(ap.model), l, r, c);
      line(buf, 116, 2, TFT_WHITE);
    }
    if (i.problem[0]) line(i.problem, 138, 1, TFT_ORANGE);
    else if (!connected && i.battery >= 0) line("(last reading: the phone is out of reach)", 138, 1, TFT_DARKGREY);
    else if (identity[0]) {  // its Bluetooth identity; in lists it shows as "Your iPhone"
      snprintf(buf, sizeof buf, "Bluetooth ID %s (\"Your iPhone\" in lists)%s", identity, i.clock[0] ? ", sets the clock" : "");
      line(buf, 138, 1, TFT_DARKGREY);
    }
    drawHints(nullptr, "view, hold: forget");
  }
  pushFrame();
}

void enter() {
  rereadSoon = true;  // a fresh battery reading when the page opens
  bleScanAcquire();   // listening (only) for AirPods' battery broadcasts while the page is open
  dirty = true;
  Serial.printf("[screen] iPhone: %s\n", paired ? (connected ? "connected" : "paired, not connected") : "not paired");
}

void leave() {
  bleScanRelease();
  findMode = false;  // back to a reading every 2 s
}

void tick(uint32_t now, const Input &in) {
  bool waitingNow = pairUntilMs && (int32_t)(pairUntilMs - now) > 0;
  bool views = paired && !linkHeld && !waitingNow;  // the views only make sense with a paired phone
  if (in.lowerShort && views) {
    view = (View)((view + 1) % VIEW_COUNT);
    findMode = view == VIEW_FIND;
    static const char *const NAMES[] = {"phone", "battery graph", "find"};
    Serial.printf("[screen] iPhone: %s view\n", NAMES[view]);
    dirty = true;
  }
  if (in.lowerLong && views && view == VIEW_FIND) {
    wantToggle = true;  // play / pause on the phone: something to listen for
  } else if (in.lowerLong && views && view == VIEW_GRAPH) {
    // nothing on the graph
  } else if (in.lowerLong) {
    bool waiting = waitingNow;
    if (linkHeld) {
      linkHeld = false;  // try the paired phone again
      startLink();
      Serial.println("[phone] trying the paired phone again");
    } else if (paired) {
      forgetPhone();
    } else if (waiting) {
      pairUntilMs = 0;
      stopAdvertising();
      Serial.println("[phone] stopped waiting for a phone");
    } else {
      startLink();
      pairUntilMs = now + PAIR_WINDOW_MS;
      if (!connected) advertise(true);
      Serial.println("[phone] waiting 2 minutes for an iPhone to pair (Settings > Bluetooth > HomeWatch)");
    }
    dirty = true;
  }
  if (dirty || now - drawnMs >= (view == VIEW_FIND ? 250u : 1000u)) {
    dirty = false;
    drawnMs = now;
    draw(now);
  }
}

}  // namespace

// Background: keeps the link to a paired phone (advertising slowly while it's away),
// and ends the pairing window. Costs nothing until a phone has been paired.
void phoneService(uint32_t now) {
  static bool loaded = false;
  if (!loaded) {
    loaded = true;
    Preferences p;
    bool wasLinking = false;
    if (p.begin("phone", false)) {
      paired = p.getBool("paired", false);
      wasLinking = p.getBool("linking", false);
      p.remove("linking");
      p.end();
    }
    if (wasLinking && esp_reset_reason() == ESP_RST_PANIC) {
      linkHeld = true;  // it crashed while talking to the phone: wait to be asked
      Serial.println("[phone] the last connection to the phone crashed the board: not reconnecting until asked");
    }
    if (paired && !linkHeld) startLink();
  }
  if (!started) return;
  // The battery history: the first reading at once, then one every 5 minutes (-1 while the
  // phone is away or the last reading is old).
  if (histCount == 0 ? info.battery >= 0 : now - histAtMs >= HIST_EVERY_MS) {
    histAtMs = now;
    int8_t v = -1;
    portENTER_CRITICAL(&mux);
    if (connected && info.battery >= 0 && now - info.batteryAtMs < 2 * HIST_EVERY_MS) v = info.battery;
    portEXIT_CRITICAL(&mux);
    hist[histNext] = v;
    histNext = (histNext + 1) % HIST_LEN;
    if (histCount < HIST_LEN) histCount++;
  }
  if (pairUntilMs && (int32_t)(pairUntilMs - now) <= 0) {  // the pairing window is over
    pairUntilMs = 0;
    if (!paired) stopAdvertising();
  }
  bool want = !connected && (paired || pairUntilMs);
  if (restartAdvertising) restartAdvertising = false, advertising = false;
  if (want && !advertising) advertise(pairUntilMs != 0);
  if (!want && advertising) stopAdvertising();
}

const Page phonePage = {"iPhone", enter, leave, tick, PAGE_MAIN};
