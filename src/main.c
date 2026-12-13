/* SPDX-License-Identifier: GPL-3.0-or-later
 * ghostcontrol-8bitdo — up to 4 controllers -> virtual DualSense pads on PS5:
 * Switch Pro / 8BitDo Switch mode (057e:2009), XInput (ff/5d/01), self-describing
 * HID / D-input gamepads (03/00/00), wired Xbox One/Series (GIP), and explicit
 * third-party DualShock 4 clones. Users are assigned as for a DualSense.
 *
 * One thread. Stop cleanly by relaunching, pressing Kill on the page, creating
 * STOP_PATH, or SIGTERM/SIGINT/SIGHUP so endpoints are stopped before exit.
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
#include <dev/usb/usb_endian.h>
#include <ps5/kernel.h>

#include "gc_types.h"
#include "usb_guard.h"
#include "switch_pad.h"
#include "ds4_pad.h"
#include "hid_pad.h"
#include "hid_cache.h"
#include "pad_rules.h"
#include "rumble.h"
#include "xinput_pad.h"
#include "gip_pad.h"
#include "usb_io.h"
#include "mapper.h"
#include "web.h"
#include "shortcut.h"
#include "mbus.h"

#ifndef VERSION
#define VERSION   "ghostcontrol-8bitdo v0.8-dev"
#endif
#define PROC_NAME "gc-8bitdo.elf"
#define DATA_DIR  "/data/ghostpad"
#define LOG_PATH  DATA_DIR "/ghostcontrol-8bitdo.log"
#define LOG_MAX   (1024 * 1024)
#define LOCK_PATH DATA_DIR "/gc_main.pid"
#define STOP_PATH DATA_DIR "/stop"
#define PROFILES_DIR DATA_DIR "/profiles"
#define CTRL_DIR     DATA_DIR "/controllers"

extern int32_t sceUserServiceInitialize(void *params);
extern int32_t sceUserServiceGetLoginUserIdList(void *list);
extern int32_t scePadGetHandle(int32_t userId, int32_t controllerType, int32_t index);
extern int32_t sceKernelOpenEventFlag(void **ef, const char *name);
extern int32_t sceKernelPollEventFlag(void *ef, uint64_t pattern, uint32_t mode, uint64_t *result);
extern int32_t scePadInit(void);
extern int32_t scePadSetProcessPrivilege(int32_t privilege);
extern int32_t scePadVirtualDeviceAddDevice(void *param, int32_t type);
extern int32_t scePadVirtualDeviceDeleteDevice(int32_t handle);
extern int32_t scePadVirtualDeviceInsertData(int32_t handle, const void *data);
extern int32_t scePadVirtualDeviceGetRemoteSetting(int32_t handle, void *out);
extern int32_t sceKernelSendNotificationRequest(int, void *req, size_t size, int);

static long g_fast_until;    /* quick 100 ms scan window after disconnect / mode switch */
static int g_take_sony;      /* GC_DS4_TAKE_SONY=1 or /data/ghostpad/take_sony */
#ifdef GC_TESTER_LOG
static int g_debug = 1;
#else
static int g_debug = 0;
#endif
static volatile sig_atomic_t g_stop;
static int g_shutdown;
static int g_sleeping;

static void on_term(int sig) { (void)sig; g_stop = 1; }
void gc_stop(void) { g_stop = 1; }

/* Remember non-gamepad HID nodes (e.g. USB audio headsets) so they are logged
 * and rejected once per plug-in instead of every 16 s. Keyed by (path, mtime). */
static struct { char path[32]; long mtime; } g_hid_reject[8];

static int hid_reject_hit(const char *path, long mtime) {
    if (!mtime) return 0;
    for (int i = 0; i < 8; i++)
        if (g_hid_reject[i].path[0] && g_hid_reject[i].mtime == mtime &&
            strcmp(g_hid_reject[i].path, path) == 0)
            return 1;
    return 0;
}

static void hid_reject_remember(const char *path, long mtime) {
    if (!mtime) return;
    int empty = -1;
    for (int i = 0; i < 8; i++) {
        if (g_hid_reject[i].path[0] && strcmp(g_hid_reject[i].path, path) == 0) {
            g_hid_reject[i].mtime = mtime;
            return;
        }
        if (!g_hid_reject[i].path[0] && empty < 0) empty = i;
    }
    int idx = empty >= 0 ? empty : 0;
    snprintf(g_hid_reject[idx].path, sizeof g_hid_reject[idx].path, "%s", path);
    g_hid_reject[idx].mtime = mtime;
}

/* Remember which HID interface parsed as a gamepad for multi-interface HID devices
 * (e.g. GameSir G7 SE). Keyed by (vid, pid, mtime) so mode switches refresh cleanly. */
static struct { uint16_t vid, pid; long mtime; int iface; } g_hid_iface[8];

static int hid_iface_get(uint16_t vid, uint16_t pid, long mtime) {
    for (int i = 0; i < 8; i++)
        if (g_hid_iface[i].vid == vid && g_hid_iface[i].pid == pid &&
            (!mtime || g_hid_iface[i].mtime == mtime))
            return g_hid_iface[i].iface;
    return -1;
}

static void hid_iface_set(uint16_t vid, uint16_t pid, long mtime, int iface) {
    for (int i = 0; i < 8; i++)
        if (g_hid_iface[i].vid == vid && g_hid_iface[i].pid == pid) {
            g_hid_iface[i].mtime = mtime;
            g_hid_iface[i].iface = iface;
            return;
        }
    for (int i = 0; i < 8; i++)
        if (!g_hid_iface[i].vid) {
            g_hid_iface[i].vid = vid;
            g_hid_iface[i].pid = pid;
            g_hid_iface[i].mtime = mtime;
            g_hid_iface[i].iface = iface;
            return;
        }
}

/* ── Logging & notifications ───────────────────────────────────────────── */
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
    static size_t written;
    if (written > LOG_MAX) return;
    written += (size_t)n;
    if (written > LOG_MAX) {
        static const char full[] = "log full: nothing more is written until the next start\n";
        write(g_log_fd, full, sizeof(full) - 1);
        return;
    }
    write(g_log_fd, buf, (size_t)n);
}

static size_t tail_into(const char *path, char *buf, size_t len, size_t cap) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return len;
    off_t end = lseek(fd, 0, SEEK_END), from = end > (off_t)cap ? end - (off_t)cap : 0;
    ssize_t r = pread(fd, buf + len, (size_t)(end - from), from);
    close(fd);
    if (r <= 0) return len;
    size_t skip = 0;
    if (from > 0) while (skip < (size_t)r && buf[len + skip++] != '\n') {}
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

