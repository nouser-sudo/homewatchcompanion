#pragma once
// Network security tools.
//
// Section "Security": PASSIVE, like the scanners. The board only listens;
// the PC checks only read its own settings.
//   myNetPage     "My network"    your WiFi's security as broadcast, twins and lookalikes (page_mynet.cpp)
//   attackPage    "Attack watch"  floods of WiFi disconnect frames and Bluetooth pop-up spam (page_deauth.cpp, page_btspam.cpp)
//   probePage     "Leak watch"    what nearby devices give away: WiFi network names they call out for, Bluetooth names and fixed addresses (page_probes.cpp)
//   pcSecPage     "PC security"   firewall, antivirus, updates, router and DNS checks, Windows
//                                 hardening, saved WiFi, IPv6 router, new devices (page_pcsec.cpp)
// Also in "Security", run on request by the companion: they only talk to
// public sites (like a browser), so they're fine on any network (page_active.cpp).
//   tamperPage    "Tampering check"    is this network interfering? HTTPS decrypted? DNS answers real? hosts file?
//   exposePage    "Internet exposure"  what Shodan has seen open on this network's internet address (and IPv6)
//   vpnPage       "VPN check"          what goes through your VPN, and does IPv6 or DNS leak around it?
//
// Section "Active scans": tools that SEND traffic. Kept apart on purpose. They
// run on the PC's network, only once you've confirmed on the board that it's
// yours (the companion enforces it).
//   lanPage       "LAN devices"      every device on the network, with names and types (page_lan.cpp)
//   routerPage    "Router openings"  ports the router opened to the internet via UPnP (page_active.cpp)
//   portsPage     "Open ports"       risky ports answering on each device, and what they run (page_active.cpp)
//   guestPage     "Guest network"    from the guest WiFi, can your other devices be reached? (page_active.cpp)
//   karmaPage     "Fake hotspots"    the BOARD asks for a made-up network name: does a fake
//                                    access point answer? (page_karma.cpp)

#include "pages.h"

extern const Page myNetPage, attackPage, probePage, pcSecPage, tamperPage, exposePage, vpnPage;
// "Security log": everything worth knowing later, kept in flash (page_seclog.cpp, seclog.h).
extern const Page secLogPage;
// "Hidden cameras": listen-only signs of WiFi cameras nearby (page_cameras.cpp).
extern const Page camerasPage;
// Finder hands the listener back (it acquires it for Hidden cameras first):
// the next enter goes straight to the pick list, with what was heard kept.
void camerasResume();
// "Connections": which programs on the PC talk to the internet, and what's new (page_pchealth.cpp).
extern const Page connsPage;
// Bluetooth spam: floods of fake pair-me pop-ups (page_btspam.cpp). btSpamService() watches in the background;
// Attack watch shows it (btSpamDrawSection: y to y + 54).
void btSpamService(uint32_t nowMs);
bool btSpamAttack();
void btSpamResetCounts();  // the "since the page opened" counts
void btSpamDrawSection(int y, uint32_t nowMs);
void btSpamLog();
// Show the log as "While you were away" (wakes the screen).
void secLogOpenAway();
// True once right after the "While you were away" view was closed (the home menu then
// starts at its top instead of on the Security log).
bool secLogLeftAway();
extern const Page lanPage, routerPage, portsPage, guestPage, karmaPage;

// Your network(s): the SSID from homewatch_config.h and the network the PC is
// on. True if this access point broadcasts one of them and is one you trust
// (learned on the My network page). Used to mark "yours" on the other pages.
bool netsecIsMyAp(const uint8_t bssid[6]);
bool netsecIsMySsid(const char *ssid);
