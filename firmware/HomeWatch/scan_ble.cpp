#include "scan_ble.h"
#include <BLEDevice.h>
#include <BLEScan.h>
#include <algorithm>
#include "settings.h"
#include "mbedtls/aes.h"  // recognising the paired iPhone's private addresses
void printableCopy(char *out, size_t outSize, const char *s);  // display.cpp (no TFT headers here)

namespace {

constexpr uint32_t KEEP_MS = 120000;  // forget a device two minutes after it was last heard

BleInfo table[BLE_MAX_DEVICES];
int count = 0;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;  // the callback runs in the Bluetooth task
volatile uint32_t adverts = 0;
int users = 0;
bool started = false, scanning = false;
BLEScan *scanner = nullptr;

// New addresses per kind of pair-me pop-up (BlePopup), for the spam detector.
volatile uint32_t popupNew[POPUP_KINDS] = {};

AirPodsInfo airpods = {};  // the strongest recent one (under mux)

// ---- recognising the paired iPhone ----
// A phone broadcasts a "resolvable private address" that changes every ~15 minutes:
// its top half is random, its bottom half a hash of that random part made with the
// phone's identity key (IRK), which the phone gave the board when it paired. The
// Bluetooth "ah" function: AES-128 with the IRK over the random part, last 3 bytes.
mbedtls_aes_context ownAes[2];  // the IRK both ways round (stored least significant byte first)
volatile bool haveOwn = false;

bool isOwnPhone(const uint8_t a[6]) {  // a: most significant byte first, as printed
  if (!haveOwn || (a[0] & 0xC0) != 0x40) return false;  // only resolvable private addresses
  uint8_t in[16] = {0}, out[16];
  in[13] = a[0];
  in[14] = a[1];
  in[15] = a[2];
  for (int k = 0; k < 2; k++) {
    mbedtls_aes_crypt_ecb(&ownAes[k], MBEDTLS_AES_ENCRYPT, in, out);
    if (out[13] == a[3] && out[14] == a[4] && out[15] == a[5]) return true;
  }
  return false;
}

// Apple "proximity pairing" (manufacturer data 0x004C, type 0x07, length 0x19), as
// AirPods broadcast it. m points at the type byte. Decoded the way the open-source
// AirPods battery apps do: battery nibbles 0-10 (x10 %), 15 = not known; one status
// bit says which bud is the left one.
void noteAirPods(const uint8_t *m, size_t n, int8_t rssi) {
  if (n < 8 || m[0] != 0x07 || m[1] < 0x19) return;
  uint16_t model = (m[3] << 8) | m[4];
  bool flip = ((m[5] >> 4) & 0x02) == 0;
  int a = flip ? m[6] >> 4 : m[6] & 0x0F, b = flip ? m[6] & 0x0F : m[6] >> 4;
  int box = m[7] & 0x0F, chg = m[7] >> 4;
  auto pct = [](int v) { return (int8_t)(v <= 10 ? v * 10 : -1); };
  uint32_t now = millis();
  portENTER_CRITICAL(&mux);
  if (now - airpods.lastMs > 5000 || rssi >= airpods.rssi - 3) {  // keep the strongest (the nearest pair)
    airpods.model = model;
    airpods.left = pct(a);
    airpods.right = pct(b);
    airpods.box = pct(box);
    airpods.chargingLeft = chg & (flip ? 0x02 : 0x01);
    airpods.chargingRight = chg & (flip ? 0x01 : 0x02);
    airpods.chargingBox = chg & 0x04;
    airpods.rssi = rssi;
    airpods.lastMs = now ? now : 1;
  }
  portEXIT_CRITICAL(&mux);
}

// Finds Apple proximity-pairing data in an advert payload.
void findAirPods(const uint8_t *p, size_t len, int8_t rssi) {
  for (size_t i = 0; i + 1 < len;) {
    uint8_t l = p[i];
    if (l == 0 || i + 1 + l > len) break;
    if (p[i + 1] == 0xFF && l >= 3 + 8 && p[i + 2] == 0x4C && p[i + 3] == 0x00 && p[i + 4] == 0x07)
      noteAirPods(p + i + 4, l - 3, rssi);
    i += 1 + l;
  }
}

// Reads the advertisement's AD structures: [length][type][data...]. popup:
// which kind of "pair with me" pop-up it asks phones and PCs to show.
void parse(const uint8_t *p, size_t len, char *name, size_t nameLen, uint16_t &company, TrackerKind &tracker,
           uint8_t &popup) {
  for (size_t i = 0; i + 1 < len;) {
    uint8_t l = p[i];
    if (l == 0 || i + 1 + l > len) break;
    uint8_t type = p[i + 1];
    const uint8_t *d = p + i + 2;
    size_t dl = l - 1;
    switch (type) {
      case 0x08:  // shortened name
      case 0x09: {  // complete name
        // UTF-8: "Sam’s AirPods" keeps its apostrophe (printableCopy), other
        // non-ASCII letters become '?'.
        char raw[32];
        size_t n = min(dl, sizeof raw - 1);
        memcpy(raw, d, n);
        raw[n] = 0;
        printableCopy(name, nameLen, raw);
        break;
      }
      case 0xFF:  // manufacturer data: 2-byte company id first
        if (dl >= 2) {
          company = d[0] | (d[1] << 8);
          // Apple "offline finding" frames are the Find My network. A long one
          // (length byte 0x19) is sent while the item is away from its owner.
          if (company == 0x004C && dl >= 4 && d[2] == 0x12)
            tracker = d[3] >= 0x19 ? TRACKER_FINDMY_SEPARATED : TRACKER_FINDMY;
          // Pop-up requests: Apple proximity pairing (AirPods) and nearby action
          // (set up a new device), Samsung's Easy Setup, Microsoft's Swift Pair.
          if (company == 0x004C && dl >= 3 && (d[2] == 0x07 || d[2] == 0x0F)) popup = POPUP_APPLE;
          else if (company == 0x0075 && dl >= 3 && d[2] == 0x42) popup = POPUP_SAMSUNG;
          else if (company == 0x0006 && dl >= 3 && d[2] == 0x03) popup = POPUP_WINDOWS;
        }
        break;
      case 0x16:  // service data, 16-bit UUID
        if (dl >= 2) {
          uint16_t uuid = d[0] | (d[1] << 8);
          if (uuid == 0xFE2C) popup = POPUP_ANDROID;  // Google Fast Pair
          if (uuid == 0xFD5A) tracker = TRACKER_SMARTTAG;
          else if (uuid == 0xFEED || uuid == 0xFEEC) tracker = TRACKER_TILE;
          else if (uuid == 0xFEAA && dl >= 3 && (d[2] == 0x40 || d[2] == 0x41)) tracker = TRACKER_GOOGLE;
        }
        break;
      case 0x02:  // 16-bit service UUID lists
      case 0x03:
        for (size_t k = 0; k + 1 < dl; k += 2) {
          uint16_t uuid = d[k] | (d[k + 1] << 8);
          if (uuid == 0xFEED || uuid == 0xFEEC) tracker = TRACKER_TILE;
          else if (uuid == 0xFD5A) tracker = TRACKER_SMARTTAG;
        }
        break;
    }
    i += 1 + l;
  }
}

class Callback : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice d) override {
    char name[24] = "";
    uint16_t company = 0xFFFF;
    TrackerKind tracker = TRACKER_NONE;
    uint8_t popup = POPUP_NONE;
    parse(d.getPayload(), d.getPayloadLength(), name, sizeof name, company, tracker, popup);
    BLEAddress a = d.getAddress();
    uint8_t addr[6];
    memcpy(addr, *a.getNative(), 6);
    int8_t rssi = d.getRSSI();
    if (popup == POPUP_APPLE) findAirPods(d.getPayload(), d.getPayloadLength(), rssi);
    bool own = isOwnPhone(addr);  // before the critical section: AES may wait for the hardware
    uint32_t now = millis();
    portENTER_CRITICAL(&mux);
    int k = 0;
    while (k < count && memcmp(table[k].addr, addr, 6)) k++;
    if (k == count) {
      if (count < BLE_MAX_DEVICES) count++;
      else {  // full: replace the one heard longest ago
        k = 0;
        for (int j = 1; j < count; j++)
          if (table[j].lastSeenMs < table[k].lastSeenMs) k = j;
      }
      BleInfo &e = table[k];
      memcpy(e.addr, addr, 6);
      e.name[0] = 0;
      e.company = 0xFFFF;
      e.tracker = TRACKER_NONE;
      e.firstSeenMs = now;
      e.adverts = 0;
      e.rssiAvg = rssi;
      if (popup != POPUP_NONE) popupNew[popup] = popupNew[popup] + 1;  // a device not heard before asking for a pop-up
    }
    BleInfo &e = table[k];
    e.addrType = d.getAddressType();
    if (name[0]) strlcpy(e.name, name, sizeof e.name);
    if (company != 0xFFFF) e.company = company;
    if (tracker != TRACKER_NONE) e.tracker = tracker;
    if (e.adverts == 0) e.ownPhone = own;
    e.rssi = rssi;
    e.rssiAvg += (rssi - e.rssiAvg) * 0.3f;  // smooth the jumpy readings a little
    e.lastSeenMs = now;
    e.adverts++;
    adverts++;
    portEXIT_CRITICAL(&mux);
  }
} callback;

