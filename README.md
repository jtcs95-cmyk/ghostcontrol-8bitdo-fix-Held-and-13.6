# ghostcontrol-8bitdo

**Xbox, Switch, XInput, and HID/D-input controllers on a jailbroken PS5 — wired or via 8BitDo adapters — as real DualSense pads.**

[![License: GPL v3](https://img.shields.io/badge/license-GPL--3.0--or--later-blue.svg)](LICENSE)
![Platform](https://img.shields.io/badge/platform-PS5%20payload-003791)
![Tested](https://img.shields.io/badge/tested-PS5%20Slim%20FW%2012.60-success)
![Version](https://img.shields.io/badge/version-0.8-informational)

A lightweight rework of [GhostControl](https://github.com/StonedModder/Ghostcontrol-PS5-USB-Controller-Patcher) by StonedModder.
Built to be small, quiet, and safe next to the other payloads you run. The console sees a virtual DualSense for each
controller: it works in menus, games, and the user picker like a real one. Buttons, sticks, and triggers can be
remapped on a page in the console's own browser, with profiles you switch from the controller.

> **Homebrew.** This is an unofficial, community-made homebrew project. It is **not affiliated with, endorsed by or
> connected to** Sony Interactive Entertainment, Microsoft / Xbox, Nintendo or 8BitDo in any way. See the [disclaimer](#disclaimer).

---

## Contents

- [Compatibility](#compatibility)
- [Features](#features)
- [Button mapping](#button-mapping)
- [Mapper and profiles](#mapper-and-profiles)
- [Installation](#installation)
- [Usage](#usage)
- [How it works](#how-it-works)
- [Known limitations](#known-limitations)
- [Building](#building)
- [Credits and license](#credits-and-license)
- [Disclaimer](#disclaimer)

## Compatibility

Up to **4 controllers at once**, in any mix of wired pads and adapters. Whatever you plug in, the console sees a virtual DualSense.

| Controller / Adapter | Mode / Connection | Analog Triggers | Wake Button | Status |
|---|---|---|---|---|
| **8BitDo USB Adapter 2** | **XInput** (`View + ↑` 3 s) | Yes | Xbox / Menu | ✅ Tested |
| | **D-Input / HID** (`View + ←` 3 s) | Yes | Any button | ✅ Tested (incl. Joy-Con) |
| | **Switch** (`View + LB` 3 s) | On/Off | Xbox / Menu | ✅ Tested |
| **Xbox One / Series / Elite / Elite 2** | USB cable (GIP) | Yes | Xbox | ✅ Tested |
| | Licensed GIP wired pads (PDP, PowerA, Hori, Razer, Thrustmaster, Turtle Beach, Mad Catz, 8BitDo, GameSir, SCUF, Nacon, ASUS…) | Yes | Xbox | Accepted |
| **Xbox 360 / XInput pads, 2.4 GHz dongles & fight sticks** | USB (`ff/5d/01`, e.g. GP2040-CE in Xbox mode) | Yes | Xbox / Menu | ✅ Supported |
| **HID / DirectInput gamepads** | USB cable (self-describing HID, incl. **Xbox Nano**, **GameSir G7 SE**) | Yes (if pad has them) | Any button | ✅ Tested |
| **Switch Pro & NSO pads** | USB cable (`057e:2009`, `2017`, `2019`, `201a`, GP2040-CE in Switch mode) | On/Off | Xbox / Menu | ✅ Supported |
| **Third-party DualShock 4 clones** | USB cable (explicit non-Sony VID:PIDs) | Yes | PS | Accepted |
| **Google Stadia Controller** | USB cable (`18d1:9400`) | Yes | Any button | Experimental, untested |

**Not supported:**
- **Xbox Wireless Adapter** and **direct Bluetooth to the PS5** (GhostControl only works with USB devices — use a USB cable or a USB adapter like the 8BitDo Adapter 2).
- **8BitDo Adapter 2 in Mac / DS4 mode** (`054c:05c4`) — switch it to **XInput** (`View + ↑`), **D-Input** (`View + ←`), or **Switch** (`View + LB`).
- **Sony DualShock 4 / DualSense / DualSense Edge / Access** — left to the console, which already supports them natively.

## Features

- **Five USB protocols in one payload:** XInput, self-describing HID / D-input, Switch Pro, wired Xbox (GIP), and explicit third-party DS4.
- **Up to 4 controllers at once**, in any mix, with hot-plug and rest-mode recovery.
- **Rumble** in PS4 games and anything that uses the classic pad API (emulators, ports, streaming clients), with per-motor strength 0–200% and an on/off switch on the mapping page. PS5-native games send haptics as audio, which a virtual pad cannot receive, so they do not rumble.
- **DualSense-style user assignment:**
  - pressing the wake button opens the console's *"Who is using this controller?"* dialog (or signs in on the sign-in screen);
  - *"Turn off"* in the console's controller menu, *"Change user"*, and user sign-out are followed cleanly with no stuck ghost pads;
  - stale virtual pads left by a crashed/killed run are purged on startup.
- **In-console button mapper** on port `8096`, opened from a **Media** tile:
  - press-to-bind button picker (press the physical button you want to assign — no scrolling a big table);
  - **Test buttons** mode to inspect live inputs, sticks and triggers without triggering browser shortcuts, plus **Test rumble** per motor;
  - each controller's live input rate (Hz) and a **debug log** switch, so a bug report needs no special build;
  - sticks & triggers tuning (swap sticks, invert axes, dead zones, trigger press points);
  - light and dark themes; accidental Circle-exit guard (hold Circle to leave the page).
- **Shared profiles** with symbol names (*Bolt, Leaf, Drop, …*); each controller remembers its own, and **Menu + RB / LB** switches profiles in game without touching the Xbox/PS button.
- **Safe by design:**
  - only external USB buses (`ugen1.*`, `ugen2.*`) are scanned;
  - devices are identified read-only by class and descriptors — storage, hubs, audio devices, keyboards, mice, and idle 8BitDo receivers are never claimed.
- **Lightweight:** single thread, single ELF (~250 KB, web page included), no system hooks or patches.

## Button mapping

The built-in **Default** profile. Everything except the shortcuts below can be remapped in the [mapper](#mapper-and-profiles).

| Xbox | PlayStation |
|---|---|
| A / B / X / Y | Cross / Circle / Square / Triangle |
| LB / RB | L1 / R1 |
| LT / RT | L2 / R2 (analog on XInput, HID, GIP, DS4; on/off on Switch) |
| L-stick / R-stick click | L3 / R3 |
| View | Create |
| Menu | Options |
| Xbox / Guide | PS |
| **View + Menu** together (selectable) | Touchpad click |
| Hold **View** (selectable), flick the **right stick** | Touchpad swipe |
| Share (Series X\|S, GIP) / Capture (Switch) | Touchpad click |
| **Menu + LB / RB** | Previous / Next profile |

Stick Y orientation is converted automatically for all protocols. If you also use **8BitDo Ultimate Software**, leave stick Y inversion off there so axes are not inverted twice.

## Mapper and profiles

<p align="center">
  <img src="docs/page-light.png" width="49%" alt="Mapper page, light theme">
  <img src="docs/page-dark.png" width="49%" alt="Mapper page, dark theme">
</p>

**Open it** from the **Media** tab (*GhostControl 8BitDo* tile, added automatically on first start) or from any browser on your network at `http://<ps5-ip>:8096/`.

- **Remapping:** click any PlayStation button row and press the physical button you want to assign. Several controller buttons can trigger the same PlayStation button (e.g. `Cross ← A + R3`). `Cross` is protected from being cleared empty so you cannot lock yourself out.
- **Test buttons:** opens a clean live view showing every button you press while suppressing console browser shortcuts (Triangle, Circle, etc.).
- **Leaving the page on PS5:** a single Circle press will not accidentally close the page — hold **Circle** (~1 s) to exit.
- **Sticks & triggers:** swap sticks, invert any axis, dead zone per stick, LT / RT press point, View + Menu touchpad toggle.
- **Profiles:** shared across all controllers, stored as plain text in `/data/ghostpad/profiles/<Name>.ini` and `/data/ghostpad/controllers/<id>.ini`. **Default** is read-only; **Apply** updates the active profile, **Save as new profile** picks the next free symbol (*Bolt, Leaf, Drop, Heart, Moon, Sun, …*). Switch profiles anytime with **Menu + LB / RB**.

## Installation

Requires a jailbroken PS5 with a payload loader. Developed and tested on **PS5 Slim, FW 12.60, kstuff-lite, Payload Manager 0.6.3**. Also tested on **PS5 (original "fat" model), FW 12.40**, with an **8BitDo Ultimate 2**.

### From Payload Manager (recommended)

1. Open Payload Manager (port `8084`) → **Settings** → **Manage Sources** → **Add Source**.
2. Paste:
   ```
   https://github.com/kh-mitya/ghostcontrol-8bitdo/releases/latest/download/payloads.json
   ```
3. Install and start **GhostControl 8BitDo** from the catalog.

### Manual

1. Download `GC_v0.8_8bitdo.elf` from [Releases](../../releases). Keep the filename so Payload Manager recognizes the name and version.
2. Upload it in Payload Manager (port `8084`), or send it to an ELF loader (port `9021`):
   ```bash
   nc -q0 <ps5-ip> 9021 < GC_v0.8_8bitdo.elf
   ```
3. A notification *"GhostControl — v0.8 started"* appears, and on first start a *GhostControl 8BitDo* tile appears in **Media**.

## Usage

### 8BitDo USB Adapter 2

1. Plug the adapter into the PS5 and pair your controller with it.
2. Pick your preferred mode on the adapter (hold for 3 s):
   - **XInput (`View + ↑`)** — recommended: analog triggers, standard Xbox layout;
   - **D-Input / HID (`View + ←`)** — analog triggers, works with Joy-Cons and arbitrary pads, wakes on any button;
   - **Switch (`View + LB`)** — digital triggers, Capture acts as Touchpad click.
3. When the toast appears (*"GhostControl · Controller 1 — XInput · 2dc8:3106 — Press Xbox to connect"*), press **Xbox** (or **Menu**, or any button in HID mode) → *"Connected"*.

### Wired controllers & 2.4 GHz dongles

Plug the controller (or dongle) into any USB port and press the wake button shown in the notification. Each controller opens the console's *"Who is using this controller?"* dialog when activated.

### Stop / update

Launch the new payload directly — it asks the running instance to release its controllers and takes over. You can also click **Kill process** at the bottom of the mapping page, or create `/data/ghostpad/stop`. Power-off, restart, and rest mode release controllers automatically.

> ⚠️ **Do not force-kill the process** from a task manager; killing mid-USB-transfer can crash the console.

Logs are written to `/data/ghostpad/ghostcontrol-8bitdo.log` (capped at 1 MB; previous run in `.log.prev`). **Save log** on the mapping page downloads both.

## How it works

```
 8BitDo adapters (XInput / HID / Switch) ──┐
 wired Xbox (GIP), XInput, HID, DS4 ───────┼─► /dev/ugen1-2.* ─► ghostcontrol-8bitdo ─► virtual DualSense ─► PS5
 …up to 4 controllers ─────────────────────┘     (USB fs ioctls)      (one thread)       (scePadVirtualDevice*)
```

| File | Purpose |
|---|---|
| `src/main.c` | Slots, USB scan & transfer loop, virtual pads, lifecycle, notifications |
| `src/usb_guard.c`, `src/usb_guard.h` | Read-only, fail-closed USB device classification |
| `src/xinput_pad.c` | Xbox 360 / XInput USB protocol |
| `src/hid_pad.c`, `src/hid_usb.c`, `src/hid_cache.c` | Self-describing HID report descriptor parser, cache, and decoder |
| `src/pad_maps.c` | Per-VID:PID button layouts for non-standard HID pads (Xbox Nano, G7 SE, 8BitDo D-input) |
| `src/switch_pad.c` | Switch Pro & NSO USB protocol |
| `src/gip_pad.c` | Xbox One / Series USB protocol (GIP) |
| `src/ds4_pad.c` | Third-party DualShock 4 report decoder |
| `src/pad_rules.h` | Pure lifecycle & retry rules (host-tested) |
| `src/mbus.c` | Console controller bus: owner tracking, turn-off & sign-out detection |
| `src/mapper.c` | Profiles, button remapping, stick/trigger processing, shortcuts |
| `src/web.c`, `assets/index.html` | Mapping page, live tester, and HTTP API on port `8096` |
| `src/shortcut.c`, `assets/icon0.png` | Media tile registration |

## Known limitations

- No player LEDs. Rumble works in PS4 games and emulators, not in PS5-native games (they use haptics).
- No Xbox Elite Series 2 back paddles (hardware paddles mapped in slots 1–3 via Xbox Accessories still work over the adapter).
- Switch protocol triggers are digital (on/off); use XInput or D-Input mode on the 8BitDo Adapter 2 for analog triggers.
- Adapters without a unique USB serial remember their profile per USB port.

## Building

Requires the [PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk).

```bash
export PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk
make                        # → ghostcontrol-8bitdo.elf
make GC_TESTER=1            # optional: diagnostic HID/USB tester logging
make send PS5_HOST=<ip>     # optional: send to an ELF loader on port 9021
```

Host unit and mutation tests (no PS5 SDK needed):

```bash
bash tests/run.sh
bash tests/mutations.sh
```

## Credits and license

- [StonedModder](https://github.com/StonedModder) for [GhostControl](https://github.com/StonedModder/Ghostcontrol-PS5-USB-Controller-Patcher), the base of this project.
- The Linux kernel [`xpad`](https://github.com/torvalds/linux/blob/master/drivers/input/joystick/xpad.c) driver, the reference for the Xbox GIP and Xbox 360 / XInput protocols.
- [`xpadneo`](https://github.com/atar-axis/xpadneo) (PR #640), reference for the Xbox Nano HID button layout.
- [ps5-payload-dev](https://github.com/ps5-payload-dev/sdk) for the PS5 Payload SDK.
- [itsPLK](https://github.com/itsPLK) for [PS5 Payload Manager](https://github.com/itsPLK/ps5-payload-manager) (custom repository schema).
- [jpemendonca](https://github.com/jpemendonca) for [OmniPad-CE](https://github.com/jpemendonca/OmniPad-CE) (Media tile registration pattern, Ximput wake code).

Licensed under **GPL-3.0-or-later**, like the original GhostControl. See [LICENSE](LICENSE).

## Disclaimer

- This is **homebrew software** for jailbroken consoles, made by enthusiasts.
- It is **not affiliated with, authorized, endorsed or supported by** Sony Interactive Entertainment, Microsoft Corporation / Xbox, Nintendo or 8BitDo (Shenzhen 8BitDo Tech Co., Ltd.), nor by any of their partners.
- PlayStation, PS5 and DualSense are trademarks of Sony Interactive Entertainment Inc. Xbox and Xbox Elite are trademarks of Microsoft Corporation. Nintendo Switch is a trademark of Nintendo. 8BitDo is a trademark of 8BitDo. All other trademarks belong to their respective owners and are used here only to describe compatibility.
- No proprietary code, firmware or keys from these companies are included.
- The software is provided **"as is", without warranty of any kind** (see [LICENSE](LICENSE)). Running homebrew on a console is at your own risk.
