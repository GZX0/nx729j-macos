"""Exercise the kern.nxload handler and registration without an XNU SDK."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CC = os.environ.get("CC") or os.environ.get("CXX") or shutil.which("clang") or shutil.which("gcc") or shutil.which("zig")

FIXTURE = r"""
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <string.h>

struct sysctl_req {
    const void *newptr;
    size_t newlen;
    int copy_error;
};
static int (*nx_load_text)(char *, size_t);
static int length, unterminated, reads, outputs;
static int provider(char *text, size_t size) {
    ++reads;
    assert(size == 192);
    if (length > 0 && (size_t)length < size) {
        memset(text, 'x', (size_t)length);
        text[length] = unterminated ? '!' : '\0';
    }
    return length;
}
static int capture(struct sysctl_req *req, const char *text, size_t size) {
    ++outputs;
    assert(!req->newptr && !unterminated && length > 0 && length < 192);
    assert(size == (size_t)length + 1 && text[length] == '\0');
    for (int i = 0; i < length; ++i) assert(text[i] == 'x');
    return req->copy_error;
}

#define SYSCTL_HANDLER_ARGS (void *oidp, void *arg1, int arg2, struct sysctl_req *req)
#define SYSCTL_OUT capture
#define BDE_DC
enum { OID_AUTO = -1, CTLTYPE_STRING = 2, CTLFLAG_RD = 4, CTLFLAG_WR = 8,
       CTLFLAG_RW = 12, CTLFLAG_LOCKED = 16 };
struct registration {
    const char *parent, *format, *description;
    int oid, flags;
    int (*handler) SYSCTL_HANDLER_ARGS;
};
#define SYSCTL_PROC(parent, oid, key, flags, ptr, arg, fn, fmt, desc) \
    static const struct registration key = {#parent, fmt, desc, oid, flags, fn}
#include "LoadSnapshot.inc"

static void check(struct sysctl_req *req, int expected, int calls, int copies) {
    reads = outputs = 0;
    assert(nxload.handler(NULL, NULL, 0, req) == expected);
    assert(reads == calls && outputs == copies);
}

int main(void) {
    assert(!strcmp(nxload.parent, "_kern") && nxload.oid == OID_AUTO);
    assert(nxload.flags == (CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED));
    assert(!strcmp(nxload.format, "A") && *nxload.description);
    assert(nxload.handler == nx_load_snapshot);
    struct sysctl_req read = {0};
    check(&read, ENOTSUP, 0, 0);
    // Writes must be rejected before checking or calling a provider.
    const size_t sizes[] = {0, 1, sizeof(int), 192, (size_t)-1};
    for (int present = 0; present <= 1; ++present) {
        nx_load_text = present ? provider : NULL;
        for (size_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
            struct sysctl_req write = {.newptr = "2", .newlen = sizes[i]};
            check(&write, EPERM, 0, 0);
        }
    }
    length = -EBUSY;
    check(&read, EBUSY, 1, 0);
    const int bad[] = {INT_MIN, -EIO, -1, 0, 192, 193, INT_MAX};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) {
        length = bad[i];
        check(&read, EOVERFLOW, 1, 0);
    }
    length = 191;
    unterminated = 1;
    check(&read, EOVERFLOW, 1, 0);
    unterminated = 0;
    check(&read, 0, 1, 1);
    length = 1;
    check(&read, 0, 1, 1);
    read.copy_error = EFAULT;
    check(&read, EFAULT, 1, 1);
    return 0;
}
"""


@unittest.skipUnless(CC, "a C11 compiler is required for the ADSP snapshot")
class LoadSnapshot(unittest.TestCase):
    def test_read_only_snapshot(self):
        source = (ROOT / "package/BootDiagExport.c").read_text(encoding="utf-8")
        start = source.index("static int nx_load_snapshot SYSCTL_HANDLER_ARGS")
        self.assertIn("extern int nx_load_text(char *, size_t) __attribute__((weak_import));", source[:start])
        registration = source.index("SYSCTL_PROC(", start)
        end = source.index(");", registration) + 2
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder = Path(tmp)
            (folder / "LoadSnapshot.inc").write_text(source[start:end] + "\n", encoding="utf-8")
            fixture = folder / "load.c"
            fixture.write_text(FIXTURE, encoding="utf-8")
            compiler = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
            exe = folder / ("load.exe" if os.name == "nt" else "load")
            subprocess.run([*compiler, "-std=c11", "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                            "-Wno-unknown-pragmas", "-Wno-unused-parameter", fixture, "-o", exe],
                           check=True, cwd=folder, env=dict(os.environ, TMP=tmp, TEMP=tmp))
            subprocess.run([exe], check=True, cwd=folder, timeout=10)
