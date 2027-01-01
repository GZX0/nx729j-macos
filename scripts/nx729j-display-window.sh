#!/bin/sh
# SPDX-License-Identifier: MIT
# Watch an existing subscription for a *new* Pin C/D high HPD notification.
# One staged connector request can corroborate it. A GET cannot generate a
# PAN, renew it or recover one invalidated by an intervening change.
# Track also reports a corroborated withdrawal, never a candidate for use.
# Sync is only for a drained query at the GET-only gate and the current
# serial. A successful row describes the instant sampled. No hardware grant.
set -efu
unset CDPATH ENV BASH_ENV
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C
IFS=' '
stop() { printf '%s\n' "$1" >&2; exit 1; }
usage() { echo 'Usage: sh nx729j-display-window.sh watch[-pin-d]|track[-pin-d]|sync[-pin-d]' >&2; exit 2; }
[ "$#" = 1 ] || usage
pin_d=0
case "$1" in
    watch|track|sync) operation=$1 ;;
    watch-pin-d|track-pin-d|sync-pin-d) pin_d=1; operation=${1%-pin-d} ;;
    *) usage ;;
esac
[ "$(/usr/bin/uname -s)" = Darwin ] && [ "$(/usr/bin/id -u)" = 0 ] ||
    stop 'The display watcher requires root on macOS.'

# Read the event serials independently. A PAN can predate subscription.
# Watch and track use the initial snapshot as an exclusion boundary.
# Sync only accepts that exact serial and a retired GET, never a new PAN.
start=$(/usr/sbin/sysctl -n kern.nxpan kern.nxalt kern.nxpan && printf '#') ||
    stop 'PAN cache unavailable.'
