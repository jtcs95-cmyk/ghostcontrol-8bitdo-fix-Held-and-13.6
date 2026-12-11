/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
#include "input.h"

/* XInput, the "Xbox 360 controller" protocol: interface ff/5d/01, a 20-byte
 * report on a 32-byte interrupt IN. Input only — rumble is the separate 8-byte
 * output packet. The stream is started by writing 01 03 02 to the interrupt OUT
 * (probed on the console, 500 Hz); nothing else is written to such a device. */

/* 1: out was filled with controller state; 0: not an input report */
int xinput_handle_packet(const uint8_t *buf, uint32_t len, struct gc_input *out);
