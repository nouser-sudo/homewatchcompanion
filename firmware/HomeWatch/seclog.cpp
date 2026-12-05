#include "seclog.h"
#include <FFat.h>
#include <stdarg.h>
#include <time.h>
#include "display.h"   // fmtDuration
#include "games.h"     // petNotify
#include "settings.h"  // bootCount, tzOffsetSeconds

// One file, /seclog.bin: a header, then SECLOG_MAX fixed-size slots used as a
// ring (entry number seq lives in slot (seq - 1) % SECLOG_MAX). Adding an
// entry rewrites only its slot and the header. The whole ring is also kept in
// PSRAM for the page.

namespace {

constexpr uint32_t MAGIC = 0x474C5748;  // "HWLG"
constexpr uint16_t VERSION = 1;
const char *const PATH = "/seclog.bin";

struct Header {
  uint32_t magic;
  uint16_t version, recSize;
  uint16_t maxRecs, pad;
  uint32_t nextSeq;  // the number the next entry gets
  uint32_t readSeq;  // entries up to this one have been seen on the page
};

SecLogEntry *ring = nullptr;  // SECLOG_MAX slots, in PSRAM
uint32_t nextSeq = 1, readSeq = 0, changes = 0;
volatile bool mountDone = false, mountOk = false;
bool loaded = false, fileOk = false, timeSeen = false;
char status[64] = "";

// Entries that arrive before the flash is ready wait here (usually a second or two).
constexpr int EARLY_MAX = 24;
SecLogEntry *early = nullptr;
int earlyCount = 0;

void mountTask(void *) {
  // First use formats the partition, which can take a few seconds: done here,
  // off the main loop, so the screen keeps going.
  mountOk = FFat.begin(true, "/ffat", 2, "ffat");
  mountDone = true;
  vTaskDelete(nullptr);
}

bool timeKnown(time_t t) { return t > 1700000000; }

SecLogEntry &slot(uint32_t seq) { return ring[(seq - 1) % SECLOG_MAX]; }

void writeHeader(File &f) {
  Header h = {MAGIC, VERSION, (uint16_t)sizeof(SecLogEntry), (uint16_t)SECLOG_MAX, 0, nextSeq, readSeq};
  f.seek(0);
  f.write((const uint8_t *)&h, sizeof h);
}

void writeAll() {
  if (!fileOk) return;
  File f = FFat.open(PATH, "w");
  if (!f) {
    snprintf(status, sizeof status, "can't write the log file: kept until a restart");
    fileOk = false;
    return;
  }
  writeHeader(f);
  f.write((const uint8_t *)ring, sizeof(SecLogEntry) * SECLOG_MAX);
  f.close();
}

void writeOne(uint32_t seq) {  // seq = 0: the header only
  if (!fileOk) return;
  File f = FFat.open(PATH, "r+");
  if (!f) {
    writeAll();
    return;
  }
  if (seq) {
    f.seek(sizeof(Header) + ((seq - 1) % SECLOG_MAX) * sizeof(SecLogEntry));
    f.write((const uint8_t *)&slot(seq), sizeof(SecLogEntry));
  }
  writeHeader(f);
  f.close();
}

void store(const SecLogEntry &in) {
  // Repeats: the same time and text (the companion resends its last week), or
  // the same text from the same source within 10 minutes of each other.
  int n = min<uint32_t>(nextSeq - 1, SECLOG_MAX);
  for (int i = 0; i < n; i++) {
    const SecLogEntry &e = slot(nextSeq - 1 - i);
    if (strcmp(e.text, in.text)) continue;
    if (in.unixS && e.unixS == in.unixS) return;
    bool sameBoot = e.boot == in.boot;
    if (strcmp(e.src, in.src)) continue;
    if (in.unixS && e.unixS && in.unixS - e.unixS < 600) return;
    if (sameBoot && in.uptimeS - e.uptimeS < 600) return;
  }
  SecLogEntry e = in;
  e.seq = nextSeq++;
  slot(e.seq) = e;
  changes++;
  writeOne(e.seq);
  static const char *KIND[] = {"", "ok", "WARNING", "PROBLEM", "note"};
  Serial.printf("[seclog] #%lu %s (%s): %s\n", (unsigned long)e.seq, KIND[e.mark <= 4 ? e.mark : 0], e.src, e.text);
  // Something worrying that just happened (not one replayed from days ago): Sprig gets nervous.
  time_t now = time(nullptr);
  if ((e.mark == 2 || e.mark == 3) && (!e.unixS || !timeKnown(now) || (uint32_t)now - e.unixS < 600)) petNotify(PET_ALARM);
}

void load() {
  loaded = true;
  if (!mountOk) {
    snprintf(status, sizeof status, "flash couldn't be mounted: kept until a restart");
    Serial.printf("[seclog] %s\n", status);
  } else {
    fileOk = true;
    File f = FFat.open(PATH, "r");
    Header h = {};
    bool good = false;
    if (f && f.size() == sizeof(Header) + sizeof(SecLogEntry) * SECLOG_MAX && f.read((uint8_t *)&h, sizeof h) == sizeof h &&
        h.magic == MAGIC && h.version == VERSION && h.recSize == sizeof(SecLogEntry) && h.maxRecs == SECLOG_MAX)
      good = f.read((uint8_t *)ring, sizeof(SecLogEntry) * SECLOG_MAX) == sizeof(SecLogEntry) * SECLOG_MAX;
    if (f) f.close();
    if (good) {
      nextSeq = max<uint32_t>(h.nextSeq, 1);
      readSeq = h.readSeq;
      for (int i = 0; i < SECLOG_MAX; i++) {  // never trust text from flash to be terminated
        ring[i].src[sizeof ring[i].src - 1] = 0;
        ring[i].text[SECLOG_TEXT - 1] = 0;
      }
    } else {
      memset(ring, 0, sizeof(SecLogEntry) * SECLOG_MAX);
      nextSeq = 1;
      readSeq = 0;
      writeAll();
    }
    Serial.printf("[seclog] flash ready: %d entries, %d unread (%lu KB free of %lu KB)\n", secLogCount(),
                  secLogUnread(false), (unsigned long)(FFat.freeBytes() / 1024), (unsigned long)(FFat.totalBytes() / 1024));
  }
  for (int i = 0; i < earlyCount; i++) store(early[i]);
  earlyCount = 0;
}

}  // namespace

