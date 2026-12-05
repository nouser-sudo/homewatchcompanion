#pragma once
// Setup pack: a copy of the whole HomeWatch project kept in the board's flash
// (the "ffat" partition, beside the Security log), so a new PC can copy it off
// the board over USB and set itself up. It holds the files of the project's
// last commit (firmware source, the PC companion, tools, README, SETUP.md,
// CLAUDE.md) and its git history as a bundle.
// No passwords: homewatch_config.h (the WiFi password) is never in it.
//
// The PC that builds the firmware uploads it (tools\hw.ps1 pack, and after
// every flash when the commit changed):
//   @packbegin {"size","sha","commit","date"}   -> @packack {"n":0}
//   @packput {"n","d":base64 of <= 300 bytes}   -> @packack {"n": the next it wants}
//   @packend {}                                 -> @packdone {"ok":1|0,"why"}
// A new PC reads it with plain-text commands (anything that can open the
// serial port can, at 115200 baud, lines ending in "\n"):
//   pack          what's here and how to copy it
//   pack info     @packinfo {"size","sha","commit","date","lines"}
//   pack get [n]  the file as "@pack <i> <base64 of 3072 bytes>" lines from line n,
//                 between "@pack begin <size> <sha256> <lines>" and "@pack end"
//   pack script   a PowerShell script that copies and unpacks it
// While no companion is talking to the board it says so every 15 s, so a
// program that opens the port sees how to start.

#include <Arduino.h>
#include <ArduinoJson.h>

void packHandle(const char *kind, JsonDocument &d);  // "begin" / "put" / "end" from the PC
void packCommand(const char *arg);                   // the "pack ..." serial commands (arg may be nullptr)
void packService(uint32_t nowMs);                    // streams "pack get"; the hint when no companion is around
