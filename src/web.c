/* SPDX-License-Identifier: GPL-3.0-or-later
 * The mapping page: a tiny HTTP server on WEB_PORT, polled from the main
 * loop between controller reports (never a thread of its own). Serves the
 * page built into the ELF and a few GET/POST calls for profiles,
 * controllers and Kill. */
#include "web.h"
#include "mapper.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>

#define INCASSET(name, file)                                                \
    __asm__(".section .rodata\n.global " #name "\n.global " #name "_size\n"  \
            ".align 16\n" #name ":\n.incbin \"" file "\"\n" #name "_end:\n"  \
            ".align 8\n" #name "_size:\n.quad " #name "_end - " #name "\n"   \
            ".previous\n");                                                 \
    extern const char name[];                                               \
    extern const size_t name##_size;

/* Copies a file into .rodata at build time: name[] and name_size. */
INCASSET(web_index_html, "assets/index.html");

static int g_listen = -1, g_port;   /* listening socket, -1 = port still busy */
static struct timespec g_retry_at;

/* Non-blocking listener on every interface: the page is opened from the
 * console's browser (127.0.0.1) or from a phone on the LAN. */
static int listen_on(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sin = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                               .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(s, (struct sockaddr *)&sin, sizeof(sin)) != 0 || listen(s, 4) != 0) {
        close(s);
        return -1;
    }
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    g_listen = s;
    return 0;
}

/* Drops the listener; web_poll binds the port again at once. Rest mode can
 * leave it dead: open, but nothing is ever accepted (Kraken Mount #110). */
void web_rebind(void) {
    if (g_listen >= 0) close(g_listen);
    g_listen = -1;
    g_retry_at.tv_sec -= 2;
}

/* -1 when the port is busy; web_poll keeps trying. */
int web_start(int port) {
    g_port = port;
    clock_gettime(CLOCK_MONOTONIC, &g_retry_at);
    return listen_on(port);
}

/* Sends everything or gives up quietly: the client may have gone. */
static void send_all(int c, const char *p, size_t n) {
    while (n > 0) {
        ssize_t w = send(c, p, n, 0);
        if (w <= 0) return;
        p += w; n -= (size_t)w;
    }
}

/* One answer per connection (Connection: close), never cached. */
static void respond(int c, int code, const char *type, const char *body, size_t len) {
    char head[256];
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                     code, code == 200 ? "OK" : code == 404 ? "Not Found" : code == 409 ? "Conflict" : "Bad Request",
                     type, len);
    send_all(c, head, (size_t)n);
    send_all(c, body, len);
}

