# Compatibility

What GhostControl drives today, and how it knows. Every row is a path the payload
actually implements; **status** says whether anyone has seen it work on a console.

Status values:

- **verified on console** — the owner pressed buttons on a PS5 and it worked;
- **needs console test** — the code path exists and its parser is unit-tested, but no
  real device has been through it on a console yet.

| Path | VID:PID | Buttons | Axes | Triggers | D-pad | Vibration | Status | Notes |
|---|---|---|---|---|---|---|---|---|
| Switch | 057e:2009 (8BitDo adapter in Switch mode), 057e:2017/2019/201a (NSO pads) | `hid: map` (Switch report) | both sticks | LT/RT are on/off only | hat | none | **verified on console** | 8BitDo adapter in Switch mode; own handshake `80 02` / `80 04` |
| GIP | any vendor with interface ff/47/d0 (Microsoft, PowerA, PDP, Hori, Razer, 8BitDo, …) | own report | both sticks | analog | hat | command `0x09` is known but **not implemented** | **verified on console** (wired Xbox pad) | needs an OUT endpoint |
| DS4 | 054c:05c4/09cc/0ba0 (Sony, left to the console), third-party clones (146b:0d06/0d08, 3285:0d16/0d17, GameSir/Brook/Nacon/Mayflash dongles) | by position | 0x80 centred | analog | hat | no | **needs console test** | taken on trial: 3 valid reports in a row, otherwise handed back as `not a DS4 (format)` |
| XInput | any vendor with interface ff/5d/01 (045e:028e, fight sticks, 8BitDo in X mode 2dc8:3106) | own report | both sticks, Y inverted | analog | hat | **no** (a motors packet made pads buzz for ever) | **verified on console** | one packet `01 03 02` on the interrupt OUT starts the stream; nothing else is ever written |
| HID (self-describing) | any HID 03/00/00 pad whose descriptor says Game Pad | from Button usages, table for odd ones | from Logical Min/Max | axes (page 0x02, C4/C5) or buttons | hat switch or four buttons | **no** | **needs console test** | the report descriptor decides; a pad is never hard-coded |

## Xbox Nano (045e:0b4e wired, 045e:0b4f Bluetooth)

- device class `0xef` (composite) with the pad on a plain HID interface — the guard
  accepts that class;
- its buttons are **1, 2, 4, 5, 7, 8, 11..15**, not 1..11: usages 3, 6, 9 and 10 do not
  exist. The row in `src/pad_maps.c` handles that; without it everything from X on
  would shift by one;
- one `05 02` page covers both triggers: Brake (0xC5) → LT, Accelerator (0xC4) → RT;
- it also carries a keyboard and a vendor collection (`0xFF45/0x63`) — ignored, and not
  a reason to refuse the device;
- **no vibration motors in the hardware**, so nothing is sent to it and nothing is
  promised;
- status: **needs console test**.

## GameSir G7 SE (3537:1082)

- two HID interfaces. The payload probes every HID interface of a device and takes the
  first whose descriptor is a gamepad, remembering it for the next scan (the chosen
  interface is logged);
- in mode `1082` the pad has no force feedback over this path;
- status: **needs console test**.

## Adding your own pad

1. Run the verbose build (`GC_v0.7-alpha3_verbose.elf`), plug the pad in, wait a few
   seconds, send the log (`/data/ghostpad/ghostcontrol-8bitdo.log`). Everything needed is
   grep-able: the `verbose:` block shows the descriptor in hex, and the release build
   prints the compact `hid:` block.
2. What we do with it: if the pad reports a Game Pad collection with the usual button
   order, **nothing** — it already works. If its buttons are numbered differently, one
   row in `src/pad_maps.c` (vid, pid, usage → button) plus one check in
   `tests/test_hid.c`.
3. What it costs: no logic changes, no new branch in the parser — the table is checked
   before the standard order, and the log prints which order was used
   (`hid: map … (Xbox Nano)` or `(standard Xbox order)`).
