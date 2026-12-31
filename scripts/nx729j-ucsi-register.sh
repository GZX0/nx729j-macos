#!/bin/sh
# SPDX-License-Identifier: MIT
# UCSI 1.x connector-1 event registration on a live NX729J staged session.
# The kernel owns the bounded capability, notification, GET and ACK sequence.
# No PAN subscription, role change, status masking, reset or fallback here.
set -efu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C

stop() { printf '%s\n' "$1" >&2; exit 1; }
usage() { echo 'Usage: sh nx729j-ucsi-register.sh [status|staged-register]' >&2; exit 2; }
[ "$#" -le 1 ] || usage
case "${1-status}" in
    status) action=status ;;
    staged-register) action=register ;;
    *) usage ;;
esac

# A single invocation keeps the live interval short. The duplicate event,
# PAN and gate rows bracket the connector and battery observations. A cache
# transition or an extra line cannot supply a missing prerequisite.
snapshot() {
    set -- "$1" "${2-}" "${3-}" kern.nxucsi_events kern.nxpan_rx
    if [ "$1" != status ]; then
        set -- "$@" kern.nxadsp_start kern.nxglink_start kern.nxucsi_start \
            kern.nxpan kern.nxbat kern.nxucsi kern.nxpan kern.nxucsi_start kern.nxucsi_events
    fi
    mode=$1 previous=$2 version=$3
    shift 3
    rows=$(/usr/sbin/sysctl -n "$@" 2>/dev/null && printf '#') || return 1
    printf '%s\n' "$rows" | awk -v mode="$mode" -v previous="$previous" -v version="$version" '
    function value(i,k) {
        if (index($i,k "=")!=1) exit 1
        return substr($i,length(k)+2)
    }
    function uint(i,k,limit,   s) {
        s=value(i,k)
        if (s!~/^(0|[1-9][0-9]*)$/ || length(s)>10 || s+0>limit) exit 1
        return s+0
    }
    function signed_number(i,k,   s) {
        s=value(i,k)
        if (s!~/^(0|-?[1-9][0-9]*)$/ || length(s)>11 || s+0<=-2147483648 || s+0>=2147483647) exit 1
        return s+0
    }
    function hexword(i,k,n,   s) {
        s=value(i,k)
        if (length(s)!=n || s!~/^[0-9a-f]+$/) exit 1
        return s
    }
    BEGIN {max=4294967295; endrow=mode=="status" ? 3 : 12}
    NR==endrow {if ($0!="#") exit 1; done=1; next}
    NR>endrow || length($0)>511 || $0!~/^[a-z0-9=_ -]+$/ || $0~/^ |  | $/ {exit 1}
    NR==1 {
        if ((NF!=14 && NF!=16) || $1!="events") exit 1
        gen=uint(2,"gen",max); basic=uint(3,"basic",1); ports=uint(4,"ports",255)
        enabled=uint(5,"enabled",1); seen=uint(6,"indications",max); confirmed=uint(7,"confirmed",max)
        last=uint(8,"last_gen",max); raw=hexword(9,"last_status",8); cci=hexword(10,"cci",8)
        reads=uint(11,"reads",max); bells=uint(12,"bells",max)
        busy=uint(13,"busy",1); diagnostic=uint(14,"diagnostic",1)
        # Newer builds also publish the PPM feature word and the
        # advertised Alt Mode count. Neither grants a mux or data role.
        if (NF==16) {
            features=hexword(15,"features",4); modes=uint(16,"am_count",255)
            if (!enabled && (features!~/^0000$/ || modes)) exit 1
        }
        if (confirmed>seen || last>gen || (!confirmed && (last || raw!~/^00000000$/)) ||
            (confirmed && !last) || (enabled && (!basic || ports!=1))) exit 1
        events=$0; next
    }
    NR==2 {
        if (NF!=19 || $1!="pan_rx=1") exit 1
        accepted=uint(2,"port0",max); early=uint(3,"early",max)
        uint(4,"foreign",max); uint(5,"legacy",max); uint(6,"invalid",max); uint(7,"other",max)
        if (early>accepted || $8!~/^last=(none|port0|foreign|legacy|invalid|other)$/) exit 1
        uint(9,"age_ms",max); uint(11,"type",max); uint(12,"bytes",max); hexword(16,"svid",4)
        split("op port orientation mux pin hpd irq",keys," ")
        for (i=1;i<=7;i++) {
            j=i==1 ? 10 : i<=4 ? i+11 : i+12
            if (value(j,keys[i])!="-1") uint(j,keys[i],i<=4 ? 255 : i==5 ? 63 : 1)
        }
        rx=$0; next
    }
    NR==3 || NR==4 || NR==5 || NR==10 {if ($0!~/^3$/) exit 1; next}
    NR==6 {
        if (NF!=5 || $1!="pan=listening" || $2!="wait=0" || $5!="err=0") exit 1
        notices=uint(3,"notices",max)
        if (notices!=uint(4,"confirmed",max) || notices>accepted-early) exit 1
        pan=$0; next
    }
    NR==7 {
        # A connector event can withdraw the old battery reading during the
        # request. Only the admission check requires a complete PMIC round.
        if (mode=="before") {
            if (NF!=8 || $1!="phase=6" || $4!="details=1") exit 1
            uint(2,"percent",100); usb=uint(3,"usb",1); state=uint(5,"status",4)
            uv=signed_number(6,"uv"); ua=signed_number(7,"ua"); signed_number(8,"decic")
            if (!state || uv<1000 || (state==1 && (!usb || ua<=-1000)) || (state==2 && ua>=1000)) exit 1
        }
        next
    }
    NR==8 {
        if (!gen || uint(2,"gen",max)!=gen || $3!~/^version=(0110|0120)$/) exit 1
        ver=value(3,"version"); window=uint(NF,"window_ms",5000)
        if ($1=="ucsi=ready") {
            if (NF!=6) exit 1
            status=hexword(4,"status",8); uint(5,"age_ms",3999)
        } else if (mode!="before" || NF!=5 || $1!="ucsi=expired" || $4!="err=0") exit 1
        if (!basic || busy || diagnostic || cci!~/^20000000$/ || seen!=confirmed) exit 1
        if (mode=="before") {
            # Only request 5 sets basic, after its own ACK. A later ordinary
            # GET may preserve that proof, but must have its own final ACK.
            if (gen==max || enabled || ports || seen || window<1500 || reads<(gen==1 ? 5 : 3)) exit 1
        } else {
            # A second event needs ACK+port-1 corroboration and a
            # separate status/ACK round before the final clean sample.
            if (gen!=previous+1 || ver!=version || !enabled || ports!=1 || seen>2 ||
                (seen==2 && !bells) || (seen && (last!=gen || substr(raw,5,1)~/[89a-f]/)) ||
                reads<7+2*seen) exit 1
        }
        next
    }
    NR==9 {if ($0!=pan) exit 1; next}
    NR==11 {if ($0!=events) exit 1; next}
    END {
        if (!done || NR!=endrow) exit 1
        if (mode=="before") {printf "%.0f %s\n",gen,ver; exit}
        print events
        print rx
        if (mode=="after") {
            printf "registration=confirmed command_ack=1 connector_ack=%u status=%s\n",confirmed,status
            print "USB role and enumeration remain unverified."
        }
    }'
}

