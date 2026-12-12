/* SPDX-License-Identifier: GPL-3.0-or-later
 * Single-shot HID report descriptor read via EP0 GET_DESCRIPTOR(Report).
 * Kept separate from hid_pad.c so the parser builds and tests cleanly on a host.
 */
#include "hid_pad.h"
#include <errno.h>
#include <string.h>
#include <sys/ioctl.h>
#include <dev/usb/usb.h>
#include <dev/usb/usb_ioctl.h>
#include <dev/usb/usb_endian.h>

int hid_read_report_descriptor(int fd, unsigned iface, uint8_t *buf, size_t len) {
    struct usb_ctl_request cr;
    if (!buf || len < 8 || len > 0xffff) return -EINVAL;
    memset(&cr, 0, sizeof cr);
    cr.ucr_data = buf;
    cr.ucr_flags = 0x0004;                 /* USB_SHORT_XFER_OK */
    cr.ucr_request.bmRequestType = 0x81;   /* device-to-host, standard, interface */
    cr.ucr_request.bRequest = 0x06;        /* GET_DESCRIPTOR */
    USETW(cr.ucr_request.wValue, 0x2200);  /* report descriptor */
    USETW(cr.ucr_request.wIndex, iface);
    USETW(cr.ucr_request.wLength, (uint16_t)len);
    errno = 0;
    if (ioctl(fd, USB_DO_REQUEST, &cr) != 0) return -errno;
    return (int)cr.ucr_actlen;
}
