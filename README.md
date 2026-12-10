# HomeWatch

Firmware that turns a LilyGO T-Display-S3 (ESP32-S3) into a pocket
home-network and PC monitor: passive WiFi and Bluetooth scanning, network
security checks, a live PC dashboard, Claude Code activity, an iPhone link,
clocks and games. Comes with a PowerShell companion for Windows.

## What it does

- **Scanners:** WiFi networks, Bluetooth devices, a radar view, a
  warmer/colder finder, item-tracker detection (AirTag-style tags following
  you), a channel planner and a signal walker. They only listen.
- **Security:** how well your own WiFi is protected (WPA3/WPA2, WPS, frame
  protection), alerts for WiFi disconnect floods and Bluetooth spam (Attack
  watch), what nearby devices give away (Leak watch), signs of hidden WiFi
  cameras, and a Security log kept on the board.
- **Your PC** (through the companion): CPU, GPU, RAM, network, temperatures,
  a process list, PC health, firewall / antivirus / updates, which programs
  go online, internet health and data use.
- **Claude Code:** every session running on the PC, what it's doing, and
  which ones are waiting for you.
- **Active scans**, only on a network you confirm as yours: devices on the
  network, ports the router opened (UPnP), risky open ports, guest-network
  separation, fake hotspots.
- **iPhone** over a Bluetooth link you pair once (no app): battery, now
  playing, AirPods battery, and a hot/cold meter to find the phone.
- **Tools and games:** clock, timer, stopwatch, focus timer, flashlight,
  dice, a virtual pet and ten small games.

## What you need

- A **LilyGO T-Display-S3** (ESP32-S3, 16 MB flash, 8 MB PSRAM, 170×320
  screen). A LiPo battery is optional.
- A **Windows PC** to build and flash it (arduino-cli).
- Optional: the **companion** on each Windows PC you plug the board into,
  for the PC, Claude and network pages (Windows PowerShell 5.1, built in).

## Quick start

1. Install the toolchain. The versions are pinned on purpose: newer ESP32
   cores crash the driver for this board's screen.
   ```powershell
   winget install ArduinoSA.CLI
   arduino-cli config init
   arduino-cli config add board_manager.additional_urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
   arduino-cli core update-index
   arduino-cli core install esp32:esp32@2.0.14
   arduino-cli lib install "TFT_eSPI@2.5.43" "ArduinoJson@7.4.3"
   powershell -ExecutionPolicy Bypass -File tools\hw.ps1 setup-tft
   ```
2. Copy `firmware\HomeWatch\homewatch_config.example.h` to
   `homewatch_config.h` in the same folder and fill in your WiFi name and
   password (a 2.4 GHz network). That file is git-ignored: never commit it.
