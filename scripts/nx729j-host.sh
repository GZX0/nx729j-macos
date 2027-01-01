#!/bin/sh
# SPDX-License-Identifier: MIT
# Run on the NX729J, over one SSH session. Keep the externally powered
# dock empty and connected throughout. staged-hub requires no PAN at all.
# staged-dp-idle is for an acknowledged pin D dock with HPD low. It also
# probes only USB2 D+/D-. No QMP, AUX, video or SuperSpeed enable here.
# sample-input pairs one connector GET with one USB input measurement
# and stops before the host request, including on an older 2aaa477 boot.
# sample-pc-input does the same for a direct PC connection with no PAN
# notices. 27867a2 saw BC with a DFP (202a0000). BC without a reported
# partner (002a0000) still does not identify a USB data role.
# No ADSP start, notification setup, VBUS request, role change or retry.
set -efu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C

stop() { printf '%s\n' "$1" >&2; exit 1; }
usage() { echo 'Usage: sh nx729j-host.sh [status|sample-input|sample-first|sample-follow GEN INPUT|sample-pc-input|sample-pc-first|sample-pc-follow GEN INPUT|sample-replug-first|sample-replug-follow GEN INPUT|sample-source-first|sample-source-follow GEN INPUT|staged-hub|staged-dp-idle]' >&2; exit 2; }
prior_g=0; prior_i=0; reserve=1500
case "${1-}" in
  sample-follow|sample-pc-follow|sample-replug-follow|sample-source-follow)
    [ "$#" = 3 ] || usage
    for n in "$2" "$3"; do
        case "$n" in ''|0*|*[!0-9]*) usage ;; esac
        [ "${#n}" -le 10 ] || usage
    done
    prior_g=$2; prior_i=$3
    ;;
  *) [ "$#" -le 1 ] || usage ;;
esac
measure=0
pc=0
reuse=0
case "${1-status}" in
    status) /usr/sbin/sysctl -n kern.nxhost kern.nxucsi_events kern.nxucsi kern.nxusbinput kern.nxpan
        exit 0 ;;
    sample-input) dp=0; alt_key= ; measure=1 ;;
    sample-first) dp=0; alt_key= ; measure=1; reserve=3600 ;;
    sample-follow) dp=0; alt_key= ; measure=1 ;;
    sample-pc-input) dp=0; alt_key= ; measure=1; pc=1 ;;
    sample-pc-first) dp=0; alt_key= ; measure=1; pc=2; reserve=3600 ;;
    sample-pc-follow) dp=0; alt_key= ; measure=1; pc=2 ;;
    sample-replug-first) dp=0; alt_key= ; measure=1; reuse=1; reserve=3600 ;;
    sample-replug-follow) dp=0; alt_key= ; measure=1; reuse=1 ;;
    sample-source-first) dp=0; alt_key= ; measure=1; reuse=2; reserve=3600 ;;
    sample-source-follow) dp=0; alt_key= ; measure=1; reuse=2 ;;
    staged-hub) dp=0; alt_key= ;;
    staged-dp-idle) dp=1; alt_key=kern.nxalt ;;
    *) usage ;;
esac
[ "$(uname -s)" = Darwin ] && [ "$(id -u)" = 0 ] || stop "$1 requires root on macOS."

