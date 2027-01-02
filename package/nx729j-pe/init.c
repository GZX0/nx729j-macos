// SPDX-License-Identifier: GPL-2.0-only
// RAM-only PID 1. Fixed USB requests, no shell, mounts or writes to phone storage.
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifndef NXPE_SLOT_TEST
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/reboot.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <termios.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#define G "/sys/kernel/config/usb_gadget/nx"
#define SIZE_BYTES 0x35f5cd3000ULL
#define WINDOW (8192 * 4096)
#define PREFIX (33 * 4096)
static uint32_t logbuf[PREFIX / 4];

// SHLOG001 v5. Slot offsets and sample points are fixed here, never supplied
// by the host. On the wire: little-endian u32s, no tag, text or addresses.
#define SLOT_BYTES (16 * 4096)
#define SLOT_COUNT ((WINDOW - PREFIX) / SLOT_BYTES)
static const unsigned early[] = {0, 8, 16, 24, 32, 40, 48, 52, 60};
struct sample {
    uint32_t seq, seconds, present;
    uint32_t valid, kicks, copies, blank, flips, retires;
    uint32_t hangs, restarts, failed, fence;
    uint32_t mode, cp, cpu, live;
    uint32_t irqs, last, seen;
    uint32_t stage;
    int32_t zap, init, setup, auth, secure;
    uint32_t wire, active, inactive, free_pages, procs, submissions;
    uint32_t bo_live_mib, bo_peak_mib, bo_refused;
};
struct sample_header {
    uint32_t boot_lo, boot_hi, written, uptime;
};
static struct {
    struct sample_header header;
    struct sample rows[12];
} report;
_Static_assert(sizeof report == 1696, "unexpected slot frame size");

// Keep the original slots frame unchanged. The separate touch request
// carries aggregate counts and signed status codes only.
struct touch_sample {
    uint32_t seq, seconds, present, step;
    int32_t error, hid;
    uint32_t frames, bad, contacts, sent, io;
};
static struct {
    struct sample_header header;
    struct touch_sample rows[12];
} touch_report;
_Static_assert(sizeof touch_report == 544, "unexpected touch frame size");

// wifi=1 reads the PCIe root port when powered. Its ID is not an endpoint ID.
struct wcn_sample {
    uint32_t seq, seconds, present;
    int32_t st;
    uint32_t v8, v0, gdsc, off, gpio, ltssm, root_id, link, phy;
};
static struct {
    struct sample_header header;
    struct wcn_sample rows[12];
} wcn_report;
_Static_assert(sizeof wcn_report == 640, "unexpected WCN frame size");

static int wcn_counters(struct wcn_sample *s, char *timebase) {
    // Only the first [wifi] row. Never forward log text or scan any Wi-Fi
    // driver messages for identifiers, calibration data or user settings.
    char *line = strstr(timebase, "\n[wifi]");
    if (!line) return 0;
    char *end = strchr(++line, '\n');
    if (!end) return -1;
    *end = 0;
    if (sscanf(line, "[wifi] st=%3d v8=%8x v0=%8x gdsc=%8x off=%3x gpio=%6x ltssm=%8x id=%8x lnk=%8x phy=%8x",
               &s->st, &s->v8, &s->v0, &s->gdsc, &s->off, &s->gpio, &s->ltssm, &s->root_id, &s->link, &s->phy) != 10)
        return -1;
    if (s->st != -7 && s->st != -1 && s->st != 1 && s->st != 2 && s->st != 3) return -1;
    if (s->off > 0x3ff || (s->gpio & ~0x030303u)) return -1;
    if (s->st < 0 && (s->v8 || s->v0 || s->gdsc || s->off || s->gpio)) return -1;
    if (s->st == 3) {
        if (!(s->gdsc & 0x80000000u) || (s->off & 0xf)) return -1;
    } else if (s->ltssm || s->root_id || s->link || s->phy) return -1;
    char expected[160];
    snprintf(expected, sizeof expected, "[wifi] st=%d v8=%x v0=%x gdsc=%x off=%x gpio=%06x ltssm=%x id=%08x lnk=%08x phy=%x",
             s->st, s->v8, s->v0, s->gdsc, s->off, s->gpio, s->ltssm, s->root_id, s->link, s->phy);
    // BootLog.c also appends this zero-only extension for -1 and -7 when
    // comparing the unsigned stage with 10. No extension fields are exported.
    const char *zero_tail = " pins=000000 pwr=0 pcs=0 dbg0=0 dbg1=0 ep=00000000 ms=0 wlan=00000000"
                            " perst=00000000 clkreq=00000000 rails=0 rsc=00000000 tcs=0/0/0/0 rsctest=0/0/0";
    size_t len = strlen(expected);
    if (strncmp(line, expected, len) || (line[len] && (s->st >= 0 || strcmp(line + len, zero_tail)))) return -1;
    s->present = 1;
    return 0;
}

