<div align="center">

# razer-tray

**Everything I used from Razer Synapse, in one 55 KB Windows tray app.**<br>
Mouse battery · polling rate per app · static keyboard lighting · no services, no drivers, no cloud.

<img src="docs/img/tray.svg" width="600" alt="The razer-tray icon in the Windows 11 taskbar: blue with a full battery bar because the mouse is charging, 1k at the desktop, 4k in a game">

</div>

## Synapse vs razer-tray

| | Razer Synapse 4 | razer-tray |
|---|---|---|
| Processes | 13 (Electron + services) | 1 |
| RAM | ~800 MB | ~3.5 MB |
| Disk | ~1.8 GB incl. caches | 96 KB (tray + CLI) |
| Services / kernel drivers | 2 / 3 | none |
| Network | Razer cloud, account | none |
| In-game polling | rewrites flash on every game start | volatile live slot, no flash wear |

## Features

<img src="docs/img/states.svg" width="640" alt="One icon: colour and bar show the mouse battery (green, amber, red, blue when charging, grey when asleep), the text shows the polling rate (1k at the desktop, 4k or 8k in games)">

- **One tray icon**: colour and level bar = mouse battery, text = the polling rate in use right now. Anti-aliased, crisp at any display scale. Percent in the tooltip, one warning at 15 %.
- **Desktop and in-game rates** per device, 125–8000 Hz, switched automatically.
- **Game detection** from the NVIDIA driver's profile list plus game library folders (Steam, Epic, GOG, Xbox, EA, Ubisoft, Riot): no game service, no process logging.
- **Static white keyboard** at full brightness, stored on the keyboard.
- Re-applies settings after replug and resume, re-creates its icons when Explorer restarts. Plain ini file.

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
    W <-- "90-byte HID<br/>feature reports" --> M["Viper V3 Pro<br/>(HyperSpeed dongle)"]
    W <-- "90-byte HID<br/>feature reports" --> K["Huntsman V2 TKL"]
```

```mermaid
stateDiagram-v2
    direction LR
    Desktop: Desktop · stored rate (1k)
    Game: Game · live rate (4k / 8k)
    [*] --> Desktop
    Desktop --> Game: game window seen in 2 scans
    Game --> Desktop: game gone for 2 scans / tray exits
```

A process counts as a game when its exe is in NVIDIA's list **or** it runs from a game library
folder (indie games NVIDIA has no profile for), it runs in your session outside `C:\Windows`, owns a
visible window and is not on the built-in deny list (browsers, launchers, overlay helpers).
Add games, folders or exclusions in the ini; `razerctl -v games` shows why a process does or doesn't count.

## Install

```sh
./build.sh                       # macOS/Linux with mingw-w64 → bin/
```

```powershell
# on Windows: copy bin\razer-tray.exe and bin\razerctl.exe to C:\Program Files\RazerTray\, then
& "C:\Program Files\RazerTray\razer-tray.exe" --autostart    # starts and adds itself to autostart

# Synapse must not run alongside. To remove it completely (elevated, dry run first):
.\scripts\remove-synapse.ps1
.\scripts\remove-synapse.ps1 -Apply
```

## Configure

Right-click the tray icon for rates, game switching, lighting and autostart.
Everything else lives in `%APPDATA%\RazerTray\razer-tray.ini` ([example](razer-tray.example.ini)):

```ini
[settings]
mouse_hz=1000          ; desktop
mouse_game_hz=4000     ; in game
keyboard_hz=1000
keyboard_game_hz=8000
icon_text=1            ; 1 mouse rate, 2 keyboard rate, 0 battery %
[games]
add=mygame.exe
ignore=someapp.exe
; extra game folders, comma separated
paths=D:\Games\
```

## razerctl

```text
razerctl status                    firmware, mode, polling (live/stored), battery, lighting
razerctl poll mouse 8000 [live]    set a rate (stored slot unless "live")
razerctl white keyboard 100        static white, percent brightness
razerctl -v games                  running game + why each candidate does (not) count
razerctl raw mouse 02 07 80 00     any command, hex
```

## Devices

| USB ID | Device | Tested |
|---|---|---|
| `1532:00C1` | Viper V3 Pro via HyperSpeed dongle | battery, charging, 125–8000 Hz |
| `1532:00C0` | Viper V3 Pro wired | same protocol, not tested |
| `1532:026B` | Huntsman V2 TKL | lighting, 125–8000 Hz |

Other Razer devices that speak the same protocol should work after adding their PID to
`rz_models[]` in [`src/razer.c`](src/razer.c). Protocol details: [docs/PROTOCOL.md](docs/PROTOCOL.md).

Not included: Snap Tap. The Huntsman V2 TKL has no firmware support; Synapse emulated it through
its drivers. Options are in [docs/PROTOCOL.md](docs/PROTOCOL.md#snap-tap-not-implemented).