if [ "$action" = status ]; then
    snapshot status || stop 'UCSI event or PAN receive cache unavailable.'
    exit 0
fi
[ "$(uname -s)" = Darwin ] && [ "$(id -u)" = 0 ] || stop 'staged-register requires root on macOS.'
baseline=$(snapshot before) || stop 'Need an acknowledged staged-notify, listening PAN, healthy battery and a 1500 ms window.'
set -- $baseline
[ "$#" = 2 ] || stop 'Invalid registration baseline.'
/usr/sbin/sysctl -w kern.nxucsi_start=6 >/dev/null 2>&1 || stop 'Registration rejected. No retry sent.'

# Poll only the staged gate. The worker can return the old generation if a
# PAN arrives before submission. Never replay, including after a lost reply.
remaining=6
while :; do
    gate=$(/usr/sbin/sysctl -n kern.nxucsi_start 2>/dev/null && printf '#') ||
        stop 'Registration gate unavailable. No retry sent.'
    case "$gate" in
        '3
#') snapshot after "$1" "$2" || stop 'Registration ACK or generation unconfirmed. No retry sent.'
            exit 0 ;;
        '2
#') [ "$remaining" -gt 0 ] || stop 'Registration timed out. No retry sent.'
            remaining=$((remaining-1))
            sleep 1 ;;
        *) stop 'Registration did not complete. No retry sent.' ;;
    esac
done