static int touch_counters(struct touch_sample *s, char *timebase) {
    char *line = strchr(timebase, '\n');
    if (!line) return -1;
    ++line;
    if (strncmp(line, "[nx touch]", 10)) return 0;
    char *end = strchr(line, '\n');
    if (!end) return -1;
    *end = 0;
    // Parse into wider temporaries to reject overflow. Compare the canonical
    // decimal representation so no suffix or extra field can be accepted.
    long long v[8];
    if (sscanf(line, "[nx touch] step=%11lld error=%11lld hid=%11lld frames=%11lld bad=%11lld contacts=%11lld sent=%11lld io=%11lld",
               &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) != 8) return -1;
    for (unsigned i = 0; i < 8; ++i) {
        if (i == 1 || i == 2) {
            if (v[i] < INT32_MIN || v[i] > INT32_MAX) return -1;
        } else if (v[i] < 0 || v[i] > UINT32_MAX) return -1;
    }
    char expected[180];
    snprintf(expected, sizeof expected, "[nx touch] step=%lld error=%lld hid=%lld frames=%lld bad=%lld contacts=%lld sent=%lld io=%lld",
             v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
    if (strcmp(line, expected)) return -1;
    s->step = v[0]; s->error = v[1]; s->hid = v[2]; s->frames = v[3];
    s->bad = v[4]; s->contacts = v[5]; s->sent = v[6]; s->io = v[7];
    s->present = 1;
    return 0;
}

// The NX729J battery profile puts one or two private, numeric rows between
// the slot header and the timebase. Consume only those adjacent rows, in
// order, from the same boot. Do not scan ahead for a plausible timebase.
static int field(char **cursor, const char *key, int64_t min, int64_t max) {
    const size_t n = strlen(key);
    if (strncmp(*cursor, key, n)) return 0;
    char *p = *cursor + n;
    int negative = *p == '-';
    if (negative) ++p;
    if (*p < '0' || *p > '9' || (*p == '0' && (negative || (p[1] >= '0' && p[1] <= '9')))) return 0;
    int64_t value = 0;
    do {
        value = 10 * value + *p++ - '0';
        if (value > UINT32_MAX) return 0;
    } while (*p >= '0' && *p <= '9');
    if (negative) value = -value;
    if (value < min || value > max) return 0;
    *cursor = p;
    return 1;
}
static char *timebase_row(char *line, uint64_t boot, uint32_t seq, uint32_t t) {
    if (strncmp(line, "[adsp nxbat]", 12)) return line;
    for (int desk = 0; desk < 2; ++desk) {
        if (desk && strncmp(line, "[nx desk]", 9)) break;
        char head[80], *p = line;
        const int n = snprintf(head, sizeof head, "%s boot=%016llx seq=%u t=%u",
                               desk ? "[nx desk]" : "[adsp nxbat]", (unsigned long long)boot, seq, t);
        if (n <= 0 || (size_t)n >= sizeof head || strncmp(p, head, n)) return NULL;
        p += n;
        if (!desk) {
            if (!field(&p, " st=", INT32_MIN, INT32_MAX) || !field(&p, " err=", INT32_MIN, INT32_MAX) ||
                !field(&p, " qrtr=", INT32_MIN, INT32_MAX) || !field(&p, " phase=", 0, 11)) return NULL;
            char *summary = p;
            if (field(&summary, " percent=", -1, 100) && field(&summary, " usb=", -1, 1) &&
                field(&summary, " details=", 0, 0)) p = summary;
            else if (!field(&p, " percent=", 0, 100) || !field(&p, " usb=", 0, 1) ||
                     !field(&p, " details=", 1, 1) || !field(&p, " status=", 0, 4) ||
                     !field(&p, " uv=", 1, INT32_MAX) || !field(&p, " ua=", INT32_MIN+1, INT32_MAX) ||
                     !field(&p, " decic=", INT32_MIN+1, INT32_MAX)) return NULL;
        } else {
            const char *keys[] = {" swap=", "/", " waits=", " gpu=", "/", " cpu=", " fail=", " touch=", "/", " keys="};
            if (!field(&p, " off=", 0, 1)) return NULL;
            for (unsigned i = 0; i < sizeof keys / sizeof *keys; ++i)
                if (!field(&p, keys[i], 0, UINT32_MAX)) return NULL;
            if (!field(&p, " host=", 0, 6)) return NULL;
        }
        if (*p != '\n' || p - line >= 256) return NULL;
        line = p + 1;
    }
    return line;
}

static int zap_result(const char *line, long long *stage, long long *init, long long *setup,
                      long long *auth, long long *secure) {
    unsigned slot;
    if (sscanf(line, "GB%2u 2 Z%11lld/%*9u i%11lld.%*9u.%*9u m%11lld.%*9u.%*9u a%11lld.%*9u.%*9u s%11lld",
               &slot, stage, init, setup, auth, secure) == 6 && slot < 40) return 1;
    unsigned last, seen;
    unsigned long long irq, hangs, restarts, failed, board, step;
    if (sscanf(line, "[gpu zap] stage=%11lld init=%11lld setup=%11lld auth=%11lld secure=%11lld "
               "irq=%10llu last=%8x seen=%8x hangs=%10llu restarts=%10llu failed=%10llu board=%10llu step=%10llu",
               stage, init, setup, auth, secure, &irq, &last, &seen, &hangs, &restarts, &failed, &board, &step) != 13 ||
        (irq | hangs | restarts | failed | board | step) > UINT32_MAX) return 0;
    char expected[256];
    const int n = snprintf(expected, sizeof expected,
                           "[gpu zap] stage=%lld init=%lld setup=%lld auth=%lld secure=%lld "
                           "irq=%llu last=%x seen=%x hangs=%llu restarts=%llu failed=%llu board=%llu step=%llu",
                           *stage, *init, *setup, *auth, *secure, irq, last, seen, hangs, restarts, failed, board, step);
    return n > 0 && (size_t)n < sizeof expected && !strcmp(line, expected);
}

// Extract only counters from known BootLog.c rows. A missing group is
// different from a measured zero. Keep the last complete ZAP stage.
static void counters(struct sample *s, const char *line) {
    unsigned a, b, c, d, e, f;
    long long z, init, setup, auth, secure;
    if (sscanf(line, "[swap stats] validated %9u kicks %9u refused(in flight %*9u not ready %*9u no head %*9u latch %*9u) fence waits %*9u copy %9u blank %9u flips %9u latches %*9u retires %9u",
               &a, &b, &c, &d, &e, &f) == 6) {
        s->present |= 1; s->valid = a; s->kicks = b; s->copies = c; s->blank = d; s->flips = e; s->retires = f;
    } else if (sscanf(line, "[gpu recovery] hangs %9u restarts %9u failed %9u fence %9u", &a, &b, &c, &d) == 4) {
        s->present |= 2; s->hangs = a; s->restarts = b; s->failed = c; s->fence = d;
    } else if (sscanf(line, "[gpu tables] mode %9u aperture %*8x/%*8x check %*8x | cp %9u cpu %9u made %*9u freed %*9u live %9u",
                      &a, &b, &c, &d) == 4) {
        s->present |= 4; s->mode = a; s->cp = b; s->cpu = c; s->live = d;
    } else if (sscanf(line, "[gpu fault-irq] n=%9u last=%8x seen=%8x", &a, &b, &c) == 3) {
        s->present |= 8; s->irqs = a; s->last = b; s->seen = c;
    } else if (sscanf(line, "[gpu bring-up] stage %8x", &a) == 1) {
        s->present |= 16; s->stage = a;
    } else if (zap_result(line, &z, &init, &setup, &auth, &secure) &&
               z >= -11 && z <= 9 && init >= INT32_MIN && init <= INT32_MAX &&
               setup >= INT32_MIN && setup <= INT32_MAX && auth >= INT32_MIN && auth <= INT32_MAX &&
               secure >= INT32_MIN && secure <= INT32_MAX && (z != 9 || !(init || setup || auth || secure))) {
        s->present |= 32; s->zap = z; s->init = init; s->setup = setup; s->auth = auth; s->secure = secure;
    } else if (sscanf(line, "[mem] max=%*9uMiB actual=%*9uMiB sane=%*9uMiB | wire=%9u(%*9uMiB) active=%9u(%*9uMiB) inactive=%9u(%*9uMiB) free=%9u",
                      &a, &b, &c, &d) == 4) {
        s->present |= 64; s->wire = a; s->active = b; s->inactive = c; s->free_pages = d;
    } else if (sscanf(line, "time=%*9us idle=%*9us IRQ=%*9u monitor=%*9u lost=%*9u root=%*9d procs=%9u", &a) == 1) {
        s->present |= 128; s->procs = a;
    } else if (sscanf(line, "[gpu ibs] submissions=%9u", &a) == 1) {
        s->present |= 256; s->submissions = a;
    } else if (sscanf(line, "[bo memory] system %*9u BOs %*9u spans, refused %9u (last %*8x), live %9u MiB (peak %9u)",
                      &a, &b, &c) == 3) {
        s->present |= 512; s->bo_live_mib = b; s->bo_peak_mib = c; s->bo_refused = a;
    }
}

static int read_slot(int fd, uint32_t seq, char *buf);

enum sample_kind { SLOTS, TOUCH, WCN };
static int samples(int fd, enum sample_kind kind) {
    static char buf[SLOT_BYTES];
    const uint64_t boot = (uint64_t)logbuf[5] << 32 | logbuf[4];
    const uint32_t written = logbuf[15], uptime = logbuf[16];
    const char *tag = (const char *)&logbuf[22];
    if (!boot || logbuf[12] != 33 || logbuf[13] != 16 || logbuf[14] != SLOT_COUNT ||
        !written || written > logbuf[17] || logbuf[18] || logbuf[19] || logbuf[20] ||
        (logbuf[21] != 2 && logbuf[21] != 5) || !memchr(tag, 0, 32)) return -1;
    const struct sample_header header = {logbuf[4], logbuf[5], written, uptime};
    if (kind == WCN) {
        memset(&wcn_report, 0, sizeof wcn_report);
        wcn_report.header = header;
    } else if (kind == TOUCH) {
        memset(&touch_report, 0, sizeof touch_report);
        touch_report.header = header;
    } else {
        memset(&report, 0, sizeof report);
        report.header = header;
    }
    unsigned n = 0, prev = 0;
    for (uint32_t i = written > SLOT_COUNT ? written - SLOT_COUNT : 0; i < written; ++i) {
        if (written - i > 3) {
            unsigned j = 0;
            while (j < sizeof early / sizeof *early && early[j] != i) ++j;
            if (j == sizeof early / sizeof *early) continue;
        }
        if (read_slot(fd, i, buf) || !memchr(buf, 0, sizeof buf)) return -1;
        // A shorter slot leaves old text beyond the first NUL. Require its
        // sequence, uptime, tag and log-sys physical clock to match this run.
        char *line = strchr(buf, '\n');
        unsigned t, hz;
        unsigned long long ticks;
        if (!line || sscanf(buf, "#slot %*9u t=%9us", &t) != 1 || t < prev || t > uptime) return -1;
        *line++ = 0;
        char expected[96];
        snprintf(expected, sizeof expected, "#slot %u t=%us tag=%.31s", i, t, tag);
        line = timebase_row(line, boot, i, t);
        if (strcmp(buf, expected) || !line ||
            sscanf(line, "[timebase] frequency=%9u physical=%18llu", &hz, &ticks) != 2 ||
            !hz || ticks < boot || (ticks - boot) / hz < t || (ticks - boot) / hz > t + 1u) return -1;
        if (kind == WCN) {
            struct wcn_sample *s = &wcn_report.rows[n++];
            s->seq = i; s->seconds = prev = t;
            if (wcn_counters(s, line)) return -1;
            continue;
        }
        if (kind == TOUCH) {
            struct touch_sample *s = &touch_report.rows[n++];
            s->seq = i; s->seconds = prev = t;
            if (touch_counters(s, line)) return -1;
            continue;
        }
        struct sample *s = &report.rows[n++];
        s->seq = i; s->seconds = prev = t;
        char *end;
        while ((end = strchr(line, '\n'))) {
            *end = 0;
            counters(s, line);
            line = end + 1;
        }
    }
    return 0;
}

#ifndef NXPE_SLOT_TEST
static int read_slot(int fd, uint32_t seq, char *buf) {
    const off_t off = SIZE_BYTES - WINDOW + PREFIX + (seq % SLOT_COUNT) * SLOT_BYTES;
    return pread(fd, buf, SLOT_BYTES, off) != SLOT_BYTES;
}

static int send_all(int fd, const void *buf, size_t n) {
    const char *ptr = buf;
    while (n) {
        ssize_t r = write(fd, ptr, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        ptr += r;
        n -= r;
    }
    return 0;
}

static int put(const char *path, const char *value) {
    int fd = open(path, O_WRONLY);
    if (fd < 0) return -1;
    int r = send_all(fd, value, strlen(value));
    close(fd);
    return r;
}

static int gadget(void) {
    mkdir(G, 0700);
    mkdir(G "/strings/0x409", 0700);
    mkdir(G "/configs/c.1", 0700);
    mkdir(G "/functions/acm.usb0", 0700);
    mkdir(G "/functions/ecm.usb0", 0700);
    mkdir(G "/functions/rndis.usb0", 0700);
    mkdir(G "/os_desc", 0700);
    mkdir(G "/os_desc/0x409", 0700);
    mkdir(G "/functions/rndis.usb0/os_desc", 0700);
    mkdir(G "/functions/rndis.usb0/os_desc/interface.rndis", 0700);
    if (put(G "/idVendor", "0x1d6b") || put(G "/idProduct", "0x0104") ||
        put(G "/bDeviceClass", "0xef") || put(G "/bDeviceSubClass", "2") ||
        put(G "/bDeviceProtocol", "1") ||
        put(G "/strings/0x409/product", "NX729J Linux PE") ||
        put(G "/strings/0x409/serialnumber", "NX729JPE") ||
        put(G "/functions/ecm.usb0/host_addr", "02:4e:58:50:45:01") ||
        put(G "/functions/ecm.usb0/dev_addr", "02:4e:58:50:45:02") ||
        put(G "/functions/rndis.usb0/host_addr", "02:4e:58:50:45:01") ||
        put(G "/functions/rndis.usb0/dev_addr", "02:4e:58:50:45:02") ||
        put(G "/os_desc/use", "1") || put(G "/os_desc/b_vendor_code", "0xcd") ||
        put(G "/os_desc/qw_sign", "MSFT100") ||
        put(G "/functions/rndis.usb0/os_desc/interface.rndis/compatible_id", "RNDIS") ||
        put(G "/functions/rndis.usb0/os_desc/interface.rndis/sub_compatible_id", "5162001")) return -1;
    if (symlink(G "/functions/acm.usb0", G "/configs/c.1/acm.usb0") && errno != EEXIST) return -1;
    if (symlink(G "/functions/ecm.usb0", G "/configs/c.1/ecm.usb0") && errno != EEXIST) return -1;
    if (symlink(G "/functions/rndis.usb0", G "/configs/c.1/rndis.usb0") && errno != EEXIST) return -1;
    if (symlink(G "/configs/c.1", G "/os_desc/0x409/c.1") && errno != EEXIST) return -1;
    DIR *d = opendir("/sys/class/udc");
    if (!d) return -1;
    int r = -1;
    errno = ENODEV;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] != '.') {
            r = put(G "/UDC", e->d_name);
            break;
        }
    }
    int error = errno;
    closedir(d);
    errno = error;
    return r;
}