# Read the connector before the USB input. A strictly younger input then
# proves ordering even across separate sysctl reads. Bracket both readings
# with matching events, gate and PAN caches. Only the kernel can revalidate
# those readings under the PMIC lock and sample CC at the point of use.
snapshot() {
    rows=$(/usr/sbin/sysctl -n kern.nxhost kern.nxadsp_start kern.nxglink_start \
        kern.nxucsi_events kern.nxucsi_start kern.nxpan $alt_key kern.nxbat kern.nxucsi \
        kern.nxusbinput $alt_key kern.nxpan kern.nxucsi_start kern.nxucsi_events 2>/dev/null && printf '#') || return 1
    printf '%s\n' "$rows" | awk -v dp="$dp" -v sample="$measure" -v pc="$pc" -v phase="$1" -v prior="${2-}" \
        -v previous="$prior_g" -v previous_input="$prior_i" -v reserve="$reserve" -v reuse="$reuse" '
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
    NR==13+2*dp {if ($0!="#") exit 1; done=1; next}
    NR>13+2*dp || length($0)>511 || $0!~/^[a-z0-9=_ -]+$/ || $0~/^ |  | $/ {exit 1}
    # Only the DP-idle profile reads nxalt. Check both sides of the GET
    # and current pair, including the PAN identity across all three phases.
    dp && (NR==7 || NR==11) {
        if (NF!=18 || $1!="alt=dp-hpd-low" || $2!="port=0" || uint(3,"events",max)!=notices ||
            $5!~/^orientation=(normal|reverse)$/ || $6!="svid=ff01" || $7!="mux=3" ||
            $8!="pin=4" || $9!="hpd=0" || $10!="irq_event=0" || $11!="dp_mux_lanes=2" ||
            $18!="applied=0") exit 1
        # Leave two seconds of the 30 s PAN lifetime for the bounded worker.
        stamp=uint(4,"age_ms",27999)
        dir=val(5,"orientation")
        waiting=($12=="aux_target=unknown" && $13=="gate=ucsi" && $14=="gen=0" &&
                 $15=="qmp_plan=none" && $16=="usb_data=none" && $17=="qmp_gen=0")
        if (waiting) {
            if (phase!="before") exit 1
        } else if (val(12,"aux_target")!=dir || $13!="gate=hpd-low" ||
                   uint(14,"gen",max)!=gen || $15!="qmp_plan=usb3-dp2" ||
                   $16!="usb_data=host" || uint(17,"qmp_gen",max)!=gen) exit 1
        if (NR==7) {
            if (phase!="before" && (dir!=b[12] || stamp<b[13])) exit 1
            direction=dir; first=stamp; unresolved=waiting
        } else if (direction!=dir || stamp<first || waiting!=unresolved ||
                   (waiting ? status!="" : status!="406b0000" || stamp<=age)) exit 1
        next
    }
    {row++}
    row==1 {
        if (reuse) {
            if (!sample || pc || dp || NF!=26 || $1!~/^host=(stopped|direct|hub)$/ ||
                $3!~/^step=(hub|direct)$/ || $5!="rail=2" || $6!="page=000" ||
                $7!="dma=2" || $8!="pinned=1" || $10!="err=0" ||
                $18!="halted=1" || $21!="hid=1" ||
                ($1!="host=stopped" && ($23!="input_err=0" || $24!="unresolved=0"))) exit 1
            host=uint(2,"gen",2147483647)
            if (host<3 || !uint(4,"input",max) || (reuse==1 && $1=="host=direct")) exit 1
            next
        }
        if (NF!=20 || $1!~/^host=(idle|retry)$/ || $8!="pinned=0" || $13!="writes=0") exit 1
        split("host gen step input rail page dma pinned phy err reg value writes repeater xhc result completions halted mbps config",keys," ")
        for (j=1;j<=20;++j) if (val(j,keys[j])!~/^-?[a-z0-9]+$/) exit 1
        host=uint(2,"gen",2147483647)
        if (($1=="host=idle")!=(host==0)) exit 1
        next
    }
    row==2 || row==3 || row==5 || row==11 {if ($0!~/^3$/) exit 1; next}
    row==4 {
        if ((NF!=14 && NF!=16) || $1!="events" || $3!="basic=1" || $4!="ports=1" ||
            $5!="enabled=1" || $10!="cci=20000000" || $13!="busy=0" || $14!="diagnostic=0") exit 1
        gen=uint(2,"gen",2147483647)
        if (gen<2 || host>gen || (phase=="before" ? gen==2147483647 : gen!=b[1]+1 || host!=b[2])) exit 1
        seen=uint(6,"indications",max); last=uint(8,"last_gen",max); raw=word(9,"last_status",8)
        reads=uint(11,"reads",max); uint(12,"bells",max)
        if (seen!=uint(7,"confirmed",max) || reads<3 || last>gen ||
            (!seen && (last || raw!~/^00000000$/)) || (seen && !last)) exit 1
        # An expired GET alone cannot identify a PC. Require a previously
        # acknowledged matching connector event, without its error bit.
        if (pc && (!seen || raw!~/^(002a|202a|202b)[0-7][0-9a-f][0-9a-f][0-9a-f]$/)) exit 1
        if (pc==2 && (host || raw!~/^202a/ || seen==max || (phase!="before" && last>=gen))) exit 1
        caps=NF==16 ? word(15,"features",4) "-" uint(16,"am_count",255) : "-"
        if (phase!="before" && (caps!=b[5] || seen<b[6] || seen>b[6]+1 || ((dp || pc) && seen!=b[6]) ||
            (seen==b[6] ? last!=b[7] || raw!=b[8] : last!=gen || reads<5 || substr(raw,5,1)~/[89a-f]/))) exit 1
        events=$0; next
    }
    row==6 || row==10 {
        if (pc || reuse==2 || (!dp && !sample)) {
            if ($0!="pan=listening wait=0 notices=0 confirmed=0 err=0") exit 1
        } else {
            if (NF!=5 || $1!="pan=listening" || $2!="wait=0" || $5!="err=0") exit 1
            count=uint(3,"notices",max-1)
            if ((!sample && !count) || count!=uint(4,"confirmed",max) ||
                (row==10 && count!=notices) || (phase!="before" && count!=b[11])) exit 1
            notices=count
        }
        next
    }
    row==7 {
        if (NF!=8 || $1!="phase=6" || $3!=(reuse==2?"usb=0":"usb=1") || $4!="details=1") exit 1
        uint(2,"percent",100); state=uint(5,"status",4); uv=sint(6,"uv")
        ua=sint(7,"ua"); sint(8,"decic")
        if (reuse && (uint(2,"percent",100)<20 || sint(8,"decic")<50 || sint(8,"decic")>420 ||
            (reuse==2 && (state!=2 || ua>0)))) exit 1
        if (!state || uv<1000 || (state==1 && ua<=-1000) || (state==2 && ua>=1000)) exit 1
        next
    }
    row==8 {
        if (uint(2,"gen",max)!=gen || $3!~/^version=(0110|0120)$/) exit 1
        version=val(3,"version"); window=uint(NF,"window_ms",5000)
        if ((pc==2 || reuse) && version!="0110") exit 1
        if ($1=="ucsi=ready") {
            if (NF!=6) exit 1
            status=word(4,"status",8); age=uint(5,"age_ms",3999)
            if (pc && (status!~/^(002a|202a|202b)0000$/ || substr(status,1,4)!=substr(raw,1,4))) exit 1
        } else if (phase!="before" || NF!=5 || $1!="ucsi=expired" || $4!="err=0") exit 1
        if (phase=="before" && previous && (gen!=previous || $1!="ucsi=ready" ||
            age>=2500 || (pc==2 ? status!="202a0000" :
              reuse==2 ? status!="403d0000" : status!~/^([48]02b|406b)0000$/))) exit 1
        # Leave enough of the four-second connector lifetime for the
        # 1800 ms kernel worker. Never mask sticky change bits (e.g. 5a44).
        if (phase!="before" && (version!=b[4] || age>=2000 ||
            (!pc && (reuse==2 ? status!="403d0000" :
              sample ? status!~/^([48]02b|406b)0000$/ : dp ? status!="406b0000" : status!~/^[48]02b0000$/)))) exit 1
        if (phase=="handoff" && (status!=b[9] || age<b[10] || seen!=b[6])) exit 1
        next
    }
    row==9 {
        pair=uint(2,"gen",max); win=uint(NF,"window_ms",5000)
        if ($1=="usb_input=ready") {
            if (!pair || NF!=6) exit 1
            v=sint(3,"uv"); a=sint(4,"ua"); ms=uint(5,"age_ms",3999)
        } else if (NF!=4 || $1!~/^usb_input=(idle|expired)$/ || $3!="err=0") exit 1
        if (phase=="before" && previous && (pair!=previous_input || $1!="usb_input=ready" ||
            ms>=age || v<4750000 || v>5250000 || a<0)) exit 1
        if (phase=="handoff") {
            if ($1!="usb_input=ready" || pair!=b[3]+1 || ms>=age || v<=0) exit 1
            if (reuse && (v<4750000 || v>5250000 || a<0 || age>=1500)) exit 1
            if (!sample && (v<4500000 || v>5500000 || a<0)) exit 1
        } else if (pair==max || (phase=="get" && (pair!=b[3] || win<500 || window<500))) exit 1
        next
    }
    row==12 {if ($0!=events) exit 1; next}
    END {
        if (!done || NR!=13+2*dp || row!=12) exit 1
        if (phase=="before" && (window<reserve || win<reserve)) {print "wait"; exit}
        if (phase=="handoff") {
            if (sample) printf "%.0f %.0f %s %.0f %.0f %u %u\n",gen,pair,status,v,a,age,ms
            else printf "%.0f %.0f\n",gen,pair
            exit
        }
        # Darwin awk rejects bare conditionals in the printf argument list.
        baseGen=(phase=="get" ? gen-1 : gen)
        portWord=(status!="" ? status : "-")
        side=(dp ? direction : "-")
        printf "%.0f %.0f %.0f %s %s %.0f %.0f %s %s %u %.0f %s %u\n", \
            baseGen,host,pair,version,caps,seen,last,raw,portWord,age,notices,side,stamp
    }'
}

