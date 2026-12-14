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
- **Works with other Razer mice and keyboards**: devices are detected and probed automatically (see [Devices](#devices)).
- **Static white keyboards, mice with lighting off**, stored on the devices.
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
    W <-- "90-byte HID<br/>feature reports" --> M["Razer mice<br/>(wired or dongle)"]
    W <-- "90-byte HID<br/>feature reports" --> K["Razer keyboards"]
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
razerctl list                      detected devices: kind, USB id, control interface
razerctl status                    probe every device: features, polling (live/stored), battery, lighting zones
razerctl poll mouse 8000 [live]    set a rate (stored slot unless "live"; legacy devices 125/500/1000)
razerctl white keyboard 100        static white on every zone, percent brightness
razerctl off mouse                 lighting off on every zone
razerctl -v games                  running game + why each candidate does (not) count
razerctl raw "#0" 02 07 80 00      any command, hex (devices: mouse, keyboard, USB product id, #index)
```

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
| Polling | 8K command (125–8000 Hz, live + stored slot) or the older command (125/500/1000 Hz); unsupported rates fall back to the next lower one | 8K command |
| Battery | any device that answers the battery command; the icon follows the main mouse | Viper V3 Pro |
| Lighting | Chroma zones from the device's own zone list, or older per-LED zones; keyboards static white, mice off | Chroma zones |
| Several devices | menu lists every device with battery and rate; rates apply per kind | 1 mouse + 1 keyboard |

Tested hardware: Viper V3 Pro via HyperSpeed dongle (`1532:00C1`) and Huntsman V2 TKL (`1532:026B`).
The older polling and LED commands follow Synapse's command tables but are untested without such a
device. `razerctl status` output from other devices helps. Headsets and products on Razer's newer
device protocols are not supported. Protocol details: [docs/PROTOCOL.md](docs/PROTOCOL.md).

Not included: Snap Tap. The Huntsman V2 TKL has no firmware support; Synapse emulated it through
its drivers. Options are in [docs/PROTOCOL.md](docs/PROTOCOL.md#snap-tap-not-implemented).
