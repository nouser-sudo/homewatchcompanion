#pragma once
// The Security log: things worth knowing later, kept in the board's flash (the
// 9.9 MB "ffat" partition, shared only with the setup pack), so they survive restarts
// and being unplugged.
//   from the companion ("@event" lines): new devices on your network, router /
//     DNS / IPv6 router changes, internet outages, what appeared on the PC
//     (devices that can type, startup programs, admins, root certificates...).
//     It sends the last week's again on every connect; repeats are dropped.
//   from the board itself: deauth floods, trackers following you, evil twins,
//     fake hotspots, hidden cameras, restarts after a crash.
// Shown on the Security log page (page_seclog.cpp), which also opens by itself
// with "While you were away" when there's something new you haven't seen.

#include <Arduino.h>

constexpr int SECLOG_MAX = 300;         // entries kept; the oldest goes first
constexpr size_t SECLOG_TEXT = 152;     // characters per entry, with the terminating 0

struct SecLogEntry {
  uint32_t seq;      // 1, 2, 3... over the board's life (0 = empty slot)
  uint32_t unixS;    // when (UTC); 0 = the clock wasn't known then
  uint32_t boot;     // the boot it was added in (bootCount())
  uint32_t uptimeS;  // seconds after that boot
  uint8_t mark;      // report.h's Mark: 1 ok, 2 warning, 3 problem, 4 note
  char src[11];      // where from: "internet", "pc", "network", "deauth", "trackers", ...
  char text[SECLOG_TEXT];
};

void secLogBegin();                // call once in setup(): mounts the flash in the background
bool secLogFlashReady();           // the "ffat" partition is mounted (the setup pack, pack.h, lives there too)
void secLogService(uint32_t nowMs);  // call every loop: loads / saves once the flash is ready

// Adds an entry. atUnixS = when it happened (UTC seconds), 0 = now. The same
// text at the same time is only kept once; so is the same text within 10
// minutes when the time is "now" (a page that keeps finding the same thing).
void secLogAdd(uint8_t mark, const char *src, uint32_t atUnixS, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));

int secLogCount();
bool secLogGet(int i, SecLogEntry &out);  // i = 0 is the newest
uint32_t secLogChanges();                 // goes up with every entry added
// Entries added since you last looked at the log; important = warnings and problems only.
int secLogUnread(bool importantOnly);
bool secLogIsUnread(const SecLogEntry &e);
void secLogMarkRead();
const char *secLogStatus();  // "" when the flash works, else what's wrong (entries then only last until a restart)
// "Thu 14:02" (this week), "3 Dec 14:02" (older), or "boot 41 +2h 10m" when the clock wasn't known.
void secLogWhen(const SecLogEntry &e, char *out, size_t n);