// The PE has no writable root, DHCP client or shell. Configure one fixed
// USB-ECM address and expose a tiny read-only command socket so the host can
// query the same reports without relying on the ACM driver.
static int usb_net_up(void) {
    for (unsigned i = 0; i < 20; ++i) {
        if (if_nametoindex("usb0")) break;
        usleep(100000);
    }
    if (!if_nametoindex("usb0")) return -1;
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    struct ifreq req;
    memset(&req, 0, sizeof req);
    snprintf(req.ifr_name, sizeof req.ifr_name, "%s", "usb0");
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0xac102a01u); // 172.16.42.1
    memcpy(&req.ifr_addr, &addr, sizeof addr);
    if (ioctl(fd, SIOCSIFADDR, &req)) { close(fd); return -1; }
    addr.sin_addr.s_addr = htonl(0xffffff00u); // /24
    memcpy(&req.ifr_netmask, &addr, sizeof addr);
    if (ioctl(fd, SIOCSIFNETMASK, &req) || ioctl(fd, SIOCGIFFLAGS, &req)) {
        close(fd); return -1;
    }
    req.ifr_flags = (short)(req.ifr_flags | IFF_UP | IFF_RUNNING);
    const int error = ioctl(fd, SIOCSIFFLAGS, &req);
    close(fd);
    return error;
}

