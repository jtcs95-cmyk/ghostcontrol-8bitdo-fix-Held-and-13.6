/* SPDX-License-Identifier: GPL-3.0-or-later
 * ghostcontrol-8bitdo — up to 4 controllers → virtual DualSense pads on PS5:
 * the 8BitDo USB Adapter 2 in Switch mode (057e:2009) and Xbox One / Series
 * pads by wire (GIP). Users are assigned as for a DualSense.
 *
 * One thread. The process sleeps except for:
 *   - a look at /dev every 2 s while a slot is free (one cached descriptor
 *     read per device on the external ports, nothing written);
 *   - the USB reports of the open controllers.
 * Stop it by launching it again or creating STOP_PATH: it then releases USB
 * and deletes its pad first. Killing it mid-transfer panicked the kernel.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <poll.h>
#include <signal.h>
#include <time.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include <dev/usb/usb.h>
#include <dev/usb/usb_ioctl.h>
#include <ps5/kernel.h>

#include "gc_types.h"
#include "usb_guard.h"
#include "switch_pad.h"
#include "ds4_pad.h"
#include "hid_pad.h"
#include "hid_cache.h"
#include "pad_rules.h"
#include "xinput_pad.h"
#include "gip_pad.h"
#include "usb_io.h"
#include "mapper.h"
#include "web.h"
#include "shortcut.h"
#include "mbus.h"

#define VERSION   "ghostcontrol-8bitdo v0.6"
#define PROC_NAME "gc-8bitdo.elf"     /* in the process list; at most 19 chars */
#define DATA_DIR  "/data/ghostpad"
#define LOG_PATH  DATA_DIR "/ghostcontrol-8bitdo.log"
#define LOG_MAX   (1024 * 1024)            /* bytes per run; the previous run is in .log.prev */
#define IDLE_RELEASE_MS 60000              /* a dongle stays on USB when its pad is switched off; silence is the only hint */
#define LOCK_PATH DATA_DIR "/gc_main.pid"   /* same lock as GhostControl 1.x */
#define STOP_PATH DATA_DIR "/stop"
#define PROFILES_DIR DATA_DIR "/profiles"
#define CTRL_DIR     DATA_DIR "/controllers"   /* profile and labels of each controller seen */

extern int32_t sceUserServiceInitialize(void *params);
/* Login list and a handle lookup: the only way to see a virtual pad that this
 * process did not create (a killed run leaves its pad in the system). */
extern int32_t sceUserServiceGetLoginUserIdList(void *list);
extern int32_t scePadGetHandle(int32_t userId, int32_t controllerType, int32_t index);
extern int32_t sceKernelOpenEventFlag(void **ef, const char *name);
extern int32_t sceKernelPollEventFlag(void *ef, uint64_t pattern, uint32_t mode, uint64_t *result);
extern int32_t scePadInit(void);
extern int32_t scePadSetProcessPrivilege(int32_t privilege);
extern int32_t scePadVirtualDeviceAddDevice(void *param, int32_t type);
extern int32_t scePadVirtualDeviceDeleteDevice(int32_t handle);
extern int32_t scePadVirtualDeviceInsertData(int32_t handle, const void *data);
extern int32_t sceKernelSendNotificationRequest(int, void *req, size_t size, int);

static long g_fast_until;             /* after a controller goes: look again quickly */
static int g_take_sony;
/* Devices taken on trial and found not to be what their interface claimed: not
 * opened again in this run, so there is no reopen loop. */
static struct { uint16_t vid, pid; unsigned kinds; } g_trial_bad[8];
static int g_trial_bad_n;
/* Which HID interface of a device turned out to be the gamepad. Two entries are not
 * enough for a device with three, so this is a small list, not a flag. */
static struct { uint16_t vid, pid; int iface; } g_hid_iface[8];
static int hid_iface_get(uint16_t vid, uint16_t pid) {
    for (int i = 0; i < 8; i++)
        if (g_hid_iface[i].vid == vid && g_hid_iface[i].pid == pid) return g_hid_iface[i].iface;
    return -1;
}
static void hid_iface_set(uint16_t vid, uint16_t pid, int iface) {
    for (int i = 0; i < 8; i++)
        if (g_hid_iface[i].vid == vid && g_hid_iface[i].pid == pid) { g_hid_iface[i].iface = iface; return; }
    for (int i = 0; i < 8; i++)
        if (!g_hid_iface[i].vid) { g_hid_iface[i].vid = vid; g_hid_iface[i].pid = pid;
                                   g_hid_iface[i].iface = iface; return; }
}

static unsigned trial_mask(uint16_t vid, uint16_t pid) {
    for (int i = 0; i < g_trial_bad_n; i++)
        if (g_trial_bad[i].vid == vid && g_trial_bad[i].pid == pid) return g_trial_bad[i].kinds;
    return 0;
}
static void trial_mark(uint16_t vid, uint16_t pid, unsigned kind) {
    for (int i = 0; i < g_trial_bad_n; i++)
        if (g_trial_bad[i].vid == vid && g_trial_bad[i].pid == pid) {
            g_trial_bad[i].kinds |= 1u << kind;
            return;
        }
    if (g_trial_bad_n < 8) {
        g_trial_bad[g_trial_bad_n].vid = vid;
        g_trial_bad[g_trial_bad_n].pid = pid;
        g_trial_bad[g_trial_bad_n].kinds = 1u << kind;
        g_trial_bad_n++;
    }
}

               /* GC_DS4_TAKE_SONY=1 or the take_sony file: claim Sony pads too */
static volatile sig_atomic_t g_stop;
static int g_shutdown;       /* the console is powering off or restarting */
static int g_sleeping;       /* rest mode: no controller is opened until the wake settles */
static void on_term(int sig) { (void)sig; g_stop = 1; }
void gc_stop(void) { g_stop = 1; }

static int g_log_fd = -1;
static void gc_log(const char *fmt, ...) {
    char buf[256]; va_list ap;
    time_t t = time(NULL);
    struct tm tm;
    int k = localtime_r(&t, &tm) ? (int)strftime(buf, sizeof(buf), "%H:%M:%S ", &tm) : 0;
    va_start(ap, fmt);
    int n = vsnprintf(buf + k, sizeof(buf) - 1 - (size_t)k, fmt, ap);
    va_end(ap);
    if (n < 0 || g_log_fd < 0) return;
    n += k;
    if (n > (int)sizeof(buf) - 2) n = sizeof(buf) - 2;
    buf[n++] = '\n';
    /* A cap, whatever goes wrong: a run never fills the disk with its log
     * (a normal evening's run is a few KB). */
    static size_t written;
    if (written > LOG_MAX) return;
    written += (size_t)n;
    if (written > LOG_MAX) { static const char full[] = "log full: nothing more is written until the next start\n";
        write(g_log_fd, full, sizeof(full) - 1); return; }
    write(g_log_fd, buf, (size_t)n);
}

/* Appends the last `cap` bytes of a file, from a line start; returns the new length. */
static size_t tail_into(const char *path, char *buf, size_t len, size_t cap) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return len;
    off_t end = lseek(fd, 0, SEEK_END), from = end > (off_t)cap ? end - (off_t)cap : 0;
    ssize_t r = pread(fd, buf + len, (size_t)(end - from), from);
    close(fd);
    if (r <= 0) return len;
    size_t skip = 0;
    if (from > 0) while (skip < (size_t)r && buf[len + skip++] != '\n') {}   /* drop a cut first line */
    memmove(buf + len, buf + len + skip, (size_t)r - skip);
    return len + (size_t)r - skip;
}

size_t gc_log_snapshot(char *buf, size_t cap) {
    static const char prev[] = "==== previous run ====\n", cur[] = "==== this run ====\n";
    size_t half = (cap - sizeof(prev) - sizeof(cur)) / 2, n = 0;
    memcpy(buf, prev, sizeof(prev) - 1); n = sizeof(prev) - 1;
    n = tail_into(LOG_PATH ".prev", buf, n, half);
    memcpy(buf + n, cur, sizeof(cur) - 1); n += sizeof(cur) - 1;
    return tail_into(LOG_PATH, buf, n, half);
}

/* A notification in two lines: "GhostControl" or "GhostControl · Controller N"
 * (slot 0 = none), then what happened. */
static void notify(int slot, const char *fmt, ...) {
    struct { char unk[45]; char message[3075]; } req;
    memset(&req, 0, sizeof(req));
    int n = snprintf(req.message, sizeof(req.message), slot ? "GhostControl \xc2\xb7 Controller %d\n" : "GhostControl\n", slot);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(req.message + n, sizeof(req.message) - (size_t)n, fmt, ap);
    va_end(ap);
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Payload Manager streams the ELF to elfldr without a file name, so the
 * process is listed as "payload.elf". The list shows the name of one of its
 * threads, and a new thread does not take its creator's name: name them all,
 * including those the system libraries started. */
static void name_threads(void) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID | KERN_PROC_INC_THREAD, getpid()};
    struct kinfo_proc kp[16];
    size_t size = sizeof(kp);
    syscall(SYS_thr_set_name, -1, PROC_NAME);
    if (sysctl(mib, 4, kp, &size, NULL, 0) != 0) return;
    for (uint8_t *p = (uint8_t *)kp; p + sizeof(kp[0]) <= (uint8_t *)kp + size; ) {
        const struct kinfo_proc *k = (const struct kinfo_proc *)p;
        if (k->ki_structsize <= 0) break;
        syscall(SYS_thr_set_name, k->ki_tid, PROC_NAME);
        p += k->ki_structsize;
    }
}

/* Sleep in short steps, answering the mapping page meanwhile; returns 1 once
 * a stop was requested. */
static void watch_tick(long now);
static int wait_or_stop(int ms) {
    for (; ms > 0 && !g_stop; ms -= 250) {
        web_poll(250);
        watch_tick(now_ms());
        if (ms % 1000 < 250 && access(STOP_PATH, F_OK) == 0) g_stop = 1;
    }
    return g_stop;
}

/* ── Controller slots ─────────────────────────────────────────────────── */
#define MAX_SLOTS 4
#define REPEAT_MS 16       /* GIP reports only changes; the PS5 drops a pad
                            * whose state stops arriving, so repeat it */
#define WEB_POLL_MS 20   /* how often the mapping page is served while playing */

struct slot {
    int used, fd, out_open, in_pending, in_done, errors;
    struct gc_usb_identity id;
    char path[32];
    struct usb_fs_endpoint eps[2];   /* the kernel keeps pointers to these */
    void *bufp[1];
    uint32_t lenv[1];
    uint8_t buf[64];
    int hs; uint8_t seq;             /* Switch handshake */
    struct gip_state gip;
    struct hid_pad hid;              /* the table a self-describing pad gave us */
    struct gc_input in;              /* latest controller state */
    int have_state;
    int pad;                         /* virtual pad handle, -1 = none */
    int lost;                        /* a pad was made but its id never came: this slot is done */
    int32_t user;                    /* its owner as the console's bus says, -1 = nobody yet */
    uint64_t dev;                    /* the pad's id on the console's bus */
    long made_at;                    /* the bus is not asked about a pad younger than 3 s */
    int gone;                        /* bus reads in a row: turned off or no such device */
    long last_rx, last_inject, retry_at;
    long arm_at;                     /* when the IN transfer was armed */
    long stop_at;                    /* when the IN endpoint was stopped after a refusal */
    long reap_at;                    /* last time a stale completion was reaped */
    long stale_at;                   /* last time a silently-idle queued read was aborted */
    int last_arm_err;                /* errno of the last failed arming, for the 5 s line */
    int arm_fail_streak;             /* armings refused in a row: the console took the interface back */
    long announce_at;                /* "Press Xbox to connect", held back a second */
    int swallow_guide;               /* the Xbox press that made the pad is not sent again */
    long dev_mtime, mtime_check;     /* the node re-enumerates between adapter modes */
    long trial_until;                /* taken on trial: no report in 1 s, hand it back */
    long why_at;                     /* when the last "pad not made" line was said */
    unsigned ds4_ok;                 /* DualShock 4: valid reports in a row */
    unsigned ds4_seen;               /* DualShock 4: reports seen at all during the trial */
    int wait_release;                /* turned off from the console's menu: a new pad only after the release */
    struct gc_combo combo;
    char ident[48];                  /* stable controller id, file name of its settings */
    char profile[PROFILE_NAME_MAX + 1];
    int nintendo;                    /* page shows Nintendo labels (Switch protocol only) */
    struct gc_profile map;           /* mapping of that profile */
    struct gc_guide guide;           /* View + LB/RB profile switch */
    /* HID pads only: the first three reports in hex, then one line per button change.
     * A self-describing pad can decode into the wrong place, and without the raw bytes
     * there is no way to see where. */
    int hid_raw_left;
    unsigned hid_rx, hid_arms, hid_arm_fail;   /* reports and reads, for the 5 s line */
    long hid_rx_at;
    long hid_dbg_at;
    uint32_t hid_dbg_buttons;
    int hid_dbg_seen;
};
static struct slot g_slots[MAX_SLOTS];

