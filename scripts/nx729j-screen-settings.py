#!/usr/bin/env python3
"""Prepare an NX729J-only copy for the device-wide idle display policy."""
import hashlib
from pathlib import Path
import sys
import tempfile

# AppleKeyStoreState at f08daaacce161c5eb462c5fc29fc3aded248e1a9.
PIN = "bfadcd9eeffbc5dbcb89e123fcf80d54edeb8725"


def prepare(data):
    data = data.replace(b"\r\n", b"\n")
    obj = b"blob %d\0" % len(data) + data
    if hashlib.sha1(obj).hexdigest() != PIN:
        raise ValueError("review the new AppleKeyStoreState configuration API first")
    return adapt(data.decode("utf-8"))


def adapt(text):
    # Sample once: a concurrent update must never change the DER length
    # between sizing the output and encoding its value.
    edits = [
        ('extern "C" size_t native_aks_encode_config(',
         'extern "C" uint32_t nx_screen_seconds(void);\n'
         'extern "C" bool nx_screen_idle_delay(uint32_t, uint64_t);\n'
         'extern "C" IOReturn nx_screen_configure(const uint64_t *, uint32_t, uint32_t);\n'
         'extern "C" size_t native_aks_encode_config('),
        ('    size_t total = entrySize("etp", 172800)',
         '    const uint32_t seconds = nx_screen_seconds();\n'
         '    size_t total = entrySize("etp", 172800)'),
        ('entrySize("gp", 0)', 'entrySize("gp", seconds)'),
        ('putIntEntry(w, "gp", 0);', 'putIntEntry(w, "gp", seconds);'),
        # Resolve the VFS-backed preference BEFORE the upstream keybag
        # snapshot. Never carry an old bag state across a blocking read.
        ('        case kSelLockDeviceNow: {\n'
         '            const bool kbActive = keybagModeEnabled();',
         '        case kSelLockDeviceNow: {\n'
         '            const bool idleDelay = selector == kSelLockDevice && args->scalarInputCount == 1 &&\n'
         '                args->scalarInput && !args->scalarOutputCount &&\n'
         '                nx_screen_idle_delay(selector, args->scalarInput[0]);\n'
         '            const bool kbActive = keybagModeEnabled();'),
        # Apply grace only when scheduling a *new software* screen timeout.
        # The upstream passcode-protected keybag branch ends before this
        # site. Never clear a prior lock or modify the unlock handler.
        ('            __atomic_store_n(&gSoftDeviceLocked, 1u, __ATOMIC_RELEASE);\n'
         '            rc = kIOReturnSuccess;\n'
         '            break;\n'
         '        }\n'
         '        case kSelUnlockDevice: {',
         '            if (!idleDelay || !snap.initialized || snap.corrupted || snap.hasPasscode) {\n'
         '                __atomic_store_n(&gSoftDeviceLocked, 1u, __ATOMIC_RELEASE);\n'
         '            }\n'
         '            rc = kIOReturnSuccess;\n'
         '            break;\n'
         '        }\n'
         '        case kSelUnlockDevice: {'),
        ('        case kSelGetConfiguration: {',
         '        case 30: {\n'
         '            if (args->structureInputSize || args->structureInputDescriptor ||\n'
         '                args->structureOutputSize || args->structureOutputDescriptor)\n'
         '                rc = kIOReturnBadArgument;\n'
         '            else rc = nx_screen_configure(args->scalarInput, args->scalarInputCount,\n'
         '                                          args->scalarOutputCount);\n'
         '            break;\n'
         '        }\n'
         '        case kSelGetConfiguration: {'),
    ]
    for token, replacement in edits:
        if text.count(token) != 1:
            raise ValueError("ambiguous configuration hook")
        text = text.replace(token, replacement)
    return text


def generate(src, dest):
    if (src.resolve().parent == dest.resolve().parent or dest.is_symlink() or
            (dest.exists() and src.samefile(dest))):
        raise ValueError("use a separate build directory")
    result = prepare(src.read_bytes()).encode("utf-8")
    with tempfile.TemporaryDirectory(dir=dest.parent) as work:
        staged = Path(work) / dest.name
        staged.write_bytes(result)
        staged.replace(dest)


if __name__ == "__main__":
    generate(*map(Path, sys.argv[1:]))