static void request(int tty, const char *line);

static void net_server(void) {
    const int server = socket(AF_INET, SOCK_STREAM, 0);
    if (server < 0) _exit(0);
    int yes = 1;
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(2222);
    addr.sin_addr.s_addr = htonl(0xac102a01u);
    if (bind(server, (struct sockaddr *)&addr, sizeof addr) || listen(server, 1)) _exit(0);
    for (;;) {
        const int client = accept(server, NULL, NULL);
        if (client < 0) continue;
        dprintf(client, "NXPE command socket\ncommands: status window messages slots wcn touch fastboot\n");
        char line[32];
        size_t n = 0;
        char c;
        while (read(client, &c, 1) == 1) {
            if (c == '\n') {
                if (n < sizeof line) { line[n] = 0; request(client, line); }
                n = 0;
            } else if (c >= 32 && c < 127 && n < sizeof line) line[n++] = c;
            else if (c != '\r') n = sizeof line;
        }
        close(client);
    }
}

static int userdata(void) {
    DIR *d = opendir("/sys/class/block");
    if (!d) return -1;
    struct dirent *e;
    int found = -1;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char path[320], line[256];
        snprintf(path, sizeof path, "/sys/class/block/%s/uevent", e->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        int match = 0;
        while (fgets(line, sizeof line, f))
            if (!strcmp(line, "PARTNAME=userdata\n")) match = 1;
        fclose(f);
        if (!match) continue;
        if (found >= 0) { close(found); found = -1; break; }
        snprintf(path, sizeof path, "/dev/%s", e->d_name);
        found = open(path, O_RDONLY | O_NOFOLLOW);
        uint64_t bytes = 0;
        if (found < 0 || ioctl(found, BLKGETSIZE64, &bytes) || bytes != SIZE_BYTES) {
            if (found >= 0) close(found);
            found = -1;
            break;
        }
    }
    closedir(d);
    return found;
}