/* Opening a controller and making or deleting a pad wait on the console
 * (USB settle, kernel log, retries). The other controllers are polled
 * meanwhile so their input does not freeze; never the one being worked on,
 * never nested (a pad made or deleted from inside waits plainly), and not
 * while every controller is being released for rest mode or a stop. */
static int slot_poll(struct slot *s, long now);
static const char *type_line(const struct slot *s);
/* Recursion guard, not pad state: a pad made or deleted while another slot waits
 * polls the other slots, and one of them must not start the same dance again. */
static int g_in_console;
static void pump(struct slot *self) {
    if (g_in_console || g_sleeping || g_stop) return;
    g_in_console = 1;
    for (int i = 0; i < MAX_SLOTS; i++)
        if (g_slots[i].used && &g_slots[i] != self) slot_poll(&g_slots[i], now_ms());
    g_in_console = 0;
}
static void nap(struct slot *self, int ms) {
    for (; ms > 0; ms -= 4) {
        pump(self);
        usleep((useconds_t)(ms < 4 ? ms : 4) * 1000);
    }
}

/* ── Virtual pad ──────────────────────────────────────────────────────────
 * scePadVirtualDeviceAddDevice() returns an error even when it creates the
 * pad; the pad's id only appears in the kernel log. /dev/klog has a single
 * reader, so it is held just for that moment. Without the log no pad is
 * made: a pad with an unknown id takes no input, cannot be deleted, and
 * leaves a "who is using this controller" dialog nothing can answer. */

static int klog_open(struct slot *self) {
    for (int i = 0; i < 50; i++) {                       /* busy: up to 5 s */
        int fd = open("/dev/klog", O_RDONLY);
        if (fd >= 0) return fd;
        if (errno != EBUSY) break;
        nap(self, 100);
    }
    /* Whoever holds /dev/klog (klogsrv) republishes it here. */
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in sin = { .sin_family = AF_INET, .sin_port = htons(3232) };
    sin.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (connect(s, (struct sockaddr *)&sin, sizeof(sin)) == 0) return s;
    close(s);
    return -1;
}

static uint64_t parse_pad_added(const char *line) {
    if (!strstr(line, "DEVICE_ADDED") || !strstr(line, "subType:22") ||
        !strstr(line, "capabilityBattery:0")) return 0;
    const char *p = strstr(line, "DeviceId:0x");
    if (!p) p = strstr(line, "deviceId=0x");
    return p ? strtoull(p + 11, NULL, 16) : 0;
}

/* want_id: return the id of the first new virtual pad within timeout_ms.
 * Otherwise drop the backlog and return after quiet_ms of silence. */
static uint64_t klog_read(struct slot *self, int fd, int timeout_ms, int want_id, int quiet_ms) {
    char buf[512], line[1024];
    size_t n = 0;
    long t0 = now_ms();
    int quiet = 0;
    while (now_ms() - t0 < timeout_ms) {
        struct pollfd pf = { fd, POLLIN, 0 };
        pump(self);
        int r = poll(&pf, 1, 4);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) {
            quiet += 4;
            if (!want_id && quiet >= quiet_ms) break;
            continue;
        }
        quiet = 0;
        ssize_t len = read(fd, buf, sizeof(buf));
        if (len <= 0) break;
        for (ssize_t i = 0; i < len; i++) {
            if (buf[i] == '\n' || n >= sizeof(line) - 1) {
                line[n] = '\0'; n = 0;
                uint64_t id = want_id ? parse_pad_added(line) : 0;
                if (id) return id;
            } else if (buf[i] != '\r') line[n++] = buf[i];
        }
    }
    return 0;
}

static int valid_user(int32_t u) { return u != -1 && u != 0; }

/* Diagnostic build 3: a killed run leaves its virtual pad in the system until the
 * console reboots — the console still shows it in the user dialog and counts it
 * as a pad, which is exactly what muddies the tests. Sweep them once, before this
 * run creates anything of its own. A handle that is not a virtual pad (a real
 * DualSense, say) makes the delete fail: that is logged and ignored. */
static int purge_stale_pads(void) {
    struct { int32_t userId[4]; } list;
    int removed = 0;
    memset(&list, 0, sizeof(list));
    int32_t r = sceUserServiceGetLoginUserIdList(&list);
    if (r != 0) {
        gc_log("purge: user list failed 0x%08x, nothing removed", (unsigned)r);
        return 0;
    }
    for (int u = 0; u < 4; u++) {
        if (list.userId[u] < 0) continue;
        for (int idx = 0; idx < 4; idx++) {
            int32_t h = scePadGetHandle(list.userId[u], 3 /* DualSense */, idx);
            if (h <= 0) continue;
            int32_t d = scePadVirtualDeviceDeleteDevice(h);
            if (d == 0) {
                removed++;
                gc_log("purge: user 0x%08x handle 0x%08x deleted", (unsigned)list.userId[u], (unsigned)h);
            } else {
                gc_log("purge: user 0x%08x handle 0x%08x failed 0x%08x", (unsigned)list.userId[u],
                       (unsigned)h, (unsigned)d);
            }
        }
    }
    gc_log("purge: %d stale pads removed", removed);
    return removed;
}


static void usb_string(int fd, unsigned index, char *out, size_t cap);
static int open_in(int fd, struct usb_fs_endpoint *eps, int ep_max, unsigned ep, unsigned *maxpkt);

/* What DualShock-4 style device is on the bus, and what we do
 * with it. One line per device, once, at start. */
static void ds4_report(void) {
    DIR *dir = opendir("/dev");
    struct dirent *e;
    int found = 0;
    while (dir && (e = readdir(dir)) != NULL) {
        unsigned bus, addr; char extra, path[32];
        if (sscanf(e->d_name, "ugen%u.%u%c", &bus, &addr, &extra) != 2 ||
            (bus != 1 && bus != 2) || addr <= 1) continue;
        if ((size_t)snprintf(path, sizeof(path), "/dev/%s", e->d_name) >= sizeof(path)) continue;
        int fd = open(path, O_RDONLY);
        struct usb_device_descriptor dev = {0};
        char man[64] = "";
        if (fd < 0) continue;
        struct gc_usb_identity id = {0};
        unsigned kind = gc_usb_inspect(fd, &id);
        if (kind == GC_KIND_DS4 && id.sony && ioctl(fd, USB_GET_DEVICE_DESC, &dev) == 0)
            usb_string(fd, dev.iManufacturer, man, sizeof man);
        close(fd);
        if (kind != GC_KIND_DS4) continue;
        found++;
        if (id.sony && !g_take_sony && strstr(man, "8BitDo"))
            gc_log("ds4: %s 054c:%04x is the 8BitDo adapter in DS4 (Mac) mode — Switch mode (View + LB) is the supported one",
                   path, id.pid);
        else
            gc_log("ds4: %s %04x:%04x %s", path, id.vid, id.pid,
                   id.sony ? (g_take_sony ? "Sony pad, taken (flag set)" : "Sony pad, left to the console")
                           : "third-party DualShock 4, ours");
    }
    if (dir) closedir(dir);
    if (!found) gc_log("ds4: no DualShock 4 style pad on the bus at start");
}

/* As a DualSense: a new pad belongs to nobody. With someone signed in the
 * console asks "who is using this controller", answered with that pad; on
 * the sign-in screen the pad signs a user in. The owner is then read from
 * the console's bus (owners_tick). */
static int pad_create(struct slot *s) {
    int kfd = klog_open(s);
    if (kfd < 0) {
        gc_log("kernel log unavailable (errno %d): no pad created", errno);
        notify((int)(s - g_slots) + 1, "Could not connect, retrying in 10 s\n%s", type_line(s));
        return -1;
    }
    klog_read(s, kfd, 2000, 0, 300);       /* older ids are not ours */
    struct { int32_t size, user; int32_t pad[6]; } param = { sizeof(param), 1, {0} };
    long t0 = now_ms();
    int ret = scePadVirtualDeviceAddDevice(&param, 3 /* DualSense */);
    /* Every step is timed: making a pad took seconds on the console and the user saw
     * nothing in between, which reads as "it does not work". */
    gc_log("%s: pad_create: add device -> 0x%08x after %ld ms", s->path, (unsigned)ret,
           now_ms() - t0);
    uint64_t id = klog_read(s, kfd, 5000, 1, 0);
    gc_log("%s: pad_create: id 0x%llx after %ld ms", s->path, (unsigned long long)id,
           now_ms() - t0);
    close(kfd);
    if (!id) {
        s->lost = 1;
        gc_log("pad created (0x%08x) but its id never arrived: restart needed", (unsigned)ret);
        notify(0, "Connection failed. Restart GhostControl\n%s", type_line(s));
        return -1;
    }
    s->pad = (int32_t)(id & 0xffffffffu);
    s->dev = id; s->made_at = now_ms(); s->gone = 0;
    s->user = -1;
    s->announce_at = 0;                    /* the pad is the answer, no "Press Xbox" */
    gc_log("%s: pad 0x%llx made, owned by nobody yet", s->path, (unsigned long long)id);
    return 0;
}

/* toast: what the user is told, NULL = nothing (rest mode, stop, shutdown). */
static void pad_delete(struct slot *s, const char *toast) {
    if (s->pad < 0) return;
    int r = -1;
    for (int i = 0, tries = g_shutdown ? 2 : 10; i < tries && r != 0; i++) {
        r = scePadVirtualDeviceDeleteDevice(s->pad);
        if (r != 0) nap(s, 500);
    }
    gc_log("%s: pad deleted (0x%08x)", s->path, (unsigned)r);
    s->pad = -1;
    if (toast && !g_stop && !g_sleeping)
        notify((int)(s - g_slots) + 1, "%s\n%s", toast, type_line(s));
}

/* ── Per-controller mapping ───────────────────────────────────────────────
 * A controller is recognised again by its USB serial number when it has a
 * real one (Microsoft pads do), otherwise by model and physical port. The
 * 8BitDo adapter is one device to the console, so the mapping follows the
 * adapter, whichever pad is paired with it. */
