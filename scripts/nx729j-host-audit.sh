#!/bin/sh
# SPDX-License-Identifier: MIT
# Run from a trusted installation on the phone. For audit-hub keep the
# externally powered dock empty, HDMI disconnected. For audit-otg keep
# PD disconnected and sample the connector first with nx729j-usb-role.sh
# staged-sample. Leave the cable still. Downstream occupancy cannot be inferred
# from VBUS. Only the kernel can check the live connector and handoff.
# This audit does not start xHCI, map DMA, configure a PHY or enable VBUS.
set -efu
unset CDPATH ENV BASH_ENV
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C
IFS=' '

stop() { printf '%s\n' "$1" >&2; exit 1; }
usage() {
    echo 'Usage: sh nx729j-host-audit.sh audit-hub|audit-otg' >&2
    exit 2
}
[ "$#" = 1 ] || usage
case "$1" in
    audit-hub) otg=0; helper=./nx729j-host.sh; action=sample-input ;;
    audit-otg) otg=1; helper=./nx729j-otg.sh; action=source-sense ;;
    *) usage ;;
esac
[ "$(/usr/bin/uname -s)" = Darwin ] && [ "$(/usr/bin/id -u)" = 0 ] ||
    stop 'The dock audit requires root on macOS.'

# Never source a helper or search PATH for it. Pin the physical working
# directory, reject symlinks and reject group/other write permissions.
trusted() {
    [ ! -L "$1" ] || return 1
    attrs=$(/usr/bin/stat -f '%u:%Lp' "$1") || return 1
    case "$attrs" in
        0:[0-7][0145][0145]|0:0[0-7][0145][0145]) return 0 ;;
        *) return 1 ;;
    esac
}
case "$0" in
    /*/nx729j-host-audit.sh) dir=${0%/*} ;;
    */nx729j-host-audit.sh) dir=./${0%/*} ;;
    nx729j-host-audit.sh) dir=. ;;
    *) stop 'Run the installed audit script by filename.' ;;
esac
[ ! -L "$dir" ] && cd -P -- "$dir" && trusted . &&
    [ -f ./nx729j-host-audit.sh ] && trusted ./nx729j-host-audit.sh &&
    [ -f "$helper" ] && trusted "$helper" ||
    stop 'Need both trusted scripts in the same root-owned directory.'

# Retain trailing newlines with a sentinel. Accept exactly one kernel row.
# Before sampling return only the last completed connector and input IDs.
audit_row() {
    wire=$(/usr/sbin/sysctl -n kern.nxhost_audit && printf '#') || return 1
    printf '%s\n' "$wire" | /usr/bin/awk -v want="$1" -v pair="$2" -v otg="$otg" '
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
        # The display observer shares this history. A previous report
        # supplies two serial numbers only, never the requested audit.
        screen=(!want && NF==13 && $13~/^display=(cc1|cc2|unknown)$/)
        if (screen && $1=="audit=observed") {
            if ($4!="step=handoff" || $5!="rail=2" || $6!="page=000" ||
                $7!="phy=3" || $8!="err=0" || $13=="display=unknown") exit 1
        } else if (screen && $1!="audit=blocked") exit 1
        if ((NF!=12 && NF!=13) || (NF==13 && !screen && $13!~/^otg=(cc1|cc2|unknown)$/) ||
            (want && NF!=12+otg) || (!screen && $1!~/^audit=(pass|blocked)$/) || $4!~/^step=(maps|rails|dock|handoff)$/ ||
            $6!~/^page=[0-9a-f]+$/ || length($6)!=8 ||
            $9!~/^reg=[0-9a-f]+$/ || length($9)!=12 ||
            $10!~/^value=[0-9a-f]+$/ || length($10)!=14 ||
            $11!="writes=0" || $12!="dma=0") exit 1
        gen=number(2,"gen",2,2147483647); input=number(3,"input",1,4294967295)
        rail=number(5,"rail",-2147483648,2147483647)
        phy=number(7,"phy",0,4294967295); err=number(8,"err",0,4294967295)
        if ($1=="audit=pass" && ($4!="step=handoff" || rail!=2 || $6!="page=000" ||
            !phy || err || (NF==13 && ($13=="otg=unknown" || phy!=3)))) exit 1
        if (want && (gen!=want || input!=pair)) exit 1
        out=want ? $0 : sprintf("%.0f %.0f",gen,input)
    }
    END {if (!done || NR!=2 || !out) exit 1; print out}'
}
baseline() {
    gate=$(/usr/sbin/sysctl -n kern.nxhost_audit_start && printf '#') || return 1
    [ "$gate" = '0
#' ] && audit_row 0 0
}
before=$(baseline) || stop 'Need an idle audit interface on the new kernel.'
rows=$(/usr/bin/env -i PATH="$PATH" LC_ALL=C /bin/sh "$helper" "$action" &&
       printf '#') || stop 'USBIN measurement failed.'

# The companion already checks a fresh, acknowledged GET and the matching
# raw contract status on PD. Require one OTG row or two PD rows, no stale IDs.
# RDO and BC are observations only. Neither determines the input voltage.
ids=$(printf '%s\n' "$rows" | /usr/bin/awk -v before="$before" -v otg="$otg" '
    function uint(i,k,lo,hi,   s) {
        s=substr($i,length(k)+2)
        if (index($i,k "=")!=1 || s!~/^(0|[1-9][0-9]*)$/ || length(s)>10 ||
            s+0<lo || s+0>hi) exit 1
        return s+0
    }
    BEGIN {split(before,old," ")}
    NR==3-otg && $0=="#" {done=1; next}
    NR>2-otg || length($0)>192 || $0!~/^[a-z0-9=_ ]+$/ || $0~/^ |  | $/ {exit 1}
    NR==1 {
        if (NF!=9 || $1!="sample" || $9!="host_request=0") exit 1
        if (otg ? $4!="status=403d0000" : $4!~/^status=([48]02b|406b)0000$/) exit 1
        gen=uint(2,"gen",3,2147483647); pair=uint(3,"input",1,4294967295)
        if (gen<=old[1] || pair<=old[2]) exit 1
        uint(5,"uv",4500000,otg?5500000:9500000); uint(6,"ua",0,otg?0:2147483646)
        age=uint(7,"port_ms",1,1999); uint(8,"input_ms",0,age-1)
    }
    NR==2 {
        if (NF!=4 || $1!="pd_cache=ready" || uint(2,"gen",gen,gen)!=gen ||
            $3!~/^rdo=[0-9a-f]+$/ || length($3)!=12 || $4!~/^bc=[0-3]$/) exit 1
    }
    END {if (!done || NR!=3-otg) exit 1; printf "%.0f %.0f\n",gen,pair}') ||
    stop 'Need a fresh matching sample for this attachment.'
set -- $ids
[ "$#" = 2 ] && [ "$(baseline)" = "$before" ] || stop 'Audit state changed during sampling.'
/usr/sbin/sysctl -w "kern.nxhost_audit_start=$1" >/dev/null ||
    stop 'Audit request rejected. No retry sent.'

left=24
while :; do
    result=$(audit_row "$1" "$2") || stop 'Audit result unavailable or inconsistent. No retry sent.'
    case "$result" in
        pending) ;;
        audit=pass\ *) printf '%s\n' "$result"; exit 0 ;;
        audit=blocked\ *) printf '%s\n' "$result"; exit 1 ;;
        *) stop 'Unexpected audit state.' ;;
    esac
    [ "$left" -gt 0 ] || stop 'Audit still pending. No retry sent.'
    left=$((left-1))
    /bin/sleep 0.10
done