static void notify(int slot, const char *fmt, ...) {
    struct { char unk[45]; char message[3075]; } req;
    memset(&req, 0, sizeof(req));
    int n = snprintf(req.message, sizeof(req.message),
                     slot ? "GhostControl \xc2\xb7 Controller %d\n" : "GhostControl\n", slot);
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

static void watch_tick(long now);
static int wait_or_stop(int ms) {
    static long last_stop_check;
    while (ms > 0 && !g_stop) {
        int step = ms < 250 ? ms : 250;
        web_poll(step);
        long now = now_ms();
        watch_tick(now);
        if (now - last_stop_check >= 1000) {
            last_stop_check = now;
            if (access(STOP_PATH, F_OK) == 0) g_stop = 1;
        }
        ms -= step;
    }
    return g_stop;
}

/* ── Controller slots ─────────────────────────────────────────────────── */
#define MAX_SLOTS   4
#define REPEAT_MS   16
#define WEB_POLL_MS 20

struct slot {
    int used, fd, out_open, in_pending, in_done, errors;
    struct gc_usb_identity id;
    char path[32];
    struct usb_fs_endpoint eps[2];
    void *bufp[1];
    uint32_t lenv[1];
    uint8_t buf[64];
    int hs; uint8_t seq;             /* Switch handshake */
    struct gip_state gip;
    struct hid_pad hid;
    struct gc_input in;
    int have_state;
    int neutralized;                 /* 1 after continuous-stream silence neutralized s->in */
    int pad;                         /* virtual pad handle, -1 = none */
    int lost;                        /* pad created but klog id never arrived */
    int32_t user;                    /* owner from mbus, -1 = nobody yet */
    uint64_t dev;                    /* device id on mbus */
    long made_at;
    int gone;                        /* consecutive mbus turned-off/gone reads */
    long last_rx, last_inject, retry_at;
    long stop_at, reap_at;
    int arm_fail_streak;
    long announce_at;
    int swallow_guide;
    long dev_mtime, mtime_check;
    long why_at;
    int wait_release;                /* sign-out / menu turn-off: wait for neutral report */
    struct gc_combo combo;
    char ident[48];
    char profile[PROFILE_NAME_MAX + 1];
    int nintendo;
    struct gc_profile map;
    struct gc_guide guide;
    struct rate_meter rate;
    struct rumble_state rumble;
    long opened_at;
    int xinput_wake_tried;
    int streaming;
    int raw_left;
    unsigned rx_5s;
    long rx_5s_at;
    long hid_dbg_at;
    uint32_t hid_dbg_buttons;
    int hid_dbg_seen;
    uint8_t hid_prev[64];
    uint32_t hid_prev_len;
    uint64_t hid_moved;
    uint8_t hid_lo[6], hid_hi[6];
    int hid_range_seen;
};
static struct slot g_slots[MAX_SLOTS];

static int slot_poll(struct slot *s, long now);
static const char *type_line(const struct slot *s);
static void rumble_stop(struct slot *s);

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

static void input_neutral(struct gc_input *in) {
    memset(in, 0, sizeof(*in));
    in->lx = in->ly = in->rx = in->ry = 128;
}

/* ── Virtual pad ──────────────────────────────────────────────────────── */
static int klog_open(struct slot *self) {
    for (int i = 0; i < 50; i++) {
        int fd = open("/dev/klog", O_RDONLY);
        if (fd >= 0) return fd;
        if (errno != EBUSY) break;
        nap(self, 100);
    }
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

/* Remove virtual pads left behind by a killed previous run. Real DualSense handles
 * reject scePadVirtualDeviceDeleteDevice harmlessly. */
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
            if (scePadVirtualDeviceDeleteDevice(h) == 0) {
                removed++;
                gc_log("purge: stale pad 0x%08x removed (user 0x%08x)",
                       (unsigned)h, (unsigned)list.userId[u]);
            }
        }
    }
    gc_log("purge: %d stale pads removed", removed);
    return removed;
}

static int pad_create(struct slot *s) {
    int kfd = klog_open(s);
    if (kfd < 0) {
        gc_log("kernel log unavailable (errno %d): no pad created", errno);
        notify((int)(s - g_slots) + 1, "%s\nCould not connect, retrying in 10 s", type_line(s));
        return -1;
    }
    klog_read(s, kfd, 500, 0, 50);
    struct { int32_t size, user; int32_t pad[6]; } param = { sizeof(param), 1, {0} };
    long t0 = now_ms();
    int ret = scePadVirtualDeviceAddDevice(&param, 3 /* DualSense */);
    uint64_t id = klog_read(s, kfd, 5000, 1, 0);
    close(kfd);
    if (!id) {
        s->lost = 1;
        gc_log("%s: pad created (0x%08x) but id never arrived after %ld ms: restart needed",
               s->path, (unsigned)ret, now_ms() - t0);
        notify(0, "%s\nConnection failed. Restart GhostControl", type_line(s));
        return -1;
    }
    /* If the controller was unplugged, switched mode, or we are stopping/sleeping while
     * klog waited, delete the newly created pad immediately so it never leaks. */
    struct stat st;
    int st_rc = stat(s->path, &st);
    if (g_stop || g_sleeping || st_rc != 0 ||
        (s->dev_mtime && (long)st.st_mtime != s->dev_mtime)) {
        scePadVirtualDeviceDeleteDevice((int32_t)(id & 0xffffffffu));
        gc_log("%s: device went away during pad creation (stat=%d mtime=%ld/%ld), pad 0x%llx deleted",
               s->path, st_rc, st_rc == 0 ? (long)st.st_mtime : -1L, s->dev_mtime,
               (unsigned long long)id);
        return -1;
    }
    s->pad = (int32_t)(id & 0xffffffffu);
    s->dev = id;
    s->made_at = now_ms();
    s->gone = 0;
    s->user = -1;
    s->announce_at = 0;
    gc_log("%s: pad 0x%llx made in %ld ms, owned by nobody yet",
           s->path, (unsigned long long)id, s->made_at - t0);
    return 0;
}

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
        notify((int)(s - g_slots) + 1, "%s\n%s", type_line(s), toast);
}

static void pad_drop(struct slot *s, const char *toast) {
    rumble_stop(s);
    pad_delete(s, toast);
    s->user = -1; s->gone = 0;
    s->retry_at = 0;
    s->swallow_guide = 0;
    s->neutralized = 0;
    input_neutral(&s->in);
    s->have_state = 0;
}

/* ── Per-controller mapping ───────────────────────────────────────────── */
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
        if (n < 6 || distinct < 3) serial[0] = '\0';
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
        if (v) {
            v += 10;
            size_t n = strcspn(v, "\r\n");
            if (n < sizeof(name)) { memcpy(name, v, n); name[n] = '\0'; }
        }
        s->nintendo = strstr(text, "labels = nintendo") != NULL;
    }
    use_profile(s, name);
}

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
    notify((int)(s - g_slots) + 1, "%s\nProfile: %s", type_line(s), s->profile);
}

static long g_capture_until;
static int g_capture_mode;
static int g_capture_release;

void gc_capture(int mode) {
    if (mode > 0) {
        g_capture_until = now_ms() + 4000;
        g_capture_mode = mode;
        g_capture_release = 1;
    } else {
        g_capture_until = 0;
        g_capture_mode = 0;
    }
}

static void inject(struct slot *s, long now) {
    ScePadData p;
    struct gc_input in = s->in;
    if (g_capture_until && now >= g_capture_until) {
        g_capture_until = 0;
        g_capture_mode = 0;
    }
    int cap = g_capture_until ? g_capture_mode : 0;
    if (cap == 1) {
        g_capture_release = 1;
        memset(&in, 0, sizeof in);
        in.lx = in.ly = in.rx = in.ry = 128;
    } else if (!cap && g_capture_release) {
        if (in.buttons || in.lt > 20 || in.rt > 20) {
            memset(&in, 0, sizeof in);
            in.lx = in.ly = in.rx = in.ry = 128;
        } else {
            g_capture_release = 0;
        }
    }
    if (s->swallow_guide) {
        if (in.buttons & GI_BIT(GI_XBOX)) in.buttons &= ~GI_BIT(GI_XBOX);
        else s->swallow_guide = 0;
    }
    if (!cap && !g_capture_release) {
        int dir = mapper_profile_combo(&s->guide, &in.buttons, now);
        if (dir) cycle_profile(s, dir);
    }
    mapper_apply(&s->map, &in, &s->combo, now, &p);
    if (cap == 2) {
        p.buttons &= SCE_PAD_BUTTON_CROSS;
        p.analogButtons.l2 = 0;
        p.analogButtons.r2 = 0;
    }
    scePadVirtualDeviceInsertData(s->pad, &p);
    s->last_inject = now;
}