static void make_ident(int fd, const struct gc_usb_identity *id, char *out, size_t size) {
    struct usb_device_info info;
    char serial[33] = "";
    memset(&info, 0, sizeof(info));
    if (ioctl(fd, USB_GET_DEVICEINFO, &info) == 0) {
        size_t n = 0;
        int seen[128] = {0}, distinct = 0;
        for (const char *c = info.udi_serial; *c && n < sizeof(serial) - 1; c++) {
            if ((*c >= '0' && *c <= '9') || (*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z')) {
                if (!seen[(int)*c]++) distinct++;
                serial[n++] = *c;
            }
        }
        serial[n] = '\0';
        if (n < 6 || distinct < 3) serial[0] = '\0';   /* "000000000001" is not unique */
    }
    if (serial[0]) {
        snprintf(out, size, "%04x-%04x-%s", id->vid, id->pid, serial);
        return;
    }
    struct usb_device_port_path pp;
    memset(&pp, 0, sizeof(pp));
    size_t n = (size_t)snprintf(out, size, "%04x-%04x-port", id->vid, id->pid);
    if (ioctl(fd, USB_GET_DEV_PORT_PATH, &pp) == 0) {
        n += (size_t)snprintf(out + n, size - n, "%u", pp.udp_bus);
        for (unsigned i = 0; i < pp.udp_port_level && i < USB_DEVICE_PORT_PATH_MAX && n < size; i++)
            n += (size_t)snprintf(out + n, size - n, "-%u", pp.udp_port_no[i]);
    }
}

static void ctrl_path(const char *ident, char *out, size_t size) {
    snprintf(out, size, CTRL_DIR "/%s.ini", ident);
}

static void store_ctrl(const struct slot *s) {
    char path[128], text[96];
    ctrl_path(s->ident, path, sizeof(path));
    int n = snprintf(text, sizeof(text), "profile = %s\nlabels = %s\n", s->profile,
                     s->nintendo ? "nintendo" : "xbox");
    mkdir(CTRL_DIR, 0755);
    if (mapper_write_file(path, text, (size_t)n) != 0) gc_log("%s: cannot save its settings", s->path);
}

/* Switch the slot to a profile; a missing one falls back to Default. */
static void use_profile(struct slot *s, const char *name) {
    if (mapper_profile_load(PROFILES_DIR, name, &s->map) != 0) {
        name = PROFILE_DEFAULT;
        mapper_defaults(&s->map);
    }
    if (name != s->profile) snprintf(s->profile, sizeof(s->profile), "%s", name);
}

static void load_ctrl(struct slot *s) {
    char path[128], text[256], name[PROFILE_NAME_MAX + 1] = PROFILE_DEFAULT;
    ctrl_path(s->ident, path, sizeof(path));
    s->nintendo = 0;
    if (mapper_read_file(path, text, sizeof(text)) >= 0) {
        char *v = strstr(text, "profile = ");
        if (v) { v += 10; size_t n = strcspn(v, "\r\n"); if (n < sizeof(name)) { memcpy(name, v, n); name[n] = '\0'; } }
        s->nintendo = strstr(text, "labels = nintendo") != NULL;
    }
    use_profile(s, name);
}

/* Point every controller file that names profile `from` at `to` (rename or
 * delete), so a later profile with a reused name is not picked up by them. */
static void retarget_ctrl_files(const char *from, const char *to) {
    DIR *d = opendir(CTRL_DIR);
    struct dirent *e;
    char want[48];
    snprintf(want, sizeof(want), "profile = %s\n", from);
    while (d && (e = readdir(d)) != NULL) {
        char path[160], text[256];
        snprintf(path, sizeof(path), CTRL_DIR "/%s", e->d_name);
        if (mapper_read_file(path, text, sizeof(text)) < 0 || !strstr(text, want)) continue;
        char out[256];
        int n = snprintf(out, sizeof(out), "profile = %s\nlabels = %s\n", to,
                         strstr(text, "labels = nintendo") ? "nintendo" : "xbox");
        mapper_write_file(path, out, (size_t)n);
    }
    if (d) closedir(d);
}

static void cycle_profile(struct slot *s, int dir) {
    const char *names[PROFILES_MAX + 1];
    names[0] = PROFILE_DEFAULT;
    int n = 1 + mapper_profile_names(PROFILES_DIR, names + 1);
    int cur = 0;
    for (int i = 0; i < n; i++) if (strcmp(names[i], s->profile) == 0) cur = i;
    use_profile(s, names[(cur + dir + n) % n]);
    store_ctrl(s);
    notify((int)(s - g_slots) + 1, "Profile: %s\n%s", s->profile, type_line(s));
}

static void inject(struct slot *s, long now) {
    ScePadData p;
    struct gc_input in = s->in;
    /* The press that made the pad has done its work (the console opened its
     * dialog): sending it again, held, is read as a second PS press on a pad
     * nobody owns yet and the console answers with its "not here" bubble. It is
     * sent again only once the button has been released. */
    if (s->swallow_guide) {
        if (in.buttons & GI_BIT(GI_XBOX)) in.buttons &= ~GI_BIT(GI_XBOX);
        else s->swallow_guide = 0;
    }
    int dir = mapper_profile_combo(&s->guide, &in.buttons, now);
    if (dir) cycle_profile(s, dir);
    mapper_apply(&s->map, &in, &s->combo, now, &p);
    scePadVirtualDeviceInsertData(s->pad, &p);
    s->last_inject = now;
}

/* Deletes the pad, keeps the controller: back to "found", the Xbox button
 * makes the pad again. */
static void pad_drop(struct slot *s, const char *toast) {
    pad_delete(s, toast);
    s->user = -1; s->gone = 0;
    s->retry_at = 0;
    memset(&s->in, 0, sizeof(s->in));
    s->in.lx = s->in.ly = s->in.rx = s->in.ry = 128;
    s->have_state = 0;
}

/* ── Power ────────────────────────────────────────────────────────────────
 * SceSystemStateMgrInfo, as Kraken Mount and ShadowMount+ read it. Power-off
 * or restart: stop now, through the clean release (USB given back, pads
 * deleted), rather than be killed mid-transfer. Rest mode: let go of the
 * controllers, look for them again once the wake has settled. */
#define STATE_SHUTDOWN 100
#define STATE_SUSPEND  300
#define STATE_STANDBY  500
#define STATE_WORKING  1000
static void *g_sysef;
static long g_wake_at;

static void slot_close(struct slot *s, const char *why, const char *toast);

static void power_tick(long now) {
    static long last;
    static uint64_t prev;
    static int failed;
    if (!g_sysef || now - last < 100) return;
    last = now;
    uint64_t pat = 0;
    int32_t rc = sceKernelPollEventFlag(g_sysef, ~0ull, 2 /* OR */, &pat);
    if (rc < 0) {
        if (!failed++) gc_log("power state unreadable (0x%08x): no shutdown handling", (unsigned)rc);
        return;
    }
    uint64_t cur = pat & 0xffff;
    if (cur != prev) {
        if (cur == STATE_SHUTDOWN) {
            gc_log("console shutting down (state 0x%llx): releasing the controllers", (unsigned long long)pat);
            g_shutdown = 1; g_stop = 1;
        } else if ((cur == STATE_SUSPEND || cur == STATE_STANDBY) && !g_sleeping) {
            gc_log("rest mode (state 0x%llx): releasing the controllers", (unsigned long long)pat);
            g_sleeping = 1; g_wake_at = 0;
            for (int i = 0; i < MAX_SLOTS; i++)
                if (g_slots[i].used) slot_close(&g_slots[i], "rest mode", NULL);
        } else if (cur == STATE_WORKING && g_sleeping) {
            g_wake_at = now + 5000;    /* USB and the user service settle first; the screen takes as long */
        }
        prev = cur;
    }
    if (g_sleeping && g_wake_at && now >= g_wake_at) {
        g_sleeping = 0; g_wake_at = 0;
        gc_log("rest mode left: looking for controllers again");
        web_rebind();                      /* the listener may not survive rest mode */
    }
}

/* ── Owner ────────────────────────────────────────────────────────────────
 * The console forgets a controller when its user signs out or it is turned
 * off in the controller menu, but a virtual pad lives on and keeps sending.
 * So once a second the console's bus is asked about each pad:
 *   - turned off, or no such device: dropped, as an unplug would be;
 *   - its owner signed out (owner now nobody): dropped too;
 *   - a new owner (the "who is using" dialog, Change user, a PS long press):
 *     recorded.
 * Dropped = back to "found": the Xbox button makes a new pad. A pad is left
 * alone for its first 3 s, while the bus may not know it yet, and turned
 * off / gone must be read twice in a row. */
static void owners_tick(long now) {
    static long last;
    if (now - last < 1000 || mbus_state(now) != 1) return;
    last = now;
    for (int i = 0; i < MAX_SLOTS; i++) {
        struct slot *s = &g_slots[i];
        uint32_t owner = 0;
        if (!s->used || s->pad < 0 || now - s->made_at < 3000) continue;
        int off = 0;
        int rc = mbus_owner(s->dev, &owner, &off);
        if (rc != 0 || off) {
            if (++s->gone < 2) continue;
            if (off) gc_log("%s: pad 0x%x turned off in the console's menu", s->path, (unsigned)s->pad);
            else gc_log("%s: pad 0x%x is no longer on the console (0x%08x)", s->path, (unsigned)s->pad, (unsigned)rc);
            if (off) s->wait_release = 1;   /* the press that did it is still in the reports */
            pad_drop(s, off ? "Turned off from the console" : "Dropped by the console. Press Xbox");
            continue;
        }
        s->gone = 0;
        int32_t o = valid_user((int32_t)owner) ? (int32_t)owner : -1;
        if (o == -1 && s->user != -1) {
            gc_log("%s: user 0x%x signed out: pad released", s->path, (unsigned)s->user);
            pad_drop(s, "User signed out. Press Xbox to reconnect");
            continue;
        }
        if (o != s->user) {
            gc_log("%s: the console has the pad with user 0x%x (was 0x%x)", s->path, (unsigned)o, (unsigned)s->user);
            s->user = o;
        }
    }
}

static void watch_tick(long now) {
    power_tick(now);
    owners_tick(now);
}

/* ── USB ──────────────────────────────────────────────────────────────── */
/* One read, one place. An IN transfer is queued with no kernel timeout and the next
 * one is armed only after this one completes: a stop/restart window drops reports from
 * pads that send on change (the 8BitGo dongle sends once per press, nothing in between).
 * 0: nothing this tick, >0: a report sits in s->buf, -1: the bus is gone, -2: too many
 * bad completions in a row. */
#define READ_WAIT_MS 4
/* Short name for the log, the same word the other lines use. */
static const char *kind_tag(unsigned kind) {
    switch (kind) {
    case GC_KIND_SWITCH: return "switch";
    case GC_KIND_XINPUT: return "xinput";
    case GC_KIND_DS4:    return "ds4";
    case GC_KIND_HID:    return "hid";
    default:             return "gip";
    }
}

static int slot_read(struct slot *s) {
    struct usb_fs_endpoint *ep = &s->eps[0];
    long now = now_ms();
    /* An armed transfer is left alone however long it sits there: a pad that sends only
     * on change keeps it queued until the next press, and that press completes it. The
     * one-second stop-and-rearm that used to live here cancelled exactly that transfer
     * and then failed to re-arm it — `read re-armed after 1001 ms` for ever, and a pad
     * that did nothing on every button. */
    /* A pad that sends only on change leaves one transfer queued for a long time: that
     * is normal idling, not a fault. But when the console's own driver quietly takes
     * the interface back, the queued transfer dies with no error and no completion —
     * and because in_pending stays set, it is never re-armed and the pad ignores every
     * press from then on. After a quiet spell this aborts the stale transfer and lets
     * the next pass arm again; an idle pad just gets a fresh queued read, a repealed
     * one either re-arms cleanly or answers EBUSY, which the path below already handles.
     * The 4 s gate keeps this from spinning the way a 1 s one did. */
    if (s->in_pending && now - s->arm_at >= 4000) {
        struct usb_fs_stop stop_stale = { .ep_index = 0 };
        ioctl(s->fd, USB_FS_STOP, &stop_stale);
        s->in_pending = 0;
        if (!s->stale_at || now - s->stale_at >= 4000) {
            s->stale_at = now;
            gc_log("%s: %s: queued read aborted after %ld ms idle", s->path,
                   kind_tag(s->id.kind), now - s->arm_at);
        }
    }
    if (!s->in_pending && read_may_arm(s->stop_at, now)) {
        struct usb_fs_start st = { .ep_index = 0 };
        s->bufp[0] = s->buf; s->lenv[0] = sizeof(s->buf);
        ep->ppBuffer = s->bufp; ep->pLength = s->lenv;
        ep->nFrames = 1; ep->timeout = 0; ep->aFrames = 0; ep->status = 0;
        int r = ioctl(s->fd, USB_FS_START, &st);
        if (s->id.kind == GC_KIND_HID && r == 0) s->hid_arms++;
        if (s->id.kind == GC_KIND_HID && r != 0) s->hid_arm_fail++;
        if (!read_arm_took(r)) {
            if (errno != EBUSY) return -1;
            /* EBUSY is not our transfer: the kernel kept the old one, and until its
             * completion is reaped every arming answers EBUSY again. Take that
             * completion, stop the endpoint, and let a later pass arm once the settle
             * is over — arming in the same pass as the stop answers EBUSY. */
            int busy = errno;
            struct usb_fs_complete c = { .ep_index = 0 };
            struct usb_fs_stop stop0 = { .ep_index = 0 };
            if (ioctl(s->fd, USB_FS_COMPLETE, &c) == 0 && c.ep_index != 0) s->in_done = 1;
            ioctl(s->fd, USB_FS_STOP, &stop0);  /* whatever the kernel kept, drop it */
            s->stop_at = now ? now : 1;
            s->last_arm_err = busy;
            /* Four refusals in a row: the console's own driver has the interface again.
             * Closing the slot makes the scan detach and claim it afresh, which is the
             * only thing that worked. Re-arming for ever is what left the pad silent
             * with a live-looking log. */
            if (++s->arm_fail_streak >= 4) return -3;
            if (!s->reap_at || now - s->reap_at >= 1000) {
                s->reap_at = now;
                gc_log("%s: %s: read start busy (errno %d), completion reaped, arming after %d ms",
                       s->path, kind_tag(s->id.kind), busy, READ_SETTLE_MS);
            }
            return 0;
        }
        s->arm_fail_streak = 0;
        s->stop_at = 0;
        s->in_pending = 1;
        s->arm_at = now;
    }
    int spins = READ_WAIT_MS / 4 + 1;
    while (spins-- > 0) {
        int done = s->in_done;
        if (!done) {
            struct usb_fs_complete c = { .ep_index = 0 };
            if (ioctl(s->fd, USB_FS_COMPLETE, &c) == 0) {
                /* The call reports whichever endpoint finished, not the one asked for. */
                if (c.ep_index != 0) continue;
                done = 1;
            } else if (errno != EBUSY && errno != ETIMEDOUT && errno != EAGAIN && errno != EWOULDBLOCK) {
                return -1;
            }
        }
        if (done) {
            s->in_done = 0;
            s->in_pending = 0;
            if (ep->status == 0) {
                uint32_t n = s->lenv[0];
                return (int)n;
            }
            return ++s->errors >= 100 ? -2 : 0;
        }
        struct timeval wait = { 0, READ_WAIT_MS * 1000 };
        fd_set rset, wset;
        FD_ZERO(&rset); FD_ZERO(&wset);
        FD_SET(s->fd, &rset); FD_SET(s->fd, &wset);
        select(s->fd + 1, &rset, &wset, NULL, &wait);
    }
    return 0;
}

/* The only door for writes to a pad. A completion for the IN endpoint is not thrown
 * away: it is kept for the next slot_read, so a report that landed while we were
 * writing is still handled. */
static int pad_send(struct slot *s, const void *data, uint32_t len) {
    struct usb_fs_endpoint *ep = &s->eps[1];
    void *bufs[1] = { (void *)data };
    uint32_t lens[1] = { len };
    struct usb_fs_start st = { .ep_index = 1 };
    int spins = 32, mine = 0;
    ep->ppBuffer = bufs; ep->pLength = lens; ep->nFrames = 1;
    ep->timeout = 150; ep->flags = 0; ep->aFrames = 0; ep->status = 0;
    if (ioctl(s->fd, USB_FS_START, &st) == 0) {
        mine = 1;
    } else if (errno == EBUSY) {
        /* The endpoint still holds a transfer from an earlier write or from the
         * console's own driver. Its completion has to be collected and the endpoint
         * stopped before the packet can be queued at all; without this the write took
         * that stale completion and reported success (errno 16) while the packet never
         * left — the XInput start packet that was never sent. */
        struct usb_fs_complete c = { .ep_index = 1 };
        struct usb_fs_stop stop = { .ep_index = 1 };
        if (ioctl(s->fd, USB_FS_COMPLETE, &c) == 0 && c.ep_index == 0) s->in_done = 1;
        ioctl(s->fd, USB_FS_STOP, &stop);
        usleep(READ_SETTLE_MS * 1000);
        if (ioctl(s->fd, USB_FS_START, &st) != 0) return -EBUSY;
        mine = 1;
    } else {
        return -ENODEV;
    }
    if (!write_owns_completion(mine)) return -EBUSY;
    while (spins-- > 0) {
        struct usb_fs_complete c = { .ep_index = 1 };
        if (ioctl(s->fd, USB_FS_COMPLETE, &c) == 0) {
            if (c.ep_index == 0) { s->in_done = 1; continue; }
            return ep->status ? -EIO : 0;
        }
        if (errno != EBUSY && errno != ETIMEDOUT && errno != EAGAIN) return -errno;
        usleep(4000);
    }
    struct usb_fs_stop stop = { .ep_index = 1 };
    ioctl(s->fd, USB_FS_STOP, &stop);
    return -EBUSY;
}

/* One row per protocol: the only place that knows a kind's name and what it does
 * differently. Adding a kind is adding a row, not hunting four branch chains. */
struct pad_ops {
    const char *name;
    int (*open)(struct slot *s, int fd, const struct gc_usb_identity *id, long now);
    int (*parse)(struct slot *s, uint32_t len, long now);
    unsigned make_mask;            /* which presses make the pad */
    int reopen_after_claim;        /* Switch: the HID driver takes the interface once */
    uint16_t fixed_packet;         /* 0: anything up to 64 bytes */
    long idle_release_ms;          /* silence after which the pad is let go; 0 = never */
};

static int open_switch(struct slot *s, int fd, const struct gc_usb_identity *id, long now) {
    static const uint8_t handshake[] = { 0x80, 0x02 }, hid_only[] = { 0x80, 0x04 };
    (void)fd; (void)id; (void)now;
    if (s->out_open) {
        pad_send(s, handshake, 2); nap(s, 30);
        pad_send(s, hid_only, 2);  nap(s, 50);
    }
    s->hs = HS_WAIT_81_01;
    s->seq = 1;
    return 0;
}
static int open_gip(struct slot *s, int fd, const struct gc_usb_identity *id, long now) {
    if (!s->out_open) { slot_close(s, "no OUT endpoint", NULL); return -1; }
    s->gip.vid = id->vid; s->gip.pid = id->pid;
    gip_start(fd, s->eps, &s->gip, now);
    return 0;
}
static int open_ds4(struct slot *s, int fd, const struct gc_usb_identity *id, long now) {
    int w;
    /* Every non-Sony pad that speaks this report: a DualShock 4 clone the console
     * does not know as its own, so its endpoints stay ours. */
    gc_log("DS4 %04x:%04x (non-Sony) claimed", id->vid, id->pid);
    s->trial_until = now + DS4_TRIAL_MS;   /* a report in a second, or it is not a DS4 */
    if (!s->out_open) return 0;
    /* An earlier run can leave its motors latched, and only an output report stops
     * them. */
    w = ds4_stop_rumble(fd, s->eps);
    if (w != 0) gc_log("%s: DualShock 4 stop frame -> %d", s->path, w);
    return 0;
}
static int open_xinput(struct slot *s, int fd, const struct gc_usb_identity *id, long now) {
    static const uint8_t led[3] = { 0x01, 0x03, 0x02 };
    (void)id; (void)now;
    /* The one packet that starts the stream: 01 03 02 on the interrupt OUT (probed on
     * the console: 749 reports a second with it, zero without). LED-off and the
     * motors frame must never be sent — the dongle goes mute after LED-off. */
    if (s->out_open) {
        int w = 0;
        /* A previous run of this payload can leave a transfer queued on the OUT
         * endpoint; every write then answers EBUSY and the dongle never gets its start
         * packet, which looks exactly like a dead X-input. Abort whatever is queued
         * before the first write, then try again a few times while the claim settles. */
        struct usb_fs_stop stop_out = { .ep_index = 1 };
        ioctl(fd, USB_FS_STOP, &stop_out);
        for (int i = 0; i < 3; i++) {
            if (i) nap(s, 40);
            w = pad_send(s, led, sizeof led);
            if (w != 0) break;
        }
        /* The dongle stays mute without this packet, so its outcome is worth a line:
         * a refused write explains silence better than any guess. */
        gc_log("%s: xinput: start packet 3 bytes -> %d (errno %d)", s->path, w, errno);
    } else {
        gc_log("%s: xinput: no OUT endpoint, the stream will not start", s->path);
    }
    return 0;
}
static int parse_switch(struct slot *s, uint32_t len, long now) {
    struct gc_input in = s->in;
    (void)now;
    if (switch_handle_packet(s->fd, s->eps, s->buf, len, &s->hs, &s->seq, &in) <= 0) return 0;
    s->in = in;
    return 1;
}
static int parse_gip(struct slot *s, uint32_t len, long now) {
    return gip_handle_packet(s->fd, s->eps, s->buf, len, &s->gip, &s->in, now) > 0;
}
static int parse_ds4(struct slot *s, uint32_t len, long now) {
    (void)now;
    return ds4_handle_packet(s->buf, len, &s->in) > 0;
}
/* Read and parse the descriptor of every HID interface this device has. The first one
 * that is a gamepad wins — the GameSir G7 SE has two, and the pad is not always the one
 * the scan met first. Read-only: descriptors only. -1 when none of them is a gamepad. */
static int read_desc_cb(int fd, unsigned iface, uint8_t *buf, size_t len, void *ctx) {
    int tries = 0;
    (void)ctx;
    return hid_read_report_descriptor(fd, iface, buf, len, &tries);
}

static int detach_cb(int fd, unsigned iface, void *ctx) {
    int i = (int)iface;
    (void)ctx;
    return ioctl(fd, USB_IFACE_DRIVER_DETACH, &i);
}

/* One copy of the descriptor on disk, for the test fixtures: the bytes a real device
 * gave, so a parser change can be checked against hardware without the hardware.
 * Never overwritten — the first answer wins. */
static void dump_descriptor(const char *path, const struct gc_usb_identity *id,
                            unsigned iface, const uint8_t *d, int len) {
    char file[96];
    if (!d || len <= 0) return;
    snprintf(file, sizeof file, "/data/ghostpad/descs/%04x-%04x-iface%u.bin",
             id->vid, id->pid, iface);
    if (access(file, F_OK) == 0) return;
    int fd = open(file, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) return;                       /* no such directory, or a race: not fatal */
    if (write(fd, d, (size_t)len) != len) { close(fd); return; }
    close(fd);
    gc_log("%s: hid: descriptor dumped to %s (%d bytes)", path, file, len);
}

/* Read the report descriptor of every HID interface now, while the node is fresh, and
 * remember which interface describes a gamepad. This is the only moment the request
 * works: after a claim the same device answers two zero bytes or EIO — the D-input
 * adapter returned 145 bytes during the scan and nothing at all once claimed.
 * Called from the inspect, before any detach. */
static void scan_hid_ifaces(const char *path, int fd, const struct gc_usb_identity *id) {
    uint8_t cfg[1024];
    struct usb_gen_descriptor full;
    int best = -1;
    memset(cfg, 0, sizeof cfg);
    memset(&full, 0, sizeof full);
    full.ugd_data = cfg; full.ugd_maxlen = sizeof cfg; full.ugd_config_index = 0;
    if (ioctl(fd, USB_GET_FULL_DESC, &full) != 0) return;
    unsigned n = full.ugd_actlen > sizeof cfg ? sizeof cfg : full.ugd_actlen;
    for (unsigned i = 0; i + 8 < n;) {
        unsigned len = cfg[i];
        if (len < 2) break;
        if (cfg[i + 1] == 4 && len >= 9 && cfg[i + 5] == 0x03) {
            unsigned iface = cfg[i + 2];
            const struct hid_cache_entry *ce;
            struct hid_pad probe;
            int err1 = 0, err2 = 0;
            if ((int)iface == best) { i += len; continue; }
            /* Read first: with the interface still attached the node answers with its
             * report descriptor (145 bytes on the 8BitDo). Detaching before the read
             * made it answer something else entirely — usage page 0x0000, no
             * collection — which is how the cache ended up holding a non-descriptor. */
            hid_cache_probe_detach(fd, id->vid, id->pid, iface, read_desc_cb, 0,
                                   detach_cb, &err1, &err2);
            ce = hid_cache_get(id->vid, id->pid, iface);
            if (!ce) {
                /* Both attempts are reported with their errno: 25 (ENOTTY) and 5 (EIO)
                 * are different stories, and without the numbers we are blind. */
                if (err1 || err2)
                    gc_log("%s: hid: iface %u: read failed (errno %d, attempt 1/2), "
                           "errno %d after detach (attempt 2/2)", path, iface, err1, err2);
                else
                    gc_log("%s: hid: iface %u: descriptor unavailable (short answer)", path, iface);
            } else if (!hid_parse_descriptor(ce->d, (size_t)ce->len, id->vid, id->pid, &probe)) {
                gc_log("%s: hid: parse from %02x %02x %02x %02x %02x %02x %02x %02x (%d bytes)",
                       path, ce->d[0], ce->d[1], ce->d[2], ce->d[3], ce->d[4], ce->d[5],
                       ce->d[6], ce->d[7], ce->len);
                gc_log("%s: hid: iface %u rejected (%s)", path, iface,
                       probe.why[0] ? probe.why : "not a gamepad");
            } else if (hid_desc_needs_reread(1, hid_has_dx(&probe))) {
                /* Parsed, but with no X axis: the middle of the answer was garbage.
                 * Drop it, so the next scan asks again instead of keeping a broken map. */
                gc_log("%s: hid: iface %u: descriptor looks truncated (no X axis), will re-read",
                       path, iface);
                hid_cache_forget(id->vid, id->pid, iface);
            } else {
                gc_log("%s: hid: descriptor cached %d bytes (iface %u, %s)", path,
                       ce->len, iface, probe.collections[0] ? probe.collections : "gamepad");
                dump_descriptor(path, id, iface, ce->d, ce->len);
                if (best < 0) best = (int)iface;
            }
        }
        i += len;
    }
    if (best >= 0) {
        /* Remember it: the next scan opens the device on this interface directly
         * instead of meeting the wrong one first (the G7 SE has two). */
        if (hid_iface_get(id->vid, id->pid) != best) {
            hid_iface_set(id->vid, id->pid, best);
            gc_log("%s: hid: iface %d is the gamepad, will open it there", path, best);
        }
    }
}

static int open_hid(struct slot *s, int fd, const struct gc_usb_identity *id, long now) {
    const struct hid_cache_entry *ce;
    (void)fd; (void)now;
    /* The descriptor was read during the inspect, when the node was still untouched.
     * Take the copy: asking the device now would return two zero bytes or EIO. */
    ce = hid_cache_get(id->vid, id->pid, id->iface_index);
    if (!ce) {
        /* No descriptor from the fresh stage. That says nothing about the pad, so the
         * device is not remembered — the next scan reads it again while it is fresh. */
        gc_log("%s: hid: no descriptor for iface %u (read failed while it was fresh)",
               s->path, id->iface_index);
        /* That failure belongs to this enumeration: the next scan re-reads it. */
        hid_cache_forget(id->vid, id->pid, id->iface_index);
        if (pad_hid_may_blacklist(PAD_HID_READ_FAILED)) trial_mark(id->vid, id->pid, GC_KIND_HID);
        slot_close(s, "no HID descriptor", NULL);
        return -1;
    }
    /* Take the interface away from the console's HID driver once more, right before the
     * endpoints are used, and say what both steps answered: an EBUSY on every arming
     * (errno 16, one report per five seconds) means somebody still holds the interface.
     * This SDK has no separate claim ioctl — the claim is the endpoint open that follows
     * this in slot_open, so a detach that answers EINVAL/ENODEV leaves us with a busy
     * endpoint and nothing to claim. */
    {
        int di = (int)id->iface_index;
        int drc = ioctl(fd, USB_IFACE_DRIVER_DETACH, &di);
        int derr = drc == 0 ? 0 : errno;
        gc_log("%s: hid: iface %u detached (rc %d, errno %d), endpoints opened next",
               s->path, id->iface_index, drc, derr);
    }
    gc_log("%s: hid: using cached descriptor %d bytes (iface %u)", s->path, ce->len,
           id->iface_index);
    if (!hid_parse_descriptor(ce->d, (size_t)ce->len, id->vid, id->pid, &s->hid)) {
        gc_log("%s: hid: parse from %02x %02x %02x %02x %02x %02x %02x %02x (%d bytes)",
               s->path, ce->d[0], ce->d[1], ce->d[2], ce->d[3], ce->d[4], ce->d[5],
               ce->d[6], ce->d[7], ce->len);
        gc_log("%s: hid: iface %u rejected (%s)", s->path, id->iface_index,
               s->hid.why[0] ? s->hid.why : "not a gamepad");
        /* "No top-level collection" means the bytes were not a descriptor at all — the
         * device answered before it settled (the same node gave a good 145-byte answer a
         * second later). That is a bad read, not a verdict: drop it and let the next scan
         * ask again, and do not remember the device as "not a gamepad". */
        if (!hid_has_app_collection(&s->hid)) {
            hid_cache_forget(id->vid, id->pid, id->iface_index);
            gc_log("%s: hid: answer is not a descriptor, will read again", s->path);
            slot_close(s, "no HID descriptor", NULL);
            return -1;
        }
        /* Another interface of the same device may be the pad; the scan already knows
         * which one, so just hand the slot back and let it reopen there. */
        int other = hid_iface_get(id->vid, id->pid);
        if (other >= 0 && other != (int)id->iface_index) {
            slot_close(s, "gamepad on another interface", NULL);
            return -1;
        }
        if (pad_hid_may_blacklist(PAD_HID_NO_GAMEPAD))
            trial_mark(id->vid, id->pid, GC_KIND_HID);
        slot_close(s, "not a gamepad", NULL);
        return -1;
    }
    /* One compact block: with these four lines a single run says what the pad is and
     * how it was mapped, so nobody has to be asked for another log. */
    gc_log("%s: hid: collections: %s", s->path,
           s->hid.collections[0] ? s->hid.collections : "none");
    gc_log("%s: hid: using gamepad report 0x%02x", s->path, s->hid.report_id);
    {
        char map[160], axes[160];
        gc_log("%s: hid: map %s (%s)", s->path, hid_map_text(&s->hid, map, sizeof map),
               s->hid.map_name ? s->hid.map_name : "?");
        gc_log("%s: hid: axes %s", s->path, hid_axes_text(&s->hid, axes, sizeof axes));
    }
    if (s->hid.un_seen)
        gc_log("%s: hid: unhandled page=0x%04X usage=0x%02x report=0x%02x", s->path,
               s->hid.un_page, s->hid.un_usage, s->hid.un_report);
    s->hid_raw_left = 3;                    /* the first three reports, in hex */
    return 0;
}
static int parse_hid(struct slot *s, uint32_t len, long now) {
    int ok = hid_decode(&s->hid, s->buf, len, &s->in) > 0;
    if (s->hid_raw_left > 0) {
        char hex[3 * 64 + 1];
        size_t o = 0;
        s->hid_raw_left--;
        hex[0] = 0;
        for (uint32_t i = 0; i < len && i < 48 && o + 3 < sizeof hex; i++)
            o += (size_t)snprintf(hex + o, sizeof hex - o, "%s%02x", i ? " " : "", s->buf[i]);
        gc_log("%s: hid: report len=%u: %s%s", s->path, len, hex,
               len > 48 ? " …" : "");
    }
    /* A report we could not use is not the same as no report: say so once a second,
     * with the length and the first byte, so a wrong report id or a short packet shows
     * up instead of looking like silence. */
    if (!ok && len > 0) {
        if (now - s->hid_dbg_at >= 1000) {
            s->hid_dbg_at = now;
            gc_log("%s: hid: report rejected len=%u first=0x%02x (want report 0x%02x, %u bits)",
                   s->path, len, s->buf[0], s->hid.report_id, s->hid.payload_bits);
        }
        return 0;
    }
    /* One line per change of the buttons, at most 20 a second: enough to see which bit
     * a press lands on, not enough to fill the log while someone plays. */
    if (ok && (!s->hid_dbg_seen || s->in.buttons != s->hid_dbg_buttons)) {
        if (now - s->hid_dbg_at >= 50) {
            s->hid_dbg_at = now;
            s->hid_dbg_seen = 1;
            s->hid_dbg_buttons = s->in.buttons;
            gc_log("%s: hid: buttons 0x%04x axes lx=%u ly=%u rx=%u ry=%u lt=%u rt=%u",
                   s->path, s->in.buttons, s->in.lx, s->in.ly, s->in.rx, s->in.ry,
                   s->in.lt, s->in.rt);
            {
                /* The raw packet next to the decoded buttons: one press of one button
                 * then says exactly which bit the pad used, and a shifted field is
                 * visible instead of guessed. */
                char hex[3 * 20 + 1];
                size_t o = 0;
                hex[0] = 0;
                for (uint32_t i = 0; i < len && i < 16 && o + 3 < sizeof hex; i++)
                    o += (size_t)snprintf(hex + o, sizeof hex - o, "%s%02x", i ? " " : "", s->buf[i]);
                gc_log("%s: hid: raw %s", s->path, hex);
            }
        }
    }
    return ok;
}
static int parse_xinput(struct slot *s, uint32_t len, long now) {
    (void)now;
    return xinput_handle_packet(s->buf, len, &s->in) > 0;
}
static const struct pad_ops g_ops[] = {
    /* GC_KIND_NONE: never opened, only gives the default name */
    { "Xbox controller",      NULL,         NULL,            GI_BIT(GI_XBOX),                 0, 0, 0 },
    { "8BitDo (Switch mode)", open_switch,  parse_switch,   GI_BIT(GI_XBOX),                 1, 64, 0 },  /* GC_KIND_SWITCH */
    { "Xbox controller",      open_gip,     parse_gip,      GI_BIT(GI_XBOX),                 0, 0, 0 },   /* GC_KIND_GIP */
    { "DualShock 4",          open_ds4,     parse_ds4,      GI_BIT(GI_XBOX),                 0, 0, 0 },   /* GC_KIND_DS4 */
    /* Guide may be missing on some XInput pads, so Start makes the pad too. Nothing else
     * does: A, B or a stick after a log-out must not bring it back. */
    { "XInput controller",    open_xinput,  parse_xinput,   GI_BIT(GI_XBOX) | GI_BIT(GI_MENU), 1, 0, IDLE_RELEASE_MS }, /* GC_KIND_XINPUT */
    /* Any other pad that describes itself: any button makes the pad, because we do
     * not know the layout well enough to insist on Guide. */
    { "HID controller",       open_hid,     parse_hid,      0xffffffffu, 1, 0, 0 },   /* GC_KIND_HID */
};
static const struct pad_ops *ops_of(unsigned kind) {
    return kind < sizeof g_ops / sizeof g_ops[0] ? &g_ops[kind] : &g_ops[0];
}

/* What the user is told about the pad they hold: the kind we recognised and its id.
 * A pad that gave us its own layout says so — that is the difference between "it
 * works by luck" and "we mapped its descriptor". */
static const char *type_line(const struct slot *s) {
    static char buf[80];
    const struct pad_ops *ops = ops_of(s->id.kind);
    if (s->id.kind == GC_KIND_HID)
        snprintf(buf, sizeof buf, "%s \xc2\xb7 %04x:%04x \xc2\xb7 map from descriptor",
                 ops->name, s->id.vid, s->id.pid);
    else
        snprintf(buf, sizeof buf, "%s \xc2\xb7 %04x:%04x", ops->name, s->id.vid, s->id.pid);
    return buf;
}


/* Said once, in two places (the scan and the start-up sweep): keep it in one string. */
#define DS4_MAC_HINT "8BitDo in DS4 (Mac) mode — put it in Switch mode (View + LB) for full support"

/* One line per device identity, not per scan: the guard sees the same keyboard
 * or headset every 2 s and the log is capped. */
static void note_once(const char *path, const struct gc_usb_identity *id, const char *text) {
    static struct { uint16_t vid, pid; } said[16];
    static int n;
    for (int i = 0; i < n; i++)
        if (said[i].vid == id->vid && said[i].pid == id->pid) return;
    if (n < 16) { said[n].vid = id->vid; said[n].pid = id->pid; n++; }
    gc_log("%s: %04x:%04x: %s", path, id->vid, id->pid, text ? text : "no reason");
}
static void skip_note(const char *path, const struct gc_usb_identity *id) {
    note_once(path, id, id->skip ? id->skip : "left alone");
}

/* ASCII of a USB string descriptor, or "" when it cannot be read. */
static void usb_string(int fd, unsigned index, char *out, size_t cap) {
    struct usb_gen_descriptor sd;
    uint8_t raw[128];
    size_t n = 0;
    out[0] = 0;
    if (!index || cap < 2) return;
    memset(&sd, 0, sizeof sd);
    memset(raw, 0, sizeof raw);
    sd.ugd_data = raw;
    sd.ugd_lang_id = 0x0409;                    /* en-US */
    sd.ugd_maxlen = sizeof raw;
    sd.ugd_string_index = (uint8_t)index;
    if (ioctl(fd, USB_GET_STRING_DESC, &sd) != 0 || sd.ugd_actlen < 4) return;
    for (unsigned i = 2; i + 1 < sd.ugd_actlen && n + 1 < cap; i += 2) {
        unsigned c = raw[i] | ((unsigned)raw[i + 1] << 8);
        if (c >= 0x20 && c < 0x7f) out[n++] = (char)c;
    }
    out[n] = 0;
}


/* Identity check and detach happen on the same fd that is then used. */
static int open_controller(const char *path, struct gc_usb_identity *id) {
    int fd = open(path, O_RDWR);
    if (fd < 0) return -1;
    int iface;
    {
        /* A HID device with two interfaces: remember which one was the gamepad last
         * time and open that one, instead of meeting the wrong one again. */
        struct usb_device_descriptor dd;
        int want = -1;
        memset(&dd, 0, sizeof dd);
        if (ioctl(fd, USB_GET_DEVICE_DESC, &dd) == 0)
            want = hid_iface_get(UGETW(dd.idVendor), UGETW(dd.idProduct));
        if (!(want >= 0 ? gc_usb_inspect_iface(fd, id, want) : gc_usb_inspect(fd, id))) {
            skip_note(path, id);
            close(fd);
            return -1;
        }
    }
    /* A device refused on trial is tried as the next kind instead of being dropped:
     * a pad refused as a DualShock 4 may still describe itself as a HID gamepad. */
    if (trial_mask(id->vid, id->pid) & (1u << id->kind)) {
        unsigned again = gc_usb_inspect_mask(fd, id, trial_mask(id->vid, id->pid));
        if (!again) { close(fd); return -1; }
    }
    /* The console keeps the data endpoints of Sony's own pads (AnyPad leaves them
     * alone for the same reason, usb_pad.c:651); taking one only wins until the
     * system claims it back. Third-party DS4 clones are ours. */
    if (id->kind == GC_KIND_DS4 && id->sony && !g_take_sony) {
        id->skip = "Sony pad, left to the console (GC_DS4_TAKE_SONY=1 to take it)";
        skip_note(path, id);
        close(fd);
        return -1;
    }
    /* Still untouched: this is the only window in which a HID node answers
     * GET_DESCRIPTOR. Read every interface's descriptor here, once per enumeration. */
    scan_hid_ifaces(path, fd, id);
    /* If that descriptor says "gamepad", this device is a HID pad and nothing else: the
     * DualShock trial would claim the interface first and leave the read endpoint dead. */
    {
        int gp = hid_iface_get(id->vid, id->pid);
        if (pad_hid_beats_ds4(id->kind, gp)) {
            gc_log("%s: %s described itself as a gamepad, taken as HID (no DS4 trial)",
                   path, "device");
            id->kind = GC_KIND_HID;
            id->iface_index = (unsigned)gp;
        }
    }
    /* The empty 8BitDo adapter (IDLE) presents a vendor collection and no gamepad. A
     * real DualShock 4 always describes itself as a gamepad, so a descriptor that was
     * read and has no gamepad, on a device the guard picked as DS4, is not a DS4: mark
     * it and stop churning the trial every scan — the churn was the toast storm. X and
     * Switch are picked by their own id and never reach this. */
    if (id->kind == GC_KIND_DS4 && hid_iface_get(id->vid, id->pid) < 0
            && hid_cache_get(id->vid, id->pid, id->iface_index)) {
        trial_mark(id->vid, id->pid, GC_KIND_DS4);
        id->skip = "no gamepad collection in its HID descriptor";
        skip_note(path, id);
        close(fd);
        return -1;
    }
    iface = (int)id->iface_index;
    if (ioctl(fd, USB_IFACE_DRIVER_DETACH, &iface) != 0) {
        /* The scan may have taken the driver off already; there is nothing to detach
         * then, and that is fine — the endpoints are ours either way. */
        int e = errno;
        if (e != EINVAL && e != ENODEV && e != ENOENT) {
            gc_log("%s: detach iface %d -> errno %d, going on", path, iface, e);
        }
    }
    hid_cache_claim(id->vid, id->pid, id->iface_index);    /* from now on: no reads */
    return fd;
}

static int open_in(int fd, struct usb_fs_endpoint *eps, int ep_max, unsigned ep, unsigned *maxpkt) {
    struct usb_fs_init init = { .pEndpoints = eps, .ep_index_max = ep_max };
    if (ioctl(fd, USB_FS_INIT, &init) != 0) return -1;
    struct usb_fs_open o = { .ep_index = 0, .ep_no = ep, .max_bufsize = 64, .max_frames = 1 };
    if (ioctl(fd, USB_FS_OPEN, &o) != 0) {
        struct usb_fs_uninit u = {0};
        ioctl(fd, USB_FS_UNINIT, &u);
        return -1;
    }
    *maxpkt = o.max_packet_length;
    return 0;
}

static void slot_close(struct slot *s, const char *why, const char *toast) {
    struct usb_fs_stop stop = { .ep_index = 0 };
    struct usb_fs_close close_out = { .ep_index = 1 }, close_in = { .ep_index = 0 };
    struct usb_fs_uninit uninit = {0};
    ioctl(s->fd, USB_FS_STOP, &stop);
    if (s->out_open) ioctl(s->fd, USB_FS_CLOSE, &close_out);
    ioctl(s->fd, USB_FS_CLOSE, &close_in);
    ioctl(s->fd, USB_FS_UNINIT, &uninit);
    close(s->fd);
    gc_log("%s: closed (%s)", s->path, why);
    g_fast_until = now_ms() + 3000;    /* the adapter re-enumerates within a second */
    pad_delete(s, toast);
    memset(s, 0, sizeof(*s));
    s->fd = -1; s->pad = -1;
}

static int slot_open(struct slot *s, const char *path) {
    struct gc_usb_identity id = {0};
    unsigned maxpkt = 0;
    int fd = -1;
    memset(s, 0, sizeof(*s));
    s->fd = -1; s->pad = -1; s->user = -1;
    const struct pad_ops *ops = ops_of(0);
    if ((fd = open_controller(path, &id)) < 0) return -1;
    ops = ops_of(id.kind);
    if (ops->reopen_after_claim) {
        /* The console's HID driver takes the interface back once after the
         * first claim, so claim it, let go, and claim again (retrying the race). */
        struct usb_fs_uninit uninit = {0};
        if (open_in(fd, s->eps, 1, id.in_ep, &maxpkt) != 0) { close(fd); return -1; }
        ioctl(fd, USB_FS_UNINIT, &uninit);
        close(fd);
        fd = -1;
        for (int attempt = 0; attempt < 5 && fd < 0; attempt++) {
            memset(s->eps, 0, sizeof(s->eps));
            if ((fd = open_controller(path, &id)) < 0) return -1;
            if (open_in(fd, s->eps, 2, id.in_ep, &maxpkt) != 0) { close(fd); fd = -1; nap(s, 50); }
        }
        if (fd < 0) return -1;
    } else {
        nap(s, 120);                       /* let a hub settle after the detach */
        if (open_in(fd, s->eps, 2, id.in_ep, &maxpkt) != 0) { close(fd); return -1; }
    }
    {
        /* The 8BitDo adapter shows up as a plain 360 pad (045e:028e) for about a
         * second and then re-enumerates as 2dc8:3106. Say it, so the log reads. */
        static struct { char path[32]; uint16_t vid, pid; } last;
        if (last.path[0] && strcmp(last.path, path) == 0 && (last.vid != id.vid || last.pid != id.pid))
            gc_log("%s: identity change %04x:%04x -> %04x:%04x", path, last.vid, last.pid, id.vid, id.pid);
        snprintf(last.path, sizeof last.path, "%s", path);
        last.vid = id.vid; last.pid = id.pid;
    }
    {
        struct stat st;
        if (stat(path, &st) == 0) s->dev_mtime = (long)st.st_mtime;
    }
    {
        /* An endpoint can come back halted after a previous run aborted mid-read. */
        struct usb_fs_clear_stall_sync cs0 = { .ep_index = 0 };
        int cr = ioctl(fd, USB_FS_CLEAR_STALL_SYNC, &cs0);
        if (cr != 0) gc_log("%s: clear stall on in 0x%02x -> %d errno %d", path, id.in_ep, cr, errno);
    }
    s->fd = fd; s->id = id; s->used = 1;
    s->in.lx = s->in.ly = s->in.rx = s->in.ry = 128;   /* centred until the first report */
    make_ident(fd, &id, s->ident, sizeof(s->ident));
    load_ctrl(s);
    snprintf(s->path, sizeof(s->path), "%s", path);
    if (maxpkt == 0 || maxpkt > 64 || (ops->fixed_packet && maxpkt != ops->fixed_packet)) {
        slot_close(s, "unexpected packet size", NULL);
        return -1;
    }
    struct usb_fs_open o = { .ep_index = 1, .ep_no = id.out_ep, .max_bufsize = 64, .max_frames = 1 };
    s->out_open = ioctl(fd, USB_FS_OPEN, &o) == 0;
    {
        /* A previous run of this payload can be killed without releasing its read, and
         * then a transfer sits in the kernel for ever: it never completes and every
         * arming answers EBUSY. Abort whatever is queued before we arm our own; the
         * arming itself reaps anything that survived (slot_read). */
        struct usb_fs_stop stop_in = { .ep_index = 0 }, stop_out = { .ep_index = 1 };
        ioctl(fd, USB_FS_STOP, &stop_in);
        if (s->out_open) ioctl(fd, USB_FS_STOP, &stop_out);
    }
    long now = now_ms();
    if (ops->open && ops->open(s, fd, &id, now) != 0) return -1;
    /* DualShock 4 needs no handshake: it starts streaming report 0x01 on its
     * own, and the lightbar/rumble report 0x05 is not sent yet, so an OUT
     * endpoint is opened only if the device has one. */
    s->eps[0].nFrames = 1;
    s->eps[0].timeout = id.kind == GC_KIND_SWITCH ? 200 : 0;   /* GIP may stay silent */
    s->eps[0].flags = USB_FS_FLAG_SINGLE_SHORT_OK | USB_FS_FLAG_MULTI_SHORT_OK;
    s->last_rx = now_ms();
    gc_log("%s: %s %04x:%04x open, id %s, profile %s", path, ops->name, id.vid, id.pid,
           s->ident, s->profile);
    /* Said a second later and only if no pad is made meanwhile: the Xbox button
     * is often already pressed, and "Press Xbox" followed by "Connected" a
     * second later is noise. */
    s->announce_at = now + 1000;
    return 0;
}

/* Refusals in a row, per node path, and when the 15 s window started. Keyed by the path
 * only — the rule in pad_rules.h never sees vid, pid or kind, so a backoff can never be
 * a statement about a device. */
struct node_fail { char path[32]; int fails; long at; };
static struct node_fail g_node_fail[8];

static struct node_fail *node_fail_for(const char *path) {
    int empty = -1;
    for (int i = 0; i < 8; i++) {
        if (g_node_fail[i].path[0] && strcmp(g_node_fail[i].path, path) == 0)
            return &g_node_fail[i];
        if (!g_node_fail[i].path[0] && empty < 0) empty = i;
    }
    if (empty < 0) return NULL;              /* no room: the node is simply retried */
    snprintf(g_node_fail[empty].path, sizeof g_node_fail[empty].path, "%s", path);
    return &g_node_fail[empty];
}

static void node_refused(struct node_fail *nf, long now) {
    if (!nf) return;
    nf->fails = node_failed_again(nf->fails);
    if (nf->fails >= NODE_BACKOFF_FAILS) nf->at = now;
}

static void node_worked(struct node_fail *nf) {
    if (!nf) return;
    nf->fails = 0;
    nf->at = 0;
}

/* Read-only look for new controllers; bus 0 is internal (ugen0.2 is the
 * BT/Wi-Fi radio) and address 1 is a root hub: neither is ever opened. */
static void scan(void) {
    static char failed[32];              /* say it once, not every 2 s */
    DIR *dir = opendir("/dev");
    struct dirent *e;
    while (dir && (e = readdir(dir)) != NULL) {
        unsigned bus, addr; char extra, path[32];
        if (sscanf(e->d_name, "ugen%u.%u%c", &bus, &addr, &extra) != 2 ||
            (bus != 1 && bus != 2) || addr <= 1) continue;
        if ((size_t)snprintf(path, sizeof(path), "/dev/%s", e->d_name) >= sizeof(path)) continue;
        struct slot *free_slot = NULL;
        int busy = 0;
        for (int i = 0; i < MAX_SLOTS; i++) {
            if (g_slots[i].used && strcmp(g_slots[i].path, path) == 0) busy = 1;
            if (!g_slots[i].used && !free_slot) free_slot = &g_slots[i];
        }
        if (busy) continue;
        if (!free_slot) break;
        long now = now_ms();
        struct node_fail *nf = node_fail_for(path);
        if (nf && node_backoff_active(nf->fails, nf->at, now)) continue;
        int fd = open(path, O_RDONLY);
        if (fd < 0) { node_refused(nf, now); continue; }
        struct gc_usb_identity id = {0};
        unsigned kind = gc_usb_inspect(fd, &id);
        if (!kind) {
            if (id.skip) skip_note(path, &id);
            close(fd);
            node_refused(nf, now);
            continue;
        }
        if (id.kind == GC_KIND_DS4 && id.sony && !g_take_sony) {
            /* Refused here, before any open attempt: otherwise the scan reports a
             * failure for a device we deliberately left alone. */
            struct usb_device_descriptor dev = {0};
            char man[64], prod[64];
            man[0] = prod[0] = 0;
            if (ioctl(fd, USB_GET_DEVICE_DESC, &dev) == 0) {
                usb_string(fd, dev.iManufacturer, man, sizeof man);
                usb_string(fd, dev.iProduct, prod, sizeof prod);
            }
            close(fd);
            node_worked(nf);                 /* left alone on purpose is not a failure */
            if (strstr(man, "8BitDo") || strstr(prod, "8BitDo"))
                note_once(path, &id, DS4_MAC_HINT);
            else
                note_once(path, &id, "Sony pad, left to the console (GC_DS4_TAKE_SONY=1 to take it)");
            continue;
        }
        close(fd);
        if (slot_open(free_slot, path) == 0) {
            failed[0] = '\0';
            node_worked(nf);
        } else {
            node_refused(nf, now);
            if (strcmp(failed, path) != 0) {
                gc_log("%s: cannot open the controller (errno %d)", path, errno);
                snprintf(failed, sizeof(failed), "%s", path);
            }
        }
    }
    if (dir) closedir(dir);
}

/* The pad appears when the Xbox button is pressed, as a DualSense turns on
 * with PS: other buttons do nothing until then, so a pad turned off or left
 * by its user stays off. The dialog it raises has a live controller to
 * answer it. */
/* The console shows one "who is using this controller" dialog at a time, and a pad
 * that was just made may still have one open. Instead of remembering a deadline, look
 * at the pads that already exist: a young one means a dialog may still be up. */
static int dialog_may_be_open(long now) {
    for (int i = 0; i < MAX_SLOTS; i++)
        if (g_slots[i].used && pad_dialog_open(g_slots[i].pad, g_slots[i].made_at, now))
            return 1;
    return 0;
}

static void maybe_create_pad(struct slot *s, long now) {
    uint32_t mask = ops_of(s->id.kind)->make_mask;
    int clear_wait = 0;
    int trial = s->id.kind == GC_KIND_DS4 && s->trial_until != 0;
    const char *why = pad_block_reason(s->wait_release, s->in.buttons, mask, s->lost, trial,
                                       g_in_console, now, s->retry_at,
                                       dialog_may_be_open(now), &clear_wait);
    if (clear_wait) s->wait_release = 0;
    if (why) {
        /* Once a second at most: a pad that will not come up has to be visible, but a
         * silent button should not fill the log. */
        if (!s->why_at || now - s->why_at >= 1000) {
            s->why_at = now;
            if (!strcmp(why, "retry"))
                gc_log("%s: pad not made: retry in %ld ms", s->path, s->retry_at - now);
            else
                gc_log("%s: pad not made: %s", s->path, why);
        }
        return;
    }
    if (pad_create(s) != 0) { s->retry_at = now_ms() + 10000; return; }
    long after = now_ms();
    /* Only the actual Xbox press that made the pad is swallowed. For a HID pad any
     * button makes it (make_mask is 'any'), and swallowing the Guide unconditionally
     * ate the first Xbox press afterward — which read as 'the Xbox button does not
     * work'. Swallow the maker press, nothing else. */
    s->swallow_guide = (s->in.buttons & GI_BIT(GI_XBOX)) != 0;
    s->last_rx = after;                    /* not polled while its pad was made */
    notify((int)(s - g_slots) + 1, "Connected\n%s", type_line(s));
}

static void handle_report(struct slot *s, long now) {
    const struct pad_ops *ops = ops_of(s->id.kind);
    if (!ops->parse || !ops->parse(s, s->lenv[0], now)) return;
    /* A device taken on trial as a DualShock 4 has to prove the format: three valid
     * reports in a row, and nothing is sent to the console before that. Half of the
     * pads that start with 0x01 are only wearing the id (GameSir G7 SE and friends). */
    if (s->trial_until && s->id.kind == GC_KIND_DS4) {
        s->ds4_seen++;
        if (!ds4_report_ok(s->buf, s->lenv[0])) { s->ds4_ok = 0; return; }
        if (++s->ds4_ok < 3) return;
        s->trial_until = 0;
    }
    s->have_state = 1;
    if (s->pad < 0) maybe_create_pad(s, now);
    else inject(s, now);
}

/* Gone from USB. A pad was unplugged, or the adapter's pad was turned off: USB
 * cannot tell the two apart, so one text says both. */
static void usb_gone(struct slot *s) {
    slot_close(s, "controller disconnected", "Turned off or unplugged");
}

/* One step for one controller; returns 1 when a report came in. */

static int slot_poll(struct slot *s, long now) {
    int got = 0;
    /* Diagnostic build: every adapter mode lives on the same ugen node and the
     * node's mtime changes on every re-enumeration (W22 measured it: same inode,
     * new mtime). That is a better marker than waiting for the 2 s scan. */
    if (now >= s->mtime_check) {
        struct stat st;
        s->mtime_check = now + 200;
        if (stat(s->path, &st) != 0) {
            gc_log("%s: node gone, reopening at once", s->path);
            slot_close(s, "unplugged", NULL);
            return 0;
        }
        if (s->dev_mtime && (long)st.st_mtime != s->dev_mtime) {
            gc_log("%s: node re-enumerated (mtime %ld -> %ld), reopening at once", s->path,
                   s->dev_mtime, (long)st.st_mtime);
            slot_close(s, "re-enumerated", NULL);
            return 0;
        }
    }
    if (s->announce_at && now >= s->announce_at) {
        s->announce_at = 0;
        notify((int)(s - g_slots) + 1, "Press Xbox to connect\n%s", type_line(s));
    }
    /* One transfer at a time: this call re-arms only after the previous one completed,
     * and it waits on the descriptor instead of asking COMPLETE in a loop. */
    int n = slot_read(s);
    if (n < 0) {
        if (n == -3) { slot_close(s, "interface taken back", NULL); return 0; }
        if (n == -2) { slot_close(s, "USB errors", "Lost signal, reconnecting"); return 0; }
        usb_gone(s);
        return 0;
    }
    if (n > 0) {
        s->errors = 0;
        s->last_rx = now;
        got = 1;
        if (s->id.kind == GC_KIND_HID) s->hid_rx++;
        handle_report(s, now);
    }
    /* HID pads send on change only, so a quiet log cannot be told apart from a dead
     * read without counting. One line per 5 s says whether packets come at all. */
    if (s->id.kind == GC_KIND_HID) {
        if (!s->hid_rx_at) s->hid_rx_at = now + 5000;
        else if (now >= s->hid_rx_at) {
            gc_log("%s: hid: reports %u in last 5s (arms %u, failed %u, last errno %d)",
                   s->path, s->hid_rx, s->hid_arms, s->hid_arm_fail, s->last_arm_err);
            s->hid_rx = s->hid_arms = s->hid_arm_fail = 0;
            s->hid_rx_at = now + 5000;
        }
    }
    /* Taken on trial: a device whose interface looked right but that never sent a
     * usable report. A wrong FORMAT is remembered (the same wrong kind is not tried
     * again in this run); silence is not — a pad that missed its window once has to be
     * tried again on the next scan, or it is dead for the whole run. */
    if (pad_trial_applies(s->id.kind)) {
        int verdict = pad_trial_verdict(s->have_state, (int)s->ds4_seen, now, s->trial_until);
        if (verdict == PAD_TRIAL_OK) {
            s->trial_until = 0;
        } else if (verdict == PAD_TRIAL_FORMAT || verdict == PAD_TRIAL_SILENT) {
            int ds4 = s->id.kind == GC_KIND_DS4;
            s->trial_until = 0;
            if (pad_may_blacklist(verdict)) trial_mark(s->id.vid, s->id.pid, s->id.kind);
            gc_log("%s: %s", s->path,
                   verdict == PAD_TRIAL_FORMAT ? "not a DS4 (format)"
                   : ds4 ? "not a DS4 (no report)" : "not an XInput pad (no report)");
            slot_close(s, "no report", NULL);
            return 0;
        }
    }
    /* The dongle keeps sitting on USB after the pad is switched off, so silence is the
     * only hint that nobody is holding it. Only the virtual pad goes: the device stays
     * open with its endpoints and picks the next press up at once. */
    if (ops_of(s->id.kind)->idle_release_ms && s->pad >= 0 &&
        now - s->last_rx > ops_of(s->id.kind)->idle_release_ms) {
        pad_drop(s, NULL);                 /* pad, owner and the stale input state all go */
        gc_log("%s: xinput: idle 60 s, pad released", s->path);
    }
    /* The Switch protocol and DualShock 4 never go quiet on their own: silence
     * means the adapter stalled (rest mode, hub reset). Let go and find it
     * again. A real DualShock 4 that the console has taken stays quiet for good,
     * which is why Sony's own pads are not claimed at all. */
    /* XInput is not in this list: the pad sends only on change, exactly like GIP, so
     * silence means nothing at all. Its slot lives while the node is there and the
     * reads do not fail — a real unplug shows up as an error or as a node that is
     * gone or re-enumerated (both checked every 200 ms). */
    if (pad_silence_closes(s->id.kind) && now - s->last_rx > 5000) {
        slot_close(s, "no reports for 5 s", "Lost signal, reconnecting"); return 0;
    }
    if (s->pad >= 0 && s->have_state && now - s->last_inject >= REPEAT_MS) inject(s, now);
    return got;
}

/* For the mapping page: what is connected, what is pressed right now, and
 * which profiles exist. */
size_t gc_status_json(char *buf, size_t size) {
    size_t n = 0;
#define PUT(...) do { int w = snprintf(buf + n, n < size ? size - n : 0, __VA_ARGS__); \
                      if (w > 0) n += (size_t)w; } while (0)
    PUT("{\"version\":\"" VERSION "\",\"controllers\":[");
    for (int i = 0, first = 1; i < MAX_SLOTS; i++) {
        const struct slot *s = &g_slots[i];
        if (!s->used) continue;
        PUT("%s{\"slot\":%d,\"id\":\"%s\",\"profile\":\"%s\",\"switch\":%d,\"nintendo\":%d,"
            "\"vid\":\"%04x\",\"pid\":\"%04x\",\"pad\":%d,\"buttons\":%u,\"lt\":%u,\"rt\":%u}",
            first ? "" : ",", i + 1, s->ident, s->profile, s->id.kind == GC_KIND_SWITCH, s->nintendo,
            s->id.vid, s->id.pid, s->pad >= 0, (unsigned)s->in.buttons, s->in.lt, s->in.rt);
        first = 0;
    }
    const char *names[PROFILES_MAX];
    int count = mapper_profile_names(PROFILES_DIR, names);
    PUT("],\"profiles\":[\"" PROFILE_DEFAULT "\"");
    for (int i = 0; i < count; i++) PUT(",\"%s\"", names[i]);
    PUT("]}");
#undef PUT
    return n < size ? n : size - 1;
}