# Registration may withdraw the battery reading until the normal refresh.
# During that refresh the cached connector can briefly report offline.
# Do not derive a baseline from those rows. Wait for a complete new round.
# No commands are sent in this loop or any other polling loop.
left=12
# A paired request must fit in one admission window. Wait for the
# first pair only. A second GET in the next battery cycle would outlive
# the first UCSI sample and could never qualify this operation.
if [ "$prior_g" != 0 ]; then left=0; fi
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
conn=$(snapshot get "$base") || {
    [ "$pc" = 0 ] || stop 'No fresh matching PC input GET and ACK. Check status.'
    stop 'No fresh clean PD host GET and ACK. Check status.'
}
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
if [ "$measure" = 1 ]; then
    # No live route is inferred here. PAN may be older than 30 seconds.
    # Print only the measured pair. Never estimate VBUS from a raw RDO.
    pair=$(snapshot handoff "$conn") || {
        [ "$pc" = 0 ] || stop 'Missing or mismatched PC input sample.'
        stop 'Missing or mismatched dock input sample.'
    }
    set -- $pair
    [ "$#" = 7 ] || stop 'Invalid measurement.'
    printf 'sample gen=%s input=%s status=%s uv=%s ua=%s port_ms=%s input_ms=%s host_request=0\n' "$@"
    # 2aaa477 lacks this optional cache. Never repeat a GET to populate it.
    if contract=$(/usr/sbin/sysctl -n kern.nxpd_contract 2>/dev/null); then
        printf '%s\n' "$contract" | awk -v g="$1" -v s="$3" '
            NR==1 && $1=="pd_cache=ready" && $2==("gen=" g) && $3~/^version=01[12]0$/ &&
            $4==("status=" s) && $5~/^age_ms=[0-9]+$/ && substr($5,8)+0<4000 &&
            $6~/^rdo=[a-f0-9]+$/ && length($6)==12 && $7~/^bc=[0-3]$/ {r=$6 " " $7}
            END {if (NR==1 && r!="") print "pd_cache=ready gen=" g " " r; else print "pd_cache=unmatched"}'
    else
        echo pd_cache=unavailable
    fi
    exit 0
fi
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