static void request(int tty, const char *line) {
    if (!strcmp(line, "fastboot")) {
        dprintf(tty, "NXPE reboot\n");
        usleep(250000);
        syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2, LINUX_REBOOT_CMD_RESTART2, "bootloader");
        return;
    }
    const int wcn = !strcmp(line, "wcn"), touch = !strcmp(line, "touch");
    if (!wcn && !touch && strcmp(line, "status") && strcmp(line, "messages") && strcmp(line, "window") && strcmp(line, "slots")) return;
    const ssize_t bytes = wcn ? 4096 : PREFIX;
    int fd = userdata();
    if (!strcmp(line, "status")) {
        struct utsname u;
        uname(&u);
        struct sysinfo info = {0};
        sysinfo(&info);
        dprintf(tty, "NXPE 1 Linux %s userdata=%s uptime=%ld cpus=%ld\n",
                u.release, fd < 0 ? "unavailable" : "matched", info.uptime, sysconf(_SC_NPROCESSORS_ONLN));
    } else if (!strcmp(line, "window")) {
        // Check the entire reserved window without exposing unrecognized contents.
        const char *state = "zero";
        for (off_t off = SIZE_BYTES - WINDOW; off < (off_t)SIZE_BYTES; off += 131072) {
            if (fd < 0 || pread(fd, logbuf, 131072, off) != 131072) {
                state = "unreadable";
                break;
            }
            if (off == SIZE_BYTES - WINDOW && !memcmp(logbuf, "SHLOG001", 8)) state = "shlog";
            if (!logbuf[0] && !memcmp(logbuf, logbuf + 1, 131072 - sizeof *logbuf)) continue;
            if (!strcmp(state, "zero")) state = "nonzero";
        }
        dprintf(tty, "NXPE window %s\n", state);
    } else if (fd < 0 || pread(fd, logbuf, bytes, SIZE_BYTES - WINDOW) != bytes ||
               memcmp(logbuf, "SHLOG001", 8) || logbuf[2] != 5 ||
               logbuf[3] != 168 || logbuf[6] != 0x3889ffb || logbuf[7] ||
               logbuf[8] != 8192 || logbuf[9] != 1 || logbuf[10] != 32 || logbuf[11] > 131072) {
        dprintf(tty, "NXPE no-log\n");
    } else if (wcn || touch || !strcmp(line, "slots")) {
        if (samples(fd, wcn ? WCN : touch ? TOUCH : SLOTS)) dprintf(tty, "NXPE no-slots\n");
        else if (wcn) {
            dprintf(tty, "NXPE wcn %zu\n", sizeof wcn_report);
            send_all(tty, &wcn_report, sizeof wcn_report);
        } else if (touch) {
            dprintf(tty, "NXPE touch %zu\n", sizeof touch_report);
            send_all(tty, &touch_report, sizeof touch_report);
        } else {
            dprintf(tty, "NXPE slots %zu\n", sizeof report);
            send_all(tty, &report, sizeof report);
        }
    } else {
        dprintf(tty, "NXPE messages %u\n", PREFIX);
        send_all(tty, logbuf, PREFIX);
    }
    if (fd >= 0) close(fd);
}