static struct slot *slot_by(int slot, const char *id) {
    if (slot < 1 || slot > MAX_SLOTS) return NULL;
    struct slot *s = &g_slots[slot - 1];
    return s->used && strcmp(s->ident, id) == 0 ? s : NULL;
}

/* Reload every connected controller that uses profile `name`. */
static void reload_users(const char *name, const char *now_name) {
    for (int i = 0; i < MAX_SLOTS; i++) {
        struct slot *s = &g_slots[i];
        if (!s->used || strcmp(s->profile, name) != 0) continue;
        use_profile(s, now_name);
    }
}

int gc_profile_get(const char *name, struct gc_profile *out) {
    return mapper_profile_load(PROFILES_DIR, name, out);
}

int gc_profile_apply(const char *name, const struct gc_profile *p) {
    if (mapper_profile_save(PROFILES_DIR, name, p) != 0) return -1;
    reload_users(name, name);
    return 0;
}

const char *gc_profile_new(int slot, const char *id, const struct gc_profile *p) {
    struct slot *s = slot_by(slot, id);
    if (!s) return NULL;
    const char *names[PROFILES_MAX];
    int count = mapper_profile_names(PROFILES_DIR, names);
    for (int i = 0; i < PROFILES_MAX; i++) {
        const char *name = mapper_profile_list[i];
        int taken = 0;
        for (int j = 0; j < count; j++) taken |= names[j] == name;
        if (taken) continue;
        if (mapper_profile_save(PROFILES_DIR, name, p) != 0) return NULL;
        use_profile(s, name);
        store_ctrl(s);
        return name;
    }
    return NULL;   /* all names taken */
}

