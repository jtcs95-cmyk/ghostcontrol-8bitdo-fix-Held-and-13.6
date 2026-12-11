8bitdo-dinput-145.bin
=====================

Where it came from
------------------
Device:      8BitDo USB Adapter 2 (2.4 GHz/Bluetooth adapter for Xbox/Switch pads)
Adapter mode: D-input (shows on USB as a DualShock 4-compatible HID gamepad)
VID:PID:     2dc8:3105
Interface:   0
Descriptor:  HID report descriptor, 145 bytes, as the device answered it
Endpoint:    GET_DESCRIPTOR(Report), wValue 0x2200, wIndex 0, one control transfer on EP0
Captured:    2026-12-11, from a live PS5 (firmware 12.60) with the console's own
             USB HID driver still attached to the interface

Integrity
---------
Size:     145 bytes
sha256:   5d3268e014c0f50cda57cca30863a71d9c15c309b2b69118817fd8875e55f8c2
First 8:  05 01 09 05 a1 01 85 01   (Generic Desktop / Game Pad, Application collection)
Last byte: c0                        (End Collection)

Notes for the parser
--------------------
- Usage page 0x01, usage 0x05 (Game Pad), report id 1 for the main report.
- Interface 1 answered byte-for-byte the same 145 bytes (the adapter ignores wIndex),
  so only interface 0 is kept here.
- Not the same bytes as the `09 00 05 01 ...` answer the payload logged while its DS4
  trial held the same node: that answer was mangled, this one parses as gamepad(0x05).
