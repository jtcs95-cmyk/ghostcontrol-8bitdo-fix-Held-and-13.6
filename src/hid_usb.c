/* SPDX-License-Identifier: GPL-3.0-or-later
 * The one USB call the HID path needs: reading the report descriptor. Kept apart
 * from hid_pad.c so the parser stays buildable (and testable) on a host.
 */
#include "hid_pad.h"
#include <errno.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <dev/usb/usb.h>
#include <dev/usb/usb_ioctl.h>
#include <dev/usb/usb_endian.h>

/* GET_DESCRIPTOR(Report, interface) on EP0, before the interface is detached: a
 * control transfer needs a writable fd (our slot fd is O_RDWR) and a descriptor
 * read is what works on a PS5 — the HID-specific ioctl and a request after a
 * detach both answer EPERM there. */
static int once(int fd, unsigned iface, uint8_t *buf, size_t len) {
    struct usb_ctl_request cr;
    memset(&cr, 0, sizeof cr);
    cr.ucr_data = buf;
    cr.ucr_flags = 0x0004;                 /* USB_SHORT_XFER_OK: descriptors are short */
    cr.ucr_request.bmRequestType = 0x81;   /* device-to-host, standard, interface */
    cr.ucr_request.bRequest = 0x06;        /* GET_DESCRIPTOR */
    USETW(cr.ucr_request.wValue, 0x2200);  /* report descriptor */
    USETW(cr.ucr_request.wIndex, iface);
    USETW(cr.ucr_request.wLength, (uint16_t)len);
    errno = 0;
    if (ioctl(fd, USB_DO_REQUEST, &cr) != 0) return -errno;
    return (int)cr.ucr_actlen;
}

int hid_read_report_descriptor(int fd, unsigned iface, uint8_t *buf, size_t len,
                               int *attempts) {
    int n = -EINVAL;
    if (!buf || len < 8 || len > 0xffff) return n;
    for (int i = 0; i < 3; i++) {
        if (i) usleep(20 * 1000);
        memset(buf, 0, len);
        n = once(fd, iface, buf, len);
        if (attempts) *attempts = i + 1;
        if (n > 0 && hid_descriptor_ok(buf, n)) return n;
        if (n < 0 && n != -EBUSY && n != -ETIMEDOUT) break;   /* not a timing problem */
    }
    return n;
}
