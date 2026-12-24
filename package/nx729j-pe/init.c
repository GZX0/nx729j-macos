// SPDX-License-Identifier: GPL-2.0-only
// RAM-only PID 1. Fixed USB requests, no shell, mounts or writes to phone storage.
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/reboot.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <termios.h>
#include <unistd.h>

#define G "/sys/kernel/config/usb_gadget/nx"
#define SIZE_BYTES 0x35f5cd3000ULL
#define WINDOW (8192 * 4096)
#define PREFIX (33 * 4096)
static uint32_t logbuf[PREFIX / 4];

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
    if (put(G "/idVendor", "0x1d6b") || put(G "/idProduct", "0x0104") ||
        put(G "/bDeviceClass", "0xef") || put(G "/bDeviceSubClass", "2") ||
        put(G "/bDeviceProtocol", "1") ||
        put(G "/strings/0x409/product", "NX729J Linux PE") ||
        put(G "/strings/0x409/serialnumber", "NX729JPE")) return -1;
    if (symlink(G "/functions/acm.usb0", G "/configs/c.1/acm.usb0") && errno != EEXIST) return -1;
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
    if (strcmp(line, "status") && strcmp(line, "messages") && strcmp(line, "window")) return;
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
    } else if (fd < 0 || pread(fd, logbuf, PREFIX, SIZE_BYTES - WINDOW) != PREFIX ||
               memcmp(logbuf, "SHLOG001", 8) || logbuf[2] != 5 ||
               logbuf[3] != 168 || logbuf[6] != 0x3889ffb || logbuf[7] ||
               logbuf[8] != 8192 || logbuf[9] != 1 || logbuf[10] != 32 || logbuf[11] > 131072) {
        dprintf(tty, "NXPE no-log\n");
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
