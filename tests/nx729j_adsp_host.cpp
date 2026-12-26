// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the loader's region checks and source selection without kernel I/O.
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "FatVolume.h"
#include "NxAdspLayout.h"

// The test runner copies openFirmware from the probe. Only the legacy fallback
// directory succeeds here, so an accidental cross-device fallback is visible.
struct Image {};
static unsigned modemVisits, directoryVisits;
static int openPair(Image &, Image &, const char *source, char *, size_t) {
    if (!strcmp(source, "modem:")) { ++modemVisits; return ENOENT; }
    ++directoryVisits;
    return 0;
}
static void IOSleep(unsigned) {}
#include "NxAdspSources.inc"

static void sources() {
    Image dtb, adsp;
    char path[112] = {};
    const int rc = openFirmware(dtb, adsp, path, sizeof path, nullptr);
#if NX729J_ADSP
    assert(rc == ENOENT && modemVisits && !directoryVisits);
    modemVisits = 0;
    assert(openFirmware(dtb, adsp, path, sizeof path, "/other/board") == EINVAL);
    assert(!modemVisits && !directoryVisits);
    assert(openFirmware(dtb, adsp, path, sizeof path, "modem:") == ENOENT);
    assert(modemVisits && !directoryVisits);
#else
    assert(rc == 0 && modemVisits == 1 && directoryVisits == 1);
    assert(openFirmware(dtb, adsp, path, sizeof path, "/explicit") == 0);
    assert(modemVisits == 1 && directoryVisits == 2);
#endif
}

static void bounds() {
    using namespace nx_adsp;
    QcomMdtImage image = {};
    image.count = 3;
    image.file_size = 16;
    image.relocatable = 1;
    image.min_address = 0x80000000;
    image.max_address = image.min_address + dsp.size;
    image.segment[1] = {0, 16, 0x1000, image.min_address, 0, 1};
    image.segment[2] = {0, 0, 0x1000, image.max_address - 0x1000, 0, 1};
    assert(fits(image, dsp));
    // A last BSS segment one byte into the old sheng-only tail.
    ++image.segment[2].memory_size;
    ++image.max_address;
    assert(!fits(image, dsp));
    assert(fits(image, {dsp.base, 0x4680000}));
    --image.segment[2].memory_size;
    --image.max_address;
    image.file_size = 15;
    assert(!fits(image, dsp));
    image.file_size = 16;
    // The unrounded length fits. PAS rounds the end past the reservation.
    ++image.min_address;
    ++image.max_address;
    ++image.segment[1].address;
    ++image.segment[2].address;
    assert(!fits(image, dsp));
    image.count = 2;
    image.max_address = UINT64_MAX;
    image.min_address = UINT64_MAX - 0x1000;
    image.segment[1].address = image.min_address;
    assert(!fits(image, dsp));

    image.relocatable = 0;
    image.min_address = dtb.base;
    image.max_address = dtb.base + dtb.size;
    image.segment[1].address = dtb.base;
    image.segment[1].memory_size = dtb.size;
    assert(fits(image, dtb));
    assert(!fits(image, dsp));
    --image.segment[1].address;
    assert(!fits(image, dtb));
    image.segment[1].address = dtb.base;
    ++image.segment[1].memory_size;
    assert(!fits(image, dtb));
    image.segment[1].load = 0;
    assert(!fits(image, dtb));
    image.count = QCOM_MDT_MAX_SEGMENTS + 1;
    assert(!fits(image, dtb));
}

// Optional local modem.img. Read the split firmware through the same FAT and
// MDT cores used on the device. No firmware files are extracted or bundled.
struct Split {
    FatVolume *volume;
    FatFile parts[QCOM_MDT_MAX_SEGMENTS];
    QcomMdtSplit layout;
};
static int readFile(void *context, uint64_t at, void *to, size_t size) {
    FILE *f = static_cast<FILE *>(context);
    return fseek(f, static_cast<long>(at), SEEK_SET) || fread(to, 1, size, f) != size;
}
static int readPiece(void *context, unsigned piece, uint64_t at, void *to, size_t size) {
    auto *s = static_cast<Split *>(context);
    return fat_read(s->volume, &s->parts[piece], at, to, size);
}
static int readImage(void *context, uint64_t at, void *to, size_t size) {
    auto *s = static_cast<Split *>(context);
    return qcom_mdt_split_read(&s->layout, readPiece, s, at, to, size);
}
static void verify(FatVolume &volume, const char *name, nx_adsp::Region region) {
    Split s = {};
    s.volume = &volume;
    char path[48];
    uint8_t headers[65536];
    snprintf(path, sizeof path, "image/%s.b00", name);
    assert(!fat_open(&volume, path, &s.parts[0]));
    assert(s.parts[0].size <= sizeof headers);
    assert(!fat_read(&volume, &s.parts[0], 0, headers, s.parts[0].size));
    assert(!qcom_mdt_split(&s.layout, headers, s.parts[0].size));
    for (unsigned i = 0; i < s.layout.count; ++i) {
        if (!s.layout.piece[i].size) continue;
        snprintf(path, sizeof path, "image/%s.b%02u", name, i);
        assert(!fat_open(&volume, path, &s.parts[i]));
        assert(s.parts[i].size >= s.layout.piece[i].size);
    }
    QcomMdtImage image = {};
    assert(!qcom_mdt_parse(&image, s.layout.size, readImage, &s));
    assert(nx_adsp::fits(image, region));
    assert(!nx_adsp::inspect(image, region, readImage, &s));
    unsigned loads = 0;
    for (unsigned i = 0; i < image.count; ++i) loads += image.segment[i].load;
    printf("%s headers=%u loads=%u relocatable=%u span=0x%llx\n", name, image.count, loads,
           unsigned(image.relocatable), static_cast<unsigned long long>(qcom_mdt_span(&image)));
}
int main(int argc, char **argv) {
    sources();
    bounds();
    if (argc == 2) {
        FILE *f = fopen(argv[1], "rb");
        assert(f && !fseek(f, 0, SEEK_END));
        const long size = ftell(f);
        FatVolume volume = {};
        assert(size > 0 && !fat_mount(&volume, size, readFile, f));
        verify(volume, "adsp_dtb", nx_adsp::dtb);
        verify(volume, "adsp", nx_adsp::dsp);
        fclose(f);
    }
}
