# Descriptors from real devices

One file per device and interface, exactly as the payload dumped it on the console:
`%04x-%04x-iface%u.bin` (the payload writes these to `/data/ghostpad/descs/`, first answer
wins, never overwritten).

| file | device |
|---|---|
| `2dc8-3105-iface0.bin` | 8BitDo adapter, D-input mode — 145 bytes, gamepad(0x05) |
| `057e-2009-iface0.bin` | 8BitDo adapter, Switch mode — 203 bytes, gamepad(0x04) |
| `2dc8-3106-iface1.bin` | 8BitDo adapter, X mode — 166 bytes, keyboard + consumer + mouse |
| `2dc8-3107-iface0.bin` | 8BitDo adapter, DualShock 4 mode — 37 bytes, vendor page 0x8C |
| `2dc8-3107-iface0-short.bin` | the two-byte `00 00` answer — not a descriptor at all |

A test that uses a fixture must still compile and pass when the file is absent (the
descriptor is then skipped and the test says so), because the fixtures come from a console
and not from the repository.
