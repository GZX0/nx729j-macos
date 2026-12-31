#!/usr/bin/env python3
"""Build one NX729J Metal desktop from R5, the staged kernel and its signed worker.

Use R5 WORKER OUTPUT --kernel STAGE --kernel-sha256 HASH --worker-sha256 HASH.
The original CPU_IMAGE WORKER OUTPUT --cpu-sha256 HASH --worker-sha256 HASH
mode remains available for existing, separately verified images.
"""
import argparse
from pathlib import Path
import plistlib
import runpy
import struct
import tomllib
import zlib

wifi = runpy.run_path(str(Path(__file__).with_name("nx729j-wifi-image.py")))
require, sha, repack = (wifi[k] for k in ("require", "sha", "repack"))
LABEL = "org.unixnu.nx729j.rotate"
BINARY = "bin/nx729j-rotate"
JOB = "Library/LaunchDaemons/" + LABEL + ".plist"
MENUS = {
    "d5c614812f067cf575f51e6433751f18bcfcdff73da9c39621fc5a697d7b9efa": True,
    "09c49487404ec097ae885b517513480ce29a4567cd4bb5c180c3279231c95a4b": False,
}
PREFERRED_MENU_SHA = "1978f40ba07e41c3c803a7189446d7a23fe1e95d04905f79da5203d2478962e1"
REQUIRED = (b"_nx_rotation_offer\0", b"_nx_rotation_withdraw\0", b"_nx_legacy_rotation_done\0",
            b"_nx_legacy_rotation_enabled\0", b"_nx_rotation_text\0", b"_sysctl__kern_nxrot\0",
            b"_nx_legacy_blit\0", b"_native_adreno_fences_detail\0", b"NX729JRotationABI\0", b"-nxr\0")


def client_check(worker, expected):
    # codesign --verify --strict and lipo run on the builder. Pin that exact
    # file here, not just a token inside an unsigned, truncated or fat binary.
    require(16384 <= len(worker) <= 2 << 20 and sha(worker) == expected, "worker digest or length")
    magic, cpu, subtype, kind, count, size = struct.unpack_from("<6I", worker)
    require((magic,cpu,subtype,kind) == (0xfeedfacf,0x100000c,0,2) and
            0 < count <= 512 and 32 + size <= len(worker), "expected a thin arm64 executable")
    pos = 32
    sig = None
    for _ in range(count):
        op, length = struct.unpack_from("<II",worker,pos)
        require(length >= 8 and not (length & 7) and pos+length <= 32+size, "bad Mach-O command")
        if op == 0x1d:
            require(length == 16 and sig is None, "bad code signature command")
            sig = struct.unpack_from("<II",worker,pos+8)
        pos += length
    require(pos == 32+size and sig and sig[0] >= pos and sum(sig) <= len(worker) and
            worker[sig[0]:sig[0]+4] == b"\xfa\xde\x0c\xc0" and
            LABEL.encode()+b"\0" in worker[sig[0]:sum(sig)], "missing worker signature or identifier")
    require(all(k in worker[:sig[0]] for k in (b"NX729JRotationABI",b"nx729j_rotate_bgra",
            b"nx729j_rotate_u8",b"_IOConnectCallStructMethod",b"_IOConnectMapMemory64",
            b"_MTLCreateSystemDefaultDevice")), "worker lacks desktop transport or kernels")


def service():
    # No KeepAlive loop. A fault leaves the existing CPU fallback running
    # until an administrator restarts the job or the device reboots.
    return plistlib.dumps(dict(Label=LABEL, ProgramArguments=["/private/var/ngpu/"+BINARY],
                          RunAtLoad=True, KeepAlive=False, UserName="root", ProcessType="Interactive",
                          Umask=0o77, ExitTimeOut=5))