bool secLogFlashReady() { return mountDone && mountOk; }

void secLogBegin() {
  ring = (SecLogEntry *)heap_caps_calloc(SECLOG_MAX, sizeof(SecLogEntry), MALLOC_CAP_SPIRAM);
  if (!ring) ring = (SecLogEntry *)calloc(SECLOG_MAX, sizeof(SecLogEntry));
  early = (SecLogEntry *)heap_caps_calloc(EARLY_MAX, sizeof(SecLogEntry), MALLOC_CAP_SPIRAM);
  if (!ring || !early) {
    snprintf(status, sizeof status, "out of memory");
    return;
  }
  xTaskCreatePinnedToCore(mountTask, "seclog", 6144, nullptr, 1, nullptr, 0);
}

void secLogService(uint32_t) {
  if (!ring) return;
  if (!loaded) {
    if (mountDone) load();
    return;
  }
  // The clock just became known (the companion sent it): date this boot's entries.
  if (!timeSeen) {
    time_t t = time(nullptr);
    if (timeKnown(t)) {
      timeSeen = true;
      uint32_t up = millis() / 1000, boot = bootCount();
      bool any = false;
      for (int i = 0; i < SECLOG_MAX; i++)
        if (ring[i].seq && !ring[i].unixS && ring[i].boot == boot) {
          ring[i].unixS = (uint32_t)t - (up - ring[i].uptimeS);
          any = true;
        }
      if (any) writeAll();
    }
  }
}

void secLogAdd(uint8_t mark, const char *src, uint32_t atUnixS, const char *fmt, ...) {
  if (!ring) return;
  SecLogEntry e = {};
  e.mark = mark;
  strlcpy(e.src, src, sizeof e.src);
  va_list args;
  va_start(args, fmt);
  vsnprintf(e.text, sizeof e.text, fmt, args);
  va_end(args);
  e.boot = bootCount();
  e.uptimeS = millis() / 1000;
  time_t now = time(nullptr);
  if (atUnixS) {
    e.unixS = atUnixS;
    if (timeKnown(now) && (uint32_t)now > atUnixS) {  // happened earlier: earlier in this boot, if it was
      uint32_t ago = (uint32_t)now - atUnixS;
      e.uptimeS = ago < e.uptimeS ? e.uptimeS - ago : 0;
    }
  } else if (timeKnown(now)) {
    e.unixS = (uint32_t)now;
  }
  if (!loaded) {
    if (earlyCount < EARLY_MAX) early[earlyCount++] = e;
    return;
  }
  store(e);
}

int secLogCount() { return ring ? (int)min<uint32_t>(nextSeq - 1, SECLOG_MAX) : 0; }

bool secLogGet(int i, SecLogEntry &out) {
  if (!ring || i < 0 || i >= secLogCount()) return false;
  uint32_t seq = nextSeq - 1 - i;
  if (slot(seq).seq != seq) return false;
  out = slot(seq);
  return true;
}

uint32_t secLogChanges() { return changes; }

bool secLogIsUnread(const SecLogEntry &e) { return e.seq > readSeq; }

int secLogUnread(bool importantOnly) {
  int n = 0, count = secLogCount();
  for (int i = 0; i < count; i++) {
    const SecLogEntry &e = slot(nextSeq - 1 - i);
    if (e.seq <= readSeq) break;
    if (!importantOnly || e.mark == 2 || e.mark == 3) n++;
  }
  return n;
}

void secLogMarkRead() {
  if (!ring || readSeq == nextSeq - 1) return;
  readSeq = nextSeq - 1;
  changes++;
  writeOne(0);
}

const char *secLogStatus() { return status; }

void secLogWhen(const SecLogEntry &e, char *out, size_t n) {
  if (!e.unixS) {
    char d[16];
    fmtDuration(d, sizeof d, e.uptimeS);
    snprintf(out, n, "boot %lu +%s", (unsigned long)e.boot, d);
    return;
  }
  time_t local = (time_t)e.unixS + tzOffsetSeconds();
  time_t now = time(nullptr);
  struct tm tm;
  gmtime_r(&local, &tm);
  bool thisWeek = timeKnown(now) && now + tzOffsetSeconds() - local < 6 * 86400L && now + 60 >= (time_t)e.unixS;
  strftime(out, n, thisWeek ? "%a %H:%M" : "%d %b %H:%M", &tm);
}
