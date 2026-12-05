#include "backup.h"
#include <Preferences.h>
#include <esp_mac.h>
#include "display.h"
#include "games.h"    // petAgeS
#include "hostlink.h"
#include "seclog.h"
#include "settings.h"  // tzOffsetSeconds

// Board -> companion (printed; the companion keeps these out of board.log):
//   @bakhello {"board","fresh","pet","log","seq"}   on connect
//   @bak      {"board","ns","k","v":hex,"pet"}       a saved blob
//   @baklog   {"board","seq","u","m","s","x"}        a Security log entry
// Companion -> board:
//   @bakinfo {"logSeq", "offer":{"from","when","pet","log"}}   what it has
//   @restore {"ns","k","off","len","v"} chunks, @restorelog {...}, @restoredone {}

namespace {

struct Blob {
  const char *ns, *key;
  bool u32;  // a number (putUInt), not bytes
  uint32_t sentHash;
};
Blob blobs[] = {
    {"homewatch", "s", false, 0},     // Settings
    {"pet", "state", false, 0},       // Sprig
    {"netsec", "known", false, 0},    // My network's trusted access points
    {"games", "rally_won", true, 0},  // game records
    {"games", "rally_lost", true, 0},
    {"games", "star_best", true, 0},
    {"games", "snake_best", true, 0},
    {"games", "brick_best", true, 0},
    {"games", "berry_best", true, 0},
    {"games", "cave_best", true, 0},
    {"games", "stack_best", true, 0},
    {"games", "router_best", true, 0},
    {"safari", "dex", false, 0},       // Radio safari's collection
};
constexpr int BLOB_COUNT = sizeof(blobs) / sizeof(blobs[0]);
constexpr size_t BLOB_MAX = 1024;

enum Mode : uint8_t { M_IDLE, M_WAIT_INFO, M_OFFERED, M_ACTIVE, M_RESTORING };
Mode mode = M_IDLE;
char boardId[18] = "";
uint32_t helloMs = 0, lastSendMs = 0, companionLogSeq = 0, sentLogSeq = 0;
// The offer, for the restore page.
char offerFrom[18] = "";
long long offerWhen = 0;
uint32_t offerPet = 0;
int offerLog = 0;
// Restoring: the blobs as they arrive (hex), written all at once at the end.
char *incoming[BLOB_COUNT] = {};
int restoredLog = 0;

const char *id() {
  if (!boardId[0]) {
    uint8_t m[6];
    esp_read_mac(m, ESP_MAC_WIFI_STA);
    snprintf(boardId, sizeof boardId, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
  }
  return boardId;
}

bool fresh() { return petAgeS() < 1800 && secLogCount() <= 3; }

uint32_t fnv(const uint8_t *p, size_t n) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
  return h ? h : 1;
}

// Reads a blob as bytes (numbers as their 4 bytes); returns its length, 0 if not saved.
size_t readBlob(const Blob &b, uint8_t *out) {
  Preferences p;
  if (!p.begin(b.ns, true)) return 0;
  size_t n = 0;
  if (b.u32) {
    uint32_t v = p.getUInt(b.key, 0xFFFFFFFFu);  // that value = never saved
    if (v != 0xFFFFFFFFu) {
      memcpy(out, &v, 4);
      n = 4;
    }
  } else {
    n = p.getBytesLength(b.key);
    if (n > BLOB_MAX) n = 0;
    if (n) p.getBytes(b.key, out, n);
  }
  p.end();
  return n;
}

void sendBlobs(bool all) {
  static uint8_t buf[BLOB_MAX];
  static char hex[BLOB_MAX * 2 + 1];
  for (auto &b : blobs) {
    size_t n = readBlob(b, buf);
    if (!n) continue;
    uint32_t h = fnv(buf, n);
    if (!all && h == b.sentHash) continue;
    b.sentHash = h;
    for (size_t i = 0; i < n; i++) sprintf(hex + i * 2, "%02x", buf[i]);
    hex[n * 2] = 0;
    Serial.printf("@bak {\"board\":\"%s\",\"ns\":\"%s\",\"k\":\"%s\",\"v\":\"%s\",\"pet\":%lu}\n", id(), b.ns, b.key, hex,
                  (unsigned long)petAgeS());
  }
}

// Security log entries the companion doesn't have yet, a few at a time.
void sendLog(int limit) {
  SecLogEntry e;
  int sent = 0;
  for (int k = secLogCount() - 1; k >= 0 && sent < limit; k--) {  // oldest first
    if (!secLogGet(k, e) || e.seq <= max(companionLogSeq, sentLogSeq)) continue;
    char text[2 * SECLOG_TEXT];
    size_t j = 0;
    for (const char *c = e.text; *c && j < sizeof text - 2; c++) {  // JSON-escape quotes and backslashes
      if (*c == '"' || *c == '\\') text[j++] = '\\';
      text[j++] = *c;
    }
    text[j] = 0;
    Serial.printf("@baklog {\"board\":\"%s\",\"seq\":%lu,\"u\":%lu,\"m\":%u,\"s\":\"%s\",\"x\":\"%s\"}\n", id(),
                  (unsigned long)e.seq, (unsigned long)e.unixS, e.mark, e.src, text);
    sentLogSeq = e.seq;
    sent++;
  }
}

int hexVal(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

void writeRestored() {
  static uint8_t buf[BLOB_MAX];
  for (int i = 0; i < BLOB_COUNT; i++) {
    if (!incoming[i]) continue;
    size_t len = strlen(incoming[i]) / 2;
    if (len > BLOB_MAX) continue;
    bool ok = true;
    for (size_t k = 0; k < len && ok; k++) {
      int hi = hexVal(incoming[i][2 * k]), lo = hexVal(incoming[i][2 * k + 1]);
      ok = hi >= 0 && lo >= 0;
      buf[k] = (uint8_t)(hi << 4 | lo);
    }
    if (!ok) continue;
    Preferences p;
    p.begin(blobs[i].ns, false);
    if (blobs[i].u32 && len == 4) {
      uint32_t v;
      memcpy(&v, buf, 4);
      p.putUInt(blobs[i].key, v);
    } else if (!blobs[i].u32) {
      p.putBytes(blobs[i].key, buf, len);
    }
    p.end();
    Serial.printf("[backup] restored %s/%s (%u bytes)\n", blobs[i].ns, blobs[i].key, (unsigned)len);
  }
}

// ---- the restore page ---------------------------------------------------------------

uint32_t pageDrawnMs = 0;

void drawRestore(uint32_t now) {
  frame.fillSprite(TFT_BLACK);
  drawHeader("Restore from backup?", "", TFT_SKYBLUE);
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);
  char line[96], age[16];
  if (mode == M_RESTORING) {
    frame.setTextColor(TFT_WHITE);
    snprintf(line, sizeof line, "Restoring... %d log entries so far", restoredLog);
    frame.drawString(line, 8, 50);
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString("The board restarts by itself when it's done.", 8, 74);
    pushFrame();
    return;
  }
  frame.setTextColor(TFT_LIGHTGREY);
  frame.drawString("This board looks new. The PC has a backup", 8, 24);
  frame.drawString("of a board (yours, or an earlier one):", 8, 40);
  fmtDuration(age, sizeof age, offerPet);
  frame.setTextColor(TFT_WHITE);
  snprintf(line, sizeof line, "Sprig %s old, %d log entries,", age, offerLog);
  frame.drawString(line, 16, 62);
  time_t w = (time_t)(offerWhen / 1000) + tzOffsetSeconds();
  struct tm tm;
  gmtime_r(&w, &tm);
  char when[24];
  strftime(when, sizeof when, "%d %b %H:%M", &tm);
  snprintf(line, sizeof line, "settings, My network; saved %s", when);
  frame.drawString(line, 16, 78);
  frame.setTextColor(TFT_DARKGREY);
  frame.drawString("Restore: this board takes all of it and restarts.", 8, 102);
  frame.drawString("Start fresh: keep this board new.", 8, 118);
  drawHints("start fresh", "hold: restore");
  pushFrame();
}

void restoreEnter() {
  pageDrawnMs = 0;
  Serial.printf("[screen] Restore from backup? (board %s, Sprig %lus, %d log entries)\n", offerFrom,
                (unsigned long)offerPet, offerLog);
}

void restoreTick(uint32_t now, const Input &in) {
  if (mode == M_OFFERED && in.lowerLong) {
    mode = M_RESTORING;
    restoredLog = 0;
    Serial.printf("@req restore {\"from\":\"%s\"}\n", offerFrom);
    Serial.println("[ui] Restore: restoring the backup");
  } else if (mode == M_OFFERED && in.upperShort) {
    Serial.println("@req bakskip {}");
    Serial.println("[ui] Restore: starting fresh");
    mode = M_ACTIVE;
    lastSendMs = 0;  // send this board's own backup now
    goHome();
    return;
  } else if (mode != M_OFFERED && mode != M_RESTORING) {
    goHome();
    return;
  }
  if (!pageDrawnMs || now - pageDrawnMs >= 500) {
    pageDrawnMs = now ? now : 1;
    drawRestore(now);
  }
}

}  // namespace

