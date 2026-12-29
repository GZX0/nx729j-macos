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
    resources)
        [ "$#" -eq 1 ] && [ "$(uname -s)" = Darwin ] || exit 2
        sysctl -n kern.nxio_plan
        exit 0 ;;
    cached)
        [ "$#" -eq 1 ] || exit 2
        sysctl -n kern.nxcache 2>/dev/null || :
        sysctl -n kern.nxpanel || :
        sysctl -n kern.nxtypec || :
        sysctl -n kern.nxalt 2>/dev/null || :
        sysctl -n kern.nxtemp 2>/dev/null || :
        sysctl -n kern.nxfan 2>/dev/null || :
        sysctl -n kern.nxadsp 2>/dev/null || :
        sysctl -n kern.nxgame 2>/dev/null || :
        sysctl -n kern.nxpdc6 2>/dev/null || :
        sysctl -n kern.nxcharge 2>/dev/null || :
        sysctl -n kern.nxusbsupply 2>/dev/null || :
        sysctl -n kern.nxalarms 2>/dev/null || :
        sysctl -n kern.nxaudio 2>/dev/null || :
        sysctl -n kern.nxbt 2>/dev/null || :
        sysctl -n kern.nxaccessory 2>/dev/null || :
        sysctl -n kern.nxdpsw 2>/dev/null || :
        sysctl -n kern.nxbuses 2>/dev/null || :
        sysctl -n kern.nxadc 2>/dev/null || :
        sysctl -n kern.nxsoc 2>/dev/null || :
        sysctl -n kern.nxbcl 2>/dev/null || :
        sysctl -n kern.nxpower 2>/dev/null || :
        sysctl -n kern.nxusbinput 2>/dev/null || :
        sysctl -n kern.nxrpc 2>/dev/null || :
        sysctl -n kern.nxsensors 2>/dev/null || :
        sysctl -n kern.nxsample 2>/dev/null || :
        sysctl -n kern.nxcache 2>/dev/null || :
        exit 0 ;;
    panel|port|temp|fan|adsp|game|pdc|charge|audio|bt|accessory|dpsw|buses|adc|soc|bcl|supply|alarms|input|capture|down|up|restore) ;;
    *) echo "Usage: sh nx729j-hardware.sh cached|resources|panel|port|temp|fan|adsp|game|pdc|charge|audio|bt|accessory|dpsw|buses|adc|soc|bcl|supply|alarms|input|capture|down [1..32]|up [1..32]|restore" >&2; exit 2 ;;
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

if [ "$1" = alarms ]; then
    sysctl -w kern.nxprobe=18 >/dev/null
    sysctl -n kern.nxalarms
    exit 0
fi
if [ "$1" = supply ]; then
    sysctl -w kern.nxprobe=17 >/dev/null
    sysctl -n kern.nxusbsupply
    exit 0
fi
if [ "$1" = bcl ]; then
    sysctl -w kern.nxprobe=16 >/dev/null
    sysctl -n kern.nxbcl
    exit 0
fi
if [ "$1" = soc ]; then
    sysctl -w kern.nxprobe=15 >/dev/null
    sysctl -n kern.nxsoc
    exit 0
fi
if [ "$1" = adc ]; then
    sysctl -w kern.nxprobe=14 >/dev/null
    sysctl -n kern.nxadc
    exit
fi

if [ "$1" = buses ]; then
    sysctl -w kern.nxprobe=13 >/dev/null
    sysctl -n kern.nxbuses
    exit
fi

if [ "$1" = dpsw ]; then
    sysctl -w kern.nxprobe=12 >/dev/null
    sysctl -n kern.nxdpsw
    exit
fi

if [ "$1" = accessory ]; then
    sysctl -w kern.nxprobe=11 >/dev/null
    sysctl -n kern.nxaccessory
    exit
fi

if [ "$1" = bt ]; then
    sysctl -w kern.nxprobe=10 >/dev/null
    # Report only. A slow read keeps running independently. Never submit twice.
    left=8
    while :; do
        state=$(sysctl -n kern.nxbt)
        [ "$state" = 'bt: state=running radio=untouched' ] && [ "$left" -gt 0 ] || break
        left=$((left-1))
        sleep 1
    done
    printf '%s\n' "$state"
    exit
fi

if [ "$1" = audio ]; then
    sysctl -w kern.nxprobe=9 >/dev/null
    sysctl -n kern.nxaudio
    exit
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

