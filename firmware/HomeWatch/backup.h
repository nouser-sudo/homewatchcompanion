#pragma once
// A copy of the board's own saved state on the PC, kept by the companion
// (board-backup.json, per board), and putting it back on a new or wiped board.
//   what: Settings, Sprig, My network's trusted access points, game records,
//         and the Security log.
//   when: on connect, then whatever changed, at most once a minute.
// A fresh board (Sprig just planted, nothing logged) that the companion has a
// richer backup for shows "Restore from backup?" (restorePage): restoring
// writes it all and restarts the board; "start fresh" keeps it new.

#include <Arduino.h>
#include <ArduinoJson.h>
#include "pages.h"

void backupOnHello();                                   // the companion connected: introduce this board
void backupHandle(const char *kind, JsonDocument &d);  // "info", "blob", "log", "done" from the companion
void backupService(uint32_t nowMs);                     // every loop: sends what changed
extern const Page restorePage;
