/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
#include <dev/usb/usb.h>
#include <dev/usb/usb_ioctl.h>
#include "input.h"

/* DualShock 4 over USB (explicit third-party DS4 clones): report 0x01, 64 bytes. */

/* Send output report 0x05 with both motors at zero (clears latched rumble). 0 on success. */
int ds4_stop_rumble(int fd, struct usb_fs_endpoint *eps, int *in_done);

/* 1: out was filled with controller state; 0: not an input report */
int ds4_handle_packet(const uint8_t *buf, uint32_t len, struct gc_input *out);
