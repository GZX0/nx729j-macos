"""Compile the NX729J Data addon reader with VFS and digest fixtures."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("zig")

HOST = r"""
#include <assert.h>
#include <errno.h>
#include <string.h>
#include "WifiFirmware.h"
#include "NxWifiStorage.h"
#ifndef EFTYPE
#define EFTYPE 79
#endif
#ifndef EAUTH
#define EAUTH 80
#endif
enum { REG_OFFSET = 2407648, REG_SIZE = 24310 };
static uint8_t file[6090817], copy[REG_SIZE];
static const char *requested, *source;
static const uint8_t *sha;
static size_t length;
static int calls, hashes, corrupt, unavailable, fail_copy, held, copied;

int sheng_wifi_firmware_read(const char *name, uint8_t **data, size_t *size) {
    assert(source && !strcmp(name, source) && !held && !copied);
    ++calls;
    if (unavailable) return EAGAIN;
    *data = file;
    *size = length;
    held = 1;
    return 0;
}
static void *IOMallocData(size_t size) {
    assert(held && !copied && size == REG_SIZE);
    if (fail_copy) return NULL;
    copied = 1;
    return copy;
}
static void IOFreeData(void *data, size_t size) {
    if (data == file) {
        assert(held && size == length);
        held = 0;
    } else {
        assert(data == copy && copied && size == REG_SIZE);
        copied = 0;
    }
}

typedef struct { const uint8_t *value; } SHA256_CTX;
static void SHA256_Init(SHA256_CTX *ctx) { ctx->value = NULL; }
static void SHA256_Update(SHA256_CTX *ctx, const uint8_t *input, size_t bytes) {
    assert(held && !ctx->value);
    if (!hashes++) {
        assert(input == file && bytes == length);
        ctx->value = sha;
    } else {
        assert(hashes == 2 && !strcmp(source, "board-2.bin"));
        assert(input == file + REG_OFFSET && bytes == REG_SIZE);
        ctx->value = reg_sha;
    }
}
static void SHA256_Final(uint8_t *out, SHA256_CTX *ctx) {
    memcpy(out, ctx->value, 32);
    if (corrupt == hashes) out[31] ^= 1;
}
"""

CHECKS = r"""
static void check(int expected, int count) {
    size_t size = 42;
    uint8_t *data = file;
    hashes = calls = 0;
    assert(nx_wifi_linux_read(requested, &data, &size) == expected);
    assert(calls == (source != NULL) && hashes == count);
    if (expected) assert(!data && !size);
    else {
        if (!strcmp(requested, "regdb.bin")) {
            assert(!held && data == copy && size == REG_SIZE && !memcmp(data, file + REG_OFFSET, REG_SIZE));
        } else assert(data == file && size == length);
        IOFreeData(data, size);
    }
    assert(!held && !copied);
}
static void exercise(const char *name, const char *path, size_t bytes, const uint8_t *digest) {
    requested = name;
    source = path;
    length = bytes;
    sha = digest;
    unavailable = 1;
    check(EAGAIN, 0);
    unavailable = 0;
    length--;
    check(EFTYPE, 0);
    length += 2;
    check(EFTYPE, 0);
    length--;
    corrupt = 1;
    check(EAUTH, 1);
    corrupt = 0;
    if (!strcmp(name, "regdb.bin")) {
        corrupt = 2;
        check(EAUTH, 2);
        corrupt = 0;
        fail_copy = 1;
        check(ENOMEM, 2);
        fail_copy = 0;
        for (size_t i = 0; i < REG_SIZE; ++i) file[REG_OFFSET + i] = (uint8_t)(i + 1);
        check(0, 2);
    } else check(0, 1);
}
int main(void) {
    const char *invalid[] = {"board-2.bin", "amss2.bin", "join.txt", "../board.bin", "M3.BIN", ""};
    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; ++i) {
        requested = invalid[i];
        check(ENOENT, 0);
    }
    requested = NULL;
    check(EINVAL, 0);
    size_t size = 1;
    uint8_t *data = file;
    assert(nx_wifi_linux_read("amss.bin", NULL, &size) == EINVAL && !size);
    assert(nx_wifi_linux_read("amss.bin", &data, NULL) == EINVAL && !data);
"""


@unittest.skipUnless(CC, "requires a C11 compiler")
class WifiLinux(unittest.TestCase):
    def test_manifest_and_ownership(self):
        pkg = ROOT / "package"
        files = json.loads((ROOT / "firmware/wcn7850/manifest.json").read_text())["files"]
        source = (pkg / "NxWifiLinux.c").read_text(encoding="utf-8")
        body = source[source.index("static int nx_wifi_digest_matches"):source.rindex("#endif")]
        reg = "ada3f31b2e57af3e7a9afd3eab7b26a8067a0132cbad3212e02bb3f1f218c459"
        def digest(hex_string):
            return "{" + ",".join(map(str, bytes.fromhex(hex_string))) + "}"
        test = f"static const unsigned char reg_sha[32] = {digest(reg)};\n" + HOST + body + CHECKS
        for name in ("amss.bin", "board.bin", "m3.bin", "regdb.bin"):
            path = "board-2.bin" if name == "regdb.bin" else name
            item = files[path]
            test += (f'    exercise("{name}", "{path}", {item["bytes"]}, '
                     f'(const uint8_t[32]){digest(item["sha256"])});\n')
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder = Path(tmp)
            (folder / "host.c").write_text(test + "    return 0;\n}\n", encoding="utf-8")
            compiler = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
            exe = folder / ("test.exe" if os.name == "nt" else "test")
            subprocess.run([*compiler, "-std=c11", "-DNX729J_WCN=1", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                            "-I", pkg, "host.c", "-o", exe], cwd=folder, check=True,
                           env=dict(os.environ, TMP=tmp, TEMP=tmp))
            subprocess.run([exe], check=True, cwd=folder, timeout=10)


if __name__ == "__main__":
    unittest.main()