panel_limit() {
    echo 'Panel test limit reached. Nothing sent.' >&2
    exit 1
}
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
# A cached 0x52 response can survive a partial transaction. Check both the
# live controller and the last transaction before and after each operation.
# Legacy kernels without transaction fields still support the panel report.
panel_values() {
    printf '%s\n' "$1" | awk -v mode="$2" '
        function number(s, top) { return s ~ /^(0|[1-9][0-9]*)$/ && s+0 <= top }
        {
            if (NR!=1 || $1!="DSI0") exit 1
            for(i=2;i<=NF;i++) {
                if(split($i,p,"=")!=2 || !length(p[2]) || p[1] in v) exit 1
                v[p[1]]=p[2]
            }
            if(v["gate"]!="ready" || v["phase"]!="idle" ||
               v["stopped"]!~/^0$/ || v["rc"]!~/^0$/ || v["stat"]!~/^0$/ ||
               v["tpg"]!~/^0$/ || v["ack"]!~/^0$/ || v["timeout"]!~/^0$/ ||
               v["txn"]!~/^0$/ || !number(v["base"],3515) || !number(v["verified"],3515) ||
               !number(v["packets"],4294967295) || !number(v["writes"],4294967295)) exit 1
            detail=("retries" in v)+("observed" in v)+("target" in v)+("first" in v)+("delayed" in v)
            retries=0
            if(detail) {
                if(detail!=5 || !number(v["retries"],4294967295) || v["retries"]+0>v["writes"]+0) exit 1
                retries=v["retries"]
                if(mode=="capture") {
                    if(v["observed"]!="na") exit 1
                } else if(!number(v["observed"],3515) || v["observed"]!=v["verified"]) exit 1
                if(v["writes"]+0==0) {
                    if(v["target"]!="na" || v["first"]!="na" || v["delayed"]!="na") exit 1
                } else {
                    if(!number(v["target"],3515) || v["target"]!=v["verified"] ||
                       !number(v["first"],3515) || v["first"]+0<64) exit 1
                    if(v["delayed"]=="na") {
                        if(v["first"]!=v["target"]) exit 1
                    } else if(!retries || !number(v["delayed"],3515) || v["first"]==v["target"] ||
                              v["delayed"]!=v["target"]) exit 1
                }
            }
            if(mode=="capture") {
                if(v["cmd"]!~/^0$/ || v["fired"]!~/^0$/ || v["rx"]!="0/0") exit 1
            } else if(v["cmd"]!="a0060052" || v["fired"]!~/^1$/ || v["rx"]!="22/4" ||
                      v["packets"]+0 != 5+6*v["writes"]+2*retries) exit 1
            print v["base"],v["verified"],v["packets"],v["writes"],detail,retries,(detail?v["first"]:"na"),(detail?v["delayed"]:"na")
        }'
}
parsed=$(panel_values "$state" "$1") || {
    echo "Panel or transaction not ready. Nothing sent." >&2
    exit 1
}
read -r base current packets writes detail retries prior_first prior_delayed <<EOF
$parsed
EOF
case "$1" in
    capture)
        [ "$base" -eq 0 ] && [ "$current" -eq 0 ] || exit 1
        [ "$packets" -eq 0 ] && [ "$writes" -eq 0 ] || exit 1
        step=0 ;;
    up|down|restore)
        [ "$base" -ge 64 ] && [ "$current" -ge 64 ] || exit 1
        if [ "$1" = restore ] && [ "$current" -eq "$base" ]; then exit 0; fi
        case "$1" in
            up) step=1; target=$((current+amount)) ;;
            down) step=-1; target=$((current-amount)) ;;
            restore) step=0; target=$base ;;
        esac
        [ "$target" -ge 64 ] && [ "$target" -le 3515 ] &&
            [ "$target" -le $((base+128)) ] && [ "$target" -ge $((base-128)) ] || panel_limit
        [ "$target" -le 2047 ] || [ "$target" -le "$base" ] || panel_limit ;;
esac
if [ "$node" = kern.nxbright_delta ]; then step=$((step*amount)); fi
if ! sysctl -w "$node=$step" >/dev/null; then
    sysctl -n kern.nxpanel >&2 || :
    exit 1
fi
after=$(sysctl -n kern.nxpanel)
printf '%s\n' "$after"
parsed=$(panel_values "$after" completed) || {
    echo "Panel result unverified. Stop and inspect the report before any other action." >&2
    exit 1
}
read -r saved observed sent applied fields after_retries first delayed <<EOF
$parsed
EOF
[ "$detail" -eq "$fields" ] || exit 1
if [ "$1" = capture ]; then
    # Page select plus two independent max-return/DBV read pairs.
    [ "$saved" -ge 64 ] && [ "$observed" -eq "$saved" ] &&
        [ "$sent" -eq 5 ] && [ "$applied" -eq 0 ] || exit 1
else
    # Only an initial reply matching the pre-write level allows the
    # driver to add one delayed read pair. Never repeat the write here.
    extra=0
    if [ "$delayed" != na ]; then
        [ "$first" -eq "$current" ] && [ "$delayed" -eq "$target" ] || exit 1
        extra=1
    fi
    [ "$saved" -eq "$base" ] && [ "$observed" -eq "$target" ] &&
        [ "$after_retries" -eq $((retries+extra)) ] &&
        [ "$sent" -eq $((packets+6+2*extra)) ] && [ "$applied" -eq $((writes+1)) ] || exit 1
fi
