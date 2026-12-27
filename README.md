<div align="center">

# razer-tray

**Everything I used from Razer Synapse, in one ~120 KB Windows tray app.**<br>
Mouse battery · polling rate per app · static keyboard lighting · no services, no drivers, no cloud.

<img src="docs/img/tray.svg" width="600" alt="The razer-tray icon enlarged: 1k at the desktop, 4k in a game; colour and bar show the mouse battery">

</div>

## Synapse vs razer-tray

| | Razer Synapse 4 | razer-tray |
|---|---|---|
| Processes | 13 (Electron + services) | 1 |
| RAM | ~800 MB | ~7 MB (mostly the NVIDIA game list) |
| Disk | ~1.8 GB incl. caches | ~215 KB (tray + CLI) |
| Services / kernel drivers | 2 / 3 | none |
| Network | Razer cloud, account | none |
| In-game polling | rewrites flash on every game start | volatile live slot, no flash wear |

## Features

<img src="docs/img/states.svg" width="640" alt="One icon: colour and bar show the mouse battery (green, amber, red, blue when charging, grey when asleep), the text shows the polling rate (1k at the desktop, 4k or 8k in games)">

- **One tray icon**: colour and level bar = mouse battery, text = the polling rate in use right now. Anti-aliased, crisp at any display scale. Percent in the tooltip, one warning at 15 %.
- **Desktop and in-game rates** per device, 125–8000 Hz, switched automatically.
- **Game detection** from the NVIDIA driver's profile list plus game library folders (Steam, Epic, GOG, Xbox, EA, Ubisoft, Riot): no game service, no process logging.
- **Works with other Razer mice and keyboards**: devices are detected and probed automatically (see [Devices](#devices)).
- **Static white keyboards, mice with lighting off**, or any static colour per kind, stored on the devices.
- Re-applies settings after replug and resume, picks up a waking mouse within seconds, re-creates its icons when Explorer restarts. Plain ini file.

## How it works

```mermaid
flowchart LR
    subgraph tray["razer-tray.exe"]
        direction TB
        UI["UI thread<br/>icons · menu · game scan every 3 s"]
        W["worker thread<br/>HID I/O"]
        UI <--> W
    end
    NV[("NVIDIA driver<br/>profile list")] -- "game exe names<br/>at start, delta only" --> UI
    LIB[("game library folders<br/>steamapps\common, Epic …")] -- "exe path" --> UI
    W <-- "90-byte HID<br/>feature reports" --> M["Razer mice<br/>(wired or dongle)"]
    W <-- "90-byte HID<br/>feature reports" --> K["Razer keyboards"]
```

```mermaid
stateDiagram-v2
    direction LR
    Desktop: Desktop · stored rate (1k)
    Game: Game · live rate (4k / 8k)
    [*] --> Desktop
    Desktop --> Game: game seen in 2 scans · front-only: game window in front
    Game --> Desktop: game gone for 2 scans · front-only: other window in front · tray exits
```

A process counts as a game when its exe is in NVIDIA's list **or** it runs from a game library
folder (indie games NVIDIA has no profile for), it runs in your session outside `C:\Windows`, owns a
visible window and is not on the built-in deny list (browsers, launchers, overlay helpers).
A minimized game still counts; with *Only while the game window is in front* (`boost_foreground_only=1`)
the rates follow the foreground window instead and switch the moment you Alt+Tab.
Add games, folders or exclusions in the ini; `razerctl -v games` shows why a process does or doesn't count.

## Install

1. Download `razer-tray.exe` and `razerctl.exe` from [Releases](../../releases) and check them against
   `SHA256SUMS`, or build them yourself (see [Build & release](#build--release)).
   The exes are not code-signed, so SmartScreen may ask: *More info → Run anyway*. Releases after
   0.2.0 carry build provenance instead: `gh attestation verify razer-tray.exe --repo kaiulb/razer-tray` checks
   that the exe was built by this repository's release workflow, and from which commit.
2. Put both in a folder, e.g. `C:\Program Files\RazerTray\`, and run `razer-tray.exe --autostart` once.
   It starts and adds itself to autostart (menu: *Start with Windows*).
3. Close Razer Synapse. While Synapse runs, razer-tray only shows status and changes nothing.

**Uninstall:** untick *Start with Windows*, *Exit*, delete the two exes and `%APPDATA%\RazerTray`.

**Removing Synapse** (optional): `scripts\remove-synapse.ps1` in an elevated PowerShell. It is
**experimental**: it removes all Razer software, services and drivers, also for Razer products that
still need Synapse. Run it without arguments first (dry run); `-Apply` asks for confirmation.

## Configure

Out of the box razer-tray only reads: battery, polling rates and running games. Static white, static
colours, mouse lighting off and in-game rates are opt-in. Right-click the tray icon for rates, game switching,
lighting and autostart.
Everything else lives in `%APPDATA%\RazerTray\razer-tray.ini` ([example](razer-tray.example.ini)):

```ini
[settings]
mouse_hz=1000           ; desktop
mouse_game_hz=4000      ; in game
keyboard_hz=1000
keyboard_game_hz=8000
game_boost=1            ; switch to the in-game rates while a game runs
boost_foreground_only=1 ; only while the game window is in front
keyboard_static_white=1
; or any static colour (RRGGBB); the two switches above and below win over it
;keyboard_color=FF0000
;mouse_color=FF0000
mouse_lighting_off=1
icon_text=1             ; 1 mouse rate, 2 keyboard rate, 0 battery %
[games]
add=mygame.exe
ignore=someapp.exe
; extra game folders, comma separated
paths=D:\Games\
```

## razerctl

```text
razerctl list                      detected devices: kind, USB id, control interface
razerctl status                    probe every device: features, polling (live/stored), battery, lighting zones
razerctl poll mouse 8000 [live]    set a rate (stored slot unless "live"; legacy devices 125/500/1000)
razerctl white keyboard 100        static white on every zone, percent brightness
razerctl color mouse FF0000        static colour (RRGGBB) on every zone, optional percent brightness
razerctl off mouse                 lighting off on every zone
razerctl -v games                  running game + why each candidate does (not) count
razerctl raw "#0" 02 07 80 00      any command, hex (devices: mouse, keyboard, USB product id, #index)
```

`razerctl status` shows the rate set on the device. To measure what the mouse really sends, run a
mouse-rate tester in the foreground: Windows 11 limits raw mouse input to background apps to about
125 reports/s, so a tester in the background reads ~125 at any rate.

## Devices

Any Razer device with a control interface is picked up automatically: razer-tray groups its HID
interfaces by physical USB device, decides mouse / keyboard / other from the HID collections, and asks
the device what it supports.

```mermaid
flowchart LR
    A["USB device<br/>VID 1532"] --> B{"91-byte<br/>feature report?"}
    B -- no --> X["ignored"]
    B -- yes --> C["kind from first interface<br/>mouse · keyboard · other"]
    C --> D["probe: firmware · mode · battery<br/>polling command · lighting zones"]
    D --> E["tray: battery, rates,<br/>lighting per kind"]
```

| Feature | How it adapts | Tested |
|---|---|---|
| Polling | 8K command (125–8000 Hz, live + stored slot) or the older command (125/500/1000 Hz); unsupported rates fall back to the next lower one | 8K command, older command (Basilisk V2) |
| Battery | any device that answers the battery command; the icon follows the main mouse | Viper V3 Pro |
| Lighting | Chroma zones from the device's own zone list, or older per-LED zones; keyboards static white, mice off, or a static colour | Chroma zones |
| Several devices | menu lists every device with battery and rate; rates apply per kind | 1 mouse + 1 keyboard |

Tested hardware: Viper V3 Pro via HyperSpeed dongle (`1532:00C1`), Huntsman V2 TKL (`1532:026B`),
Basilisk V2 (`1532:0085`: older polling command, zones 1 and 4) and BlackWidow Elite (`1532:0228`:
lighting only, it answers neither polling command). The older LED commands follow Synapse's command
tables but are untested without such a device. `razerctl status` output from other devices helps. Headsets and products on Razer's newer
device protocols are not supported. Protocol details: [docs/PROTOCOL.md](docs/PROTOCOL.md).

Not included: Snap Tap. The Huntsman V2 TKL has no firmware support; Synapse emulated it through
its drivers. Options are in [docs/PROTOCOL.md](docs/PROTOCOL.md#snap-tap-not-implemented).

## Build & release

`./build.sh` cross-compiles both exes with mingw-w64 in a few seconds (Windows/MSYS2 notes in the
script); `tests/run.sh` runs the unit tests with the host compiler. CI builds every push and pull
request. Bumping the version in `src/version.h` on `main` publishes release `v<version>` with both
exes, `SHA256SUMS` and build provenance.

## Safety & privacy

- No input injection: razer-tray sends the devices' own settings commands (HID feature reports) and
  reads the NVIDIA profile list. Keystrokes and mouse movement are never touched.
- Device writes: polling rate, lighting and device mode, only what differs and only for what you
  switched on. In-game rates use the volatile live slot where the device has one.
- No network, no telemetry, no account. The log (`%APPDATA%\RazerTray\razer-tray.log`, max 256 KB)
  holds device names, rates and the names of detected games, and stays on your PC.

## License & credits

MIT, see [LICENSE](LICENSE). NVAPI function IDs and structure layouts follow NVIDIA's public NVAPI
headers (MIT). Razer, Synapse and Chroma are trademarks of Razer Inc., NVIDIA is a trademark of NVIDIA
Corporation; this project is not affiliated with either.