void onScanEnded(BLEScanResults) { scanning = false; }  // shouldn't happen with duration 0

}  // namespace

void bleSetOwnPhone(const uint8_t irk[16]) {
  if (!irk) {  // forgotten
    haveOwn = false;
    return;
  }
  uint8_t be[16];
  for (int i = 0; i < 16; i++) be[i] = irk[15 - i];
  haveOwn = false;
  mbedtls_aes_init(&ownAes[0]);
  mbedtls_aes_setkey_enc(&ownAes[0], be, 128);
  mbedtls_aes_init(&ownAes[1]);
  mbedtls_aes_setkey_enc(&ownAes[1], irk, 128);
  haveOwn = true;
  portENTER_CRITICAL(&mux);  // devices already listed get looked at again as they're heard
  for (int k = 0; k < count; k++) table[k].adverts = 0;
  portEXIT_CRITICAL(&mux);
}

bool airpodsNearby(AirPodsInfo &out, uint32_t maxAgeMs, int minRssi) {
  portENTER_CRITICAL(&mux);
  out = airpods;
  portEXIT_CRITICAL(&mux);
  return out.lastMs && millis() - out.lastMs <= maxAgeMs && out.rssi >= minRssi;
}

const char *airpodsModelName(uint16_t model) {
  switch (model) {
    case 0x0220: return "AirPods";
    case 0x0F20: return "AirPods (2nd)";
    case 0x1320: return "AirPods (3rd)";
    case 0x0E20: return "AirPods Pro";
    case 0x1420: return "AirPods Pro 2";
    case 0x2420: return "AirPods Pro 2";
    case 0x0A20: return "AirPods Max";
    case 0x0B20: return "Powerbeats Pro";
    case 0x1220: return "Beats Fit Pro";
    case 0x1120: return "Beats Studio Buds";
    default: return "AirPods";
  }
}