/* ── Power & owner watch ──────────────────────────────────────────────── */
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
            g_wake_at = now + 5000;
        }
        prev = cur;
    }
    if (g_sleeping && g_wake_at && now >= g_wake_at) {
        g_sleeping = 0; g_wake_at = 0;
        gc_log("rest mode left: looking for controllers again");
        web_rebind();
    }
}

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
            s->wait_release = 1;
            pad_drop(s, off ? "Turned off from the console" : "Dropped by the console. Press Xbox");
            continue;
        }
        s->gone = 0;
        int32_t o = valid_user((int32_t)owner) ? (int32_t)owner : -1;
        if (o == -1 && s->user != -1) {
            gc_log("%s: user 0x%x signed out: pad released", s->path, (unsigned)s->user);
            s->wait_release = 1;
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

/* ── USB I/O ──────────────────────────────────────────────────────────── */
#define READ_WAIT_MS 4

static const char *kind_tag(unsigned kind) {
    switch (kind) {
    case GC_KIND_SWITCH: return "switch";
    case GC_KIND_XINPUT: return "xinput";
    case GC_KIND_DS4:    return "ds4";
    case GC_KIND_HID:    return "hid";
    default:             return "gip";
    }
}

static int pad_send(struct slot *s, const void *data, uint32_t len) {
    return usb_send(s->fd, s->eps, &s->in_done, data, len);
}

static void rumble_stop(struct slot *s) {
    if (!s || s->fd < 0 || !s->out_open || s->rumble.disabled) return;
    if (!s->rumble.last_large && !s->rumble.last_small && !s->rumble.test_until) return;
    uint8_t pkt[RUMBLE_MAX];
    size_t len = rumble_encode(s->id.kind, s->id.vid, s->id.pid, 0, 0, s->rumble.seq, pkt);
    if (len > 0) pad_send(s, pkt, (uint32_t)len);
    s->rumble.last_large = 0;
    s->rumble.last_small = 0;
    s->rumble.test_until = 0;
}

static void rumble_tick(struct slot *s, long now) {
    if (!s->out_open || s->rumble.disabled) return;
    uint8_t large = s->rumble.last_large, small = s->rumble.last_small;
    if (s->rumble.test_until) {
        if (now < s->rumble.test_until) {
            large = s->rumble.test_large;
            small = s->rumble.test_small;
        } else {
            s->rumble.test_until = 0;
            large = 0;
            small = 0;
        }
    } else if (s->pad >= 0) {
        if (now - s->rumble.last_poll < RUMBLE_POLL_MS) return;
        s->rumble.last_poll = now;
        uint8_t rem[64];
        memset(rem, 0, sizeof rem);
        if (scePadVirtualDeviceGetRemoteSetting(s->pad, rem) != 0) return;
        large = rem[3];
        small = rem[4];
    } else {
        large = 0;
        small = 0;
    }
    if (!rumble_should_send(&s->rumble, large, small, now)) return;
    uint8_t pkt[RUMBLE_MAX];
    size_t len = rumble_encode(s->id.kind, s->id.vid, s->id.pid, large, small, s->rumble.seq, pkt);
    if (len == 0) { s->rumble.disabled = 1; return; }
    int rc = pad_send(s, pkt, (uint32_t)len);
    rumble_record(&s->rumble, large, small, rc == 0, now);
    if (s->rumble.disabled)
        gc_log("%s: rumble disabled after %d write errors", s->path, RUMBLE_MAX_ERRS);
    else if (g_debug && rc == 0 && (large || small))
        gc_log("%s: rumble L=%u S=%u", s->path, large, small);
}

/* 0: nothing this tick, >0: report length in s->buf, -1: USB gone, -2: too many errors,
 * -3: interface taken back by console driver (reopen via scan). */
static int slot_read(struct slot *s) {
    struct usb_fs_endpoint *ep = &s->eps[0];
    long now = now_ms();
    if (!s->in_pending) {
        if (!read_may_arm(s->stop_at, now)) return 0;
        struct usb_fs_start st = { .ep_index = 0 };
        s->bufp[0] = s->buf; s->lenv[0] = sizeof(s->buf);
        ep->ppBuffer = s->bufp; ep->pLength = s->lenv;
        ep->nFrames = 1; ep->timeout = 0; ep->aFrames = 0; ep->status = 0;
        if (ioctl(s->fd, USB_FS_START, &st) != 0) {
            if (errno == EINTR) {
                if (g_debug)
                    gc_log("%s: %s: read start EINTR, retrying", s->path, kind_tag(s->id.kind));
                return 0;
            }
            if (errno != EBUSY) {
                if (g_debug)
                    gc_log("%s: %s: read start failed (errno %d)", s->path, kind_tag(s->id.kind), errno);
                return -1;
            }
            int busy = errno;
            struct usb_fs_complete c = { .ep_index = 0 };
            struct usb_fs_stop stop0 = { .ep_index = 0 };
            ioctl(s->fd, USB_FS_COMPLETE, &c);
            ioctl(s->fd, USB_FS_STOP, &stop0);
            s->stop_at = now ? now : 1;
            if (++s->arm_fail_streak >= 4) return -3;
            if (!s->reap_at || now - s->reap_at >= 1000) {
                s->reap_at = now;
                gc_log("%s: %s: read start busy (errno %d), reaped, retry after %d ms",
                       s->path, kind_tag(s->id.kind), busy, READ_SETTLE_MS);
            }
            return 0;
        }
        s->arm_fail_streak = 0;
        s->stop_at = 0;
        s->in_pending = 1;
    }
    int spins = 4;
    while (spins-- > 0) {
        int done = s->in_done;
        if (!done) {
            struct usb_fs_complete c = { .ep_index = 0 };
            if (ioctl(s->fd, USB_FS_COMPLETE, &c) == 0) {
                if (c.ep_index != 0) continue;
                done = 1;
            } else if (errno == EINTR) {
                if (g_debug)
                    gc_log("%s: %s: read complete EINTR, retrying", s->path, kind_tag(s->id.kind));
                return 0;
            } else if (errno != EBUSY && errno != ETIMEDOUT && errno != EAGAIN && errno != EWOULDBLOCK) {
                if (g_debug)
                    gc_log("%s: %s: read complete failed (errno %d)", s->path, kind_tag(s->id.kind), errno);
                return -1;
            }
        }
        if (done) {
            s->in_done = 0;
            s->in_pending = 0;
            if (ep->status == 0) return (int)s->lenv[0];
            if (g_debug && (s->errors == 0 || s->errors == 24 || s->errors == 49 || s->errors == 99))
                gc_log("%s: %s: read ep status=%d (errors=%d)",
                       s->path, kind_tag(s->id.kind), (int)ep->status, s->errors + 1);
            return ++s->errors >= 100 ? -2 : 0;
        }
        return 0;
    }
    return 0;
}

/* Wait once across all armed controller endpoints so a quiet pad (e.g. GIP)
 * never stalls a fast streaming pad (e.g. 500 Hz XInput). */
static void wait_slots(int timeout_ms) {
    fd_set rset, wset;
    int maxfd = -1;
    FD_ZERO(&rset);
    FD_ZERO(&wset);
    for (int i = 0; i < MAX_SLOTS; i++) {
        if (g_slots[i].used && g_slots[i].fd >= 0 && g_slots[i].in_pending) {
            FD_SET(g_slots[i].fd, &rset);
            FD_SET(g_slots[i].fd, &wset);
            if (g_slots[i].fd > maxfd) maxfd = g_slots[i].fd;
        }
    }
    if (maxfd < 0) {
        usleep((useconds_t)timeout_ms * 1000);
        return;
    }
    struct timeval wait = { 0, timeout_ms * 1000 };
    select(maxfd + 1, &rset, &wset, NULL, &wait);
}

/* ── Protocol ops table ───────────────────────────────────────────────── */
struct pad_ops {
    const char *name;
    int (*open)(struct slot *s, int fd, const struct gc_usb_identity *id, long now);
    int (*parse)(struct slot *s, uint32_t len, long now);
    uint32_t make_mask;
    int reopen_after_claim;
    uint16_t fixed_packet;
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
    gip_start(fd, s->eps, &s->in_done, &s->gip, now);
    return 0;
}

static int open_ds4(struct slot *s, int fd, const struct gc_usb_identity *id, long now) {
    (void)now;
    gc_log("%s: DS4 %04x:%04x claimed", s->path, id->vid, id->pid);
    if (s->out_open) {
        int w = ds4_stop_rumble(fd, s->eps, &s->in_done);
        if (w != 0) gc_log("%s: DS4 stop-rumble frame -> %d", s->path, w);
    }
    return 0;
}

static int open_xinput(struct slot *s, int fd, const struct gc_usb_identity *id, long now) {
    static const uint8_t led[3] = { 0x01, 0x03, 0x02 };
    (void)id; (void)now;
    if (!s->out_open) {
        gc_log("%s: xinput: no OUT endpoint, stream will not start", s->path);
        return 0;
    }
    struct usb_fs_stop stop_out = { .ep_index = 1 };
    ioctl(fd, USB_FS_STOP, &stop_out);
    int w = -EBUSY;
    for (int i = 0; i < 3; i++) {
        if (i) nap(s, 80);
        w = pad_send(s, led, sizeof led);
        if (w == 0) break;
    }
    gc_log("%s: xinput: start packet -> %d", s->path, w);
    return 0;
}

/* Fallback vendor wake-up control transfer (0xc1/0x01/0x0100) for dormant 2.4 GHz
 * XInput clones that stay silent after the standard LED start packet. Never sent to
 * pads that already stream after 01 03 02 (e.g. 8BitDo 2dc8:3106). */
static void xinput_vendor_wake(struct slot *s) {
    static const uint8_t led[3] = { 0x01, 0x03, 0x02 };
    uint8_t dummy[20] = {0};
    struct usb_ctl_request req;
    memset(&req, 0, sizeof req);
    req.ucr_request.bmRequestType = 0xc1;
    req.ucr_request.bRequest = 0x01;
    USETW(req.ucr_request.wValue, 0x0100);
    USETW(req.ucr_request.wIndex, (uint16_t)s->id.iface_index);
    USETW(req.ucr_request.wLength, sizeof dummy);
    req.ucr_data = dummy;
    int r = ioctl(s->fd, USB_DO_REQUEST, &req);
    int w = s->out_open ? pad_send(s, led, sizeof led) : -1;
    gc_log("%s: xinput: dormant 500 ms, fallback vendor wake -> %d, led -> %d", s->path, r, w);
}

static int read_desc_cb(int fd, unsigned iface, uint8_t *buf, size_t len, void *ctx) {
    (void)ctx;
    return hid_read_report_descriptor(fd, iface, buf, len);
}

static int detach_cb(int fd, unsigned iface, void *ctx) {
    int i = (int)iface;
    (void)ctx;
    return ioctl(fd, USB_IFACE_DRIVER_DETACH, &i);
}

#define DESCS_DIR DATA_DIR "/descs"

static void log_hex(const char *path, const char *what, const uint8_t *d, int len) {
    char hex[3 * 32 + 1];
    for (int at = 0; at < len; at += 32) {
        size_t o = 0;
        hex[0] = 0;
        for (int i = at; i < len && i < at + 32; i++)
            o += (size_t)snprintf(hex + o, sizeof hex - o, "%s%02x", i > at ? " " : "", d[i]);
        gc_log("%s: %s +%03d: %s", path, what, at, hex);
    }
}

static struct { uint16_t vid, pid; unsigned iface; } g_desc_dumped[16];
static int g_desc_dumped_n;

static void dump_desc_tester(const char *path, const struct gc_usb_identity *id,
                             unsigned iface, const uint8_t *d, int len) {
    if (!d || len <= 0) return;
    for (int i = 0; i < g_desc_dumped_n; i++)
        if (g_desc_dumped[i].vid == id->vid && g_desc_dumped[i].pid == id->pid &&
            g_desc_dumped[i].iface == iface)
            return;
    if (g_desc_dumped_n < 16) {
        g_desc_dumped[g_desc_dumped_n].vid = id->vid;
        g_desc_dumped[g_desc_dumped_n].pid = id->pid;
        g_desc_dumped[g_desc_dumped_n].iface = iface;
        g_desc_dumped_n++;
    }
    char what[48], file[96];
    snprintf(what, sizeof what, "hid: iface %u desc (%d B)", iface, len);
    log_hex(path, what, d, len);
    mkdir(DESCS_DIR, 0755);
    snprintf(file, sizeof file, DESCS_DIR "/%04x-%04x-iface%u.bin", id->vid, id->pid, iface);
    if (access(file, F_OK) == 0) return;
    int fd = open(file, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd >= 0) {
        if (write(fd, d, (size_t)len) != len) { /* best effort */ }
        close(fd);
    }
}

/* Probe HID interfaces of a GC_KIND_HID device (cached per vid/pid/iface/mtime). */
static void scan_hid_ifaces(const char *path, int fd, const struct gc_usb_identity *id, long mtime) {
    uint8_t cfg[1024];
    struct usb_gen_descriptor full;
    int best = hid_iface_get(id->vid, id->pid, mtime);
    if (best >= 0 && hid_cache_get(id->vid, id->pid, (unsigned)best, mtime)) return;

    memset(cfg, 0, sizeof cfg);
    memset(&full, 0, sizeof full);
    full.ugd_data = cfg; full.ugd_maxlen = sizeof cfg; full.ugd_config_index = 0;
    if (ioctl(fd, USB_GET_FULL_DESC, &full) != 0) return;
    unsigned n = full.ugd_actlen > sizeof cfg ? sizeof cfg : full.ugd_actlen;
    int checked = 0, all_real = 1;

    for (unsigned i = 0; i + 8 < n;) {
        unsigned len = cfg[i];
        if (len < 2) break;
        if (cfg[i + 1] == 4 && len >= 9 && cfg[i + 5] == 0x03 && cfg[i + 6] == 0x00 && cfg[i + 7] == 0x00) {
            unsigned iface = cfg[i + 2];
            int err1 = 0, err2 = 0;
            checked++;
            hid_cache_read(fd, id->vid, id->pid, iface, mtime, read_desc_cb, 0, detach_cb, &err1, &err2);
            const struct hid_cache_entry *ce = hid_cache_get(id->vid, id->pid, iface, mtime);
            struct hid_pad probe;
            if (!ce) {
                all_real = 0;
                gc_log("%s: hid: iface %u descriptor unavailable (err %d/%d)", path, iface, err1, err2);
            } else {
                if (g_debug) dump_desc_tester(path, id, iface, ce->d, ce->len);
                if (!hid_parse_descriptor(ce->d, (size_t)ce->len, id->vid, id->pid, &probe)) {
                    if (!hid_has_app_collection(&probe)) all_real = 0;
                    gc_log("%s: hid: iface %u rejected (%s)", path, iface,
                           probe.why[0] ? probe.why : "not a gamepad");
                } else if (!hid_has_dx(&probe)) {
                    all_real = 0;
                    gc_log("%s: hid: iface %u descriptor truncated (no X axis), dropping", path, iface);
                    hid_cache_forget(id->vid, id->pid, iface);
                } else {
                    if (best < 0) best = (int)iface;
                }
            }
        }
        i += len;
    }
    if (best >= 0) hid_iface_set(id->vid, id->pid, mtime, best);
    else if (checked > 0 && all_real) hid_reject_remember(path, mtime);
}

static int open_hid(struct slot *s, int fd, const struct gc_usb_identity *id, long now) {
    (void)fd; (void)now;
    const struct hid_cache_entry *ce = hid_cache_get(id->vid, id->pid, id->iface_index, s->dev_mtime);
    if (!ce) {
        gc_log("%s: hid: no descriptor for iface %u", s->path, id->iface_index);
        slot_close(s, "no HID descriptor", NULL);
        return -1;
    }
    if (!hid_parse_descriptor(ce->d, (size_t)ce->len, id->vid, id->pid, &s->hid)) {
        gc_log("%s: hid: iface %u rejected (%s)", s->path, id->iface_index,
               s->hid.why[0] ? s->hid.why : "not a gamepad");
        if (!hid_has_app_collection(&s->hid))
            hid_cache_forget(id->vid, id->pid, id->iface_index);
        int other = hid_iface_get(id->vid, id->pid, s->dev_mtime);
        slot_close(s, other >= 0 && other != (int)id->iface_index
                      ? "gamepad on another interface" : "not a gamepad", NULL);
        return -1;
    }
    char map[160], axes[160];
    gc_log("%s: hid: iface %u report 0x%02x (%s)", s->path, id->iface_index,
           s->hid.report_id, s->hid.collections[0] ? s->hid.collections : "gamepad");
    gc_log("%s: hid: map %s (%s)", s->path, hid_map_text(&s->hid, map, sizeof map),
           s->hid.map_name ? s->hid.map_name : "?");
    gc_log("%s: hid: axes %s", s->path, hid_axes_text(&s->hid, axes, sizeof axes));
    return 0;
}

static int parse_switch(struct slot *s, uint32_t len, long now) {
    struct gc_input in = s->in;
    (void)now;
    if (switch_handle_packet(s->fd, s->eps, &s->in_done, s->buf, len, &s->hs, &s->seq, &in) <= 0)
        return 0;
    s->in = in;
    return 1;
}

static int parse_gip(struct slot *s, uint32_t len, long now) {
    return gip_handle_packet(s->fd, s->eps, &s->in_done, s->buf, len, &s->gip, &s->in, now) > 0;
}

static int parse_ds4(struct slot *s, uint32_t len, long now) {
    (void)now;
    return ds4_handle_packet(s->buf, len, &s->in) > 0;
}

static int parse_xinput(struct slot *s, uint32_t len, long now) {
    (void)now;
    return xinput_handle_packet(s->buf, len, &s->in) > 0;
}

static int parse_hid(struct slot *s, uint32_t len, long now) {
    (void)now;
    return hid_decode(&s->hid, s->buf, len, &s->in) > 0;
}

static const struct pad_ops g_ops[] = {
    { "Controller", NULL,        NULL,         GI_BIT(GI_XBOX),                 0, 0 },
    { "Switch",     open_switch, parse_switch, GI_BIT(GI_XBOX) | GI_BIT(GI_MENU), 1, 64 },
    { "Xbox (GIP)", open_gip,    parse_gip,    GI_BIT(GI_XBOX),                 0, 0 },
    { "DS4",        open_ds4,    parse_ds4,    GI_BIT(GI_XBOX),                 0, 0 },
    { "XInput",     open_xinput, parse_xinput, GI_BIT(GI_XBOX) | GI_BIT(GI_MENU), 0, 0 },
    { "HID",        open_hid,    parse_hid,    0xffffffffu,                     1, 0 },
};

static const struct pad_ops *ops_of(unsigned kind) {
    return kind < sizeof g_ops / sizeof g_ops[0] ? &g_ops[kind] : &g_ops[0];
}

static const char *type_line(const struct slot *s) {
    static char buf[64];
    const struct pad_ops *ops = ops_of(s->id.kind);
    snprintf(buf, sizeof buf, "%s \xc2\xb7 %04x:%04x", ops->name, s->id.vid, s->id.pid);
    return buf;
}

#define DS4_MAC_HINT "8BitDo in DS4 (Mac) mode — put it in Switch mode (View + LB) for full support"

static void note_once(const char *path, const struct gc_usb_identity *id, const char *text) {
    static struct { uint16_t vid, pid; } said[16];
    static int n;
    for (int i = 0; i < n; i++)
        if (said[i].vid == id->vid && said[i].pid == id->pid) return;
    if (n < 16) { said[n].vid = id->vid; said[n].pid = id->pid; n++; }
    gc_log("%s: %04x:%04x: %s", path, id->vid, id->pid, text ? text : "left alone");
}

static void usb_string(int fd, unsigned index, char *out, size_t cap) {
    struct usb_gen_descriptor sd;
    uint8_t raw[128];
    size_t n = 0;
    out[0] = 0;
    if (!index || cap < 2) return;
    memset(&sd, 0, sizeof sd);
    memset(raw, 0, sizeof raw);
    sd.ugd_data = raw;
    sd.ugd_lang_id = 0x0409;
    sd.ugd_maxlen = sizeof raw;
    sd.ugd_string_index = (uint8_t)index;
    if (ioctl(fd, USB_GET_STRING_DESC, &sd) != 0 || sd.ugd_actlen < 4) return;
    for (unsigned i = 2; i + 1 < sd.ugd_actlen && n + 1 < cap; i += 2) {
        unsigned c = raw[i] | ((unsigned)raw[i + 1] << 8);
        if (c >= 0x20 && c < 0x7f) out[n++] = (char)c;
    }
    out[n] = 0;
}

/* Once per (vid, pid) per run (or debug toggle): log full device/config/interface/endpoint
 * layout and save config bytes under /data/ghostpad/descs/. Strings are read only for
 * devices left alone (never serial number — personal data). */
static struct { uint16_t vid, pid; } g_census_said[24];
static int g_census_n;

static void usb_census(const char *path, int fd, int with_strings) {
    struct usb_device_descriptor dev = {0};
    char man[64] = "", prod[64] = "";
    if (ioctl(fd, USB_GET_DEVICE_DESC, &dev) != 0 || dev.bLength != 18) return;
    uint16_t vid = UGETW(dev.idVendor), pid = UGETW(dev.idProduct);
    for (int i = 0; i < g_census_n; i++)
        if (g_census_said[i].vid == vid && g_census_said[i].pid == pid) return;
    if (g_census_n >= 24) return;
    g_census_said[g_census_n].vid = vid; g_census_said[g_census_n].pid = pid; g_census_n++;

    if (with_strings) {
        usb_string(fd, dev.iManufacturer, man, sizeof man);
        usb_string(fd, dev.iProduct, prod, sizeof prod);
    }
    gc_log("%s: usb: %04x:%04x bcd %04x class %02x/%02x/%02x ep0 %u cfg %u \"%s\" / \"%s\"",
           path, vid, pid, (unsigned)UGETW(dev.bcdDevice), dev.bDeviceClass,
           dev.bDeviceSubClass, dev.bDeviceProtocol, dev.bMaxPacketSize,
           dev.bNumConfigurations, man, prod);
    for (unsigned cfg = 0; cfg < dev.bNumConfigurations && cfg < 4; cfg++) {
        uint8_t b[1024] = {0};
        struct usb_gen_descriptor full = {0};
        char what[32], file[96];
        full.ugd_data = b; full.ugd_maxlen = sizeof b; full.ugd_config_index = (uint16_t)cfg;
        if (ioctl(fd, USB_GET_FULL_DESC, &full) != 0 || full.ugd_actlen > sizeof b) continue;
        int len = (int)full.ugd_actlen;
        for (int at = 0; at + 2 <= len && b[at] >= 2; at += b[at]) {
            const uint8_t *d = b + at;
            if (at + d[0] > len) break;
            if (d[1] == 4 && d[0] >= 9)
                gc_log("%s: usb:   iface %u alt %u class %02x/%02x/%02x eps %u",
                       path, d[2], d[3], d[5], d[6], d[7], d[4]);
            else if (d[1] == 5 && d[0] >= 7) {
                static const char *const type[] = { "ctrl", "isoc", "bulk", "intr" };
                gc_log("%s: usb:     ep 0x%02x %s %s maxpkt %u iv %u", path, d[2],
                       type[d[3] & 3], (d[2] & 0x80) ? "in" : "out",
                       (unsigned)(d[4] | (d[5] << 8)), d[6]);
            } else if (d[1] == 0x21 && d[0] >= 9)
                gc_log("%s: usb:     hid %x.%02x report_desc %u B", path, d[3], d[2],
                       (unsigned)(d[7] | (d[8] << 8)));
        }
        snprintf(what, sizeof what, "usb: cfg %u", cfg);
        log_hex(path, what, b, len);
        mkdir(DESCS_DIR, 0755);
        snprintf(file, sizeof file, DESCS_DIR "/%04x-%04x-cfg%u.bin", vid, pid, cfg);
        if (access(file, F_OK) != 0) {
            int out = open(file, O_WRONLY | O_CREAT | O_EXCL, 0644);
            if (out >= 0) {
                if (write(out, b, (size_t)len) != len) { /* best effort */ }
                close(out);
            }
        }
    }
}

/* ── Open / close / scan ──────────────────────────────────────────────── */
static int open_controller(const char *path, long mtime, struct gc_usb_identity *id) {
    int fd = open(path, O_RDWR);
    if (fd < 0) return -1;
    struct usb_device_descriptor dd;
    int want = -1;
    memset(&dd, 0, sizeof dd);
    if (ioctl(fd, USB_GET_DEVICE_DESC, &dd) == 0)
        want = hid_iface_get(UGETW(dd.idVendor), UGETW(dd.idProduct), mtime);
    if (!(want >= 0 ? gc_usb_inspect_iface(fd, id, want) : gc_usb_inspect(fd, id))) {
        note_once(path, id, id->skip);
        close(fd);
        return -1;
    }
    if (id->kind == GC_KIND_DS4 && id->sony && !g_take_sony) {
        note_once(path, id, "Sony pad, left to the console (GC_DS4_TAKE_SONY=1 to take it)");
        close(fd);
        return -1;
    }
    if (id->kind == GC_KIND_HID) {
        scan_hid_ifaces(path, fd, id, mtime);
        int gp = hid_iface_get(id->vid, id->pid, mtime);
        if (gp < 0) {
            close(fd);
            return -1;
        }
        if (gp != (int)id->iface_index && !gc_usb_inspect_iface(fd, id, gp)) {
            close(fd);
            return -1;
        }
    }
    int iface = (int)id->iface_index;
    if (ioctl(fd, USB_IFACE_DRIVER_DETACH, &iface) != 0) {
        int e = errno;
        if (e != EINVAL && e != ENODEV && e != ENOENT)
            gc_log("%s: detach iface %d -> errno %d, continuing", path, iface, e);
    }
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
    struct usb_fs_stop stop_in = { .ep_index = 0 }, stop_out = { .ep_index = 1 };
    struct usb_fs_close close_out = { .ep_index = 1 }, close_in = { .ep_index = 0 };
    struct usb_fs_uninit uninit = {0};
    if (s->fd >= 0) {
        rumble_stop(s);
        ioctl(s->fd, USB_FS_STOP, &stop_in);
        if (s->out_open) {
            ioctl(s->fd, USB_FS_STOP, &stop_out);
            ioctl(s->fd, USB_FS_CLOSE, &close_out);
        }
        ioctl(s->fd, USB_FS_CLOSE, &close_in);
        ioctl(s->fd, USB_FS_UNINIT, &uninit);
        close(s->fd);
    }
    gc_log("%s: closed (%s)", s->path, why);
    g_fast_until = now_ms() + 3000;
    pad_delete(s, toast);
    memset(s, 0, sizeof(*s));
    s->fd = -1; s->pad = -1; s->user = -1;
}

static int slot_open(struct slot *s, const char *path, long mtime) {
    struct gc_usb_identity id = {0};
    unsigned maxpkt = 0;
    int fd = -1;
    memset(s, 0, sizeof(*s));
    s->fd = -1; s->pad = -1; s->user = -1;
    s->dev_mtime = mtime;

    if ((fd = open_controller(path, mtime, &id)) < 0) return -1;
    const struct pad_ops *ops = ops_of(id.kind);
    if (ops->reopen_after_claim) {
        struct usb_fs_uninit uninit = {0};
        if (open_in(fd, s->eps, 1, id.in_ep, &maxpkt) != 0) { close(fd); return -1; }
        ioctl(fd, USB_FS_UNINIT, &uninit);
        close(fd);
        fd = -1;
        for (int attempt = 0; attempt < 5 && fd < 0; attempt++) {
            memset(s->eps, 0, sizeof(s->eps));
            if ((fd = open_controller(path, mtime, &id)) < 0) return -1;
            if (open_in(fd, s->eps, 2, id.in_ep, &maxpkt) != 0) { close(fd); fd = -1; nap(s, 50); }
        }
        if (fd < 0) return -1;
    } else {
        nap(s, 120);
        if (open_in(fd, s->eps, 2, id.in_ep, &maxpkt) != 0) { close(fd); return -1; }
    }
    {
        static struct { char path[32]; uint16_t vid, pid; } last;
        if (last.path[0] && strcmp(last.path, path) == 0 && (last.vid != id.vid || last.pid != id.pid))
            gc_log("%s: identity change %04x:%04x -> %04x:%04x", path, last.vid, last.pid, id.vid, id.pid);
        snprintf(last.path, sizeof last.path, "%s", path);
        last.vid = id.vid; last.pid = id.pid;
    }
    {
        struct usb_fs_clear_stall_sync cs0 = { .ep_index = 0 };
        ioctl(fd, USB_FS_CLEAR_STALL_SYNC, &cs0);
    }
    s->fd = fd; s->id = id; s->used = 1;
    input_neutral(&s->in);
    make_ident(fd, &id, s->ident, sizeof(s->ident));
    load_ctrl(s);
    snprintf(s->path, sizeof(s->path), "%s", path);
    if (maxpkt == 0 || maxpkt > 64 || (ops->fixed_packet && maxpkt != ops->fixed_packet)) {
        slot_close(s, "unexpected packet size", NULL);
        return -1;
    }
    struct usb_fs_open o = { .ep_index = 1, .ep_no = id.out_ep, .max_bufsize = 64, .max_frames = 1 };
    s->out_open = id.out_ep && ioctl(fd, USB_FS_OPEN, &o) == 0;
    {
        struct usb_fs_stop stop_in = { .ep_index = 0 }, stop_out = { .ep_index = 1 };
        ioctl(fd, USB_FS_STOP, &stop_in);
        if (s->out_open) ioctl(fd, USB_FS_STOP, &stop_out);
    }
    long now = now_ms();
    if (ops->open && ops->open(s, fd, &id, now) != 0) return -1;
    s->eps[0].nFrames = 1;
    s->eps[0].flags = USB_FS_FLAG_SINGLE_SHORT_OK | USB_FS_FLAG_MULTI_SHORT_OK;
    s->last_rx = now_ms();
    s->opened_at = s->last_rx;
    s->raw_left = g_debug ? 3 : 0;
    gc_log("%s: %s %04x:%04x open, id %s, profile %s", path, ops->name, id.vid, id.pid,
           s->ident, s->profile);
    s->announce_at = now + 1000;
    return 0;
}

/* Per-node backoff on repeated failures, cleared immediately when mtime changes. */
struct node_fail { char path[32]; int fails; long at; long mtime; };
static struct node_fail g_node_fail[8];

static struct node_fail *node_fail_for(const char *path) {
    int empty = -1;
    for (int i = 0; i < 8; i++) {
        if (g_node_fail[i].path[0] && strcmp(g_node_fail[i].path, path) == 0)
            return &g_node_fail[i];
        if (!g_node_fail[i].path[0] && empty < 0) empty = i;
    }
    if (empty < 0) return NULL;
    snprintf(g_node_fail[empty].path, sizeof g_node_fail[empty].path, "%s", path);
    return &g_node_fail[empty];
}

static void node_refused(struct node_fail *nf, long now, long mtime) {
    if (!nf) return;
    if (nf->mtime && mtime && nf->mtime != mtime) nf->fails = 0;
    nf->mtime = mtime;
    nf->fails = node_failed_again(nf->fails);
    if (nf->fails >= NODE_BACKOFF_FAILS) nf->at = now;
}

static void node_worked(struct node_fail *nf) {
    if (!nf) return;
    nf->fails = 0;
    nf->at = 0;
    nf->mtime = 0;
}

static void scan(void) {
    static char failed[32];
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
        struct stat st;
        long mtime = stat(path, &st) == 0 ? (long)st.st_mtime : 0;
        if (hid_reject_hit(path, mtime)) continue;
        long now = now_ms();
        struct node_fail *nf = node_fail_for(path);
        if (nf && node_backoff_active(nf->fails, nf->at, nf->mtime, mtime, now)) continue;
        int fd = open(path, O_RDONLY);
        if (fd < 0) { node_refused(nf, now, mtime); continue; }
        struct gc_usb_identity id = {0};
        unsigned kind = gc_usb_inspect(fd, &id);
        if (g_debug) usb_census(path, fd, !kind);
        if (!kind) {
            if (id.skip) note_once(path, &id, id.skip);
            close(fd);
            node_refused(nf, now, mtime);
            continue;
        }
        if (id.kind == GC_KIND_DS4 && id.sony && !g_take_sony) {
            struct usb_device_descriptor dev = {0};
            char man[64] = "", prod[64] = "";
            if (ioctl(fd, USB_GET_DEVICE_DESC, &dev) == 0) {
                usb_string(fd, dev.iManufacturer, man, sizeof man);
                usb_string(fd, dev.iProduct, prod, sizeof prod);
            }
            close(fd);
            node_worked(nf);
            if (strstr(man, "8BitDo") || strstr(prod, "8BitDo"))
                note_once(path, &id, DS4_MAC_HINT);
            else
                note_once(path, &id, "Sony pad, left to the console (GC_DS4_TAKE_SONY=1 to take it)");
            continue;
        }
        close(fd);
        if (slot_open(free_slot, path, mtime) == 0) {
            failed[0] = '\0';
            node_worked(nf);
        } else {
            node_refused(nf, now, mtime);
            if (strcmp(failed, path) != 0) {
                gc_log("%s: cannot open controller (errno %d)", path, errno);
                snprintf(failed, sizeof(failed), "%s", path);
            }
        }
    }
    if (dir) closedir(dir);
}