def entries(blob):
    magic, count, reserved, size = struct.unpack_from("<8sIIQ",blob)
    require(magic==b"NGPUADD2" and not reserved and 0<count<=512 and size==len(blob), "bad NGPUADD2")
    pos = 24
    records = {}
    for _ in range(count):
        length, mode, total, compressed = struct.unpack_from("<IIQQ",blob,pos)
        pos += 24
        require(1 < length <= 160 and pos+length <= size and blob[pos+length-1]==0, "bad addon name")
        name = blob[pos:pos+length-1].decode("utf8")
        require(name not in records and "\0" not in name and name and not name.startswith("/") and
                ".." not in name.split("/"), "duplicate or unsafe addon entry")
        pos += (length+7)&~7
        require(compressed>0 and pos+compressed<=size, "truncated addon")
        records[name] = (mode,total,pos,compressed)
        pos += (compressed+7)&~7
    require(pos==size, "trailing addon bytes")
    return records


def append_files(original,worker):
    require(sha(original)==wifi["R5_ADDON_SHA"], "unexpected R5 addon")
    records=entries(original)
    require(len(records)==374 and not {JOB,BINARY}.intersection(records), "unexpected file set")
    result=bytearray(original)
    files={BINARY:(0o755,worker), JOB:(0o644,service())}
    for name,(mode,data) in files.items():
        key=name.encode("ascii")+b"\0"
        zipped=zlib.compress(data,9)
        result+=struct.pack("<IIQQ",len(key),mode,len(data),len(zipped))
        result+=key+bytes(-len(key)%8)+zipped+bytes(-len(zipped)%8)
    struct.pack_into("<IIQ",result,8,len(records)+2,0,len(result))
    after=entries(result)
    require(result[24:len(original)]==original[24:] and set(after)==set(records)|set(files), "R5 contents changed")
    for name,(mode,data) in files.items():
        perm,size,start,n=after[name]
        require((perm,size)==(mode,len(data)) and zlib.decompress(result[start:start+n])==data, "bad worker payload")
    return result


def enable(menu,kernel):
    digest=sha(menu)
    require(digest in MENUS, "unexpected CPU profile")
    require(all(key in kernel for key in REQUIRED), "kernel lacks NX rotation v1")
    require("-nxr" not in wifi["boot_values"](wifi["xnu_defaults"](kernel)), "rotation enabled by default")
    cfg=tomllib.loads(menu.decode("ascii"))
    desktop,off=cfg["entry"]
    args=desktop["args"]
    require({"nx-panel=4","fb-gpu=0","gpu-metal=1","gpu-addon=1","dpu-scanout=0","nx-bl=1",
             "nx-touch=2","offline-legacy-phase=4","offline-legacy-unit-scale=2","data-persist=2"} <= set(args.split())
            and off["action"]=="shutdown" and "-nxr" not in args, "unrecognized display")
    require(len(args)+5<=1000 and menu.count(args.encode())==1, "no space for NX switch")
    desktop["args"]+=" -nxr"
    new=menu.replace(args.encode(),desktop["args"].encode())
    require(tomllib.loads(new.decode("ascii"))==cfg and len(new)<=wifi["CLUSTER"], "unexpected menu edit")
    wifi["check_daily_defaults"](kernel,new,online=MENUS[digest])
    return new


def read_client(executable, worker_digest):
    require(executable.stat().st_size<=2<<20, "oversize worker")
    worker=executable.read_bytes()
    client_check(worker,worker_digest)
    return worker


def build_preferred(source, kernel_file, executable, output=None, *, kernel_sha256, worker_sha256):
    """Return the final SHA256. Omit output for an entirely in-memory round trip."""
    require(output is None or not output.exists(), "output already exists")
    worker = read_client(executable, worker_sha256)

    def pair(menu, kernel, original):
        require(MENUS.get(sha(menu)) is True, "expected the online R5 desktop")
        enabled = enable(menu, kernel)
        require(sha(enabled) == PREFERRED_MENU_SHA, "unexpected preferred menu or boot arguments")
        return enabled, append_files(original, worker)

    return wifi["build"](source, kernel_file, output, kernel_sha256=kernel_sha256, battery="online",
                         native_hidpi=True, ssh_on_boot=True, simple_menu=True, keystore=True,
                         screen_settings=True, control_center=True, preferred_rotation=pair)


