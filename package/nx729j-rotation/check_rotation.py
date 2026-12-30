#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Verify the AIR module and compare its CPU execution with NxLandscape.h.

Requires llvmlite (LLVM 21+) and clang++, g++, or Zig. Use --half-codes DIR
with the GopFramebuffer checkout for the real linear/encoded tables. Without
it, the two independent synthetic LUTs require no checkout or network.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from llvmlite import binding as llvm

ROOT = Path(__file__).resolve().parent


def wrapper(name, convert):
    # Pass grid coordinates as scalars across the host ABI, constructing the
    # AIR uint2 inside LLVM so a host ABI cannot reinterpret the vector.
    declaration = "ptr %lut, " if convert else ""
    table = "%t = addrspacecast ptr %lut to ptr addrspace(1)" if convert else ""
    argument = "ptr addrspace(1) %t, " if convert else ""
    return f"""
define void @test_{name}(ptr %src, ptr %dst, {declaration}ptr %params, i32 %x, i32 %y) {{
  %s = addrspacecast ptr %src to ptr addrspace(1)
  %d = addrspacecast ptr %dst to ptr addrspace(1)
  {table}
  %p = addrspacecast ptr %params to ptr addrspace(2)
  %one = insertelement <2 x i32> poison, i32 %x, i32 0
  %gid = insertelement <2 x i32> %one, i32 %y, i32 1
  call void @nx729j_rotate_{"u8" if convert else name}(ptr addrspace(1) %s, ptr addrspace(1) %d,
                                 {argument}ptr addrspace(2) %p, <2 x i32> %gid)
  ret void
}}
"""


def host_object(adreno=None):
    if adreno is None:
        source = (ROOT / "scanout_rotate.ll").read_text(encoding="ascii")
    else:
        from stage_presenter import stage
        source = stage(adreno)["shaders/scanout_convert.ll"]
    air = llvm.parse_assembly(source)
    air.verify()
    serialized = air.as_bitcode()
    llvm.parse_bitcode(serialized).verify()
    print("Verified LLVM", llvm.llvm_version_info, "AIR bitcode bytes", len(serialized), flush=True)
    llvm.initialize_native_target()
    llvm.initialize_native_asmprinter()
    # The JIT default emits ELF even on Windows. Produce a normal host object.
    target = llvm.Target.from_default_triple().create_target_machine(reloc="pic", codemodel="default")
    host = llvm.parse_assembly(source + wrapper("bgra", False) + wrapper("convert", True))
    host.triple = llvm.get_default_triple()
    host.data_layout = str(target.target_data)
    host.verify()
    return target.emit_object(host)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--half-codes", type=Path, metavar="DIR")
    parser.add_argument("--adreno", type=Path, help="check the combined AIR module using pinned AdrenoMetal sources")
    args = parser.parse_args()
    cxx = os.getenv("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")
    if not cxx:
        parser.error("set CXX to a C++17 compiler or zig")
    command = [cxx, "cc"] if Path(cxx).stem == "zig" else [cxx]
    command += ["-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                "-fno-exceptions", "-fno-rtti", "-fno-strict-aliasing"]
    if args.half_codes:
        command += ["-DNX_REAL_HALF_CODES", "-I", args.half_codes.resolve(strict=True)]
    print("Half-code tables", args.half_codes or "synthetic", flush=True)
    with tempfile.TemporaryDirectory(prefix="nx-rotation-", dir=ROOT.parents[1] if os.name == "nt" else None) as tmp:
        env = dict(os.environ, TEMP=tmp, TMP=tmp, TMPDIR=tmp)
        obj = Path(tmp) / "rotation.o"
        obj.write_bytes(host_object(args.adreno))
        exe = Path(tmp) / ("rotation.exe" if os.name == "nt" else "rotation")
        subprocess.run([*command, ROOT / "rotation_host.cpp", obj, "-o", exe],
                       check=True, cwd=tmp, env=env, timeout=120)
        subprocess.run([exe], check=True, cwd=tmp, env=env, timeout=30)


if __name__ == "__main__":
    main()
