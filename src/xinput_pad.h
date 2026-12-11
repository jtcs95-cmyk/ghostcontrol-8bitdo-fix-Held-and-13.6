/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
#include "input.h"

/* XInput, the "Xbox 360 controller" protocol: interface ff/5d/01, a 20-byte
 * report on a 32-byte interrupt IN. Input only — rumble is the separate 8-byte
 * output packet. The stream is started by writing 01 03 02 to the interrupt OUT
 * (probed on the console, 500 Hz); nothing else is written to such a device. */

/* How long the slot waits for the first report before handing the device back. The
 * adapter needs time after 01 03 02: its own enumeration and the handshake with the
 * pad come first, and one second is not enough for it. */
#define XINPUT_TRIAL_MS 5000

/* 1: out was filled with controller state; 0: not an input report */
int xinput_handle_packet(const uint8_t *buf, uint32_t len, struct gc_input *out);