int gc_profile_delete(const char *name) {
    char path[160];
    if (mapper_profile_index(name) < 0) return -1;
    snprintf(path, sizeof(path), PROFILES_DIR "/%s.ini", name);
    if (unlink(path) != 0) return -1;
    reload_users(name, PROFILE_DEFAULT);
    retarget_ctrl_files(name, PROFILE_DEFAULT);
    return 0;
}

int gc_profile_rename(const char *from, const char *to) {
    char a[160], b[160];
    if (mapper_profile_index(from) < 0 || mapper_profile_index(to) < 0) return -1;
    snprintf(a, sizeof(a), PROFILES_DIR "/%s.ini", from);
    snprintf(b, sizeof(b), PROFILES_DIR "/%s.ini", to);
    if (access(b, F_OK) == 0 || rename(a, b) != 0) return -1;
    reload_users(from, to);
    retarget_ctrl_files(from, to);
    return 0;
}

int gc_controller_set(int slot, const char *id, const char *profile, int nintendo) {
    struct slot *s = slot_by(slot, id);
    if (!s) return -1;
    if (profile) {
        if (strcmp(profile, PROFILE_DEFAULT) != 0 && mapper_profile_index(profile) < 0) return -1;
        use_profile(s, profile);
    }
    if (nintendo >= 0) s->nintendo = nintendo;
    store_ctrl(s);
    return 0;
}

