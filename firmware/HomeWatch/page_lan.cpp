// LAN devices (ACTIVE SCAN): every device on the PC's network. The PC
// companion pings each address of its subnet (the /24 around it at most),
// reads which ones answered and their hardware addresses, and asks devices to
// announce their names and types (mDNS and SSDP, like phones and TVs do), so
// rows read "Living Room TV, Chromecast". Devices it has never seen on that
// network before are marked NEW.
//
// Scanning sends traffic to every address, so it only runs on a network you
// confirm is yours: the first scan of a network asks you to hold the button a
// second time, and the companion then remembers that network (by its router's
// hardware address) and refuses any other. Never scan networks you don't own.
//
// After the device pages come advice pages (the companion's "lanx" findings):
// smart gadgets sharing the network with your PCs, and whether a second
// device hands out addresses (a rogue router). Whole findings only per page.
//   lower tap: next page     hold: scan (on a new network: hold again to confirm)

#include "security_pages.h"
#include "display.h"
#include "hostlink.h"
#include "report.h"

namespace {

constexpr int VISIBLE = 6, ROW_H = 21, ROW_Y = 40;
int first = 0;
int advFirst = -1;  // -1: device pages; else the advice page starting at this line
uint32_t lastDrawMs = 0, confirmUntil = 0, advBuilt = 0;
Report adv;

inline uint16_t rgb565(int r, int g, int b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }

bool resultsForThisNet() {
  const LanScan &l = lanScan();
  return l.count && !strcmp(l.key, pcNet().key);
}

// The advice for this network, rebuilt when new findings arrive; false if none.
bool haveAdvice() {
  const ActiveFindings &x = activeFindings("lanx");
  if (strcmp(x.state, "done") || !x.count || strcmp(x.key, pcNet().key)) return false;
  if (advBuilt != x.updatedMs) {
    advBuilt = x.updatedMs;
    reportClear(adv);
    for (int i = 0; i < x.count; i++) reportAdd(adv, (Mark)constrain(x.mark[i], 1, 4), "%s", x.line[i]);
    if (advFirst >= adv.count) advFirst = 0;
  }
  return adv.count > 0;
}

void drawAdvice() {
  char right[24];
  uint16_t color = TFT_GREEN;
  if (adv.bad) snprintf(right, sizeof right, "advice: %d problem%s", adv.bad, adv.bad == 1 ? "" : "s"), color = TFT_RED;
  else if (adv.warn) snprintf(right, sizeof right, "advice: %d warning%s", adv.warn, adv.warn == 1 ? "" : "s"), color = TFT_ORANGE;
  else snprintf(right, sizeof right, "advice: all good");
  adv.first = advFirst;
  reportDraw(adv, "LAN devices", right, color, nullptr, "next, hold: rescan");
}

void draw(uint32_t now) {
  const PcNet &n = pcNet();
  const LanScan &l = lanScan();
  bool here = resultsForThisNet();
  bool advice = here && haveAdvice();
  if (advice && advFirst >= 0 && (int32_t)(confirmUntil - now) <= 0) return drawAdvice();
  frame.fillSprite(TFT_BLACK);
  char right[32] = "";
  if (here) snprintf(right, sizeof right, "%d devices, %d new", l.count, l.newCount);
  drawHeader("LAN devices", right, rgb565(200, 60, 160));
  frame.setTextFont(2);
  frame.setTextDatum(TL_DATUM);

  // Which network, and whether it's confirmed as yours.
  char line[96];
  if (!n.valid) snprintf(line, sizeof line, hostLinkAlive(now) ? "Waiting for the PC's network..." : "No data from the PC companion");
  else
    snprintf(line, sizeof line, "%s  %s/%d  router %s%s", n.ssid[0] ? n.ssid : "wired", n.ip, n.prefix, n.gw,
             n.trusted ? "  (yours)" : "");
  frame.setTextColor(n.trusted ? TFT_GREENYELLOW : TFT_LIGHTGREY);
  drawClipped(line, 4, 20, SCREEN_W - 8);

  // A request the PC never answered doesn't count for long: 10 s without an
  // answer, or 2 minutes without a result, and it's over.
  bool pending = !strcmp(l.state, "scanning") || !strcmp(l.state, "asked") || !strcmp(l.state, "receiving");
  bool scanning = pending && (now - l.updatedMs) < (!strcmp(l.state, "asked") ? 10000u : 120000u);
  bool unanswered = pending && !scanning;
  if ((int32_t)(confirmUntil - now) > 0) {  // second step of the first scan of a network
    frame.fillRoundRect(6, 42, SCREEN_W - 12, 86, 6, rgb565(90, 20, 70));
    frame.setTextColor(TFT_WHITE);
    snprintf(line, sizeof line, "Is \"%s\" YOUR network?", n.ssid[0] ? n.ssid : n.gw);
    drawClipped(line, 14, 48, SCREEN_W - 28);
    frame.setTextColor(TFT_LIGHTGREY);
    frame.drawString("This scan pings every address on it.", 14, 68);
    frame.drawString("Only scan networks you own.", 14, 86);
    frame.setTextColor(TFT_YELLOW);
    snprintf(line, sizeof line, "Hold the lower button again to confirm (%lus)", (unsigned long)((confirmUntil - now) / 1000 + 1));
    drawClipped(line, 14, 106, SCREEN_W - 28);
  } else if (scanning) {
    frame.setTextColor(TFT_YELLOW);
    snprintf(line, sizeof line, "%s%s", l.text[0] ? l.text : "Scanning", &"..."[3 - (now / 400) % 4]);
    frame.drawString(line, 6, 46);
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString("Pinging every address; this takes about 10 s.", 6, 64);
  } else if (!here) {
    frame.setTextColor(TFT_LIGHTGREY);
    if (!strcmp(l.state, "error") || !strcmp(l.state, "untrusted") || unanswered) {
      frame.setTextColor(TFT_ORANGE);
      drawClipped(unanswered ? (hostLinkAlive(now) ? "The PC didn't answer. Hold to try again." : "No answer: is the PC companion running?")
                             : l.text,
                  6, 46, SCREEN_W - 12);
      frame.setTextColor(TFT_LIGHTGREY);
    }
    frame.drawString("ACTIVE scan: finds every device on this", 6, 66);
    frame.drawString("network by pinging each address.", 6, 82);
    frame.setTextColor(TFT_DARKGREY);
    frame.drawString(n.trusted ? "Hold the lower button to scan." : "Only on your own network: hold the lower", 6, 104);
    if (!n.trusted) frame.drawString("button, then confirm it's yours.", 6, 120);
  } else {
    for (int i = 0; i < VISIBLE && first + i < l.count; i++) {
      const LanDevice &d = l.dev[first + i];
      int y = ROW_Y + i * ROW_H;
      int x = 6;
      if (d.isNew) {  // NEW chip
        frame.fillRoundRect(x, y + 1, 34, 15, 3, TFT_ORANGE);
        frame.setTextColor(TFT_BLACK);
        frame.drawString("NEW", x + 5, y);
      }
      x = 44;
      frame.setTextColor(d.live ? TFT_WHITE : TFT_DARKGREY);
      frame.drawString(d.ip, x, y);
      x += 108;
      const char *what = d.name[0] ? d.name : d.kind[0] ? d.kind : d.mac[0] ? d.mac : "?";
      const char *kind = d.name[0] && d.kind[0] && strcmp(d.kind, d.name) ? d.kind : "";
      char label[80];
      snprintf(label, sizeof label, "%s%s%s%s%s%s", what, kind[0] ? ", " : "", kind, d.tag[0] ? " (" : "", d.tag,
               d.tag[0] ? ")" : "");
      frame.setTextColor(d.tag[0] ? TFT_GREENYELLOW : d.live ? TFT_LIGHTGREY : TFT_DARKGREY);
      drawClipped(label, x, y, SCREEN_W - x - 6);
    }
    if (l.count > VISIBLE) {
      int trackH = VISIBLE * ROW_H, barH = max(8, trackH * VISIBLE / l.count);
      int barY = ROW_Y + (trackH - barH) * first / max(1, l.count - VISIBLE);
      frame.fillRect(SCREEN_W - 2, ROW_Y, 2, trackH, 0x2104);
      frame.fillRect(SCREEN_W - 2, barY, 2, barH, TFT_LIGHTGREY);
    }
  }
  if ((int32_t)(confirmUntil - now) > 0) drawHints(nullptr, "hold: yes, scan");
  else if (here && (l.count > VISIBLE || advice)) drawHints(nullptr, "next, hold: rescan");
  else drawHints(nullptr, here ? "hold: rescan" : n.valid ? "hold: scan" : nullptr);
  pushFrame();
}

void enter() {
  first = 0;
  advFirst = -1;
  lastDrawMs = 0;
  confirmUntil = 0;
  Serial.println("[screen] LAN devices (active scan)");
}

// Device pages, then advice pages, then back to the first device page.
void nextPage() {
  const LanScan &l = lanScan();
  bool advice = haveAdvice();
  if (advFirst >= 0) {
    advFirst = reportPageEnd(adv, advFirst);
    if (advFirst >= adv.count) advFirst = -1, first = 0;
  } else if (first + VISIBLE < l.count) first += VISIBLE;
  else if (advice) {
    advFirst = 0;
    reportLog(adv, "LAN devices advice");
  } else first = 0;
  if (advFirst >= 0)
    Serial.printf("[ui] LAN devices: advice lines %d-%d of %d\n", advFirst + 1, reportPageEnd(adv, advFirst), adv.count);
  else Serial.printf("[ui] LAN devices: devices %d-%d of %d\n", first + 1, min(first + VISIBLE, l.count), l.count);
}

void tick(uint32_t now, const Input &in) {
  const PcNet &n = pcNet();
  if (in.lowerShort && resultsForThisNet()) nextPage();
  if (in.lowerLong && n.valid && n.gwmac[0]) {
    bool confirming = (int32_t)(confirmUntil - now) > 0;
    if (n.trusted || confirming) {
      confirmUntil = 0;
      first = 0;
      advFirst = -1;
      Serial.printf("[ui] LAN devices: scan \"%s\"%s\n", n.ssid, confirming ? " (confirmed as yours)" : "");
      requestLanScan(confirming);
    } else {
      confirmUntil = now + 6000;  // ask once more before the first scan of this network
      Serial.printf("[ui] LAN devices: is \"%s\" yours? hold again to confirm\n", n.ssid);
    }
  }
  if (now - lastDrawMs >= 200 || in.lowerShort || in.lowerLong) {
    lastDrawMs = now;
    draw(now);
  }
}

}  // namespace

const Page lanPage = {"LAN devices", enter, [] {}, tick, 0};
