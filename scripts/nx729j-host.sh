#!/bin/sh
# SPDX-License-Identifier: MIT
# Run on the NX729J, over one SSH session. staged-hub is for an empty,
# externally powered PD dock. Keep the dock connected throughout.
# No ADSP start, notification setup, VBUS request, role change or retry.
set -efu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C

stop() { printf '%s\n' "$1" >&2; exit 1; }
usage() { echo 'Usage: sh nx729j-host.sh [status|staged-hub]' >&2; exit 2; }
[ "$#" -le 1 ] || usage
case "${1-status}" in
    status) /usr/sbin/sysctl -n kern.nxhost kern.nxucsi_events kern.nxucsi kern.nxusbinput kern.nxpan
        exit 0 ;;
    staged-hub) ;;
    *) usage ;;
esac
[ "$(uname -s)" = Darwin ] && [ "$(id -u)" = 0 ] || stop 'staged-hub requires root on macOS.'

# Read the connector before the USB input. A strictly younger input then
# proves ordering even across separate sysctl reads. Bracket both readings
# with matching events, gate and PAN caches. Only the kernel can revalidate
# those readings under the PMIC lock and sample CC at the point of use.
snapshot() {
    rows=$(/usr/sbin/sysctl -n kern.nxhost kern.nxadsp_start kern.nxglink_start \
        kern.nxucsi_events kern.nxucsi_start kern.nxpan kern.nxbat kern.nxucsi \
        kern.nxusbinput kern.nxpan kern.nxucsi_start kern.nxucsi_events 2>/dev/null && printf '#') || return 1
    printf '%s\n' "$rows" | awk -v phase="$1" -v prior="${2-}" '
    function val(i,k) {
        if (index($i,k "=")!=1) exit 1
        return substr($i,length(k)+2)
    }
    function uint(i,k,limit,   s) {
        s=val(i,k)
        if (s!~/^(0|[1-9][0-9]*)$/ || length(s)>10 || s+0>limit) exit 1
        return s+0
    }
    function sint(i,k,   s) {
        s=val(i,k)
        if (s!~/^(0|-?[1-9][0-9]*)$/ || length(s)>11 || s+0<=-2147483648 || s+0>=2147483647) exit 1
        return s+0
    }
    function word(i,k,n,   s) {
        s=val(i,k)
        if (length(s)!=n || s!~/^[a-f0-9]+$/) exit 1
        return s
    }
    BEGIN {max=4294967295; split(prior,b," ")}
    NR==13 {if ($0!="#") exit 1; done=1; next}
    NR>13 || length($0)>511 || $0!~/^[a-z0-9=_ -]+$/ || $0~/^ |  | $/ {exit 1}
    NR==1 {
        if (NF!=20 || $1!~/^host=(idle|retry)$/ || $8!="pinned=0" || $13!="writes=0") exit 1
        split("host gen step input rail page dma pinned phy err reg value writes repeater xhc result completions halted mbps config",keys," ")
        for (j=1;j<=20;++j) if (val(j,keys[j])!~/^-?[a-z0-9]+$/) exit 1
        host=uint(2,"gen",2147483647)
        if (($1=="host=idle")!=(host==0)) exit 1
        next
    }
    NR==2 || NR==3 || NR==5 || NR==11 {if ($0!~/^3$/) exit 1; next}
    NR==4 {
        if ((NF!=14 && NF!=16) || $1!="events" || $3!="basic=1" || $4!="ports=1" ||
            $5!="enabled=1" || $10!="cci=20000000" || $13!="busy=0" || $14!="diagnostic=0") exit 1
        gen=uint(2,"gen",2147483647)
        if (gen<2 || host>gen || (phase=="before" ? gen==2147483647 : gen!=b[1]+1 || host!=b[2])) exit 1
        seen=uint(6,"indications",max); last=uint(8,"last_gen",max); raw=word(9,"last_status",8)
        reads=uint(11,"reads",max); uint(12,"bells",max)
        if (seen!=uint(7,"confirmed",max) || reads<3 || last>gen ||
            (!seen && (last || raw!~/^00000000$/)) || (seen && !last)) exit 1
        caps=NF==16 ? word(15,"features",4) "-" uint(16,"am_count",255) : "-"
        if (phase!="before" && (caps!=b[5] || seen<b[6] || seen>b[6]+1 ||
            (seen==b[6] ? last!=b[7] || raw!=b[8] : last!=gen || reads<5 || substr(raw,5,1)~/[89a-f]/))) exit 1
        events=$0; next
    }
    NR==6 || NR==10 {
        if ($0!="pan=listening wait=0 notices=0 confirmed=0 err=0") exit 1
        next
    }
    NR==7 {
        if (NF!=8 || $1!="phase=6" || $3!="usb=1" || $4!="details=1") exit 1
        uint(2,"percent",100); state=uint(5,"status",4); uv=sint(6,"uv")
        ua=sint(7,"ua"); sint(8,"decic")
        if (!state || uv<1000 || (state==1 && ua<=-1000) || (state==2 && ua>=1000)) exit 1
        next
    }
    NR==8 {
        if (uint(2,"gen",max)!=gen || $3!~/^version=(0110|0120)$/) exit 1
        version=val(3,"version"); window=uint(NF,"window_ms",5000)
        if ($1=="ucsi=ready") {
            if (NF!=6) exit 1
            status=word(4,"status",8); age=uint(5,"age_ms",3999)
        } else if (phase!="before" || NF!=5 || $1!="ucsi=expired" || $4!="err=0") exit 1
        # Leave enough of the four-second connector lifetime for the
        # 1800 ms kernel worker. Never mask sticky change bits (e.g. 5a44).
        if (phase!="before" && (version!=b[4] || status!~/^[48]02b0000$/ || age>=2000)) exit 1
        if (phase=="handoff" && (status!=b[9] || age<b[10] || seen!=b[6])) exit 1
        next
    }
    NR==9 {
        pair=uint(2,"gen",max); win=uint(NF,"window_ms",5000)
        if ($1=="usb_input=ready") {
            if (!pair || NF!=6) exit 1
            v=sint(3,"uv"); a=sint(4,"ua"); ms=uint(5,"age_ms",3999)
        } else if (NF!=4 || $1!~/^usb_input=(idle|expired)$/ || $3!="err=0") exit 1
        if (phase=="handoff") {
            if ($1!="usb_input=ready" || pair!=b[3]+1 || ms>=age || v<4500000 || v>5500000 || a<0) exit 1
        } else if (pair==max || (phase=="get" && (pair!=b[3] || win<500 || window<500))) exit 1
        next
    }
    NR==12 {if ($0!=events) exit 1; next}
    END {
        if (!done || NR!=13) exit 1
        if (phase=="before" && (window<1500 || win<1500)) {print "wait"; exit}
        if (phase=="handoff") {printf "%.0f %.0f\n",gen,pair; exit}
        printf "%.0f %.0f %.0f %s %s %.0f %.0f %s %s %u\n", \
            phase=="get" ? gen-1 : gen,host,pair,version,caps,seen,last,raw,status ? status : "-",age
    }'
}

