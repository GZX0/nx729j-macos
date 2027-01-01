#!/bin/sh
# SPDX-License-Identifier: MIT
# Read-only inspection of a powered USB-C display. Keep the cable still.
# HPD may be high and a previous PAN may have expired or been withdrawn.
# Only the kernel checks live CC. This observation grants no host or HID
# access and performs no PHY, VBUS, power, DMA or controller writes.
set -efu
unset CDPATH ENV BASH_ENV
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C
IFS=' '
stop() { printf '%s\n' "$1" >&2; exit 1; }
if [ "$#" != 1 ] || [ "$1" != audit-display ]; then
    echo 'Usage: sh nx729j-display-audit.sh audit-display' >&2
    exit 2
fi
[ "$(/usr/bin/uname -s)" = Darwin ] && [ "$(/usr/bin/id -u)" = 0 ] ||
    stop 'The display audit requires root on macOS.'

# Pin the physical directory before invoking its root-owned sampler.
trusted() {
    [ ! -L "$1" ] || return 1
    attrs=$(/usr/bin/stat -f '%u:%Lp' "$1") || return 1
    case "$attrs" in
        0:[0-7][0145][0145]|0:0[0-7][0145][0145]) return 0 ;;
        *) return 1 ;;
    esac
}
case "$0" in
    /*/nx729j-display-audit.sh) dir=${0%/*} ;;
    */nx729j-display-audit.sh) dir=./${0%/*} ;;
    nx729j-display-audit.sh) dir=. ;;
    *) stop 'Run the installed display audit by filename.' ;;
esac
[ ! -L "$dir" ] && cd -P -- "$dir" && trusted . &&
    [ -f ./nx729j-display-audit.sh ] && trusted ./nx729j-display-audit.sh &&
    [ -f ./nx729j-host.sh ] && trusted ./nx729j-host.sh ||
    stop 'Need both trusted scripts in the same root-owned directory.'

# Retain trailing newlines. Require one unambiguous display result, even
# if the shared audit cache contains a result from a different operation.
audit_row() {
    wire=$(/usr/sbin/sysctl -n kern.nxhost_audit && printf '#') || return 1
    printf '%s\n' "$wire" | /usr/bin/awk -v want="$1" -v pair="$2" '
    function number(i,k,lo,hi,   s) {
        s=substr($i,length(k)+2)
        if (index($i,k "=")!=1 || s!~/^(0|-?[1-9][0-9]*)$/ || length(s)>11 ||
            s+0<lo || s+0>hi) exit 1
        return s+0
    }
    NR==2 && $0=="#" {done=1; next}
    NR!=1 || length($0)>256 || $0!~/^[a-z0-9=_ -]+$/ || $0~/^ |  | $/ {exit 1}
    !want && $0=="audit=idle" {out="0 0"; next}
    want && ($0=="audit=busy" || $0==("audit=running gen=" want)) {out="pending"; next}
    {
        if (NF!=13 || ($1!~/^audit=(observed|blocked)$/ && (want || $1!="audit=checked")) || $4!~/^step=(maps|rails|dock|handoff)$/ ||
            $6!~/^page=[0-9a-f]+$/ || length($6)!=8 ||
            $9!~/^reg=[0-9a-f]+$/ || length($9)!=12 ||
            $10!~/^value=[0-9a-f]+$/ || length($10)!=14 ||
            $11!="writes=0" || $12!="dma=0" || $13!~/^display=(cc1|cc2|unknown)$/) exit 1
        gen=number(2,"gen",2,2147483647); input=number(3,"input",1,4294967295)
        number(5,"rail",-2147483648,2147483647)
        number(7,"phy",0,4294967295); number(8,"err",0,4294967295)
        if (($1=="audit=observed" || $1=="audit=checked") && ($4!="step=handoff" || $5!="rail=2" || $6!="page=000" ||
            $7!="phy=3" || $8!="err=0" || $13=="display=unknown")) exit 1
        if (want && (gen!=want || input!=pair)) exit 1
        out=want ? $0 : sprintf("%.0f %.0f",gen,input)
    }
    END {if (!done || NR!=2 || !out) exit 1; print out}'
}
baseline() {
    gate=$(/usr/sbin/sysctl -n kern.nxscreen_audit_start && printf '#') || return 1
    [ "$gate" = '0
#' ] && audit_row 0 0
}
before=$(baseline) || stop 'Need an idle display audit interface.'
# The trusted helper checks registered UCSI, balanced ACKs, battery USB
# input and two incrementing serials. It issues exactly one GET per cache.
rows=$(/usr/bin/env -i PATH="$PATH" LC_ALL=C /bin/sh ./nx729j-host.sh sample-input &&
       printf '#') || stop 'USBIN measurement failed.'
ids=$(printf '%s\n' "$rows" | /usr/bin/awk -v before="$before" '
    function uint(i,k,lo,hi,   s) {
        s=substr($i,length(k)+2)
        if (index($i,k "=")!=1 || s!~/^(0|[1-9][0-9]*)$/ || length(s)>10 ||
            s+0<lo || s+0>hi) exit 1
        return s+0
    }
    BEGIN {split(before,old," ")}
    NR==3 && $0=="#" {done=1; next}
    NR>2 || length($0)>192 || $0!~/^[a-z0-9=_ ]+$/ || $0~/^ |  | $/ {exit 1}
    NR==1 {
        if (NF!=9 || $1!="sample" || $4!="status=406b0000" || $9!="host_request=0") exit 1
        gen=uint(2,"gen",3,2147483647); pair=uint(3,"input",1,4294967295)
        if (gen<=old[1] || pair<=old[2]) exit 1
        uint(5,"uv",4500000,9500000); uint(6,"ua",0,2147483646)
        age=uint(7,"port_ms",1,1999); uint(8,"input_ms",0,age-1)
    }
    NR==2 {
        if (NF!=4 || $1!="pd_cache=ready" || uint(2,"gen",gen,gen)!=gen ||
            $3!~/^rdo=[0-9a-f]+$/ || length($3)!=12 || $3=="rdo=00000000" || $4!~/^bc=[0-3]$/) exit 1
    }
    END {if (!done || NR!=3) exit 1; printf "%.0f %.0f\n",gen,pair}') ||
    stop 'Need a new paired 4.50-9.50 V USB input and a powered display.'
set -- $ids
[ "$#" = 2 ] && [ "$(baseline)" = "$before" ] || stop 'Audit state changed during sampling.'
/usr/sbin/sysctl -w "kern.nxscreen_audit_start=$1" >/dev/null ||
    stop 'Display audit rejected. No retry sent.'

left=24
while :; do
    result=$(audit_row "$1" "$2") || stop 'Display audit result inconsistent. No retry sent.'
    case "$result" in
        pending) ;;
        audit=observed\ *) printf '%s\n' "$result"; exit 0 ;;
        audit=blocked\ *) printf '%s\n' "$result"; exit 1 ;;
        *) stop 'Unexpected display audit state.' ;;
    esac
    [ "$left" -gt 0 ] || stop 'Display audit still pending. No retry sent.'
    left=$((left-1))
    /bin/sleep 0.10
done