void gc_web_ready(void) {
    gc_log("mapping page: port %d ready", WEB_PORT);
}

int main(void) {
    mkdir(DATA_DIR, 0755);
    int lock = open(LOCK_PATH, O_RDWR | O_CREAT, 0600);
    if (lock < 0) { notify(0, "Cannot start: storage not writable"); return 1; }
    if (flock(lock, LOCK_EX | LOCK_NB) != 0) {
        /* Already running: ask that instance to let go of USB, then take over. */
        int st = open(STOP_PATH, O_WRONLY | O_CREAT, 0600);
        if (st >= 0) close(st);
        notify(0, "Restarting");
        int locked = 0;
        for (int i = 0; i < 200 && !locked; i++) {       /* up to 20 s */
            usleep(100000);
            locked = flock(lock, LOCK_EX | LOCK_NB) == 0;
        }
        if (!locked) { notify(0, "Already running, could not restart"); return 1; }
    }
    unlink(STOP_PATH);
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);
    signal(SIGHUP, on_term);
    signal(SIGPIPE, SIG_IGN);              /* a browser may hang up mid-answer */
    char pid[16];
    int n = snprintf(pid, sizeof(pid), "%d", (int)getpid());
    if (ftruncate(lock, 0) == 0) pwrite(lock, pid, (size_t)n, 0);

    rename(LOG_PATH, LOG_PATH ".prev");
    g_log_fd = open(LOG_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    gc_log(VERSION " started");

    uint8_t caps[16];
    memset(caps, 0xff, sizeof(caps));
    kernel_set_ucred_authid(getpid(), 0x3800000000010003l);
    kernel_set_ucred_caps(getpid(), caps);
    sceUserServiceInitialize(NULL);
    int r1 = scePadInit(), r2 = scePadSetProcessPrivilege(1);
    if (r1 || r2) gc_log("scePadInit 0x%08x, privilege 0x%08x", (unsigned)r1, (unsigned)r2);
    {
        const char *v = getenv("GC_DS4_TAKE_SONY");
        g_take_sony = (v && v[0] == '1') || access(DATA_DIR "/take_sony", F_OK) == 0;
        gc_log("ds4: Sony pads %s", g_take_sony ? "taken (GC_DS4_TAKE_SONY is on)"
                                                : "left to the console (GC_DS4_TAKE_SONY=1 to take them)");
    }
    purge_stale_pads();                    /* only ever before our first pad */
    ds4_report();
    name_threads();                        /* after the libraries started theirs */
    int32_t efr = sceKernelOpenEventFlag(&g_sysef, "SceSystemStateMgrInfo");
    if (efr < 0) { g_sysef = NULL; gc_log("power state unavailable (0x%08x): no shutdown handling", (unsigned)efr); }
    mbus_start(gc_log);
    if (web_start(WEB_PORT) != 0)
        gc_log("mapping page: port %d busy (errno %d), retrying", WEB_PORT, errno);
    int sc = shortcut_install();
    if (sc) gc_log(sc > 0 ? "home-screen shortcut installed" : "home-screen shortcut failed (0x%08x)", (unsigned)sc);
    notify(0, "%s started", strrchr(VERSION, ' ') + 1);

    for (int i = 0; i < MAX_SLOTS; i++) { g_slots[i].fd = -1; g_slots[i].pad = -1; }
    long last_scan = now_ms() - 2000, last_stop_check = 0, last_web = 0;
    while (!g_stop) {
        long now = now_ms();
        int active = 0;
        for (int i = 0; i < MAX_SLOTS; i++) active += g_slots[i].used;
        watch_tick(now);
        if (g_stop) break;
        if (now - last_scan >= (now < g_fast_until ? 100 : 2000) && active < MAX_SLOTS && !g_sleeping) {
            last_scan = now;
            scan();
            active = 0;
            for (int i = 0; i < MAX_SLOTS; i++) active += g_slots[i].used;
        }
        if (!active) { wait_or_stop(2000); continue; }

        int got = 0;
        for (int i = 0; i < MAX_SLOTS && !g_stop; i++)
            if (g_slots[i].used) got |= slot_poll(&g_slots[i], now_ms());
        if (now - last_web >= WEB_POLL_MS) {
            last_web = now;
            web_poll(0);
        }
        if (now - last_stop_check >= 1000) {
            last_stop_check = now;
            if (access(STOP_PATH, F_OK) == 0) g_stop = 1;
        }
        if (!got) usleep(1000);
    }

    for (int i = 0; i < MAX_SLOTS; i++)
        if (g_slots[i].used) {
            gc_log("%s: endpoints released on exit", g_slots[i].path);
            slot_close(&g_slots[i], g_shutdown ? "console shutting down" : "stop requested", NULL);
        }
    gc_log(g_shutdown ? "stopped for the shutdown" : "stopped");
    unlink(STOP_PATH);
    if (!g_shutdown) notify(0, "Stopped");
    close(lock);
    return 0;
}
