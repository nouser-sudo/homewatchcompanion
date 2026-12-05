#pragma once
// Signs of a WiFi camera (page_cameras.cpp), shared with the Radar's Cameras filter.

#include "sniff.h"

// The camera company that registered this hardware address (camera_ouis.h), or nullptr.
const char *cameraMaker(const uint8_t mac[6]);
// Named like a camera's own hotspot (IPCAM, V380, "MV" + a long number...).
bool cameraLikeName(const char *ssid);
// Uploads steadily, the way a camera streams video; the rate goes to *kbps
// (may be nullptr). Never true for a made-up (randomized) address: those are
// phones and laptops.
bool cameraStreams(const Station &s, uint32_t *kbps);
