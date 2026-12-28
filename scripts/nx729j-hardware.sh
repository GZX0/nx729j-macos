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

# Parse only the two unsigned DBV fields. A repeated capture must never
# trigger the driver's other zero command (restore).
field() {
    printf '%s\n' "$1" | awk -v k="$2" '{ for (i=1;i<=NF;i++) {
        split($i,p,"="); if(p[1]==k && p[2]~/^[0-9]+$/) { v=p[2]; ++n }
    } } END { if(n!=1 || v>3515) exit 1; print v }'
}
base=$(field "$state" base)
current=$(field "$state" verified)
case "$1" in
    capture)
        [ "$base" -eq 0 ] && [ "$current" -eq 0 ] || exit 1
        step=0 ;;
    up|down|restore)
        [ "$base" -ge 64 ] && [ "$current" -ge 64 ] || exit 1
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
if [ "$1" = capture ]; then
    [ "$saved" -ge 64 ] && [ "$observed" -eq "$saved" ] &&
        [ "$(field "$after" writes)" -eq 0 ] || exit 1
else
    [ "$saved" -eq "$base" ] && [ "$observed" -eq "$target" ] || exit 1
fi