void bleScanAcquire() { users++; }
void bleScanRelease() {
  if (users > 0) users--;
}
bool bleScanRunning() { return users > 0; }
uint32_t bleScanAdverts() { return adverts; }
uint32_t blePopupNew(BlePopup kind) { return kind < POPUP_KINDS ? popupNew[kind] : 0; }

void bleScanService(uint32_t now) {
  if (users > 0 && !scanning) {
    if (!started) {
      BLEDevice::init("");  // starts the BLE stack; we never advertise or connect
      scanner = BLEDevice::getScan();
      scanner->setAdvertisedDeviceCallbacks(&callback, true /*every advert*/, false /*we parse ourselves*/);
      scanner->setActiveScan(false);  // passive: never send scan requests
      scanner->setInterval(100);
      scanner->setWindow(90);
      started = true;
      Serial.printf("[ble] BLE stack started, internal heap free %u\n", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    }
    scanning = scanner->start(0, onScanEnded, false);  // 0 = keep scanning until stopped
  } else if (users <= 0 && scanning) {
    scanner->stop();
    scanning = false;
  }
  // Forget devices not heard for a while.
  static uint32_t lastPrune = 0;
  if (now - lastPrune > 5000) {
    lastPrune = now;
    portENTER_CRITICAL(&mux);
    int kept = 0;
    for (int k = 0; k < count; k++)
      if ((int32_t)(now - table[k].lastSeenMs) <= (int32_t)KEEP_MS) table[kept++] = table[k];
    count = kept;
    portEXIT_CRITICAL(&mux);
  }
}

int bleScanSnapshot(BleInfo *out, int max, uint32_t maxAgeMs, bool filtered) {
  uint32_t now = millis();
  int floor = minSignalDbm(), n = 0;
  portENTER_CRITICAL(&mux);
  for (int k = 0; k < count && n < max; k++) {
    const BleInfo &e = table[k];
    // Signed: the Bluetooth task may stamp lastSeenMs a moment after we read the clock.
    if ((int32_t)(now - e.lastSeenMs) > (int32_t)maxAgeMs || (filtered && e.rssiAvg < floor)) continue;
    out[n++] = e;
  }
  portEXIT_CRITICAL(&mux);
  std::sort(out, out + n, [](const BleInfo &a, const BleInfo &b) { return a.rssiAvg > b.rssiAvg; });
  return n;
}

bool bleScanFind(const uint8_t addr[6], BleInfo &out) {
  bool found = false;
  portENTER_CRITICAL(&mux);
  for (int k = 0; k < count; k++)
    if (!memcmp(table[k].addr, addr, 6)) {
      out = table[k];
      found = true;
      break;
    }
  portEXIT_CRITICAL(&mux);
  return found;
}

const char *bleMakerName(uint16_t id) {
  switch (id) {
    case 0x004C: return "Apple";
    case 0x0006: return "Microsoft";
    case 0x0075: return "Samsung";
    case 0x00E0: return "Google";
    case 0x0087: return "Garmin";
    case 0x0171: return "Amazon";
    case 0x02E5: return "Espressif";
    case 0x0157: return "Huami";
    case 0x038F: return "Xiaomi";
    case 0x0059: return "Nordic";
    default: return nullptr;
  }
}

const char *trackerName(TrackerKind k) {
  switch (k) {
    case TRACKER_FINDMY: return "Find My (near owner)";
    case TRACKER_FINDMY_SEPARATED: return "Find My, away from owner";
    case TRACKER_TILE: return "Tile";
    case TRACKER_SMARTTAG: return "Samsung SmartTag";
    case TRACKER_GOOGLE: return "Google Find My";
    default: return "";
  }
}

void fmtAddr(char *out, size_t n, const uint8_t a[6]) {
  snprintf(out, n, "%02x:%02x:%02x:%02x:%02x:%02x", a[0], a[1], a[2], a[3], a[4], a[5]);
}
