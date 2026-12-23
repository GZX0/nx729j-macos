#!/usr/bin/env python3
"""Generate the UniXNU variant next to Mu's unchanged NX729J platform files."""
import os
from pathlib import Path

MODULES = (
    "UniXNUPkg/Application/UniXNU/UniXNU.inf",
    "UniXNUPkg/Driver/UniXNUDxe/UniXNUDxe.inf",
    "UniXNUPkg/Driver/UniXNURamDiskDxe/UniXNURamDiskDxe.inf",
    "DarwinBootPkg/Driver/DarwinBoot.inf",
)


def replace_once(text, anchor, replacement):
    if text.count(anchor) != 1:
        raise ValueError(f"unexpected upstream NX729J layout near {anchor!r}")
    return text.replace(anchor, replacement)


def prepare(uefi):
    pkg = uefi / "Platforms/ZTE/nx729jPkg"
    dsc = (pkg / "nx729j.dsc").read_text()
    fdf = (pkg / "nx729j.fdf").read_text()
    dsc = replace_once(dsc, "nx729jPkg/nx729j.fdf", "nx729jPkg/UniXNU.fdf")
    dsc = replace_once(dsc, "[LibraryClasses]", """[LibraryClasses]
  UniXNULib|UniXNUPkg/Library/UniXNULib/UniXNULib.inf
  FdtLib|MdePkg/Library/BaseFdtLib/BaseFdtLib.inf""")
    dsc = replace_once(dsc, "[Components]", "[Components]\n" +
                       "\n".join("  " + module for module in MODULES))
    # The registrar and application must reside in the same inner FV as BDS.
    # Leave the ZTE GOP, key, UFS and memory-map providers intact.
    fdf = replace_once(fdf, "  !include Include/DXE.inc",
                       "  !include Include/DXE.inc\n" +
                       "\n".join("  INF " + module for module in MODULES))
    # The embedded boot payload needs no firmware access to UFS. For the
    # isolated handoff test, leave the controller to XNU. Preserve stock files.
    if os.environ.get("NX729J_SKIP_UFSDXE") == "1":
        for name in ("APRIORI", "DXE"):
            source = pkg / "Include" / (name + ".inc")
            dest = source.with_name("UniXNU-" + source.name)
            text = replace_once(source.read_text(),
                                "  INF Binaries/nx729j/QcomPkg/Drivers/UFSDxe/UFSDxe.inf", "")
            dest.write_text(text)
            fdf = replace_once(fdf, "!include Include/" + source.name,
                               "!include Include/" + dest.name)
        print("NX729J: UFS controller left to XNU")
    for name, data in (("UniXNU.fdf", fdf), ("UniXNU.dsc", dsc)):
        target = pkg / name
        if not target.exists() or target.read_text() != data:
            target.write_text(data)
    print(f"NX729J UniXNU platform generated in {pkg}")


if __name__ == "__main__":
    prepare(Path(os.environ["UNIXNU_UEFI"]))