def pack(base,base_digest,executable,worker_digest,output):
    require(not output.exists(), "output already exists")
    worker=read_client(executable, worker_digest)
    require(base.stat().st_size<=wifi["check"]["BOOT_LIMIT"] and sha(base.read_bytes())==base_digest,
            "unverified CPU image")
    header,arm,dtb=repack["read_image"](base,base_digest)
    prefix=arm[:repack["PREFIX"]]
    raw=wifi["unpack"](arm[len(prefix):])
    del arm
    links=wifi["tables"](raw)
    fixed=wifi["fixed_payloads"](raw,links)
    kc,kernel=wifi["read_file"](raw,links,wifi["KERNEL"])
    ac,adt=wifi["read_file"](raw,links,wifi["ADT"])
    require(sha(adt)==wifi["WLAN_ADT_SHA"], "unexpected panel tree")
    mc,old=wifi["read_file"](raw,links,wifi["MENU"])
    menu=enable(old,kernel)
    gc,original=wifi["read_file"](raw,links,wifi["ADDON"])
    addon=append_files(original,worker)
    free=links[2:].count(0)
    updated=wifi["replace_file"](raw,links,wifi["ADDON"],gc,addon)
    require(wifi["replace_file"](raw,links,wifi["MENU"],mc,menu)==mc and
            free+len(gc)-len(updated)==links[2:].count(0), "unexpected allocation")
    expected=sha(raw)
    image=wifi["encode"](header,prefix,dtb,raw)
    del raw
    stream=zlib.decompressobj(31)
    arm=stream.decompress(image[4096:4096+struct.unpack_from("<I",image,8)[0]])
    require(stream.eof and stream.unused_data==dtb and arm[:16]==prefix[:16] and arm[24:len(prefix)]==prefix[24:]
            and image[:8]==header[:8] and image[12:4096]==header[12:], "boot transport changed")
    raw=wifi["unpack"](arm[len(prefix):])
    require(sha(raw)==expected, "EFI readback")
    links=wifi["tables"](raw)
    for name,cells,data in (("MENU",mc,menu),("KERNEL",kc,kernel),("ADT",ac,adt),("ADDON",updated,addon)):
        require(wifi["read_file"](raw,links,wifi[name])==(cells,data), "readback "+name)
    for entry,(cells,digest) in fixed.items():
        if entry!=wifi["ADDON"]:
            after,data=wifi["read_file"](raw,links,entry)
            require(after==cells and sha(data)==digest, "trust, seed or root policy changed")
    with output.open("xb") as f:
        f.write(image)
    require(sha(output.read_bytes())==sha(image),"disk readback")
    print("GPU image",output.name,"bytes",len(image),"SHA256",sha(image))
    print("verified addon",sha(addon),"kernel",sha(kernel),"menu",sha(menu))


def main(argv=None):
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source",type=Path,help="pinned R5 base or previously verified CPU image")
    parser.add_argument("worker",type=Path)
    parser.add_argument("output",type=Path)
    mode=parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--cpu-sha256",help="digest of an existing desktop image")
    mode.add_argument("--kernel",type=Path,help="pair this staged kernel with the original R5 in one pass")
    parser.add_argument("--kernel-sha256",help="required with --kernel")
    parser.add_argument("--worker-sha256",required=True)
    args=parser.parse_args(argv)
    if (args.kernel is None) != (args.kernel_sha256 is None):
        parser.error("--kernel and --kernel-sha256 must be supplied together")
    if args.kernel is not None:
        return build_preferred(args.source, args.kernel, args.worker, args.output,
                               kernel_sha256=args.kernel_sha256, worker_sha256=args.worker_sha256)
    return pack(args.source,args.cpu_sha256,args.worker,args.worker_sha256,args.output)


if __name__=="__main__":
    main()
