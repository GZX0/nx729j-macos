#!/bin/sh
# SPDX-License-Identifier: MIT
# One explicit action per invocation. No service, loop or startup writes.
set -eu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C
amount=32
node=kern.nxbright
if [ "$#" -eq 2 ]; then
    case "$1" in up|down) ;; *) exit 2 ;; esac
    case "$2" in [1-9]|[12][0-9]|3[0-2]) amount=$2 ;; *) exit 2 ;; esac
    node=kern.nxbright_delta
    set -- "$1"
fi

case "${1-}" in
    cached)
        sysctl -n kern.nxpanel || :
        sysctl -n kern.nxtypec || :
        sysctl -n kern.nxalt 2>/dev/null || :
        sysctl -n kern.nxtemp 2>/dev/null || :
        sysctl -n kern.nxfan 2>/dev/null || :
        sysctl -n kern.nxadsp 2>/dev/null || :
        sysctl -n kern.nxgame 2>/dev/null || :
        sysctl -n kern.nxpdc6 2>/dev/null || :
        sysctl -n kern.nxcharge 2>/dev/null || :
        sysctl -n kern.nxusbinput 2>/dev/null || :
        exit 0 ;;
    panel|port|temp|fan|adsp|game|pdc|charge|input|capture|down|up|restore) ;;
    *) echo "Usage: sh nx729j-hardware.sh cached|panel|port|temp|fan|adsp|game|pdc|charge|input|capture|down [1..32]|up [1..32]|restore" >&2; exit 2 ;;
esac
[ "$#" -eq 1 ] && [ "$(id -u)" = 0 ] && [ "$(uname -s)" = Darwin ] || exit 2
if [ "$node" = kern.nxbright_delta ]; then
    [ "$(sysctl -n "$node" 2>/dev/null)" = 0 ] || exit 1
fi

if [ "$1" = input ]; then
    # Read the result in the same SSH session, before the four-second
    # cache expires. One manual request only. Never start the DSP.
    read_input() {
        report=$(sysctl -n kern.nxusbinput) || exit 1
        parsed=$(printf '%s\n' "$report" | awk '
            NR!=1 || $1!~/^usb_input=(idle|pending|running|ready|expired|offline)$/ ||
                $2!~/^gen=(0|[1-9][0-9]*)$/ || $NF!~/^window_ms=(0|[1-9][0-9]*)$/ {exit 1}
            {
                gen=substr($2,5); ms=substr($NF,11)
                if (length(gen)>10 || gen+0>4294967295 || length(ms)>4 || ms+0>5000) exit 1
                if ($1=="usb_input=ready") {
                    if (!gen || NF!=6 || $3!~/^uv=(0|[1-9][0-9]*)$/ || $4!~/^ua=(0|-?[1-9][0-9]*)$/ ||
                        $5!~/^age_ms=(0|[1-9][0-9]*)$/ || substr($3,4)+0>=2147483647 ||
                        substr($4,4)+0<=-2147483648 || substr($4,4)+0>=2147483647 || substr($5,8)+0>=4000) exit 1
                } else if (NF!=4 || $3!="err=0") exit 1
                print substr($1,11),gen,ms
            }') || exit 1
        [ -n "$parsed" ] || exit 1
        phase=${parsed%% *}
        pair=${parsed#* }
        gen=${pair%% *}
        window=${pair#* }
    }
    read_input
    previous=$gen
    [ "$previous" != 4294967295 ] || exit 1
    remaining=12
    while :; do
        case "$phase" in
            idle|expired|ready) [ "$gen" = "$previous" ] || exit 1 ;;
            offline) [ "$remaining" -lt 12 ] && [ "$window" = 0 ] && [ "$gen" = "$previous" ] || exit 1 ;;
            *) echo 'USB input sampling unavailable.' >&2; exit 1 ;;
        esac
        [ "$window" -lt 500 ] || break
        [ "$remaining" -gt 0 ] || exit 1
        remaining=$((remaining-1))
        sleep 1
        read_input
    done
    sysctl -w kern.nxusbinput_query=1 >/dev/null || exit 1
    remaining=6
    while :; do
        read_input
        case "$phase" in
            ready)
                [ "$gen" = "$((previous+1))" ] || exit 1
                printf '%s\n' "$report"
                exit 0 ;;
            pending|running)
                if [ "$phase" = pending ]; then [ "$gen" = "$previous" ] || exit 1
                else [ "$gen" = "$((previous+1))" ] || exit 1; fi
                [ "$remaining" -gt 0 ] || exit 1
                remaining=$((remaining-1))
                sleep 1 ;;
            *) exit 1 ;;
        esac
    done
fi

if [ "$1" = charge ]; then
    sysctl -w kern.nxprobe=8 >/dev/null
    sysctl -n kern.nxcharge
    exit
fi

if [ "$1" = pdc ]; then
    sysctl -w kern.nxprobe=7 >/dev/null
    sysctl -n kern.nxpdc6
    exit
fi

if [ "$1" = game ]; then
    sysctl -w kern.nxprobe=6 >/dev/null
    sysctl -n kern.nxgame
    exit
fi

if [ "$1" = adsp ]; then
    # Request only an IRQ and active-slot observation. No DSP launch.
    sysctl -w kern.nxprobe=5 >/dev/null
    sysctl -n kern.nxadsp
    sysctl -n kern.nxbat_plan
    sysctl -n kern.nxbat_bw
    exit
fi

if [ "$1" = fan ]; then
    sysctl -w kern.nxprobe=4 >/dev/null
    sysctl -n kern.nxfan
    exit
fi

if [ "$1" = temp ]; then
    sysctl -w kern.nxprobe=3 >/dev/null
    sysctl -n kern.nxtemp
    exit
fi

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

# Skip any request for DSI traffic while the display is blank or starting.
# The kernel checks the state again in the transaction itself.
if [ "$1" != panel ]; then
    display=$(sysctl -n kern.nxinput) || exit 1
    printf '%s\n' "$display" | awk '/^display / {
        seen++
        if ($0 ~ /^display off=0 validated=[0-9]+ copy=[1-9][0-9]* blank=[0-9]+ retired=[1-9][0-9]* transfers=[0-9]+ err=0$/) good++
    } END {exit !(seen == 1 && good == 1)}' || {
        echo 'No active built-in display. Nothing sent.' >&2
        exit 1
    }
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
            up) step=1; target=$((current+amount)) ;;
            down) step=-1; target=$((current-amount)) ;;
            restore) step=0; target=$base ;;
        esac
        [ "$target" -ge 64 ] && [ "$target" -le 3515 ] &&
            [ "$target" -le $((base+128)) ] && [ "$target" -ge $((base-128)) ] || exit 1
        [ "$target" -le 2047 ] || [ "$target" -le "$base" ] || exit 1 ;;
esac
if [ "$node" = kern.nxbright_delta ]; then step=$((step*amount)); fi
if ! sysctl -w "$node=$step" >/dev/null; then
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
