#!/bin/sh
# SPDX-License-Identifier: MIT
# Explicit live USB2 CDC ACM on the observed direct USB-A connection.
# No firmware start, xHC, role change, VBUS enable, SSH or relay launch.
set -efu
unset ENV BASH_ENV CDPATH
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C
fail() { printf '%s\n' "$1" >&2; exit 1; }
usage() { echo 'Usage: sh nx729j-pc.sh status|check|start|stop GEN' >&2; exit 2; }
case "$#-${1-}" in
    1-status) /usr/sbin/sysctl -n kern.nxacm kern.nxhid_watch; exit 0 ;;
    1-check|1-start|2-stop) action=$1 ;;
    *) usage ;;
esac
[ "$(/usr/bin/uname -s)" = Darwin ] && [ "$(/usr/bin/id -u)" = 0 ] || fail 'Requires root on macOS.'
if [ "$action" = stop ]; then
    case "$2" in ''|0*|*[!0-9]*) usage ;; esac
    [ "${#2}" -le 10 ] && [ "$2" -ge 4 ] && [ "$2" -le 2147483647 ] || usage
    /usr/sbin/sysctl -w "kern.nxacm_stop=$2" >/dev/null || fail 'Stop rejected.'
    left=25
    while [ "$left" -gt 0 ]; do
        rows=$(/usr/sbin/sysctl -n kern.nxacm && printf '#') || fail 'Session state unavailable.'
        case "$rows" in
            'acm=busy'*) ;;
            "acm=stopped gen=$2 "*)
                printf '%s\n' "$rows" | /usr/bin/awk -v g="$2" '
                    NR==1 && NF==25 && $1=="acm=stopped" && $2=="gen=" g && $9=="dma=2" &&
                        $10=="pinned=1" && $11=="stage=10" && $14=="scratch=4" &&
                        $15=="halted=1" && $16=="node=0" {ok=1}
                    NR==2 && $0=="#" {done=1}
                    END {exit !(ok && done && NR==2)}' || fail 'Controller halt not confirmed.'
                printf 'acm=stopped gen=%s halted=1 pinned=1\n' "$2"
                exit 0 ;;
            "acm=running gen=$2 "*|"acm=starting gen=$2 "*) ;;
            *) fail 'Check session status. Memory remains reserved.' ;;
        esac
        left=$((left-1)); /bin/sleep 0.10
    done
    fail 'Stop is still pending. No repeat sent.'
fi