3. Plug the board in and flash it (add `-Port COM5` if it isn't on COM3):
   ```powershell
   powershell -ExecutionPolicy Bypass -File tools\hw.ps1 flash
   ```
4. For the PC pages, install the companion once on each PC:
   ```powershell
   powershell -ExecutionPolicy Bypass -File companion\install-companion.ps1
   ```

It starts on the WiFi page, or on the PC dashboard when the PC companion
answers within 30 s of starting (unless you press a button first; another
start page in Settings turns this off). Buttons: the top one goes to the next
page (hold it for the home menu), the bottom one does the page's own thing. See [Buttons](#buttons).

## Privacy and safety

- **Listening by default.** The scanners only receive. Anything that sends
  traffic to other devices lives under Active scans, runs only when you start
  it, and only on a network you confirmed as your own.
- **The companion stays on your PC.** It talks to the board over the USB
  cable and uploads nothing anywhere. By itself it only pings two public DNS
  services every 5 s (internet health) and looks up the names of addresses
  your programs connect to; every other internet check runs only when you
  start it. For Claude Code it logs only a tool name and a short label, never
  your prompts, files or commands.
- **Your WiFi password** stays in `homewatch_config.h` (git-ignored) and in
  the board's flash. Erase the board before giving it away
  (`tools\hw.ps1 erase`).
- Use the scanners and active checks only on networks and devices you own or
  have permission to test.

## What's where

| Path | What's in it |
|---|---|
| `firmware/HomeWatch` | the Arduino sketch, one `page_*.cpp` per screen |
| `companion` | the Windows companion, its installer and uninstaller |
| `tools/hw.ps1` | build, flash, serial monitor, setup pack |
| `SETUP.md` | setting HomeWatch up on another PC (written for an AI assistant) |
| `CLAUDE.md` | notes for Claude Code working on the project |

The rest of this file is the full reference: every page, button and option.

## Moving to a new PC

The board carries a copy of this whole project (its
*setup pack*: the files of the last commit and the git history; no
passwords). On the new PC, plug the board in and ask your AI
assistant to set HomeWatch up from it: the board tells it how to pull the
pack, and `SETUP.md` (written for the AI doing the install) takes it through
pulling, installing the companion, checking that it works, and what to leave
to you. `tools\hw.ps1 pack` puts the current
commit on the board (`flash` does it too when the commit changed).

## Buttons

Hold the board in landscape with the USB-C port on the **right** (or flip the
screen in Settings; the buttons swap jobs to match).

| Where | Top button | Bottom button |
|---|---|---|
| Main pages (WiFi, Bluetooth, Radar, PC, Claude, iPhone) | tap: next main page | the page's own action (scroll, next view, filter) |
| Anywhere except games | **hold ~1 s: home menu** | |
| Home menu | tap: open the section (its apps show under it and the section stays picked; one section at a time) or the app; hold: close the section, or back | tap: next, hold: previous (keep holding: on up, one by one; past the top it carries on from the bottom). A hold survives the button letting go for under 0.25 s, so a wobbly press doesn't turn into taps |
| Home menu (both buttons) | **hold both for 1 s: flip the screen** (USB-C on the left / right, the same as Settings > Screen flip; the buttons swap with it) | |
| Settings | tap: change the value | tap: next row, hold: change back (keep holding: on down, for brightness, time zone and other ranges) |
| Games | move up | move down |
| Games | **hold both for 1 s: quit** | |

To leave Settings, hold the top button, or go to the last row ("Done") and tap
the top button. Tapping the top button anywhere else in Settings changes the
highlighted setting. Bottom-right hints with ▲/▼ show what each button does on
the current screen. If the screen has gone dark after the timeout, any button
wakes it.

## Everything on it

The home menu opens with every section collapsed (the section of the page you came from is picked); opening one lists its apps under it. They come in this order, Games first. Games is split into groups (Sprig, Idle, Radio, Arcade, Puzzle & timing) that open the same way inside it; hold ▲ closes the group, then the section. A red badge on Security (and on Security log inside it) counts the warnings and problems you haven't seen yet; opening the Security log clears it.

| Section | App | What it does | Buttons |
|---|---|---|---|
| Games | **Sprig (pet)** | a little sprout creature that grows while the board is on; feed, play (a game of Berry catch: what it catches, it eats), sleep, clean. It cheers when a Claude session finishes, gets nervous for 10 minutes when a warning goes into the Security log, and dozes off while the PC is locked or asleep (waking with it) | ▼ next action, hold ▼ back (keep holding: on back), ▲ do it |
| Games | **Berry catch** | Sprig catches falling berries: red 1, gold 5, avoid brown ones; a rotten one or a dropped good one costs a heart (3). Afterwards the real Sprig eats what you caught (food and joy). Best score kept | hold ▲▼ move left / right |
| Games | **Sprig's garden** (Sprig group) | plant the seeds you win in the games, water them, pick the berries when ripe; Sprig eats the harvest. Plants grow while the board is on | ▼ next plot (hold: previous), ▲ plant / water / pick |
| Games | **Seed sling** (Sprig group) | fling seeds from a twig slingshot at towers of crates and slabs to knock out the weed-beetles; 3 seeds a level, 22 levels | ▲ lock / unlock the swinging aim, hold ▼ pull back, let go: fling |
| Games | **Radio City Idle** (Idle group) | one idle place with four views of the radios nearby: a town of Bluetooth devices, an aquarium, weather and a night sky. Leave it running | ▲ next view |
| Games | **Seed mill** (Idle group) | Sprig's windmill grinds flour while the board is on; flour buys upgrades that grind faster | ▼ next upgrade, ▲ buy (or a pinch of flour) |
| Games | **Moss tiles** (Idle group) | three mosses slowly spread over a path of stepping stones and nudge each other back and forth | ▼ next stone, ▲ plant a spore / clear |
| Games | **Pebble tower** (Idle group) | Sprig adds a pebble to a cairn every 4 minutes the board is on; gusts knock the top off now and then | ▲ a bonus pebble by hand (every 10 min) |
| Games | **Root Delve** (Idle group) | an idle dungeon crawler: Sprig explores the tunnels under the garden on its own, fights critters, opens chests and picks up glow-moss, seeds and berries, floor after floor; time in the game only passes while its page is open (Sprig waits where it is; Claude's scrolls and new radios still arrive meanwhile). What it carries is only safe once banked: retreating banks it but starts again from the last camp; fainting loses it. Endless, in **biomes** of 10 floors (Root tunnels, Mushroom grotto, Crystal caves, Underground lake, Ember vents, Frost hollows, Fossil beds, Sunken ruins, Clockwork depths, Starlit abyss), each with its own look, five critters, a mid-boss on its 5th floor, a boss on its 10th (a camp: banks by itself, the new start) and a trait (spores, shells, dodging, burns, frost, regrowth, heavy hits, double strikes, darkness) that an upgrade or piece of gear softens; after floor 100 they come round again as Elder, Ancient and Primal versions. Gear is named after the biome it was found in. A **Bestiary** view lists what has been beaten. Bosses are walls: get past them by banking and buying upgrades (each upgrade level multiplies). **Runs** keeps three separate saves; any of them can be started over. Banked moss buys upgrades (health, attack, defence, luck, lantern speed, a homing whistle that retreats by itself at low health). A busy PC makes Sprig delve up to twice as fast; every 10 Claude tool steps write a scroll (full heal, double attack); a radio the board hasn't heard before brings a merchant (banks the loot for a 10% fee) or a shiny critter (three times the loot). Banked seeds go to Sprig's garden, berries feed Sprig. Views: Delve, Pack, Camp, Bestiary, Runs | ▲ next view; Delve: ▼ rally, hold ▼ bank at camp, hold ▲ read a scroll; Camp: ▼ next upgrade, hold ▲ buy; Bestiary: ▼ next biome; Runs: ▼ next run, hold ▲ play it, hold ▼ twice start it over |
| Games | **Radio safari** | every WiFi network and Bluetooth gadget nearby hatches a creature made from its address (shape, colours, eyes, name: the same device always gives the same one). Get close (-60 dBm or stronger) and catch it; the collection is kept (and backed up). Rarer: hidden networks, printers' and TVs' DIRECT- networks, camera-like hotspots, named gadgets, and 1 in 61 legendary. Phones with changing Bluetooth addresses don't hatch anything; only a 32-bit fingerprint of each device is saved | ▼ next, ▲ catch, hold ▼ collection (there ▼ next page, ▲ back) |
| Games | **Signal hunt** (Radio group) | the board secretly picks a nearby radio; carry it around, warmer / colder, until the signal is strong for 2 s | ▼ start / new target, ▲ hint |
| Games | **Channel surfer** (Radio group) | glide through towers made of the real WiFi channels around you: busier channels, taller towers | ▲ flap up, ▼ dive |
| Games | **Rally Bot** | paddle game against the board, first to 7 | ▲▼ move |
| Games | **Starfence** | sideways space shooter, waves of raiders | ▲▼ move, fires by itself |
| Games | **Snake** | steer a growing snake to the berries without hitting a wall or itself; each berry makes it longer and faster; golden berries (worth 5) show up for a few seconds. Best score kept | tap ▲ turn left, tap ▼ turn right (two quick taps queue up) |
| Games | **Brickfall** | knock down the wall of bricks with the ball. Your paddle is on the button side, the bricks on the far side; darker bricks take two hits, grey ones three. A new pattern and a faster ball each level, a life back for each cleared wall (up to 5), three lives. Best score kept | ▲▼ move the paddle |
| Games | **Cave flyer** | fly a glider through a winding cave that keeps narrowing; score = distance. Best kept | hold a button: climb, let go: drop |
| Games | **Lantern dive** (Arcade group) | sink down a dark well with a lantern that burns down; avoid the ledges, catch sparks for light | hold ▲ drift left, hold ▼ drift right |
| Games | **Moon hopper** (Arcade group) | land a pod gently on a pad on a cratered moon; smaller pads pay more, less fuel each level, wind from level 3 | hold ▼ lean left, hold ▲ lean right, hold both: boost |
| Games | **Stacker** | a block slides back and forth; drop it on the tower; the overhang breaks off; a near-perfect drop grows it back a little. Best height kept | press a button: drop |
| Games | **Router defense** | packets race along two lanes to your router: zap the red ones (attacks) in the gate with that lane's button, let the green ones (your traffic) through; the router has 5 health. Best kept | tap ▲ top lane, ▼ bottom lane |
| Games | **Quick draw** | a reaction duel for two, one button each: wait for DRAW!, first press wins; too early is a foul. First to 5; fastest reaction shown | one button per player |
| Games | **Tower drop** (Puzzle & timing) | a crane swings floors; drop them onto a swaying tower without it toppling | either button: let go |
| Games | **Field sweeper** (Puzzle & timing) | dig up a garden plot without striking one of the 8 hidden roots; numbers show roots nearby | ▼ next patch, ▲ dig, hold ▲ stake |
| Games | **Rhythm tap** (Puzzle & timing) | press a lane's button as its note crosses the line; the tempo follows the PC's CPU load with the companion | ▲ / ▼ one lane each |
| Games | **Duel** (Puzzle & timing) | two players, one button each, best of 5 quick challenges | ▲ top player, ▼ bottom player |
| Pages | **WiFi** | access points heard in the last 20 s, strongest first, with channel | ▼ scroll, hold ▼ back up (keep holding: line by line) |
| Pages | **Bluetooth** | BLE devices heard in the last 30 s, live; trackers in orange | ▼ scroll, hold ▼ back up (keep holding: line by line) |
| Pages | **Radar** | WiFi and BLE blips: distance from the centre = signal. Direction is unknown (one antenna), so the angle is just fixed per device. Access points that look like cameras (a camera maker's address or a camera-like hotspot name) are red in every view; Bluetooth trackers are orange. **Trackers**: only Bluetooth item trackers (Find My items away from their owner, Tile, SmartTag, Google Find My), the same ones the Trackers page lists; Apple items near their owner are only counted in the header. **Cameras**: only signs of WiFi cameras, from the same listen-only capture as Hidden cameras (camera makers' devices red; uploading like a video stream or camera-like hotspots orange; ~14 s per pass over the channels) | ▼ filter: both / WiFi / BLE / trackers / cameras |
| Pages | **PC dashboard** | CPU (and its speed now, like Task Manager's), GPU, RAM, VRAM, network, disk, battery, busiest processes of the PC it's plugged into. Temperatures: the GPU's (NVIDIA cards), and "Case": Windows' thermal zone, the only temperature ordinary programs may read (a sensor in the case, slower and cooler than the CPU itself; the CPU's own temperature needs a driver with admin rights). Shown once the companion has seen it change (many desktops report a fake fixed one). When heat holds the CPU back, the CPU tile says HOT and how much speed it's allowed. **Pages 2 and on: PC health**, from the companion every 10 minutes: free space on each drive, each disk's own health verdict, how much charge the laptop battery still holds compared with new (and its charge cycles), a restart Windows is waiting for, days since the last restart; whole findings per page. **Next to last: Processes**, the PC's programs grouped by name like Task Manager (all chrome.exe together, the count in brackets), with their CPU and memory (Task Manager's "Memory" column), the 8 busiest or the 8 biggest, every 3 s; the header shows how many processes are running. **Last page: Desk plant**, a potted plant (pixel art) that grows while the PC is busy (its CPU use adds up in the background, whatever page shows; leaves, a bud, then flowers in 9 stages) and rests while it is idle; it droops and browns when the PC runs hot for a long while (case 80 °C or more, or heat slowing the CPU) and perks up when it cools; a caption says why ("growing: the PC is busy", "too hot: 85 C for 20 min"); asleep without the companion; its growth is kept in flash (saved every 10 minutes and when leaving). **Pages in order:** PC (live stats, with a little plant in the corner that grows with the desk plant), Processes, **Internet health, Data use, Network info** (below), PC health, Desk plant; every page has the PC page's header colour. The header shows "pg 1/7" | ▼ next page (on Network info it scrolls first, then goes on); hold on Processes: sort by CPU / by RAM; hold on Internet health: its graph; hold on Data use: hotspot or not; hold on Network info: back up a line |
| PC dashboard | **Internet health** | from the companion's check every 5 s: working / SLOW / DOWN (and for how long), the last ping, typical time and % lost over 5 minutes, the PC's WiFi signal, and whose side a problem is on: the router answers but the internet doesn't = your provider; the router doesn't answer either = WiFi or router (the router is only checked on a network you confirmed as yours). A 10-minute graph with lost checks in red, and the last outage from the Security log | hold ▼ graph: internet / router |
| PC dashboard | **Data use** | what the PC sent and received on the network it's on: today (big), this month, the last 7 days as bars, the networks used most this month. A **hotspot** (a phone's data plan: Windows calls it metered, an iPhone's 172.20.10.x addresses, a phone-like name, or you said so) gets a bar against Settings > Hotspot data warn and, past it, a warning once a day (the page opens, and it goes to the Security log) | hold ▼ this network is / isn't a hotspot |
| PC dashboard | **Network info** | board IP, WiFi, gateway and DNS, signal, MAC address, free memory | ▼ scroll, hold ▼ back up (keep holding: line by line) |
| Pages | **Claude** | overview of every active Claude Code session on that PC (and your other PCs, on your home network: see the companion section), one row each: status, title, time in that state, current step, folder. Waiting ones first, then working, then the rest; 4 rows on screen, scrolls for more. With only one session it shows that one in full (the detail view). **After the last session: Claude's workshop**: every 2 tool steps Claude takes in any session add a piece to the current build (a robot, a boat, a castle, a rocket: 10 pieces each, pixel art); a session finishing its turn completes it with a little celebration and the next starts; shows what is being built and "built so far"; dark without the companion. Steps are counted in the background, whatever page shows; kept in flash, saved every 3 minutes and when leaving | ▼ highlight next (after the last: the workshop; ▼ there: back to the first; hold ▼ there: Build race, a bet on whether a session finishes in time; hold both there: back to the workshop), hold ▼ open its detail |
| Pages | **iPhone** | your iPhone over a Bluetooth link you pair once, no app: hold ▼ on the page, then on the phone Settings > Bluetooth > HomeWatch (Other Devices) > Pair; iOS then reconnects by itself whenever the phone is near. **Phone view**: battery %, model, roughly how far away (from the link's signal), now playing (Apple Media Service), your AirPods' left / right / case battery (from their own broadcasts, nearest pair, + = charging), and its Bluetooth identity address; its time also sets the board's clock. **Battery graph**: the last 6 hours, a reading every 5 minutes, rate and time left. **Find**: a hot/cold meter twice a second, warmer / colder, strongest seen; hold ▼ to play / pause the phone's media so you can hear it. The pairing also lets the board recognise the phone's changing private addresses: it shows as **Your iPhone** in the Bluetooth, Radar and Finder lists. iOS shares nothing more with accessories (no battery health, storage or temperature). Nothing runs or transmits until a phone is paired; afterwards the board advertises once a second only while the phone is away. A crash while linking stops automatic reconnects until you hold ▼ to retry | ▼ tap: next view; hold: pair / forget (phone view), play/pause (Find) |
| (from Claude) | **Claude session** | one session in detail: title, working / waiting for you / done, its folder, this turn (time, steps, tokens today), recent steps (the newest is what it is doing now); an orange bar names another session waiting for you. Goes back to the overview by itself once the session is no longer listed. Hold ▼ to bring that session's window to the front on the PC (sessions on the PC the board is plugged into) | ▲ back to the overview, ▼ next session, hold ▼ show it on the PC |
| Scanners | **Finder** | pick a device, then a "warmer/colder" signal meter to find it. Also follows a transmitter Hidden cameras heard (its "track"): the listener stays on that channel and reads every frame it sends; any tap goes back to Hidden cameras with what it heard kept | ▼ next, hold ▼ previous (keep holding: on up), ▲ track; any tap: back to list |
| Scanners | **Signal walker** | live strength of your WiFi network, to find dead spots | ▼ next network |
| Scanners | **Channel planner** | how crowded each 2.4 GHz channel is; recommends 1, 6 or 11 | ▼ arches / bars |
| Scanners | **Tracker detector** | AirTag-style Find My items away from their owner, Tile, SmartTag, Google tags; flags any near you 10+ min | ▼ scroll, hold ▼ back up (keep holding: one by one) |
| Scanners | **Device history** | WiFi/BLE counts since the board started: every minute while this page or another scanner page is open, every 5 minutes in the background (a short ~8 s passive listen; skipped while Deauth/Leak watch or clock sync needs the radio). Kept in PSRAM until a restart (~11 days of minutes, ~2 months of 5-minute samples). Note: once Bluetooth has started it keeps ~60 KB of internal RAM | ▼ range: 1 h / 6 h / 24 h / 7 days |
| Security | **Security log** | everything worth knowing later, newest first, kept in the board's flash (survives restarts and unplugging; the last 300). From the companion: new devices on your network, router / DNS / IPv6 router changes, internet outages, what appeared on the PC. From the board: deauth floods, trackers near you 10+ min, evil twins, fake hotspots, hidden-camera signs, restarts after a crash. Entries you haven't seen say NEW. Unseen warnings and problems put a red badge on Security in the home menu (nothing pops up by itself) | ▼ scroll, hold ▼ only warnings and problems / everything |
| Security | **My network** | your WiFi as it broadcasts itself: WPA3/WPA2/WPA/WEP/open, cipher (TKIP flagged), WPS (flagged). Frame protection from its beacons (a 1.5 s listen on its channel every 30 s, receive only): PMF / 802.11w required, optional, or off (off = the fake disconnect frames Attack watch looks for work), and WPA2/WPA3 mixed "transition" mode. Evil twins: access points using your network's name that you haven't trusted, above all with weaker security or none. Lookalike names (Home vs H0me). Your network = WIFI_SSID in the config, and the PC's network | ▼ scroll, hold ▼ trust the access points seen now |
| Security | **Attack watch** | the two flood attacks on one screen, listen-only (the screen stays on). The one radio takes turns: WiFi alone 6 s, then Bluetooth too 4 s (Bluetooth scanning would leave WiFi nearly deaf). **WiFi**: disconnect frames (deauth/disassoc) in the air; a flood, especially aimed at everyone, is an attack (hopping channels 1-13, or only your network's). **Bluetooth**: gadgets like the Flipper Zero flood phones and PCs with fake "pair with me" pop-ups (AirPods, set up your iPhone, Android Fast Pair, Samsung, Windows Swift Pair), each from a new made-up address: new pop-up devices per kind in the last 10 s, a 1-minute graph; 15+ of one kind in 10 s = an attack. Bluetooth spam is also watched in the background whenever the Bluetooth scanner runs (Bluetooth, Radar, Finder, Trackers, Device history's listens): an attack goes to the Security log and opens this page | ▼ all channels / your network's channel |
| Security | **Leak watch** | what nearby devices give away without being asked, listen-only, two views. **WiFi**: network names devices call out for (where they've been; a fake access point can answer to them), real vs made-up addresses; devices naming your network first. Made-up addresses asking for the same names share a row (usually one phone changing its address). **Bluetooth**: devices broadcasting a personal name ("Sam's AirPods", orange) or a name with a fixed address (yellow: the same address every day, so it can be followed from place to place; phones change theirs every few minutes). "All" adds fixed addresses without a name and names with changing addresses. Good for checking your own gadgets: rename them or turn off "discoverable". Each switch starts listening afresh (the radio does one at a time) | ▲ WiFi / Bluetooth, ▼ scroll, hold ▼ only leaks / all |
| Security | **Hidden cameras** | listen-only signs of WiFi cameras near you (a hotel room, a rental): the board listens on every 2.4 GHz channel, about a second each, and looks only at who sends data frames and how much, never at their contents: a device from a camera maker (its hardware address), one that keeps uploading like a video stream (made-up addresses, usually phones, only as notes), access points named like a camera's own hotspot (IPCAM, V380...) or with a camera maker's address. Camera makers: 200 address prefixes of 30 companies (Hikvision, Dahua, EZVIZ, Wyze, Ring, Reolink, Arlo, Axis...) from the IEEE's public registry (`camera_ouis.h`); general electronics makers are left out. The chip only decodes WiFi 4 data (what most cameras use), not WiFi 6 phones and laptops; can't hear 5 GHz or wired cameras. Findings go to the Security log; the screen stays on while it listens. **Track a signal**: ▲ opens a list of everything heard (suspects first, in red / orange); pick one and Finder's warmer / colder meter follows that one transmitter (the listener stays on its channel so it hears every frame). Walk around: the number rises towards -30 as you get closer. Any tap in Finder comes back to this list, with what was heard kept | findings: ▼ scroll, hold ▼ start over, ▲ pick a signal; list: ▼ next, hold ▼ previous, ▲ track in Finder |
| Security | **PC security** | from the companion: firewall per profile, antivirus and its definitions, last Windows update, UAC, the PC's WiFi security and Windows profile, router hardware address and DNS servers compared with last time (ARP spoofing / DNS hijack signs). Also: **new devices** on your network (only one you confirmed as yours: noticed from the PC's neighbour tables and the announcements devices send anyway, nothing sent; the first 10 minutes on a network learn what's normal; a new one opens this page), the **IPv6 router** (a second one, a different device than the IPv4 router, or a changed one: a rogue router slips past the ARP check) and whether the PC has a public IPv6 address, **Windows hardening** (SMBv1, LLMNR/NetBIOS answering, Remote Desktop, BitLocker / device encryption, Secure Boot, sharing allowed on Public networks), and **saved WiFi networks** (open ones the PC joins by itself, WEP, hidden ones: the PC calls out their names everywhere it goes, see Leak watch), and **Windows privacy** (diagnostic data level, advertising ID, tailored experiences, location, and which apps may use the camera, microphone and location). And **what's new on the PC** (listed first, "NEW ON THIS PC", and the page opens by itself): a device that can type (BadUSB), a network adapter, a startup program, scheduled task, service, administrator, user account or trusted root certificate that wasn't there before | ▼ scroll, hold ▼ accept a router/DNS/IPv6 change, new devices and what's new on the PC as normal |
| Security | **Connections** | from the companion every 30 s: which programs on the PC talk to the internet now (and how many sites each), and what's new: a program going online for the first time (a warning, also in the Security log), a known program reaching a new site (a note). **Incoming**: the ports programs on the PC accept connections on from the network, and which program (remote access like RDP/SSH/VNC flagged). Sites are named by Windows' DNS cache, else the address's own name (amazonaws.com, 1e100.net = Google). The first 10 minutes learn what's normal; browsers visit everything, so only their totals count. Reading only: nothing is blocked | ▼ scroll |
| Security | **Tampering check** | on request: is this network interfering with your connections? Two checks at once, one list. **HTTPS**: opens 5 well-known HTTPS sites (the handshake only) and checks who signed their certificates and whether Windows trusts them. Flags certificate errors, all sites signed by one issuer (interception), and company proxies / antivirus that decrypt HTTPS (Zscaler, Netskope, Fortinet, Avast...). **DNS**: looks up 5 well-known sites with the PC's DNS and makes each address prove (with a valid certificate) it's the real site; asks for a name that can't exist (a provider redirecting typos answers anyway); lists hosts-file overrides; **DNS rebinding protection**: asks for names that point at private addresses (192.168.1.1.nip.io): a resolver that passes them on lets a web page reach devices on your network. Fine on any network: it's what a browser does | hold ▼ run, ▼ scroll |
| Security | **Internet exposure** | on request: what Shodan's InternetDB has seen open on the internet address of the network the PC is on, with known vulnerabilities; the same for the PC's public IPv6 address if it has one (with IPv6 every device has its own, so the router's IPv6 firewall matters). Sends those addresses to ipify.org (to learn them) and to Shodan. Its last line points to Router openings, which asks your own router | hold ▼ run, ▼ scroll |
| Security | **VPN check** | on request: is a VPN (WireGuard, OpenVPN, Windows VPN...) up, does it carry everything or only some networks (split tunnel: fine for reaching your PCs), and with a full tunnel does anything leak around it: sites still seeing this network's own address, IPv6 going out the WiFi, DNS lookups outside the tunnel. Also: are the PCs in peers.txt reached through WireGuard, which other PCs it hears. Sends your address to ipify.org and looks up one Google test name | hold ▼ run, ▼ scroll |
| Active scans | **LAN devices** | ACTIVE: the companion pings every address on the PC's network (the /24 around it at most) and lists who answered, with names and types: it asks devices to announce themselves the way phones and TVs do (mDNS, SSDP), so rows read "Living Room TV, Chromecast". Devices that don't name themselves show **who made them** (from the IEEE's public list of hardware address prefixes, `companion\oui.txt`; "private address" = a phone's made-up one). Devices never seen there before are marked NEW. After the device pages come **advice** pages (whole findings only): smart gadgets sharing the network with your PCs (a guest or IoT network keeps a hacked one away from them), and **a second router**: the companion asks once, by broadcast, who hands out addresses (a DHCP "discover", no address is taken); more than one answer, or one that isn't the router, can redirect everyone's traffic. Only on a network you confirmed as yours | ▼ next page, hold ▼ scan (first time on a network: hold again to confirm it's yours) |
| Active scans | **Router openings** | ACTIVE: asks the router over UPnP which ports it has opened to the internet and for which device (apps and gadgets can open them by themselves). Flags UPnP being on, camera/remote-access ports open to the internet, and a router behind another router. Names the router's model and firmware when it describes itself (or its network chip's maker), as a reminder to check for updates. Its last line points to Internet exposure, the same question from outside. Read-only | hold ▼ run, ▼ scroll |
| Active scans | **Open ports** | ACTIVE: tries 16 telling TCP ports on every device (Telnet, FTP, SSH, file sharing, camera streams, MQTT, Remote Desktop, VNC, Android debugging, TR-069, the router's admin page...), then reads what each open one says about itself the way any client starts: SSH/FTP greetings (SSH version 1, old Dropbear/OpenSSH, the backdoored vsFTPd 2.3.4), web server names (Boa, uc-httpd, old RomPager, GoAhead flagged), passwords asked over plain HTTP, whether the router's page sends you on to HTTPS, TLS 1.0/1.1, file sharing that still accepts SMBv1, VNC with no password, camera streams (RTSP) that play without a password (asks for the stream description on common paths, plays nothing). No logins. Runs a LAN scan first if there's no recent one; up to a minute | hold ▼ run, ▼ scroll |
| Active scans | **Guest network** | ACTIVE: run it with the PC on your guest WiFi (confirmed as yours): tries a ping and 10 ports on the router and devices your LAN scans found on your other confirmed networks. Anything answering = guests can reach it; same hardware address = the networks aren't separated at all. Also: does the router's admin page answer on the guest side | hold ▼ run, ▼ scroll |
| Active scans | **Fake hotspots** | ACTIVE, done by the board itself: asks on every 2.4 GHz channel for a made-up network name, three times a few seconds apart. A real access point never answers; a Karma/Pineapple-style fake hotspot (which poses as any network your phone remembers) does. The board transmits, so it only runs while the PC is on a network you confirmed as yours (the companion checks that); about 20 s | hold ▼ run, ▼ scroll |
| Tools | **Clock** | time from the PC (the companion sends it, with the PC's time zone, when it connects and every 10 minutes), or from the internet (needs WiFi), or set by hand. The board has no clock battery, so it needs one of these after each restart; with the PC's time zone known, the Settings time zone is only a fallback | hold ▼ set; then ▼ +1, hold ▼ +10, ▲ next field |
| Tools | **Timer** | countdown with a flashing alarm, runs in the background | ▼ +1 min, hold ▼ +5 / reset, ▲ start/pause |
| Tools | **Stopwatch** | with laps, runs in the background | ▲ start/stop, ▼ lap / reset |
| Tools | **Focus timer** | 25/5 min focus/break, long break every 4th | ▲ start/pause, ▼ skip, hold ▼ reset |
| Tools | **Battery** | voltage, %, time left (from the last half hour), last hour (only readable when USB is unplugged). On battery: at 15% this page opens; below 3.35 V for 30 s the board saves everything and switches itself off to protect the battery (plug in USB, then press the KEY button: top, or bottom when flipped). **Battery saver** (Settings, on by default): on battery the brightness is capped at 4, the screen goes off after 5 minutes at most, and Device history listens every 15 minutes instead of 5 | |
| Tools | **Flashlight** | the screen as a lamp at full brightness | ▼ white / warm / red |
| Tools | **Dice & coin** | d6, 2d6, d20, coin, 1-100 | ▲ mode, ▼ roll |
| System | **Settings** | brightness, screen timeout, flip, which pages the top button cycles, start page, Claude alerts, time zone, temperature in Celsius or Fahrenheit, **night mode** (off / 21-7 / 22-7 (default) / 23-7 / always: dimmed to 2 and shown in shades of red; the flashlight keeps its colours), **battery saver**, **hotspot data warning** (off / 500 MB / 1 GB (default) / 2 GB / 5 GB a day), scanner filters | see above |
| System | **About** | firmware, chip, memory, uptime, total runtime over all boots | |

The board keeps a total-runtime counter in flash (saved every minute); Sprig
ages only while the board is on.

## PC dashboard and Claude page: the companion

The board can't see inside the computer, so a small PowerShell helper runs on
it and sends data down the USB cable. Set it up **once on each PC**:

```powershell
powershell -ExecutionPolicy Bypass -File companion\install-companion.ps1
```

It copies the companion to `%USERPROFILE%\.homewatch`, adds a hook to your
user-level Claude Code settings (`%USERPROFILE%\.claude\settings.json`, backed up
first), adds "HomeWatch companion" to your Run list
(`HKCU\Software\Microsoft\Windows\CurrentVersion\Run`, so it starts at login),
and starts it. Plug the board into any PC that has it and the PC and Claude
pages come alive within a couple of seconds. (Until 2026-12-04 it lived in
`%LOCALAPPDATA%\HomeWatch` with a Startup-folder shortcut. Installed from inside
the Claude desktop app, Windows never saw either: that app keeps AppData and
registry changes made from inside it to itself. The installer moves the old
folder's saved data over once, and writes the Run entry from a helper outside
the app.) Undo everything with
`companion\uninstall-companion.ps1`. To start it by hand (it normally starts at
login), use `companion\start-companion.ps1`: it keeps running even when the
window or app that started it closes.

- The hook logs only a tool name and a short label (a file's name, a command's
  description, a web host) to `%USERPROFILE%\.homewatch\claude-events.jsonl`.
  Never your prompts, file contents, full commands or tool output. It runs in
  the background (`async`), so Claude never waits for it. Needs a recent Claude
  Code (hooks with `"shell": "powershell"`).
- When Claude needs your permission the board opens that session's detail
  (Settings > Claude alerts to turn off; never during a game, and not while a
  Claude page is already up: the overview lists it first, flashing).
- Every Claude Code session on the PC reports (desktop app, terminal, IDE;
  not claude.ai chats), each tagged with a short session id and its folder.
  The pages show each session's title, as in the Claude app's sidebar: the
  companion reads it from `%USERPROFILE%\.claude\sessions\<pid>.json`, so it
  appears on the board and in `board.log`. A session is listed until it has
  been quiet for 10 minutes (an hour if it's waiting for you, a minute once
  it ended). On every connect the companion replays each recent session's
  last steps, so a board that just restarted lists the quiet ones too.
- For PC security and My network it runs background checks that only read
  this PC's own settings: every 30 s the network (WiFi security, router,
  IPv6 router, DNS, Windows profile, listening ports, the neighbour tables),
  every 5 minutes firewall, antivirus, Windows updates, UAC, SMBv1,
  LLMNR/NetBIOS, Remote Desktop, BitLocker, Secure Boot, sharing on Public
  networks, the saved WiFi networks and Windows' privacy settings (all
  readable without admin rights).
- **Who made a device**: `companion\oui.txt` (installed next to the
  companion) is the IEEE's public list of hardware address prefixes, one
  `XXXXXX<TAB>maker` line each. LAN devices and new-device events use it for
  devices that don't name themselves.
  Per network it remembers the router's and IPv6 router's hardware
  addresses, the DNS servers, whether you confirmed the network as yours,
  which devices it knows and which new ones wait for you to accept, in
  `%USERPROFILE%\.homewatch\networks.json`.
- **New-device watch** (only on a network you confirmed as yours): besides
  the neighbour tables it listens, never asking, to the announcements
  devices multicast anyway (mDNS on UDP 5353, SSDP on 1900). Windows
  Firewall has to let those in: `companion\allow-peers.ps1` adds a rule for
  that too (PowerShell, local subnet, Private networks only). Without it the
  watch only notices devices this PC talks to, and PC security says so.
- Besides `@req pcok` and `@req focus` (above), the active scans are the only things the board can ask the companion to
  do: it prints `@req lanscan {...}`, `@req upnp {...}`, `@req ports {...}`
  or `@req guest {...}` (and `@req netok` to accept a router/DNS/IPv6 change
  and new devices). For the Fake hotspots test the board itself transmits;
  it asks first with `@req karma {...}`, and the companion only answers "go".
  The companion only acts on the network the PC is on right now, only if you
  confirmed it on the board, and forgets that confirmation if the router's
  hardware address changes. It ignores any other request. The Tampering check
  (HTTPS and DNS), Internet exposure and VPN check (`@req tls`, `@req dns`,
  `@req expose`, `@req vpn`) need no confirmation: they only talk to public
  sites, never to devices on the network.
- **Claude sessions from your other PCs.** Companions share their recent
  Claude sessions with each other, so the Claude pages show every PC's
  (rows say "on DESKTOP-..."; the overview header counts the PCs). Small UDP
  packets on port 47811, one per session: its title and last few steps, the
  same short labels the board gets anyway. Sent and accepted only on a home
  network (one Windows calls **Private**, or one you confirmed as yours on
  the board), never on work or public WiFi; also to and from your other PCs
  over **WireGuard**: put their tunnel addresses in
  `%USERPROFILE%\.homewatch\peers.txt`, one per line (only used while the
  route to them really goes through a WireGuard tunnel). On each PC, once:
  install or update the companion, then run
  `powershell -ExecutionPolicy Bypass -File companion\allow-peers.ps1`
  (Windows asks for admin rights; it lets UDP 47811 in from private
  addresses only; `-Remove` undoes it). companion.log says whether sharing is
  on for the current network. The companion only listens on a home network or
  for WireGuard peers, so Windows' "allow PowerShell on networks?" prompt only
  shows up there; allow Private only. Windows treats a WireGuard tunnel as
  Public: mark it Private (`Set-NetConnectionProfile -InterfaceAlias
  "<tunnel name>" -NetworkCategory Private`, admin) or a Public block rule for
  PowerShell will stop the sharing. Once WireGuard is up, Security > VPN
  check shows what goes through the tunnel and whether these PCs are reached
  through it.
- **Internet health.** Every 5 s, in the background, it pings 1.1.1.1 and
  8.8.8.8 and, on a network you confirmed as yours, the router too (or, if the
  router ignores pings but is the PC's DNS server, asks it one cached DNS
  question). Router answering while the internet doesn't = your provider's
  side; neither = WiFi or the router. Sent to the board as `@inet {...}`; an
  outage of 30 s or more goes to the Security log, start and end.
- **PC watch** (what sneaks onto this PC), reading only, no admin rights:
  devices that can type (a "BadUSB" stick poses as a keyboard and types
  commands) and network adapters, checked every minute and the moment Windows
  reports a device change; startup programs (Run keys, Startup folders),
  administrators, user accounts and trusted root certificates every minute;
  scheduled tasks and services every 5 minutes. The first look learns what's
  normal (`%USERPROFILE%\.homewatch\pcwatch.json`). Anything new after that
  shows first on PC security ("NEW ON THIS PC", which opens by itself) until
  you hold the lower button there (`@req pcok`). Windows' own scheduled tasks
  and the root certificates Windows downloads by itself are accepted without
  asking; new services in Windows' folder are only notes.
- **Security log feed.** New devices, router / DNS / IPv6 router changes,
  outages and what appeared on the PC go to the board as `@event {...}`.
  The companion keeps the last 60 (`security-events.json`) and resends the
  last week's on every connect, so what happened while the board was
  unplugged still reaches it (the board drops repeats).
- **PC health** (every 10 minutes, reading only): drives' free space, each
  disk's health verdict (`Get-PhysicalDisk`), the laptop battery's wear from
  Windows' battery report (`powercfg /batteryreport`), a pending restart.
  Sent as findings to the PC health pages of the board's PC dashboard.
- **Data use**: the network adapter's byte counters every 10 s, added up per
  network and day in `data-use.json` (two months). Sent as `@data {...}` every
  30 s. The board may mark a network as a hotspot or not (`@req hotspot`).
  Windows doesn't flag an iPhone hotspot as metered, hence the address-range
  and name checks.
- **Claude usage today**: once a minute it reads the token counts Claude Code
  writes next to each reply in `%USERPROFILE%\.claude\projects\...\*.jsonl`
  (only the new lines; only the usage numbers, reply id, session id and time
  are picked out; the conversation itself is never kept, sent or logged). The
  board shows today's total on the Claude overview and each session's on its
  detail page.
- **Connections watch** (every 30 s, in the background, reading only):
  Windows' table of open connections with the program behind each, named
  by the DNS cache or, failing that, each address's reverse-DNS name (a few
  look-ups per round, cached). Kept in `connections.json`; sent as findings
  ("conns") to the board's Connections page; a program online for the first
  time also goes to the Security log.
- **Backups of the board** (`board-backup.json`, per board): the board sends
  its settings, Sprig, My network's trusted access points, game records and
  Security log (`@bak...` lines, kept out of board.log) on connect and when
  they change. A fresh board (Sprig under 30 minutes old, almost nothing
  logged) is offered the richest backup; the board asks "Restore from
  backup?" (hold ▼ restore: it saves everything and restarts; ▲ start fresh).
  Until you answer, a fresh board's backups don't replace anything.
- **Show a Claude session on the PC.** Hold the lower button on a session's
  detail page: the board sends `@req focus {"sid":...}`, and the companion
  finds the program that runs it (Windows Terminal, VS Code, the Claude
  app...) and brings that window to the front. Windows only lets a background
  program do that right after a key press, so it taps Alt once first (nothing
  is typed). With several tabs in one window, the window comes forward, not
  the tab.
- The companion uses about 2% of one CPU core and holds the board's serial
  port; `tools\hw.ps1` pauses it automatically while flashing or monitoring.
- Logs: `%USERPROFILE%\.homewatch\companion.log` and `board.log` (what the board printed).

## Building and flashing

Toolchain: arduino-cli 1.6.0, ESP32 Arduino core **2.0.14**
(pinned: TFT_eSPI's driver for this parallel screen still crashes on later
cores, TFT_eSPI issue #3329), TFT_eSPI 2.5.43 with `Setup206_LilyGo_T_Display_S3`
enabled (`tools\hw.ps1 setup-tft`, redo after updating TFT_eSPI), ArduinoJson
7.4.3. Board entry `esp32:esp32:lilygo_t_display_s3`.

```powershell
powershell -ExecutionPolicy Bypass -File tools\hw.ps1 flash
```

compiles, uploads over USB and shows 20 s of serial output. Other actions:
`compile`, `upload`, `monitor -Seconds 60`, `erase`.

If an upload drops out (it did with one cable), the script retries the
firmware in small pieces automatically. If the board doesn't respond at all,
put it in download mode by hand: **hold BOOT (the bottom button), press and
release RST (on the side), release BOOT**, then upload again.

Serial commands for testing (one per line): `u`/`U` tap/hold top, `l`/`L`
tap/hold bottom, `hold u|l|b <ms>`, `menu`, `back`, `open <name>`,
`page <n>`, `status`, `pack` (the setup pack: `pack info`, `pack get`,
`pack script`; see `SETUP.md` and `firmware\HomeWatch\pack.h`).

## WiFi

Fill in `firmware\HomeWatch\homewatch_config.h` yourself (copy
`homewatch_config.example.h`): `WIFI_SSID` and `WIFI_PASSWORD` (a 2.4 GHz
network). The firmware never prints the password, but it sits in plain text in
that file, in `firmware\build\`, and inside the board's flash. **Erase the
board before giving it away** (`tools\hw.ps1 erase`). The WiFi details can't
be changed from the device's menus, by design.

## Scanning is passive

WiFi scans only listen for beacons (no probe requests). Bluetooth scans only
listen to advertisements (no scan requests; the board never advertises or
connects). My network's frame-protection check only listens too. The one
exception is Active scans > Fake hotspots: on request, and only while the PC
is on a network you confirmed as yours, the board sends probe requests for a
made-up network name. Both are shared by all pages and run only while a page that needs
them is open. Once the Bluetooth stack has started, WiFi sweeps are shorter
because the two share the radio; access points stay listed for 20 s after
they were last heard to make up for it. Up to 64 access points and 256
Bluetooth devices are tracked.

## Memory and speed

At boot 235 KB internal RAM free and 8.26 MB PSRAM free; with Bluetooth
running, about 170-183 KB internal free (lowest seen
147 KB) and 7.99 MB PSRAM free. Every frame spends about 28 ms pushing the
picture to the screen (TFT_eSPI drives the 8-bit bus from the CPU), which caps
animated pages at about 28 fps.

## Known quirks

- On core 2.0.14 with this board entry `psramFound()` reports false although
  all 8 MB of PSRAM works; the firmware allocates PSRAM directly.
- A PC's first open of the board's USB port after it's plugged in restarts the
  board: the ESP32-S3's built-in USB serial port does that in hardware (Windows'
  default line state at that first open reads as "reset") and the S3 can't be
  told not to. Later opens don't. How HomeWatch lives with it:
  - **Plugged in without a battery** (the board starts from cold): the companion
    makes that first open straight away and the board keeps its screen dark for
    up to 2.5 s after power-on while a PC is on the USB lines, so the restart
    lands before anything shows: it starts once, then connects (about 3 s).
  - **With a battery** (the board was already running): the restart can't be
    hidden, but nothing is lost. The moment a PC shows up on the USB lines the
    board saves the page on screen and the timers (countdown, stopwatch, focus);
    after the restart it reopens that page and the timers carry on (about 3 s
    short). Games start over. Sprig saves itself anyway.
- Battery or USB: the battery pin reads over 4.5 V on USB. In case a fitted
  battery makes it read the cell instead, a PC on the USB lines (the USB frame
  counter moving) or a battery voltage rising over the last minute (charging)
  count as USB power too, so a flat battery on a charger never shows "low" or
  switches the board off.