/* ── Report handling & slot poll ──────────────────────────────────────── */
static int dialog_may_be_open(long now) {
    for (int i = 0; i < MAX_SLOTS; i++)
        if (g_slots[i].used &&
            pad_dialog_open(g_slots[i].pad, g_slots[i].user, g_slots[i].made_at, now))
            return 1;
    return 0;
}

static void maybe_create_pad(struct slot *s, long now) {
    const struct pad_ops *ops = ops_of(s->id.kind);
    int clear_wait = 0;
    const char *why = pad_block_reason(s->wait_release, s->in.buttons, ops->make_mask, s->lost,
                                       g_in_console, now, s->retry_at,
                                       dialog_may_be_open(now), &clear_wait);
    if (clear_wait) s->wait_release = 0;
    if (why) {
        /* Stay quiet during normal idle ("no button"); log only real blocks once/s. */
        if (strcmp(why, "no button") != 0 && (!s->why_at || now - s->why_at >= 1000)) {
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
    s->swallow_guide = pad_swallow_guide(s->in.buttons);
    s->last_rx = after;
    notify((int)(s - g_slots) + 1, "%s\nConnected", type_line(s));
}

static void tester_on_report(struct slot *s, uint32_t len, int ok, long now) {
    s->rx_5s++;
    if (s->raw_left > 0) {
        char hex[3 * 64 + 1];
        size_t o = 0;
        s->raw_left--;
        hex[0] = 0;
        for (uint32_t i = 0; i < len && i < 64 && o + 3 < sizeof hex; i++)
            o += (size_t)snprintf(hex + o, sizeof hex - o, "%s%02x", i ? " " : "", s->buf[i]);
        gc_log("%s: %s: raw len=%u: %s", s->path, kind_tag(s->id.kind), len, hex);
    }
    if (s->id.kind != GC_KIND_HID) return;
    if (!ok && len > 0) {
        if (now - s->hid_dbg_at >= 1000) {
            s->hid_dbg_at = now;
            gc_log("%s: hid: report rejected len=%u first=0x%02x (want id 0x%02x, %u bits)",
                   s->path, len, s->buf[0], s->hid.report_id, s->hid.payload_bits);
        }
        return;
    }
    if (!ok) return;
    const uint8_t v[6] = { s->in.lx, s->in.ly, s->in.rx, s->in.ry, s->in.lt, s->in.rt };
    for (uint32_t i = 0; i < len && i < 64; i++) {
        if (i < s->hid_prev_len && s->buf[i] != s->hid_prev[i]) s->hid_moved |= 1ull << i;
        s->hid_prev[i] = s->buf[i];
    }
    s->hid_prev_len = len < 64 ? len : 64;
    for (int k = 0; k < 6; k++) {
        if (!s->hid_range_seen || v[k] < s->hid_lo[k]) s->hid_lo[k] = v[k];
        if (!s->hid_range_seen || v[k] > s->hid_hi[k]) s->hid_hi[k] = v[k];
    }
    s->hid_range_seen = 1;
    if ((!s->hid_dbg_seen || s->in.buttons != s->hid_dbg_buttons) && now - s->hid_dbg_at >= 50) {
        char hex[3 * 64 + 1];
        size_t o = 0;
        s->hid_dbg_at = now;
        s->hid_dbg_seen = 1;
        s->hid_dbg_buttons = s->in.buttons;
        hex[0] = 0;
        for (uint32_t i = 0; i < len && i < 64 && o + 3 < sizeof hex; i++)
            o += (size_t)snprintf(hex + o, sizeof hex - o, "%s%02x", i ? " " : "", s->buf[i]);
        gc_log("%s: hid: buttons 0x%05x lx=%u ly=%u rx=%u ry=%u lt=%u rt=%u | raw %s",
               s->path, s->in.buttons, s->in.lx, s->in.ly, s->in.rx, s->in.ry,
               s->in.lt, s->in.rt, hex);
    }
}

static void tester_tick_5s(struct slot *s, long now) {
    if (!s->rx_5s_at) { s->rx_5s_at = now + 5000; return; }
    if (now < s->rx_5s_at) return;
    s->rx_5s_at = now + 5000;
    if (s->id.kind == GC_KIND_HID && s->hid_moved) {
        char bytes[3 * 64 + 1];
        size_t o = 0;
        bytes[0] = 0;
        for (unsigned i = 0; i < 64 && o + 4 < sizeof bytes; i++)
            if (s->hid_moved & (1ull << i))
                o += (size_t)snprintf(bytes + o, sizeof bytes - o, "%s%u", o ? "," : "", i);
        gc_log("%s: hid: 5s reports=%u moved=[%s] lx=%u..%u ly=%u..%u rx=%u..%u ry=%u..%u lt=%u..%u rt=%u..%u",
               s->path, s->rx_5s, bytes,
               s->hid_lo[0], s->hid_hi[0], s->hid_lo[1], s->hid_hi[1],
               s->hid_lo[2], s->hid_hi[2], s->hid_lo[3], s->hid_hi[3],
               s->hid_lo[4], s->hid_hi[4], s->hid_lo[5], s->hid_hi[5]);
        s->hid_moved = 0;
    }
    s->rx_5s = 0;
}

static void handle_report(struct slot *s, long now) {
    const struct pad_ops *ops = ops_of(s->id.kind);
    int ok = ops->parse && ops->parse(s, s->lenv[0], now);
    if (g_debug) tester_on_report(s, s->lenv[0], ok, now);
    if (!ok) return;
    s->have_state = 1;
    s->neutralized = 0;
    if (s->pad < 0) maybe_create_pad(s, now);
    else inject(s, now);
}

static void usb_gone(struct slot *s) {
    slot_close(s, "controller disconnected", "Turned off or unplugged");
}

static int slot_poll(struct slot *s, long now) {
    int got = 0;
    if (now >= s->mtime_check) {
        struct stat st;
        s->mtime_check = now + 200;
        if (stat(s->path, &st) != 0) {
            if (errno == EINTR) {
                if (g_debug) gc_log("%s: stat EINTR, retrying", s->path);
            } else {
                if (g_debug) gc_log("%s: stat failed (errno %d)", s->path, errno);
                usb_gone(s);
                return 0;
            }
        } else if (s->dev_mtime && (long)st.st_mtime != s->dev_mtime) {
            gc_log("%s: node re-enumerated (mtime %ld -> %ld)", s->path,
                   s->dev_mtime, (long)st.st_mtime);
            slot_close(s, "re-enumerated", NULL);
            return 0;
        }
    }
    if (s->announce_at && now >= s->announce_at) {
        s->announce_at = 0;
        notify((int)(s - g_slots) + 1, "%s\n%s", type_line(s),
               s->id.kind == GC_KIND_HID ? "Press any button to connect" : "Press Xbox to connect");
    }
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
        rate_meter_on_report(&s->rate, now);
        got = 1;
        handle_report(s, now);
    }
    rate_meter_tick(&s->rate, now);
    if (s->id.kind == GC_KIND_XINPUT) {
        if (s->rate.hz >= 50) s->streaming = 1;
        if (!s->have_state && !s->xinput_wake_tried && s->opened_at && now - s->opened_at >= 500) {
            s->xinput_wake_tried = 1;
            xinput_vendor_wake(s);
        }
    }
    if (g_debug) tester_tick_5s(s, now);
    int continuous = pad_silence_closes(s->id.kind) || (s->id.kind == GC_KIND_XINPUT && s->streaming);
    if (continuous && now - s->last_rx > (s->id.kind == GC_KIND_XINPUT ? 3000 : PAD_SILENCE_CLOSE_MS)) {
        slot_close(s, s->id.kind == GC_KIND_XINPUT ? "XInput stream stalled" : "no reports for 5 s",
                   "Lost signal, reconnecting");
        return 0;
    }
    if (s->pad >= 0 && s->have_state) {
        int want_neutral = pad_should_neutralize(s->id.kind, s->last_rx, now) ||
                           (s->id.kind == GC_KIND_XINPUT && s->streaming &&
                            s->last_rx > 0 && now - s->last_rx >= PAD_NEUTRALIZE_MS);
        if (!s->neutralized && want_neutral) {
            input_neutral(&s->in);
            s->neutralized = 1;
            inject(s, now);
        } else if (now - s->last_inject >= REPEAT_MS) {
            inject(s, now);
        }
    }
    rumble_tick(s, now);
    return got;
}

/* ── Web API glue ─────────────────────────────────────────────────────── */
void gc_set_debug(int on) {
    int want = on ? 1 : 0;
    if (g_debug == want) return;
    g_debug = want;
    gc_log("debug logging: %s", g_debug ? "ON" : "OFF");
    if (g_debug) {
        g_census_n = 0;
        g_desc_dumped_n = 0;
        for (int i = 0; i < MAX_SLOTS; i++) {
            if (!g_slots[i].used) continue;
            g_slots[i].raw_left = 3;
            g_slots[i].rx_5s = 0;
            g_slots[i].rx_5s_at = 0;
            gc_log("%s: active %s %04x:%04x pad=%d hz=%u profile=%s",
                   g_slots[i].path, ops_of(g_slots[i].id.kind)->name,
                   g_slots[i].id.vid, g_slots[i].id.pid, g_slots[i].pad >= 0,
                   (unsigned)g_slots[i].rate.hz, g_slots[i].profile);
        }
    }
}

size_t gc_status_json(char *buf, size_t size) {
    size_t n = 0;
#define PUT(...) do { int w = snprintf(buf + n, n < size ? size - n : 0, __VA_ARGS__); \
                      if (w > 0) n += (size_t)w; } while (0)
    PUT("{\"version\":\"" VERSION "\",\"debug\":%d,\"controllers\":[", g_debug);
    for (int i = 0, first = 1; i < MAX_SLOTS; i++) {
        const struct slot *s = &g_slots[i];
        if (!s->used) continue;
        PUT("%s{\"slot\":%d,\"id\":\"%s\",\"kind\":\"%s\",\"hz\":%u,\"profile\":\"%s\",\"switch\":%d,\"nintendo\":%d,"
            "\"vid\":\"%04x\",\"pid\":\"%04x\",\"pad\":%d,\"buttons\":%u,\"lx\":%u,\"ly\":%u,\"rx\":%u,\"ry\":%u,\"lt\":%u,\"rt\":%u}",
            first ? "" : ",", i + 1, s->ident, ops_of(s->id.kind)->name, (unsigned)s->rate.hz,
            s->profile, s->id.kind == GC_KIND_SWITCH, s->nintendo,
            s->id.vid, s->id.pid, s->pad >= 0, (unsigned)s->in.buttons,
            s->in.lx, s->in.ly, s->in.rx, s->in.ry, s->in.lt, s->in.rt);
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

int gc_rumble_test(int slot, const char *id, uint8_t large, uint8_t small, int ms) {
    struct slot *s = slot_by(slot, id);
    if (!s) return -1;
    if (ms <= 0 || (!large && !small)) {
        rumble_stop(s);
        return 0;
    }
    s->rumble.disabled = 0;
    s->rumble.err_streak = 0;
    s->rumble.test_large = large;
    s->rumble.test_small = small;
    s->rumble.test_until = now_ms() + ms;
    return 0;
}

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
    return NULL;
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

/* ── Main ─────────────────────────────────────────────────────────────── */
int main(void) {
    mkdir(DATA_DIR, 0755);
    int lock = open(LOCK_PATH, O_RDWR | O_CREAT, 0600);
    if (lock < 0) { notify(0, "Cannot start: storage not writable"); return 1; }
    if (flock(lock, LOCK_EX | LOCK_NB) != 0) {
        int st = open(STOP_PATH, O_WRONLY | O_CREAT, 0600);
        if (st >= 0) close(st);
        notify(0, "Restarting");
        int locked = 0;
        for (int i = 0; i < 200 && !locked; i++) {
            usleep(100000);
            locked = flock(lock, LOCK_EX | LOCK_NB) == 0;
        }
        if (!locked) { notify(0, "Already running, could not restart"); return 1; }
    }
    unlink(STOP_PATH);
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);
    signal(SIGHUP, on_term);
    signal(SIGPIPE, SIG_IGN);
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
    }
    purge_stale_pads();
    name_threads();
    int32_t efr = sceKernelOpenEventFlag(&g_sysef, "SceSystemStateMgrInfo");
    if (efr < 0) { g_sysef = NULL; gc_log("power state unavailable (0x%08x): no shutdown handling", (unsigned)efr); }
    mbus_start(gc_log);
    if (web_start(WEB_PORT) != 0)
        gc_log("mapping page: port %d busy (errno %d), retrying", WEB_PORT, errno);
    int sc = shortcut_install();
    if (sc) gc_log(sc > 0 ? "home-screen shortcut installed" : "home-screen shortcut failed (0x%08x)", (unsigned)sc);
    notify(0, "%s started", strrchr(VERSION, ' ') + 1);

    for (int i = 0; i < MAX_SLOTS; i++) { g_slots[i].fd = -1; g_slots[i].pad = -1; g_slots[i].user = -1; }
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
        if (!active) {
            wait_or_stop(now < g_fast_until ? 100 : 2000);
            continue;
        }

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
        if (!got && !g_stop) wait_slots(READ_WAIT_MS);
    }

    for (int i = 0; i < MAX_SLOTS; i++)
        if (g_slots[i].used)
            slot_close(&g_slots[i], g_shutdown ? "console shutting down" : "stop requested", NULL);
    gc_log(g_shutdown ? "stopped for the shutdown" : "stopped");
    unlink(STOP_PATH);
    if (!g_shutdown) notify(0, "Stopped");
    close(lock);
    return 0;
}
