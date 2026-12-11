/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
#include <dev/usb/usb.h>
#include <dev/usb/usb_ioctl.h>
#include "input.h"

/* DualShock 4 over USB: report 0x01, 64 bytes, streamed by the pad itself
 * every 1-4 ms. Input only for now — the lightbar/rumble report 0x05 is not
 * sent yet. */

/* One output report 0x05 with both motors at zero: a pad can come back from an
 * earlier run (or another payload) with its motors latched, and this is the only
 * thing that stops them. USB report, 32 bytes, no CRC — the CRC belongs to the
 * Bluetooth 0x11 report (hid-playstation.c: struct dualshock4_output_report_usb,
 * valid flag 0x01 | 0x02). 0 on success. */
int ds4_stop_rumble(int fd, struct usb_fs_endpoint *eps);

/* A DualShock 4 streams as soon as it is asked, so one second is plenty. */
#define DS4_TRIAL_MS 1000

/* Is this the wired DualShock 4 report and not something that merely starts with
 * 0x01? Id 0x01, hat in the low nibble of byte 6 (0..8), and bytes 6/7 never both
 * 0xff — a pad that echoes a dead buffer sends that. */
int ds4_report_ok(const uint8_t *b, uint32_t len);

/* 1: out was filled with controller state; 0: not an input report */
int ds4_handle_packet(const uint8_t *buf, uint32_t len, struct gc_input *out);
