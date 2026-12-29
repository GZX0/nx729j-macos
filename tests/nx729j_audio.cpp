#include <assert.h>
#include <stdint.h>
#include <string.h>

static const char *bad;
static bool PE_parse_boot_arg_str(const char *key, char *out, unsigned size) {
    assert(size >= 3);
    if (bad && !strcmp(key, bad)) { memcpy(out, "00", 3); return true; }
    out[0] = !strcmp(key, "nx-panel") ? '4' : !strcmp(key, "wifi") ? '5' :
        !strcmp(key, "buttons") || !strcmp(key, "nx-touch") ? '2' :
        !strcmp(key, "nx-wcn-power") || !strcmp(key, "nx-dma") || !strcmp(key, "native-ufs-root") ? '1' : '0';
    return true;
}
#include "../package/NxAudio.h"

static unsigned cfg[] = {0x241, 0x200, 0, 0x283, 0x081};
static unsigned io[] = {2, 1, 3, 3, 2};
static unsigned opened, inputs, checks, stop, change, transfers;
static bool busy() { return ++checks == stop; }
struct Mock {
    unsigned i, reads = 0, samples = 0;
    bool open(uint64_t pa) {
        constexpr unsigned addresses[] = {0xf16c000,0xf179000,0xf17a000,0xf17b000,0xf17c000};
        i = opened++;
        assert(i < 5 && pa == addresses[i]);
        return change != 4 || i != 2;
    }
    unsigned read(unsigned off) {
        ++transfers;
        if (off == 0) {
            ++reads;
            if (i == 1 && ((change == 1 && reads == 2) || (change == 2 && reads > 2))) return cfg[i] ^ 1;
            return cfg[i];
        }
        assert(off == 4);
        inputs |= 1u << i;
        ++samples;
        return io[i] ^ (change == 3 && i == 4 && samples == 2 ? 1u : 0u);
    }
};

int main() {
    using nx_audio::status;
    char buf[128];
    auto run = [&](unsigned n = sizeof buf) {
        opened = inputs = checks = transfers = 0;
        buf[0] = '!';
        int rc = status<Mock>(buf, n, busy);
        if (rc < 0) assert(!buf[0]);
        else { assert(rc == int(strlen(buf))); puts(buf); }
        return rc;
    };
    assert(status<Mock>(nullptr, 8, busy) == -EINVAL);
    assert(status<Mock>(buf, sizeof buf, nullptr) == -EINVAL);
    assert(run(1) == -EINVAL && !opened);
    assert(run(16) == -EOVERFLOW);
    const char *wrong[] = {"nx-panel","nx-touch","adsp","audio","cam","platform-sleep"};
    for (auto key : wrong) { bad = key; assert(run() == -ENOTSUP && !opened); }
    bad = nullptr;
    stop = 1; assert(run() == -EBUSY && !opened);
    for (stop=2; stop<=37; ++stop) {
        assert(run()==-EBUSY && opened==(stop<=6 ? stop-2 : 5));
        assert(transfers==(stop<=6 ? 0 : stop-7));
    }
    stop = 0; assert(run() > 0 && inputs == 31);
    assert(!strcmp(buf, "AUDIO st=stable cfg=241/200/000/283/081 level=1/0/1/1/0 applied=0"));
    for (change = 1; change <= 3; ++change) {
        assert(run() > 0 && !strcmp(buf, "AUDIO st=changed applied=0"));
        assert(transfers==(change==1?6u:change==2?25u:17u));
    }
    assert(run() == -EIO && !inputs);
    change = 0;
    cfg[0] = 0; cfg[1] = 0x204; cfg[2] = 0x200; cfg[3] = 0x600;
    assert(run() > 0 && inputs == 16 && strstr(buf, "st=config") && strstr(buf, "level=na/na/na/na/0"));
    cfg[0] = 0x1000 | 0x200; cfg[1] = 0x800 | 0x200; cfg[2] = 0x80000000;
    cfg[3] = 0x1800 | 0x200; cfg[4] = 0x3803;
    assert(run() > 0 && inputs == 24 && strstr(buf, "st=config cfg=1200/a00/80000000/1a00/3803 level=na/na/na/1/0"));
    for (unsigned pull = 0; pull < 3; ++pull) {
        cfg[3] = 0x2200 | pull; cfg[4] = 0x3800 | pull;
        assert(run() > 0 && !inputs && strstr(buf, "level=na/na/na/na/na"));
    }
    cfg[3] = 0x2203; cfg[4] = 0x3803;
    assert(run() > 0 && inputs == 24);
    cfg[0] = ~0u; assert(run() == -EIO);
    cfg[0] = 0x200; io[0] = ~0u; assert(run() == -EIO);
}
