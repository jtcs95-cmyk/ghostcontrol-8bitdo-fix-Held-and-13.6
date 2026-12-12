/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <errno.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <dev/usb/usb.h>
#include <dev/usb/usb_ioctl.h>

/* Single synchronous OUT write path (ep_index 1) for main.c and all protocol modules.
 * Preserves any IN (ep_index 0) completion that lands during the write by setting
 * *in_done = 1 instead of dropping it. On EBUSY from START, reaps the stale
 * completion, stops ep 1, settles 20 ms, and retries START once. Only a completion
 * for a transfer we started counts as our answer. */
static inline int usb_send(int fd, struct usb_fs_endpoint *eps, int *in_done,
                           const void *data, uint32_t len) {
    void *bufs[1] = { (void *)data };
    uint32_t lens[1] = { len };
    struct usb_fs_endpoint *ep = &eps[1];
    struct usb_fs_start st = { .ep_index = 1 };
    ep->ppBuffer = bufs; ep->pLength = lens; ep->nFrames = 1;
    ep->timeout = 150; ep->flags = 0; ep->aFrames = 0; ep->status = 0;
    if (ioctl(fd, USB_FS_START, &st) != 0) {
        if (errno != EBUSY) return -errno;
        struct usb_fs_complete c = { .ep_index = 1 };
        struct usb_fs_stop stop = { .ep_index = 1 };
        if (ioctl(fd, USB_FS_COMPLETE, &c) == 0 && c.ep_index == 0 && in_done)
            *in_done = 1;
        ioctl(fd, USB_FS_STOP, &stop);
        usleep(20 * 1000);
        if (ioctl(fd, USB_FS_START, &st) != 0) return -EBUSY;
    }
    for (int spins = 0; spins < 32; spins++) {
        struct usb_fs_complete c = { .ep_index = 1 };
        if (ioctl(fd, USB_FS_COMPLETE, &c) == 0) {
            if (c.ep_index == 0) {
                if (in_done) *in_done = 1;
                continue;
            }
            return ep->status ? -EIO : 0;
        }
        if (errno != EBUSY && errno != ETIMEDOUT && errno != EAGAIN) return -errno;
        usleep(4000);
    }
    struct usb_fs_stop stop = { .ep_index = 1 };
    ioctl(fd, USB_FS_STOP, &stop);
    return -EBUSY;
}
