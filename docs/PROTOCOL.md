# Razer HID protocol notes

Command bytes and names come from the device command tables of **Razer Synapse 4.0.896** (Windows,
December 2026) for the Viper V3 Pro and the Huntsman V2 TKL. Verified against the real devices with
`razerctl`. The report format and many of these commands are also documented by
[OpenRazer](https://github.com/openrazer/openrazer), the open-source Linux driver.

Synapse product ids are the decimal USB PIDs: `192` = `1532:00C0` Viper V3 Pro wired,
`193` = `1532:00C1` Viper V3 Pro via HyperSpeed dongle, `619` = `1532:026B` Huntsman V2 TKL.

## Transport

```mermaid
sequenceDiagram
    participant App as razer-tray
    participant Dev as device (control collection)
    App->>Dev: HidD_SetFeature(report id 0 + 90 bytes, status 0, tid n)
    loop until status != busy (4 ms wired / 20 ms wireless)
        App->>Dev: HidD_GetFeature(91 bytes)
        Dev-->>App: status · tid n · class/id · data
    end
```

- Feature report, report id 0, 90-byte payload → 91-byte buffer.
- One transaction at a time: a second process polling the same device can read back the other's
  response. razer-tray and razerctl share the named mutex `Global\RazerTray.HID` (current user only,
  3 s wait) around send + read back.
- Control collection = the HID collection with `FeatureReportByteLength == 91`:
  Viper V3 Pro on `MI_00` (mouse collection), Huntsman V2 TKL on `MI_03` (consumer control).
  Keyboard and mouse collections are held exclusively by Windows; open them with access `0`,
  feature reports still work.
- Skip `RZVIRTUAL` collections (Razer's virtual bus driver).
- Works with or without Razer's kernel drivers installed.
- razer-tray groups collections by physical USB device (parent of the per-interface node), takes the
  91-byte collection with the lowest interface number, and classifies the device by the collections on
  its first interface: mouse (`01:02`) or keyboard (`01:06`). Mice also expose keyboard collections for
  macros and keyboards expose mouse collections, so "any mouse collection" is not enough.

## Report layout

| byte | meaning |
|---|---|
| 0 | status: `0` new · `1` busy · `2` ok · `3` failed · `4` timeout (dongle cannot reach the mouse) · `5` not supported |
| 1 | transaction id; Synapse cycles `0…30` and expects the echo |
| 2–4 | `0` (remaining packets, protocol type) |
| 5 | data size |
| 6, 7 | command class, command id (bit 7 of the id = get) |
| 8–87 | arguments |
| 88 | XOR of bytes 2…87 |

## Commands

| what | size class id | arguments → response |
|---|---|---|
| Get / Set Device Mode | `02 00 84` / `02 00 04` | → `[mode, 0]` · set `[mode, 0]` · `0` normal, `3` driver (Synapse) |
| Get Firmware Version | `02 00 81` | → `[major, minor]` |
| Get USB High Speed Polling Period | `02 00 C0` | `[slot]` → `[slot, code]` |
| Set USB High Speed Polling Period | `02 00 40` | `[slot, code]` · `01`=8000 `02`=4000 `04`=2000 `08`=1000 `10`=500 `20`=250 `40`=125 Hz |
| Get Battery Level | `02 07 80` | `[0]` → `[0, level]` · percent = ⌊level / 255 × 100⌋ |
| Get Device Charging Status | `02 07 84` | `[0]` → `[0, state]` · `0` none/full `1` charging `4` fast `5` full-charging `6` limit |
| Get Chroma Effect | `50 0F 82` | `[1, region]` → `[profile, region, effect, flags, rate, nColors, r, g, b …]` |
| Set Chroma Effect | `09 0F 02` | `[1, region, effect, 0, 0, 1, r, g, b]` · effect `0` off `1` static `3` spectrum |
| Get / Set Chroma Brightness | `03 0F 84` / `03 0F 04` | `[1, region (, 0…255)]` |
| Get Chroma Region ID List | `50 0F 80` | → 5-byte entries `[zone, update rate, data type, columns, rows]` × n (n = size / 5) |
| Get / Set Device Polling Period (older devices) | `01 00 85` / `01 00 05` | `[code]` · `01`=1000 `02`=500 `08`=125 Hz, no slots |
| Get / Set LED State (older devices) | `03 03 80` / `03 03 00` | `[1, led (, 0/1)]` |
| Get / Set LED RGB | `05 03 81` / `05 03 01` | `[1, led (, r, g, b)]` |
| Get / Set LED Effect | `03 03 82` / `03 03 02` | `[1, led (, effect)]` · `0` static |
| Get / Set LED Brightness | `03 03 83` / `03 03 03` | `[1, led (, 0…255)]` |
| Set LED Matrix Effect (older keyboards) | `04 03 0A` | static: `[06, r, g, b]` |

Zones: `0` all, `1` scroll wheel, `3` battery, `4` logo, `5` backlight, `16`/`17` right/left side.
The Huntsman V2 TKL lists one zone, `05 19 03 06 16`: backlight, RGB matrix 6 × 22.
The Viper V3 Pro answers *not supported* to every lighting command (it has no LEDs).
The class `03` LED commands come from Synapse's command tables and are untested.

## Polling slots

```mermaid
flowchart LR
    S1["slot 1 · stored (flash)<br/>Synapse writes here"] -- "write also sets" --> L
    S0["slot 0 · live"] --> L(("current<br/>rate"))
    R["replug / power cycle"] -. "live ← stored" .-> L
```

- **Slot 1** is persistent. Synapse always uses it, including its "in-game polling rate" feature,
  so every game start/stop is a flash write.
- **Slot 0** changes only the current rate. razer-tray uses it for in-game rates: no flash wear, and a
  crash or replug falls back to the stored desktop rate.

## Game list from the NVIDIA driver

The driver's application profile database (`%ProgramData%\NVIDIA Corporation\Drs\nvdrsdb0.bin`,
the list behind "Manage 3D settings → Program settings") is read through NVAPI, resolved at runtime
via `nvapi_QueryInterface`:

| function | id |
|---|---|
| `NvAPI_Initialize` | `0x0150E828` |
| `NvAPI_DRS_CreateSession` / `DestroySession` | `0x0694D52E` / `0xDAD9CFF8` |
| `NvAPI_DRS_LoadSettings` | `0x375DBD6B` |
| `NvAPI_DRS_EnumProfiles` / `GetProfileInfo` | `0xBC371EE0` / `0x61CD6FD6` |
| `NvAPI_DRS_EnumApplications` | `0x7FA2173A` |

A December 2026 driver has ~7,750 profiles with ~10,900 distinct exe names. The list also contains
non-games (browsers, Office, Discord, launchers, overlay helpers, Windows shell processes, generic
names like `launcher.exe`), hence razer-tray's extra rules: deny list, same session, user-openable
process outside `%WINDIR%`, visible top-level window. Indie games often have no NVIDIA profile, so
programs in game library folders (`\steamapps\common\`, Epic, GOG, Xbox, EA, Ubisoft, Riot) count too.

With `boost_foreground_only=1` only the process that owns the foreground window (`GetForegroundWindow`)
can count, and a `SetWinEventHook(EVENT_SYSTEM_FOREGROUND)` callback re-checks on every foreground
change, so Alt+Tab switches the rates at once instead of after the next two scans.

## Snap Tap (not implemented)

The Huntsman V2 TKL (firmware v1.0) has no Snap Tap (SOCD, last key wins, e.g. A+D) in its firmware:
Synapse did it in software through Razer's drivers, so it is gone once both are removed.

Ways to add it back to razer-tray later:

- **Low-level keyboard hook** (`WH_KEYBOARD_LL` + `SendInput`): no driver, simple. Games and anti-cheats can
  see the corrected keys as injected (`LLKHF_INJECTED`, raw input without a device handle).
  Limit it to detected games, otherwise fast typing rolls can repeat a key.
- **Kernel filter driver** (e.g. the third-party Interception driver): keys look like hardware input, but
  some anti-cheats block or flag these drivers.
- Valve kicks players who use Snap Tap or SOCD on official CS2 servers, whichever way it is done.

## Removing Synapse 4 silently

`RazerInstaller.exe /uninstall true /silent true /app anne` (`anne` = Synapse 4) only starts the
component uninstaller and exits, which kills it. What works: run each component's uninstaller and wait,
`%WINDIR%\Installer\Razer\<component>\uninstall.exe "/U:<same folder>\uninstall.xml" /S` for
`Razer Synapse`, then `RazerAppEngine Upgrade`. `scripts/remove-synapse.ps1` does this and cleans up
the rest (driver packages, services, folders, firewall rules).