/* Copies the value of `key` from a query string; "" when absent. */
static void param(const char *query, const char *key, char *out, size_t size) {
    out[0] = '\0';
    size_t klen = strlen(key);
    for (const char *q = query; q && *q; q = strchr(q, '&') ? strchr(q, '&') + 1 : NULL) {
        if (strncmp(q, key, klen) != 0 || q[klen] != '=') continue;
        q += klen + 1;
        size_t n = strspn(q, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-");
        if (n < size) { memcpy(out, q, n); out[n] = '\0'; }
        return;
    }
}

/* Reads one request and answers it; the routes are below. */
static void serve(int c) {
    static char req[12288];
    static char out[8192];
    size_t n = 0, need = 0;
    char *body = NULL;
    /* Served on the controller thread: a slow client must not stall input
     * for long. Requests from the console's own browser take well under 1 ms. */
    struct timeval tv = { 0, 40000 };
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    while (n < sizeof(req) - 1) {
        ssize_t r = recv(c, req + n, sizeof(req) - 1 - n, 0);
        if (r <= 0) return;
        n += (size_t)r; req[n] = '\0';
        if (!body && (body = strstr(req, "\r\n\r\n")) != NULL) {
            body += 4;
            char *cl = strstr(req, "Content-Length:");
            if (!cl) cl = strstr(req, "content-length:");
            need = (size_t)(body - req) + (cl && cl < body ? strtoul(cl + 15, NULL, 10) : 0);
            if (need >= sizeof(req)) { respond(c, 400, "text/plain", "too large", 9); return; }
        }
        if (body && n >= need) break;
    }
    if (!body) return;
    req[need] = '\0';
    int post = strncmp(req, "POST ", 5) == 0;
    char *path = req + (post ? 5 : 4);
    if (!post && strncmp(req, "GET ", 4) != 0) { respond(c, 400, "text/plain", "method", 6); return; }
    path[strcspn(path, " \r\n")] = '\0';
    /* ?slot=N&id=X&name=X&to=X&profile=X&labels=X; values are [A-Za-z0-9-] */
    char *query = strchr(path, '?');
    char id[64], name[PROFILE_NAME_MAX + 1], to[PROFILE_NAME_MAX + 1], profile[PROFILE_NAME_MAX + 1], labels[16];
    if (query) *query++ = '\0';
    param(query, "id", id, sizeof(id));
    param(query, "name", name, sizeof(name));
    param(query, "to", to, sizeof(to));
    param(query, "profile", profile, sizeof(profile));
    param(query, "labels", labels, sizeof(labels));
    char slot_s[8], cap_s[8];
    param(query, "slot", slot_s, sizeof(slot_s));
    param(query, "cap", cap_s, sizeof(cap_s));
    int slot = atoi(slot_s);

    struct gc_profile p;
    if (!post && strcmp(path, "/") == 0) {
        respond(c, 200, "text/html; charset=utf-8", web_index_html, web_index_html_size);
    } else if (!post && strcmp(path, "/status") == 0) {
        if (cap_s[0] == '1' || cap_s[0] == '2') gc_capture(cap_s[0] - '0');
        size_t len = gc_status_json(out, sizeof(out));
        respond(c, 200, "application/json", out, len);
    } else if (!post && strcmp(path, "/profile") == 0) {
        if (gc_profile_get(name, &p) != 0) { respond(c, 404, "text/plain", "no such profile", 15); return; }
        size_t len = mapper_format(&p, out, sizeof(out));
        respond(c, 200, "text/plain; charset=utf-8", out, len);
    } else if (post && (strcmp(path, "/profile/apply") == 0 || strcmp(path, "/profile/new") == 0)) {
        int bad = mapper_parse(body, &p);
        if (bad) {
            int len = snprintf(out, sizeof(out), "error on line %d", bad);
            respond(c, 400, "text/plain", out, (size_t)len);
            return;
        }
        if (path[9] == 'a') {
            if (gc_profile_apply(name, &p) != 0) respond(c, 400, "text/plain", "cannot save", 11);
            else respond(c, 200, "text/plain", name, strlen(name));
        } else {
            const char *made = gc_profile_new(slot, id, &p);
            if (!made) respond(c, 409, "text/plain", "no free profile", 15);
            else respond(c, 200, "text/plain", made, strlen(made));
        }
    } else if (post && strcmp(path, "/profile/delete") == 0) {
        if (gc_profile_delete(name) != 0) respond(c, 404, "text/plain", "no such profile", 15);
        else respond(c, 200, "text/plain", "deleted", 7);
    } else if (post && strcmp(path, "/profile/rename") == 0) {
        if (gc_profile_rename(name, to) != 0) respond(c, 409, "text/plain", "cannot rename", 13);
        else respond(c, 200, "text/plain", to, strlen(to));
    } else if (post && strcmp(path, "/controller") == 0) {
        int nintendo = !strcmp(labels, "nintendo") ? 1 : !strcmp(labels, "xbox") ? 0 : -1;
        if (gc_controller_set(slot, id, profile[0] ? profile : NULL, nintendo) != 0)
            respond(c, 409, "text/plain", "controller changed", 18);
        else respond(c, 200, "text/plain", "ok", 2);
    } else if (!post && strcmp(path, "/log") == 0) {
        static char log[64 * 1024];   /* small enough to send in a few ms */
        respond(c, 200, "text/plain; charset=utf-8", log, gc_log_snapshot(log, sizeof(log)));
    } else if (post && strcmp(path, "/capture") == 0) {
        char on_s[8];
        param(query, "on", on_s, sizeof(on_s));
        gc_capture(atoi(on_s));
        respond(c, 200, "text/plain", "ok", 2);
    } else if (post && strcmp(path, "/debug") == 0) {
        char on_s[8];
        param(query, "on", on_s, sizeof(on_s));
        gc_set_debug(atoi(on_s) != 0);
        respond(c, 200, "text/plain", "ok", 2);
    } else if (post && strcmp(path, "/rumble") == 0) {
        char mode[8], pct_s[8], ms_s[8];
        param(query, "mode", mode, sizeof(mode));
        param(query, "pct", pct_s, sizeof(pct_s));
        param(query, "ms", ms_s, sizeof(ms_s));
        int pct = pct_s[0] ? atoi(pct_s) : -1;
        if (pct > 200) pct = 200;
        int ms = ms_s[0] ? atoi(ms_s) : 1000;
        if (ms < 0) ms = 0;
        if (ms > 1500) ms = 1500;
        uint8_t base = 128;
        uint8_t l = base, sm = base;
        if (mode[0] == 'L') { l = base; sm = 0; }
        else if (mode[0] == 'R') { l = 0; sm = base; }
        else if (mode[0] == '0') { l = 0; sm = 0; ms = 0; }
        if (pct >= 0) {
            unsigned sl = ((unsigned)l * (unsigned)pct + 50u) / 100u;
            unsigned ss = ((unsigned)sm * (unsigned)pct + 50u) / 100u;
            l = sl > 255u ? 255u : (uint8_t)sl;
            sm = ss > 255u ? 255u : (uint8_t)ss;
        }
        if (gc_rumble_test(slot, id, l, sm, ms, pct >= 0) != 0)
            respond(c, 409, "text/plain", "controller changed", 18);
        else respond(c, 200, "text/plain", "ok", 2);
    } else if (post && strcmp(path, "/kill") == 0) {
        respond(c, 200, "text/plain", "stopping", 8);
        gc_stop();
    } else {
        respond(c, 404, "text/plain", "not found", 9);
    }
}

/* Waits up to timeout_ms for a client and serves it. */
void web_poll(int timeout_ms) {
    if (g_listen < 0) {
        /* The port can stay taken for a while after the previous instance
         * exits: try again every 2 s. */
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (g_port && now.tv_sec - g_retry_at.tv_sec >= 2) {
            g_retry_at = now;
            if (listen_on(g_port) == 0) gc_web_ready();
        }
        if (g_listen < 0) {
            if (timeout_ms > 0) usleep((useconds_t)timeout_ms * 1000);
            return;
        }
    }
    struct pollfd pf = { g_listen, POLLIN, 0 };
    if (poll(&pf, 1, timeout_ms) <= 0) return;
    if (pf.revents & (POLLERR | POLLHUP | POLLNVAL)) { web_rebind(); return; }
    int c = accept(g_listen, NULL, NULL);
    if (c < 0) return;
    fcntl(c, F_SETFL, fcntl(c, F_GETFL) & ~O_NONBLOCK);
    serve(c);
    close(c);
}