base=$(printf '%s\n' "$start" | /usr/bin/awk '
    NR==1 {
        if ($0!~/^pan=listening wait=0 notices=(0|[1-9][0-9]*) confirmed=(0|[1-9][0-9]*) err=0$/ ||
            substr($3,9)!=substr($4,11)) exit 1
        pan=$0; n=substr($3,9)+0
    }
    NR==2 {
        if (length($0)>511 || $0!~/^alt=[a-z-]+ port=0 events=(0|[1-9][0-9]*)( [a-z0-9=_-]+)*$/ ||
            $1=="alt=offline") exit 1
        e=substr($3,8)+0
    }
    NR==3 && $0==pan {stable=1}
    END {
        if (!stable || NR!=4 || $0!="#" || n>e || e>=4294967295) exit 1
        printf "%.0f %.0f\n",n,e
    }') || stop 'Need a stable, acknowledged PAN subscription.'

# Both ALT rows must bracket the same raw GLINK indication. The final
# GET must be newer than the notification and confirm it without another
# connector change, even if a follow-up read returns a clean status.
snapshot() {
    rows=$(/usr/sbin/sysctl -n kern.nxadsp_start kern.nxglink_start kern.nxucsi_start \
        kern.nxucsi_events kern.nxpan kern.nxalt kern.nxpan_rx kern.nxpan_cause \
        kern.nxbat kern.nxucsi kern.nxpd_contract kern.nxalt kern.nxpan kern.nxucsi_events kern.nxucsi_start &&
        printf '#') || return 1
    printf '%s\n' "$rows" | /usr/bin/awk -v prior="$base" -v expected="$1" -v split_lanes="$pin_d" -v op="$operation" '
    function uint(i,k,limit,  v) {
        v=substr($i,length(k)+2)
        if (index($i,k "=")!=1 || v!~/^(0|[1-9][0-9]*)$/ || length(v)>10 || v+0>limit) exit 1
        return v+0
    }
    function signed_num(i,k,  v) {
        v=substr($i,length(k)+2)
        if (index($i,k "=")!=1 || v!~/^(0|-?[1-9][0-9]*)$/ || length(v)>11 ||
            v+0<=-2147483648 || v+0>=2147483647) exit 1
        return v+0
    }
    BEGIN {
        max=4294967294
        offline="events gen=0 basic=0 ports=0 enabled=0 indications=0 confirmed=0 last_gen=0"
        offline=offline " last_status=00000000 cci=00000000 reads=0 bells=0 busy=0 diagnostic=0 features=0000 am_count=0"
        split(prior,initial," ")
        final=(expected!="")
        sync=(op=="sync" && !final)
        mode=(split_lanes?"mux=3":"mux=2")
        assignment=(split_lanes?"pin=4":"pin=3")
        pin=(split_lanes?"d":"c")
        if (final && split(expected,old," ")!=10) exit 1
    }
    NR==16 && $0=="#" {done=1; next}
    NR>15 || length($0)>511 || $0!~/^[a-z0-9=_ -]+$/ || $0~/^ |  | $/ {exit 1}
    NR<=3 || NR==15 {if ($0!=(sync && NR>=3?"1":"3")) exit 1; next}
    NR==4 {
        # The worker temporarily publishes View{} during battery refresh.
        # Discard that whole frame. Never bridge a gap across our GET.
        if (!final && $0==offline) {events=$0; skip=1; next}
        if (NF!=16 || $1!="events" || $3!="basic=1" || $4!="ports=1" || $5!="enabled=1" ||
            ($10!="cci=20000000" && (!sync || $10!="cci=00000000")) || $13!="busy=0" || $14!="diagnostic=0" ||
            $15!~/^features=[a-f0-9]+$/ || length($15)!=13) exit 1
        gen=uint(2,"gen",2147483647)
        seen=uint(6,"indications",max); last=uint(8,"last_gen",gen)
        raw=$9; capabilities=$15; modes=uint(16,"am_count",255)
        reads=uint(11,"reads",max)
        if (gen<2 || (!final && gen==2147483647) || seen!=uint(7,"confirmed",max) ||
            (reads<3 && (!sync || reads==2)) || (!seen && (last || raw!="last_status=00000000")) ||
            (seen && (!last || raw!~/^last_status=[0-9a-f]+$/ || length(raw)!=20))) exit 1
        bells=uint(12,"bells",max)
        if (sync && (!last || last>=gen || raw!~/^last_status=406b[0-7]/ ||
            (reads<3 && bells) || (!reads && $10!="cci=00000000") || (reads>=3 && $10!="cci=20000000"))) exit 1
        if (final) {
            if (gen!=old[1]+1 || !seen || raw!~/^last_status=406b[0-7]/ ||
                capabilities!=old[9] || modes!=old[10]) exit 1
            withdrawn=(op=="track" && seen==old[6]+1 && last==gen && reads>=5)
            if (!withdrawn && (seen!=old[6] || last!=old[7] || raw!=old[8])) exit 1
        }
        events=$0; next
    }
    NR==5 {
        if (NF!=5 || $1!="pan=listening" || $5!="err=0") exit 1
        n=uint(3,"notices",max); paid=uint(4,"confirmed",max)
        if (paid>n || n<initial[1]) exit 1
        if (uint(2,"wait",1) || n!=paid || (!sync && !final && n==initial[1])) skip=1
        if (op=="sync" && n!=initial[1]) exit 1
        pan=$0; next
    }
    NR==13 {if ($0!=pan) skip=1; next}
    NR==14 {
        if (!final && ($0==offline || events==offline)) {skip=1; next}
        if ($0!=events) exit 1
        next
    }
    skip {next}
    NR==6 || NR==12 {
        if (withdrawn) {
            if (NF!=5 || $1!="alt=invalid" || $2!="port=0" || $5!="reason=change" ||
                uint(3,"events",max)!=old[3] || n!=old[2]) exit 1
            age=uint(4,"age_ms",27999)
            if (age<old[5] || (NR==12 && age<rxAge)) exit 1
            if (NR==6) {event=old[3]; first=age; dir=old[4]}
            next
        }
        if ($1!="alt=dp") {skip=1; next}
        if (NF!=18 || $2!="port=0" || $5!~/^orientation=(normal|reverse)$/ || $6!="svid=ff01" ||
            $7!=mode || $8!=assignment || $9!="hpd=1" || $10!="irq_event=0" ||
            $11!=(split_lanes?"dp_mux_lanes=2":"dp_mux_lanes=4") || $18!="applied=0") {skip=1; next}
        serial=uint(3,"events",max); age=uint(4,"age_ms",29999)
        if ((op=="sync"?(!serial || serial!=initial[2]):serial<=initial[2]) ||
            serial-initial[2]!=n-initial[1] || age>=28000 || age<80) {skip=1; next}
        if (NR==6) {
            event=serial; first=age; dir=substr($5,13)
            if (final && (n!=old[2] || event!=old[3] || dir!=old[4] || age<old[5])) exit 1
        } else if (serial!=event || $5!=("orientation=" dir) || age<rxAge) exit 1
        if (final) {
            if ($12!=("aux_target=" dir) || $13!="gate=hpd" || uint(14,"gen",max)!=gen ||
                $15!=(split_lanes?"qmp_plan=usb3-dp2":"qmp_plan=dp4") || $16!="usb_data=host" ||
                uint(17,"qmp_gen",max)!=gen) exit 1
        } else if ($12!="aux_target=unknown" || $13!="gate=ucsi" || $14!="gen=0" ||
                   $15!="qmp_plan=none" || $16!="usb_data=none" || $17!="qmp_gen=0") exit 1
        next
    }
    NR==7 {
        if (NF!=19 || $1!="pan_rx=1" || uint(2,"port0",max)!=event || uint(3,"early",max)>event-n ||
            $8!="last=port0" || $10!="op=22" || $11!="type=2" || $12!="bytes=32" || $13!="port=0" ||
            $14!=(dir=="normal" ? "orientation=0" : "orientation=1") || $15!=mode ||
            $16!="svid=ff01" || $17!=assignment || $18!="hpd=1" || $19!="irq=0") exit 1
        uint(4,"foreign",max); uint(5,"legacy",max); uint(6,"invalid",max); uint(7,"other",max)
        rxAge=uint(9,"age_ms",29999)
        if (rxAge<first) exit 1
        next
    }
    NR==8 {
        if (withdrawn) {
            if (NF!=10 || $1!="pan_cause=1" || uint(2,"events",max)!=event || $3!="reason=ucsi-read" ||
                uint(4,"delay_ms",first)<old[5] || uint(5,"gen",max)!=gen || $6!="in_flight=1" ||
                $7!="cci=20000002" || $8!="cc=-1" || $9!="status=00000000" || $10!="err=0") exit 1
            next
        }
        if (NF!=10 || $1!="pan_cause=1" || uint(2,"events",max)!=event || $3!="reason=none" ||
            $4!="delay_ms=0" || $5!="gen=0" || $6!="in_flight=0" || $7!="cci=00000000" ||
            $8!="cc=-1" || $9!="status=00000000" || $10!="err=0") exit 1
        next
    }
    NR==9 {
        if ($1~/^phase=([1-5]|1[01])$/) {skip=1; next}
        if (NF!=8 || $1!="phase=6" || $4!="details=1") exit 1
        if (!uint(3,"usb",1)) {skip=1; next}
        pct=uint(2,"percent",100); state=uint(5,"status",4); ua=signed_num(7,"ua"); temp=signed_num(8,"decic")
        if (!state || pct<20 || temp<50 || temp>420 || signed_num(6,"uv")<1000) exit 1
        # At 100% on this monitor the PMIC alternated between 0 and
        # -22/-26 mA while still reporting charging. Ignore that whole
        # pre-GET frame. Only an independent, coherent round may proceed.
        # The original PAN still has to be fresh. No retry after a GET.
        if (!final && pct==100 && state==1 && ua<=-1000) {skip=1; next}
        if ((state==1 && ua<=-1000) || (state==2 && ua>=1000)) exit 1
        next
    }
    NR==10 {
        if (!final && $0=="ucsi=offline gen=0 version=0000 err=0 window_ms=0") {skip=1; next}
        if (uint(2,"gen",2147483647)!=gen || $3!="version=0110") exit 1
        window=uint(NF,"window_ms",5000)
        if (final) {
            if (NF!=6 || $1!="ucsi=ready" || $4!="status=406b0000") exit 1
            ms=uint(5,"age_ms",1999)
            if (ms>=first) exit 1
        } else {
            if (NF!=5 || $1!="ucsi=expired" || $4!="err=0") exit 1
            if (window<1500) skip=1
        }
        next
    }
    NR==11 {
        if (!final && $0=="pd_cache=offline gen=0 version=0000 err=0") {skip=1; next}
        if (uint(2,"gen",max)!=gen || $3!="version=0110") exit 1
        if (!final) {
            if (NF!=4 || $1!="pd_cache=expired" || $4!="err=0") exit 1
            next
        }
        # A different GET cannot supply the contract. Never infer voltage
        # from RDO. The data role and this signal window grant no power.
        pdAge=uint(5,"age_ms",1999)
        if (NF!=15 || $1!="pd_cache=ready" || $4!="status=406b0000" ||
            pdAge<ms || pdAge>=first || $6!~/^rdo=[a-f0-9]+$/ || length($6)!=12 ||
            $6!~/^rdo=[1-7][2367abef]/ || $7!~/^bc=[0-3]$/ || !uint(8,"cap_gen",last) ||
            $9!~/^attributes=[a-f0-9]+$/ || length($9)!=19 || $10!="ports=1" ||
            $11!=capabilities || uint(12,"am_count",255)!=modes ||
            $13!~/^bc_ver=[a-f0-9]+$/ || length($13)!=11 ||
            $14!~/^pd_ver=[a-f0-9]+$/ || length($14)!=11 ||
            $15!~/^typec_ver=[a-f0-9]+$/ || length($15)!=14) exit 1
    }
    END {
        if (!done || NR!=16 || (final && skip)) exit 1
        if (skip) {print "wait"; exit}
        if (!final) {
            printf "%.0f %.0f %.0f %s %u %.0f %.0f %s %s %u\n",gen,n,event,dir,age,seen,last,raw,capabilities,modes
        } else if (withdrawn) {
            printf "display_window=withdrawn gen=%.0f events=%.0f notices=%.0f cause=ucsi-read former=%s\n",gen,event,n,(dir=="normal"?"cc1":"cc2")
        } else {
            cc=(dir=="normal" ? "cc1" : "cc2")
            printf "display_window=ready gen=%.0f events=%.0f notices=%.0f cc=%s pin=%s hpd=1 age_ms=%u port_ms=%u\n",gen,event,n,cc,pin,age,ms
        }
    }'
}

left=120
while :; do
    candidate=$(snapshot '') || stop 'Unstable display or connector state. No GET sent.'
    [ "$candidate" = wait ] || break
    [ "$left" -gt 0 ] || stop 'No matching acknowledged HPD-high signal. No GET sent.'
    left=$((left-1))
    /bin/sleep 0.50
done
/usr/sbin/sysctl -w kern.nxucsi_start=1 >/dev/null || stop 'Connector GET rejected. No retry sent.'
left=40
while :; do
    gate=$(/usr/sbin/sysctl -n kern.nxucsi_start && printf '#') || stop 'Connector gate unavailable.'
    case "$gate" in
        '3
#') break ;;
        '2
#') ;;
        *) stop 'Connector GET unconfirmed. No retry sent.' ;;
    esac
    [ "$left" -gt 0 ] || stop 'Connector GET timed out. No retry sent.'
    left=$((left-1))
    /bin/sleep 0.10
done
snapshot "$candidate" || stop 'Signal changed, expired or was withdrawn during GET. No retry sent.'