const Page restorePage = {"Restore from backup", restoreEnter, [] {}, restoreTick, PAGE_STAY_AWAKE};

void backupOnHello() {
  if (mode == M_RESTORING) return;
  mode = M_WAIT_INFO;
  helloMs = millis();
  companionLogSeq = sentLogSeq = 0;
  for (auto &b : blobs) b.sentHash = 0;
  bool f = fresh();
  SecLogEntry e;
  uint32_t seq = secLogGet(0, e) ? e.seq : 0;
  Serial.printf("@bakhello {\"board\":\"%s\",\"fresh\":%d,\"pet\":%lu,\"log\":%d,\"seq\":%lu}\n", id(), f ? 1 : 0,
                (unsigned long)petAgeS(), secLogCount(), (unsigned long)seq);
}

void backupHandle(const char *kind, JsonDocument &d) {
  if (!strcmp(kind, "info")) {
    companionLogSeq = d["logSeq"] | 0u;
    if (d["offer"].is<JsonObjectConst>() && fresh() && mode != M_RESTORING) {
      printableCopy(offerFrom, sizeof offerFrom, d["offer"]["from"] | "");
      offerWhen = d["offer"]["when"] | 0LL;
      offerPet = d["offer"]["pet"] | 0u;
      offerLog = d["offer"]["log"] | 0;
      mode = M_OFFERED;
      Serial.printf("[backup] the PC offers a backup of board %s\n", offerFrom);
      if (!(currentPage()->flags & PAGE_GAME)) alertOpen(&restorePage);
    } else if (mode != M_RESTORING) {
      mode = M_ACTIVE;
      lastSendMs = 0;
    }
    return;
  }
  if (mode != M_RESTORING) return;  // only asked-for restores are accepted
  if (!strcmp(kind, "blob")) {
    const char *ns = d["ns"] | "", *k = d["k"] | "", *v = d["v"] | "";
    int off = d["off"] | 0, len = d["len"] | 0;
    for (int i = 0; i < BLOB_COUNT; i++) {
      if (strcmp(blobs[i].ns, ns) || strcmp(blobs[i].key, k)) continue;
      if (len <= 0 || len > (int)(BLOB_MAX * 2) || off < 0 || off + (int)strlen(v) > len) return;
      if (!incoming[i]) incoming[i] = (char *)heap_caps_calloc(1, BLOB_MAX * 2 + 1, MALLOC_CAP_SPIRAM);
      if (!incoming[i]) return;
      memcpy(incoming[i] + off, v, strlen(v));
      incoming[i][len] = 0;
    }
  } else if (!strcmp(kind, "log")) {
    char text[SECLOG_TEXT], src[11];
    printableCopy(text, sizeof text, d["x"] | "");
    printableCopy(src, sizeof src, d["s"] | "");
    if (text[0]) secLogAdd(d["m"] | 4, src[0] ? src : "board", d["u"] | 0u, "%s", text);
    restoredLog++;
  } else if (!strcmp(kind, "done")) {
    writeRestored();
    Serial.printf("[backup] restore done (%d log entries): restarting\n", restoredLog);
    Serial.flush();
    delay(300);
    ESP.restart();
  }
}

void backupService(uint32_t now) {
  if (mode == M_WAIT_INFO && now - helloMs > 15000) {  // an older companion that doesn't keep backups
    mode = M_IDLE;
    return;
  }
  if (mode != M_ACTIVE || !hostLinkAlive(now)) return;
  if (lastSendMs && now - lastSendMs < 60000) return;
  bool first = !lastSendMs;
  lastSendMs = now ? now : 1;
  sendBlobs(first);
  sendLog(first ? SECLOG_MAX : 40);
}