# Registration may withdraw the battery reading until the normal refresh.
# During that refresh the cached connector can briefly report offline.
# Do not derive a baseline from those rows. Wait for a complete new round.
# No commands are sent in this loop or any other polling loop.
left=12
while :; do
    batrow=$(/usr/sbin/sysctl -n kern.nxbat) || stop 'Battery cache unavailable.'
    case "$batrow" in
        phase=6\ *) base=$(snapshot before) || stop 'Need idle host, registered UCSI, quiet listening PAN and USB power.' ;;
        phase=[1-5]\ *|phase=1[01]\ *) base=wait ;;
        *) stop 'Battery session unavailable.' ;;
    esac
    [ "$base" = wait ] || break
    [ "$left" -gt 0 ] || stop 'No sampling window.'
    left=$((left-1))
    sleep 1
done
/usr/sbin/sysctl -w kern.nxucsi_start=1 >/dev/null || stop 'UCSI GET rejected. No retry sent.'
left=32
while :; do
    gate=$(/usr/sbin/sysctl -n kern.nxucsi_start && printf '#') || stop 'UCSI gate unavailable.'
    case "$gate" in
        '3
#') break ;;
        '2
#') ;;
        *) stop 'UCSI GET unconfirmed. No retry sent.' ;;
    esac
    [ "$left" -gt 0 ] || stop 'UCSI GET timed out.'
    left=$((left-1))
    sleep 0.10
done
conn=$(snapshot get "$base") || stop 'No fresh clean PD host GET and ACK. Check status.'
/usr/sbin/sysctl -w kern.nxusbinput_query=1 >/dev/null || stop 'USB input GET rejected. No retry sent.'
left=16
while :; do
    row=$(/usr/sbin/sysctl -n kern.nxusbinput) || stop 'USB input unavailable.'
    case "$row" in
        usb_input=ready\ *) break ;;
        usb_input=pending\ *|usb_input=running\ *) ;;
        *) stop 'USB input GET unconfirmed.' ;;
    esac
    [ "$left" -gt 0 ] || stop 'USB input GET timed out.'
    left=$((left-1))
    sleep 0.10
done
pair=$(snapshot handoff "$conn") || stop 'No fresh 4.50-5.50 V nonnegative input on the same connector.'
set -- $pair
[ "$#" = 2 ] || stop 'Invalid handoff.'
/usr/sbin/sysctl -w "kern.nxhost_start=$1" >/dev/null || stop 'Host request rejected. No retry sent.'

left=24
while :; do
    row=$(/usr/sbin/sysctl -n kern.nxhost) || stop 'Host result unavailable. No retry sent.'
    case "$row" in
        host=busy|"host=running gen=$1 "*) ;;
        *) break ;;
    esac
    [ "$left" -gt 0 ] || stop 'Host still pending. Check status. No retry sent.'
    left=$((left-1))
    sleep 0.10
done
printf '%s\n' "$row" | awk -v gen="$1" -v pair="$2" '
    NR!=1 || NF!=20 || $0!~/^[a-z0-9=_ -]+$/ || $0~/^ |  | $/ ||
    $1!~/^host=(hub|retry|retained|stopped)$/ ||
    $2!=("gen=" gen) || $4!=("input=" pair) {exit 1}
    {
        split("host gen step input rail page dma pinned phy err reg value writes repeater xhc result completions halted mbps config",keys," ")
        for (j=1;j<=20;++j)
            if (index($j,keys[j] "=")!=1 || substr($j,length(keys[j])+2)!~/^-?[a-z0-9]+$/) exit 1
        line=$0
        ok=($1=="host=hub" && $3=="step=hub" && $5=="rail=2" && $6=="page=000" &&
            $10=="err=0" && $16=="result=15" && $18=="halted=1" && $19=="mbps=480" &&
            $20~/^config=[1-9][0-9]*$/ && substr($20,8)+0<=255)
    }
    END {if (NR!=1 || !line) exit 1; print line; if (!ok) exit 1}' ||
    stop 'Hub enumeration unconfirmed. Check status. No retry sent.'
