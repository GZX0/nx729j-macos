#!/bin/sh
# SPDX-License-Identifier: MIT
# One explicit action per invocation. No service, loop or startup writes.
set -eu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C

case "${1-}" in
    cached)
        sysctl -n kern.nxpanel || :
        sysctl -n kern.nxtypec || :
        sysctl -n kern.nxalt 2>/dev/null || :
        exit 0 ;;
    panel|port|capture|down|up|restore) ;;
    *) echo "Usage: sh nx729j-hardware.sh cached|panel|port|capture|down|up|restore" >&2; exit 2 ;;
esac
[ "$#" -eq 1 ] && [ "$(id -u)" = 0 ] && [ "$(uname -s)" = Darwin ] || exit 2

if [ "$1" = port ]; then
    sysctl -w kern.nxprobe=2 >/dev/null
    sysctl -n kern.nxtypec
    sysctl -n kern.nxalt 2>/dev/null || :
    # Match each class and its subclasses. A depth of one counts matches,
    # not their descendants. Never forward names, serials or properties.
    count_class() {
        if listing=$(ioreg -p IOService -r -c "$1" -d 1 -w 0 2>/dev/null); then
            printf '%s\n' "$listing" | awk '
                /<class / {n++}
                /[^[:space:]]/ {seen=1}
                END {if (seen && !n) print "unknown"; else print n+0}'
        else
            printf 'unknown\n'
        fi
    }
    # A registry failure must not be mistaken for an empty USB bus.
    case "$(count_class IOService)" in
        unknown|0) echo 'ioreg xhci=unknown usb_devices=unknown usb_interfaces=unknown' ;;
        *) printf 'ioreg xhci=%s usb_devices=%s usb_interfaces=%s\n' \
               "$(count_class AppleUSBXHCI)" "$(count_class IOUSBHostDevice)" "$(count_class IOUSBHostInterface)" ;;
    esac
    exit
fi

sysctl -w kern.nxprobe=1 >/dev/null
state=$(sysctl -n kern.nxpanel)
printf '%s\n' "$state"
[ "$1" != panel ] || exit 0
case "$state" in
    "DSI0 gate=ready stopped=0 "*) ;;
    *) echo "Panel not idle or session stopped. Nothing sent." >&2; exit 1 ;;
esac

# A repeated capture must never trigger the driver's other zero command
# (restore). Discard ambiguous reports rather than assuming a counter is 0.
field() {
    printf '%s\n' "$1" | awk -v k="$2" -v limit="${3:-3515}" '{ for (i=1;i<=NF;i++) {
        parts=split($i,p,"="); if(p[1]==k) {
            ++n; if(parts!=2 || p[2]!~/^(0|[1-9][0-9]*)$/) bad=1; v=p[2]
        }
    } } END { if(bad || n!=1 || v>limit) exit 1; print v }'
}
base=$(field "$state" base)
current=$(field "$state" verified)
packets=$(field "$state" packets 4294967295)
writes=$(field "$state" writes 4294967295)
case "$1" in
    capture)
        [ "$base" -eq 0 ] && [ "$current" -eq 0 ] || exit 1
        [ "$packets" -eq 0 ] && [ "$writes" -eq 0 ] || exit 1
        step=0 ;;
    up|down|restore)
        [ "$base" -ge 64 ] && [ "$current" -ge 64 ] || exit 1
        case "$state" in
            *" stopped=0 rc=0 "*" rx=22/4 "*) ;;
            *) exit 1 ;;
        esac
        [ "$packets" -ge 5 ] || exit 1
        if [ "$1" = restore ] && [ "$current" -eq "$base" ]; then exit 0; fi
        case "$1" in
            up) step=1; target=$((current+32)) ;;
            down) step=-1; target=$((current-32)) ;;
            restore) step=0; target=$base ;;
        esac
        [ "$target" -ge 64 ] && [ "$target" -le 3515 ] &&
            [ "$target" -le $((base+128)) ] && [ "$target" -ge $((base-128)) ] || exit 1
        [ "$target" -le 2047 ] || [ "$target" -le "$base" ] || exit 1 ;;
esac
if ! sysctl -w "kern.nxbright=$step" >/dev/null; then
    sysctl -n kern.nxpanel >&2 || :
    exit 1
fi
after=$(sysctl -n kern.nxpanel)
printf '%s\n' "$after"
case "$after" in
    "DSI0 gate="*" stopped=0 rc=0 "*" rx=22/4 "*) ;;
    *) exit 1 ;;
esac
saved=$(field "$after" base)
observed=$(field "$after" verified)
sent=$(field "$after" packets 4294967295)
applied=$(field "$after" writes 4294967295)
if [ "$1" = capture ]; then
    # Page select plus two independent max-return/DBV read pairs.
    [ "$saved" -ge 64 ] && [ "$observed" -eq "$saved" ] &&
        [ "$sent" -eq 5 ] && [ "$applied" -eq 0 ] || exit 1
else
    # Page select, read pair, one DCS write and a second read pair.
    [ "$saved" -eq "$base" ] && [ "$observed" -eq "$target" ] &&
        [ "$sent" -eq $((packets+6)) ] && [ "$applied" -eq $((writes+1)) ] || exit 1
fi
