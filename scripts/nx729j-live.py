#!/usr/bin/env python3
"""Read a small macOS driver status report locally or through an existing SSH login."""
import argparse
import platform
import re
import subprocess


# Use system utilities available before installing developer tools. Only
# counts leave the phone. Do not send the device tree, IPs or process list.
PROBE = r"""
set -eu
export LC_ALL=C PATH=/usr/bin:/bin:/usr/sbin:/sbin
[ "$(uname -s)" = Darwin ] || exit 2
mouse_tree=$(ioreg -p IOService -r -c NxTouchMouse -w 0)
screen_tree=$(ioreg -p IOService -r -c NxTouchScreen -w 0)
printf '%s\n' "$mouse_tree" "$screen_tree" | awk '
    /<class NxTouchMouse[,>]/ {mouse++}
    /<class NxTouchScreen[,>]/ {screen++}
    /<class IOHIDInterface[,>]/ {iface++}
    /<class (IOHIDEventDriver|IOHIDEventService|AppleUserHIDEventService|AppleUserHIDEventDriver)[,>]/ {child++}
    END {printf "touch_mouse=%d touch_screen=%d hid_interface=%d hid_event_child=%d\n", mouse, screen, iface, child}'
processes=$(ps -Aww -o comm=)
printf '%s\n' "$processes" | awk -F/ '
    {sub(/^[ \t]+/, "", $NF); sub(/[ \t]+$/, "", $NF)}
    $NF=="WindowServer" {w++}
    $NF=="loginwindow" {l++}
    $NF=="Finder" {f++}
    END {printf "window_server=%d login_window=%d finder=%d\n", w, l, f}'
if nic=$(ifconfig en0 2>/dev/null); then
    printf '%s\n' "$nic" | awk '
        $1=="status:" && $2=="active" {active=1}
        $1=="inet" && $2 !~ /^(0\.|127\.|169\.254\.)/ {v4++}
        $1=="inet6" && $2 !~ /^(::1$|fe[89ab][0-9a-f]:)/ {v6++}
        END {printf "en0=1 active=%d ipv4=%d ipv6=%d\n", active, v4, v6}'
else
    echo 'en0=0 active=0 ipv4=0 ipv6=0'
fi
"""

FIELDS = (("touch_mouse", "touch_screen", "hid_interface", "hid_event_child"),
          ("window_server", "login_window", "finder"),
          ("en0", "active", "ipv4", "ipv6"))


def command(host):
    if not host:
        if platform.system() != "Darwin":
            raise ValueError("provide --ssh with an existing macOS SSH destination")
        return ["/bin/sh", "-s"]
    if not re.fullmatch(r"(?:[a-zA-Z0-9_][\w.-]*@)?[a-zA-Z0-9][a-zA-Z0-9.-]*", host, re.ASCII):
        raise ValueError("use a host name, SSH alias or user@host")
    return ["ssh", "-T", "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=yes",
            "-o", "ClearAllForwardings=yes", "-o", "ForwardAgent=no", "-o", "ForwardX11=no",
            "-o", "ConnectTimeout=10", host, "/bin/sh -s"]


def collect(host=None):
    proc = subprocess.run(command(host), input=PROBE.encode("ascii"), stdout=subprocess.PIPE,
                          check=True, timeout=30)
    lines = proc.stdout.decode("ascii").splitlines()
    if len(lines) != len(FIELDS) or not all(
            re.fullmatch(" ".join(field + r"=[0-9]{1,6}" for field in fields), line)
            for line, fields in zip(lines, FIELDS)):
        raise ValueError("unexpected macOS status report")
    return "\n".join(lines)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ssh", metavar="USER@HOST", help="verified SSH destination with key login")
    try:
        print(collect(parser.parse_args().ssh))
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        raise SystemExit(f"Unable to read macOS status ({type(exc).__name__}). Check the SSH host and login.") from None