int main(void) {
    if (getpid() != 1) return 1;
    signal(SIGPIPE, SIG_IGN);
    mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    mount("configfs", "/sys/kernel/config", "configfs", 0, NULL);
    int console = open("/dev/console", O_WRONLY | O_NOCTTY);
    if (console < 0) console = 1;
    dprintf(console, "NX729J Linux PE: waiting for USB\n");
    for (unsigned tries = 0; gadget(); ++tries) {
        if (tries % 10 == 0) {
            int error = errno, fd = userdata();
            dprintf(console, "NXPE USB retry=%u errno=%d userdata=%s\n", tries, error,
                    fd < 0 ? "unavailable" : "matched");
            if (fd >= 0) close(fd);
        }
        sleep(1);
    }
    dprintf(console, "NX729J Linux PE: USB ready\n");
    if (!usb_net_up()) {
        dprintf(console, "NXPE ECM 172.16.42.1:2222\n");
        if (!fork()) net_server();
    } else {
        dprintf(console, "NXPE ECM unavailable\n");
    }
    for (;;) {
        int tty = open("/dev/ttyGS0", O_RDWR | O_NOCTTY);
        if (tty < 0) { sleep(1); continue; }
        struct termios settings;
        if (!tcgetattr(tty, &settings)) {
            cfmakeraw(&settings);
            tcsetattr(tty, TCSANOW, &settings);
        }
        char line[32], c;
        size_t n = 0;
        while (read(tty, &c, 1) == 1) {
            if (c == '\n') {
                if (n < sizeof line) { line[n] = 0; request(tty, line); }
                n = 0;
            } else if (c >= 32 && c < 127 && n < sizeof line) line[n++] = c;
            else if (c != '\r') n = sizeof line;
        }
        close(tty);
        usleep(200000);
    }
}
#endif
