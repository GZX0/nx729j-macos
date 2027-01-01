#!/bin/sh
# SPDX-License-Identifier: MIT
# Manual USB2 restart. Never repeats a request, authorizes outlets, or
# attempts a role switch. Initial launch must use the matching HID tool.
set -efu
unset ENV BASH_ENV CDPATH
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C
fail() { printf '%s\n' "$1" >&2; exit 1; }
case "$#-${1-}" in
    1-status) /usr/sbin/sysctl -n kern.nxreplug kern.nxhost kern.nxhid_watch; exit 0 ;;
    1-check|1-start) action=$1 ;;
    *) echo 'Usage: sh nx729j-replug.sh status|check|start' >&2; exit 2 ;;
esac
[ "$(/usr/bin/uname -s)" = Darwin ] && [ "$(/usr/bin/id -u)" = 0 ] || fail 'Requires root on macOS.'
trusted() {
    [ ! -L "$1" ] || return 1
    perms=$(/usr/bin/stat -f '%u:%Lp' "$1") || return 1
    case "$perms" in 0:[0-7][0145][0145]|0:0[0-7][0145][0145]) return 0 ;; *) return 1 ;; esac
}
case "$0" in
    /*/nx729j-replug.sh) dir=${0%/*} ;;
    */nx729j-replug.sh) dir=./${0%/*} ;;
    nx729j-replug.sh) dir=. ;;
    *) fail 'Run by filename.' ;;
esac
[ ! -L "$dir" ] && cd -P -- "$dir" && trusted . || fail 'Need a trusted helper directory.'
for script in ./nx729j-replug.sh ./nx729j-hid-watch.inc ./nx729j-host.sh; do
    [ -f "$script" ] && trusted "$script" || fail 'Need trusted helper files.'
done
. ./nx729j-hid-watch.inc
for key in nxreplug_check nxreplug_start nxhid_keep; do
    [ "$(/usr/sbin/sysctl -n "kern.$key")" = 0 ] || fail 'Missing USB2 interface.'
done

base=0; born=0; mode=0; changed=0; count=0; gen=0; pair=0; native=0
snapshot() {
    row=$(/usr/sbin/sysctl -n kern.nxreplug && printf '#') || return 1
    printf '%s\n' "$row" | /usr/bin/awk -v phase="$1" -v b="$base" -v p="$born" -v m="$mode" \
        -v d="$changed" -v c="$count" -v g="$gen" -v t="$pair" -v os="$native" '
        function num(i,k,max, v) {
            if (index($i,k "=")!=1) exit 1
            v=substr($i,length(k)+2)
            if (length(v)>10 || v!~/^(0|[1-9][0-9]*)$/ || v+0>max) exit 1
            return v+0
        }
        NR==2 && $0=="#" {done=1;next}
        NR!=1 || length($0)>320 || $0!~/^[a-z0-9=_ ]+$/ || $0~/^ |  | $/ {exit 1}
        $0=="replug=busy" && phase!="before" {out="wait";next}
        {
            if ((NF!=13 && NF!=14) || length($10)!=11 || $10!~/^offset=[0-9a-f]+$/) exit 1
            x=num(2,"base",2147483645); y=num(3,"original",4294967292); z=num(4,"mode",4)
            q=num(5,"changed",1); u=num(6,"gen",2147483647); v=num(7,"input",4294967294)
            n=num(8,"count",4294967294); stage=num(9,"stage",9); tries=num(11,"attempts",1)
            polls=num(12,"polls",2000); allow=num(13,"eligible",1)
            system_hid=(NF==14 ? num(14,"native",1) : 0)
            if (x<3 || !y || !z || (z==2 && system_hid)) exit 1
            if (phase=="before") {
                if (!allow || $1!~/^replug=(parked|disconnected|checked|rejected)$/ ||
                    ($1=="replug=parked" && q) || ($1=="replug=disconnected" && !q)) exit 1
                out=sprintf("%.0f %.0f %u %u %.0f %u",x,y,z,q,n,system_hid)
                next
            }
            if (x!=b || y!=p || z!=m || q!=d || u!=g || v!=t || os!=system_hid) exit 1
            if (phase=="check" && n==c && $1=="replug=checking" && !allow) out="wait"
            if (phase=="check" && n==c && $1=="replug=checked" && allow && stage==5 && !tries && !polls) out="checked"
            if (phase=="start" && n==c && $1=="replug=starting" && !allow) out="wait"
            if (phase=="start" && n==c+1 && $1=="replug=running" && !allow &&
                stage==9 && tries==1 && polls) out="running"
        }
        END {if (!done || NR!=2 || !out) exit 1;print out}'
}
capture() {
    rows=$(/usr/bin/env -i PATH="$PATH" LC_ALL=C /bin/sh ./nx729j-host.sh "$@" &&
           printf '#') || return 1
    printf '%s\n' "$rows" | /usr/bin/awk -v b="$base" -v p="$born" -v m="$mode" '
        function num(i,k,max, v) {
            if (index($i,k "=")!=1) exit 1
            v=substr($i,length(k)+2)
            if (length(v)>10 || v!~/^(0|[1-9][0-9]*)$/ || v+0>max) exit 1
            return v+0
        }
        NR==1 {
            if ($1!="sample" || NF!=9 || $9!="host_request=0") exit 1
            g=num(2,"gen",2147483647); i=num(3,"input",4294967294)
            if (g<=b || i<=p || num(5,"uv",5250000)<4750000 ||
                (m==1 && $4!~/^status=[48]02b0000$/) || (m==2 && $4!="status=403d0000") ||
                (m>=3 && $4!="status=406b0000")) exit 1
            num(6,"ua",2147483646); age=num(7,"port_ms",1499)
            num(8,"input_ms",age-1)
        }
        NR==2 && NF==4 && $1=="pd_cache=ready" && $2=="gen=" g &&
            length($3)==12 && $3~/^rdo=[0-9a-f]+$/ && $4~/^bc=[0-3]$/ &&
            (m!=2 || $3=="rdo=00000000") {ok=1}
        NR==3 && $0=="#" {done=1}
        END {if (NR!=3 || !done || !ok) exit 1;printf "%.0f %.0f\n",g,i}'
}
wait_state() {
    left=20
    while [ "$left" -gt 0 ]; do
        result=$(snapshot "$1") || return 1
        [ "$result" = wait ] || return 0
        left=$((left-1)); /bin/sleep 0.10
    done
    return 1
}
initial=$(snapshot before) || fail 'No reusable stopped USB2 host.'
set -- $initial
base=$1; born=$2; mode=$3; changed=$4; count=$5; native=$6
kind=replug
[ "$mode" != 2 ] || kind=source
first=$(capture "sample-$kind-first") || fail 'No first USB2 pair.'
set -- $first
gen=$1; pair=$2
/usr/sbin/sysctl -w "kern.nxreplug_check=$gen" >/dev/null || fail 'Check rejected.'
wait_state check || fail 'No matching stopped controller. Read status.'
printf 'replug=checked base=%s gen=%s input=%s mode=%s\n' "$base" "$gen" "$pair" "$mode"
[ "$action" = start ] || exit 0
second=$(capture "sample-$kind-follow" "$gen" "$pair") || fail 'No second USB2 pair.'
set -- $second
[ "$1" -eq "$((gen+1))" ] && [ "$2" -eq "$((pair+1))" ] || fail 'Nonconsecutive pair.'
gen=$1; pair=$2
/usr/sbin/sysctl -w "kern.nxreplug_start=$gen" >/dev/null || fail 'Restart rejected.'
wait_state start || fail 'Controller reset not confirmed. No retry sent.'
# Acknowledging HCRST never suffices. Only report a persistent session
# after at least two fresh UCSI and USBIN rounds and one active HID.
if [ "$native" = 1 ]; then
    # A renewed watch alone cannot prove the second OS controller bound.
    if ! line=$(native_observe "$gen" "$pair" "$mode"); then
        if [ "$(snapshot start)" = running ]; then
            /usr/sbin/sysctl -w kern.nxhid_keep=0 >/dev/null 2>&1 || :
        fi
        fail 'No matching system HID after replug. Check nxnative and nxhost.'
    fi
else
    line=$(watch_observe "$gen" "$pair" "$mode") || fail 'Input not confirmed. Check status before stopping.'
fi
[ "$(snapshot start)" = running ] || fail 'Host ended before confirmation.'
printf '%s\n' "$line"
