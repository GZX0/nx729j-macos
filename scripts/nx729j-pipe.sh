#!/bin/sh
# SPDX-License-Identifier: MIT
# Powered, plain USB 3 dock only. Leave it empty for audit/probe.
# Only hid or keep-hid may configure the USB2 companion and its keyboard/mouse.
# read-marker is separate: connect only a dedicated, already powered
# test stick with NX729J.BIN. No media writes, mounts, or fallback.
# Warm and cold requests are distinct. Only an explicit cold launch
# programs USB QMP. No DP, VBUS requests, outlet switching or fallback.
set -efu
unset CDPATH ENV BASH_ENV
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C
stop() { printf '%s\n' "$1" >&2; exit 1; }
[ "$#" = 1 ] || stop 'Usage: sh nx729j-pipe.sh status|[cold-]audit|[cold-]probe|[cold-]hid|[cold-]keep-hid|[cold-]read-marker'
check=nxss_check; start=nxss_start; paired=nxss_hid; marker=nxss_read; path=pipe
case "$1" in
    status) /usr/sbin/sysctl -n kern.nxhost_audit kern.nxhost; exit 0 ;;
    audit|probe|hid|keep-hid|read-marker) action=$1 ;;
    cold-audit|cold-probe|cold-hid|cold-keep-hid|cold-read-marker)
        action=${1#cold-}; path=cold
        check=nxss_cold_check; start=nxss_cold; paired=nxss_cold_hid; marker=nxss_cold_read ;;
    *) stop 'Unknown operation.' ;;
esac
[ "$(/usr/bin/uname -s)" = Darwin ] && [ "$(/usr/bin/id -u)" = 0 ] ||
    stop 'Run as root on the phone.'