trusted() {
    [ ! -L "$1" ] || return 1
    mode=$(/usr/bin/stat -f '%u:%Lp' "$1") || return 1
    case "$mode" in 0:[0-7][0145][0145]|0:0[0-7][0145][0145]) return 0 ;; *) return 1 ;; esac
}
case "$0" in
    /*/nx729j-pc.sh) dir=${0%/*} ;;
    */nx729j-pc.sh) dir=./${0%/*} ;;
    nx729j-pc.sh) dir=. ;;
    *) fail 'Run by filename.' ;;
esac
[ ! -L "$dir" ] && cd -P -- "$dir" && trusted . && trusted ./nx729j-pc.sh &&
    [ -f ./nx729j-host.sh ] && trusted ./nx729j-host.sh || fail 'Need trusted helper files.'
for key in nxacm_check nxacm_start nxacm_stop; do
    [ "$(/usr/sbin/sysctl -n "kern.$key")" = 0 ] || fail 'Missing ACM interface.'
done
[ "$(/usr/sbin/sysctl -n kern.nxhid_watch)" = watch=off ] || fail 'USB worker already used.'
capture() {
    rows=$(/usr/bin/env -i PATH="$PATH" LC_ALL=C /bin/sh ./nx729j-host.sh "$@" &&
           printf '#') || return 1
    printf '%s\n' "$rows" | /usr/bin/awk '
        function value(i,k,min,max, v) {
            if (index($i,k "=")!=1) exit 1
            v=substr($i,length(k)+2)
            if (length(v)>10 || v!~/^(0|[1-9][0-9]*)$/ || v+0<min || v+0>max) exit 1
            return v+0
        }
        NR==1 {
            if (NF!=9 || $1!="sample" || $4!="status=202a0000" || $9!="host_request=0") exit 1
            g=value(2,"gen",3,2147483647); p=value(3,"input",1,4294967294)
            value(5,"uv",4750000,5250000); value(6,"ua",0,2147483646)
            age=value(7,"port_ms",1,1499); value(8,"input_ms",0,age-1)
        }
        NR==2 && NF==4 && $1=="pd_cache=ready" && $2=="gen=" g &&
              $3=="rdo=00000000" && $4=="bc=0" {ok=1}
        NR==3 && $0=="#" {done=1}
        END {if (NR!=3 || !done || !ok) exit 1; printf "%.0f %.0f\n",g,p}'
}
# Match the complete board result. Only fixed, validated output leaves
# the script. No endpoint activity is taken as proof of a working relay.
state() {
    rows=$(/usr/sbin/sysctl -n kern.nxacm && printf '#') || return 1
    printf '%s\n' "$rows" | /usr/bin/awk -v g="$gen" -v p="$pair" -v want="$1" -v side="$side" '
        NR==2 && $0=="#" {done=1;next}
        NR!=1 || length($0)>511 || $0!~/^[a-z0-9=_ ]+$/ || $0~/^ |  | $/ {exit 1}
        $0=="acm=busy" || $0=="acm=checking gen=" g {out="wait";next}
        {
            if (NF!=25 || $2!="gen=" g || $3!="input=" p || $5!="rail=2" || $6!="page=000" ||
                $7!="fifo=2" || $8!~/^misc=(a9|ab)$/ || $12!="err=0" || $15!="halted=0") exit 1
            if (want=="check") {
                if ($1!="acm=checked" || $4!="step=checked" || $9!="dma=0" || $10!="pinned=0" ||
                    $11!="stage=0" || $13!="writes=0" || $14!="scratch=0" || $16!="node=0" ||
                    $17!="connects=0" || $18!="resets=0" || $19!="speed=255" || $20!="config=0" ||
                    $21!="dtr=0" || $22!="open=0" || $23!="events=0" || $24!="setups=0" ||
                    $25!="polls=0") exit 1
                out=$8;next
            }
            if ($8!=side || $4!="step=serial" || $9!="dma=2" || $10!="pinned=1") exit 1
            if ($1=="acm=starting" && $11~/^stage=[1-7]$/) {out="wait";next}
            if ($1!="acm=running" || $11!="stage=8" || $13!~/^writes=[1-9][0-9]*$/ ||
                $14!="scratch=2" || $16!~/^node=[01]$/ || $17!~/^connects=[0-9]+$/ ||
                $18!~/^resets=[0-9]+$/ || $19!~/^speed=(0|1|3|255)$/ || $20!~/^config=[01]$/ ||
                $21!~/^dtr=[01]$/ || $22!~/^open=[01]$/ || $23!~/^events=[0-9]+$/ ||
                $24!~/^setups=[0-9]+$/ || $25!~/^polls=[0-9]+$/) exit 1
            if ($20=="config=0" || $16=="node=0") {out="wait";next}
            if ($19=="speed=255" || $17=="connects=0" || $23=="events=0" ||
                $24=="setups=0" || $25=="polls=0") exit 1
            out=($19=="speed=0"?"480":"12")
        }
        END {if (!done || NR!=2 || !out) exit 1;print out}'
}
wait_for() {
    left=$2
    while [ "$left" -gt 0 ]; do
        row=$(state "$1") || return 1
        if [ "$row" != wait ]; then printf '%s\n' "$row";return 0;fi
        left=$((left-1)); /bin/sleep 0.15
    done
    return 1
}
renewed() {
    rows=$(/usr/sbin/sysctl -n kern.nxhid_watch && printf '#') || return 1
    printf '%s\n' "$rows" | /usr/bin/awk -v g="$gen" -v p="$pair" '
        NR==1 && NF==12 && $1~/^watch=(live|port|input)$/ && $2=="root=" g &&
        $3=="input=" p && $4=="mode=8" && $7~/^rounds=[0-9]+$/ &&
        $8=="stop=0" && $9=="reason=0" && $10=="inputs=0" &&
        $11=="kbd_reports=0" && $12=="mouse_reports=0" {
            r=substr($7,8)+0
            if (r<4294967295 && $5=="port=" (g+r) && $6=="pair=" (p+r)) ok=1
        }
        NR==2 && $0=="#" {done=1}
        END {if (!(NR==2 && ok && done)) exit 1; print (r>=2?"yes":"wait")}'
}

initial=$(capture sample-pc-first) || fail 'No direct 5 V PC pair.'
set -- $initial
gen=$1; pair=$2; side=
/usr/sbin/sysctl -w "kern.nxacm_check=$gen" >/dev/null || fail 'Board check rejected.'
side=$(wait_for check 12) || fail 'No matching stopped peripheral. Inspect kern.nxacm.'
printf 'acm=checked gen=%s input=%s %s\n' "$gen" "$pair" "$side"
[ "$action" = start ] || exit 0
next=$(capture sample-pc-follow "$gen" "$pair") || fail 'Missing second PC pair.'
set -- $next
[ "$1" -eq "$((gen+1))" ] && [ "$2" -eq "$((pair+1))" ] || fail 'Nonconsecutive pair.'
gen=$1; pair=$2
/usr/sbin/sysctl -w "kern.nxacm_start=$gen" >/dev/null || fail 'Start rejected.'
printf 'acm=requested gen=%s input=%s\n' "$gen" "$pair"
# Require configuration and two distinct renewals. Do not reissue start.
left=120
while [ "$left" -gt 0 ]; do
    rate=$(state running) || break
    if [ "$rate" != wait ]; then
        lease=$(renewed) || break
        if [ "$lease" = yes ]; then
            confirm=$(state running) || break
            [ "$confirm" = "$rate" ] || break
            printf 'acm=configured gen=%s input=%s mbps=%s node=1\n' "$gen" "$pair" "$rate"
            exit 0
        fi
    fi
    left=$((left-1)); /bin/sleep 0.20
done
/usr/sbin/sysctl -w "kern.nxacm_stop=$gen" >/dev/null 2>&1 || :
fail 'Enumeration not confirmed. Stop requested for this generation only.'
