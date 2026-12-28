"""Test the board-only ath12k refill edit and the resulting DMA span."""
import ast
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
from types import SimpleNamespace
import unittest


ROOT = Path(__file__).resolve().parents[1]
MODULE = ROOT / "drivers/Ath12kWifi"
SCRIPT = ROOT / "scripts/build-ath12k-wifi.py"
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")

# Run only the pure transform and the source selection loop. The script's
# top level also fetches sources, runs xcrun, and links kernel objects.
TREE = ast.parse(SCRIPT.read_text(encoding="utf-8"))
FN, = [n for n in TREE.body if isinstance(n, ast.FunctionDef) and n.name == "nx729j_rx_align"]
LOOP, = [n for n in TREE.body if isinstance(n, ast.For) and isinstance(n.target, ast.Name)
         and n.target.id == "line"]
TRANSFORM = {}
exec(compile(ast.Module([FN], []), str(SCRIPT), "exec"), TRANSFORM)
align = TRANSFORM[FN.name]


# Allocation through DMA mapping as in Linux 458c6079fc1d, dp_rx.c:112-126.
REFILL = """\
int ath12k_dp_rx_bufs_replenish(struct ath12k_dp *dp, unsigned count)
{
    struct sk_buff *skb;
    while (count--) {
		skb = dev_alloc_skb(DP_RX_BUFFER_SIZE +
				    DP_RX_BUFFER_ALIGN_SIZE);
		if (!skb)
			break;

		if (!IS_ALIGNED((unsigned long)skb->data,
				DP_RX_BUFFER_ALIGN_SIZE)) {
			skb_pull(skb,
				 PTR_ALIGN(skb->data, DP_RX_BUFFER_ALIGN_SIZE) -
				 skb->data);
		}

		paddr = dma_map_single(dp->dev, skb->data,
				       skb->len + skb_tailroom(skb),
				       DMA_FROM_DEVICE);
    }
    return 0;
}
"""


def definitions(path, *prefixes):
    lines = (MODULE / path).read_text(encoding="utf-8").splitlines()
    return "\n".join(next(line for line in lines if line.startswith(p)) for p in prefixes)


class RxAlign(unittest.TestCase):
    def test_exact_target(self):
        other = "void consume(void) { skb_pull(skb, 14); }\n"
        self.assertEqual(align(REFILL + other), REFILL.replace("skb_pull(", "skb_reserve(") + other)
        for changed in (REFILL * 2, align(REFILL), REFILL.replace("DMA_FROM_DEVICE", "DMA_TO_DEVICE"),
                        REFILL.replace("skb_tailroom(skb)", "2048"),
                        REFILL.replace("dev_alloc_skb", "alloc_skb"),
                        REFILL.replace("    while", "}\nvoid other(void) {\n    while")):
            with self.assertRaises(ValueError):
                align(changed)

    def test_private_copy(self):
        with tempfile.TemporaryDirectory() as tmp:
            module = Path(tmp)
            (module / "tools").mkdir()
            (module / "tools/sources.txt").write_text("ath12k:dp_rx.c\nath12k:wifi7/dp_rx.c\n")
            src = module / "out/ath12k-src/dp_rx.c"
            src.parent.mkdir(parents=True)
            src.write_text(REFILL)
            sibling = src.with_name("wifi7") / src.name
            out = module / "board"
            out.mkdir()
            for args in ([], ["--nx729j"]):
                jobs = []
                env = dict(TRANSFORM, sys=SimpleNamespace(argv=["script", "mod", "out", *args]),
                           trees={"ath12k": []}, module=module, out=out, jobs=jobs)
                exec(compile(ast.Module([LOOP], []), str(SCRIPT), "exec"), env)
                selected = out / "nx729j/dp_rx.c" if args else src
                self.assertEqual([job[0] for job in jobs], [selected, sibling])
                self.assertEqual(selected.read_text(), align(REFILL) if args else REFILL)
                self.assertEqual(src.read_text(), REFILL)

    @unittest.skipUnless(CXX and (MODULE / "shim/include/lx_skb.h").is_file(),
                         "requires C++17 and the Ath12kWifi checkout")
    def test_empty_skb_dma_offsets(self):
        # Compile the real shim operations and board address calculation.
        # On LLP64 the Linux LP64 pointer casts need a pointer-sized type.
        probe = (ROOT / "package/WifiProbe.cpp").read_text(encoding="utf-8")
        start = probe.index("uint64_t pDmaMap(")
        dma_map = probe[start:probe.index("\n}", start) + 2]
        code = """
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
using u32 = uint32_t;
using gfp_t = unsigned;
enum { DP_RX_BUFFER_SIZE = 2048, DP_RX_BUFFER_ALIGN_SIZE = 128, DMA_FROM_DEVICE = 1 };
struct ath12k_dp { int dev; };
struct sk_buff { uint8_t *data, *tail, *end; u32 len; };
alignas(128) static uint8_t pool[2560 + 64];
static struct { uint8_t *va; uint64_t iova; size_t bytes; } gArena = {pool, 0xa0000000, sizeof pool};
static sk_buff s;
static unsigned offset, capacity;
static uint64_t paddr;
static sk_buff *alloc_skb(unsigned size, gfp_t) {
    assert(size == 2208 && size <= capacity);
    uint8_t *p = pool + offset;
    s = {p, p, p + capacity, 0};
    return &s;
}
""" + dma_map + """
static uint64_t lx_dma_map(int, void *p, size_t n, int dir) {
    assert(dir == DMA_FROM_DEVICE && n >= 2048 && (uint8_t *)p + n == s.end);
    return pDmaMap(p, n, dir);
}
""" + "\n".join([
            definitions("shim/include/lx.h", "#define ALIGN(", "#define IS_ALIGNED("),
            definitions("shim/include/lx_pci.h", "#define PTR_ALIGN("),
            definitions("shim/include/lx_skb.h", "#define dev_alloc_skb(", "static inline u32 skb_tailroom(",
                        "static inline void skb_reserve(", "static inline void *skb_pull("),
            definitions("shim/include/lx_os.h", "#define dma_map_single("),
            definitions("src/nw_net.c", "struct sk_buff *__dev_alloc_skb("),
            REFILL.replace("ath12k_dp_rx_bufs_replenish", "unpatched"),
            align(REFILL),
        ]) + """
int main() {
    ath12k_dp dp{};
    const unsigned sizes[] = {2208, 2560};
    for (unsigned size : sizes) {
        capacity = size;
        for (offset = 0; offset <= 64; offset += 64) {
            unpatched(&dp, 1);
            assert(paddr == gArena.iova + offset + 32);
            ath12k_dp_rx_bufs_replenish(&dp, 1);
            assert(paddr == gArena.iova + 128 && s.data == pool + 128);
            assert(!s.len && s.tail == s.data && skb_tailroom(&s) >= DP_RX_BUFFER_SIZE);
        }
    }
}
"""
        if os.name == "nt":
            code = code.replace("(unsigned long)", "(uintptr_t)")
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            src = Path(tmp) / "rx.cpp"
            src.write_text(code, encoding="utf-8")
            exe = src.with_suffix(".exe" if os.name == "nt" else "")
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            subprocess.run([*compiler, "-std=gnu++17", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            "-UNDEBUG", "-Wall", "-Wextra", "-Werror", src, "-o", exe],
                           cwd=tmp, env=dict(os.environ, TMP=tmp, TEMP=tmp), check=True)
            subprocess.run([exe], cwd=tmp, check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