trusted() {
    [ ! -L "$1" ] || return 1
    mode=$(/usr/bin/stat -f '%u:%Lp' "$1") || return 1
    case "$mode" in 0:[0-7][0145][0145]|0:0[0-7][0145][0145]) return 0 ;; *) return 1 ;; esac
}
case "$0" in
    /*/nx729j-pipe.sh) dir=${0%/*} ;;
    */nx729j-pipe.sh) dir=./${0%/*} ;;
    nx729j-pipe.sh) dir=. ;;
    *) stop 'Run by filename.' ;;
esac
[ ! -L "$dir" ] && cd -P -- "$dir" && trusted . && trusted ./nx729j-pipe.sh &&
    [ -f ./nx729j-host.sh ] && trusted ./nx729j-host.sh || stop 'Need a trusted host helper.'
[ "$(/usr/sbin/sysctl -n "kern.$check")" = 0 ] &&
    [ "$(/usr/sbin/sysctl -n "kern.$start")" = 0 ] || stop 'No matching PIPE interface.'
keep=0
if [ "$action" = read-marker ]; then
    [ "$(/usr/sbin/sysctl -n "kern.$marker")" = 0 ] || stop 'No SuperSpeed marker interface.'
fi
if [ "$action" = keep-hid ]; then
    [ -f ./nx729j-hid-watch.inc ] && trusted ./nx729j-hid-watch.inc ||
        stop 'Need a trusted HID watch helper.'
    . ./nx729j-hid-watch.inc
    action=hid
    keep=1
fi
if [ "$action" = hid ]; then
    [ "$(/usr/sbin/sysctl -n "kern.$paired")" = 0 ] || stop 'No companion HID interface.'
fi
# The companion helper obtains a fresh GET and input pair, never a host
# launch. A raw contract only binds two measurements, never proves VBUS.
capture() {
    rows=$(/bin/sh ./nx729j-host.sh "$@") || return 1
    printf '%s\n' "$rows" | /usr/bin/awk '
    function val(i,k,min,max,  v) {
        if(index($i,k "=")!=1) exit 1
        v=substr($i,length(k)+2)
        if(v!~/^(0|[1-9][0-9]*)$/ || length(v)>10 || v+0<min || v+0>max) exit 1
        return v+0
    }
    NR==1 {
        if (NF!=9 || $1!="sample" || $4!~/^status=[48]02b0000$/ || $9!="host_request=0") exit 1
        g=val(2,"gen",3,2147483647); n=val(3,"input",1,4294967294); s=$4
        val(5,"uv",4750000,5250000); val(6,"ua",0,2147483646)
        age=val(7,"port_ms",1,1999); val(8,"input_ms",0,age-1)
    }
    NR==2 {
        if (NF!=4 || $1!="pd_cache=ready" || val(2,"gen",3,2147483647)!=g ||
            $3!~/^rdo=[1-7][0-9a-f]+$/ || length($3)!=12 || $4!~/^bc=[0-3]$/) exit 1
        sig=s "-" $3 "-" $4
    }
    END {if (NR!=2 || sig=="") exit 1; printf "%.0f %.0f %s\n",g,n,sig}'
}
wait_for() {
    key=$1
    n=32
    while [ "$n" -gt 0 ]; do
        line=$(/usr/sbin/sysctl -n "kern.$key") || return 1
        case "$line" in
            'audit=busy'|'host=busy'|"audit=running gen=$gen"|"host=running gen=$gen")
                n=$((n-1)); /bin/sleep 0.10 ;;
            *) return 0 ;;
        esac
    done
    return 1
}
pair=$(capture sample-first) || stop 'Need a fresh 5 V powered USB-only data host and matching contract.'
set -- $pair
[ "$#" = 3 ] || stop 'Invalid pair.'
gen=$1; input=$2; sig=$3
/usr/sbin/sysctl -w "kern.$check=$gen" >/dev/null || stop 'PIPE check refused.'
wait_for nxhost_audit || stop 'Check not confirmed. Read status.'
printf '%s\n' "$line" | /usr/bin/awk -v g="$gen" -v i="$input" -v p="$path" '
    NR==1 && NF==12 && $1==("audit=" p) && $2==("gen=" g) && $3==("input=" i) &&
        $4==("step=" p) && $5=="rail=2" && $6=="page=000" && $7=="phy=3" && $8=="err=0" &&
        $9~/^reg=[0-9a-f]+$/ && $10~/^value=[0-9a-f]+$/ && $11=="writes=0" && $12=="dma=0" {ok=1}
    END {if (NR!=1 || !ok) exit 1}' || stop 'Selected PIPE preflight did not pass. Read status.'
printf '%s\n' "$line"
[ "$action" != audit ] || exit 0
pair=$(capture sample-follow "$gen" "$input") || stop 'Second measurement failed.'
set -- $pair
[ "$#" = 3 ] && [ "$1" = "$((gen+1))" ] && [ "$2" = "$((input+1))" ] &&
    [ "$3" = "$sig" ] || stop 'Dock or measurement changed.'
gen=$1; input=$2
key=$start
if [ "$action" = hid ]; then key=$paired; fi
if [ "$action" = read-marker ]; then key=$marker; fi
if [ "$keep" = 1 ]; then
    watch_arm "$gen" "$input" 1 || stop 'No renewal grant on this powered dock.'
fi
if ! /usr/sbin/sysctl -w "kern.$key=$gen" >/dev/null; then
    if [ "$keep" = 1 ]; then /usr/sbin/sysctl -w kern.nxhid_keep=0 >/dev/null 2>&1 || :; fi
    stop 'SuperSpeed launch refused.'
fi
if [ "$keep" = 1 ]; then
    watch_observe "$gen" "$input" 1 && exit 0
    /usr/sbin/sysctl -w kern.nxhid_keep=0 >/dev/null 2>&1 || :
    stop 'No confirmed sustained keyboard or mouse. Inspect nxhid_watch and nxhost.'
fi
wait_for nxhost || stop 'Stop not confirmed. Read status.'
record=$line
if [ "$path" = cold ]; then
    suffix=' cold=1 qmp=0 isolated=1'
    case "$record" in
        *"$suffix") record=${record%"$suffix"} ;;
        *) stop 'Cold PHY completion or isolation not confirmed. Read status.' ;;
    esac
fi
if [ "$action" = read-marker ]; then
    printf '%s\n' "$record" | /usr/bin/awk -v g="$gen" -v i="$input" '
        function valid(n,k,low,high,  s) {
            if (index($n,k "=")!=1) exit 1
            s=substr($n,length(k)+2)
            if (s!~/^[1-9][0-9]*$/ || length(s)>10 || s+0<low || s+0>high) exit 1
            return s+0
        }
        NR==1 && NF==32 && $1=="host=hub" && $2==("gen=" g) && $3=="step=marker" &&
            $4==("input=" i) && $5=="rail=2" && $6=="page=000" && $7=="dma=2" && $8=="pinned=1" &&
            $9=="phy=10" && $10=="err=0" && $11~/^reg=[0-9a-f]+$/ && $12~/^value=[0-9a-f]+$/ &&
            $13~/^writes=[1-9][0-9]*$/ && $14=="repeater=0" && $15=="xhc=26" &&
            $16=="result=23" && $18=="halted=1" && $19~/^mbps=(5000|10000)$/ &&
            $21=="media=10" && $22~/^port=[1-8]$/ && $23~/^downstream=(5000|10000)$/ &&
            $24=="cc=1" && $25=="bot=6" && $28=="file=6" && $30=="matched=65536" &&
            $31=="verified=1" && $32=="unresolved=0" {
            valid(17,"completions",80,255); valid(20,"config",1,255)
            if ($19=="mbps=5000" && $23!="downstream=5000") exit 1
            tags=valid(26,"tags",13,21)
            if (valid(27,"replies",13,21)!=tags) exit 1
            reads=valid(29,"reads",10,14)
            gap=tags-reads
            if (reads%2 || (gap!=3 && gap!=5 && gap!=7)) exit 1
            ok=1
        }
        END {if (NR!=1 || !ok) exit 1}' || stop 'No complete read-only marker check. Read status.'
    printf '%s\n' "$line"
    exit 0
fi
if [ "$action" = hid ]; then
    printf '%s\n' "$record" | /usr/bin/awk -v g="$gen" -v i="$input" '
        NR==1 && NF==27 && $1=="host=hub" && $2==("gen=" g) && $3=="step=paired" &&
            $4==("input=" i) && $5=="rail=2" && $6=="page=000" && $7=="dma=2" && $8=="pinned=1" &&
            $9=="phy=10" && $10=="err=0" && $11~/^reg=[0-9a-f]+$/ && $12~/^value=[0-9a-f]+$/ &&
            $13~/^writes=[1-9][0-9]*$/ && $14=="repeater=0" && $15=="xhc=25" &&
            $16=="result=15" && $17~/^completions=2[23]$/ && $18=="halted=1" &&
            $19=="mbps=480" && $20~/^config=[1-9][0-9]*$/ && substr($20,8)+0<=255 &&
            $21=="hid=1" && $22~/^inputs=[1-8]$/ && $23=="input_err=0" && $24=="unresolved=0" &&
            $25~/^kbd_reports=[0-9]+$/ && $26~/^mouse_reports=[0-9]+$/ &&
            $27~/^ss_mbps=(5000|10000)$/ {ok=1}
        END {if (NR!=1 || !ok) exit 1}' || stop 'No confirmed companion HID. Read status.'
    printf '%s\n' "$line"
    exit 0
fi
printf '%s\n' "$record" | /usr/bin/awk -v g="$gen" -v i="$input" '
    NR==1 && NF==20 && $1=="host=hub" && $2==("gen=" g) && $3=="step=hub" &&
        $4==("input=" i) && $5=="rail=2" && $6=="page=000" && $7=="dma=2" && $8=="pinned=1" &&
        $9=="phy=10" && $10=="err=0" && $11~/^reg=[0-9a-f]+$/ && $12~/^value=[0-9a-f]+$/ &&
        $13~/^writes=[1-9][0-9]*$/ && $14=="repeater=0" && $15=="xhc=12" &&
        $16=="result=15" && $17=="completions=9" && $18=="halted=1" &&
        $19~/^mbps=(5000|10000)$/ && $20~/^config=[1-9][0-9]*$/ && substr($20,8)+0<=255 {ok=1}
    END {if (NR!=1 || !ok) exit 1}' || stop 'No confirmed SuperSpeed result. Read status.'
printf '%s\n' "$line"
