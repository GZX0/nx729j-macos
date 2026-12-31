#!/bin/sh
# SPDX-License-Identifier: MIT
# One connector GET and one USBIN voltage/current GET on the existing
# NX729J 27867a2 battery worker. No controller, charger, VBUS or role
# requests. Do not use USBIN as an output grant or downstream ammeter.
# First sample this cable with nx729j-usb-role.sh staged-sample. That
# separate command may reject an unresolved CC role. Keep wiring still.
set -efu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C
IFS=' '
stop() { printf '%s\n' "$1" >&2; exit 1; }
usage() { echo 'Usage: sh nx729j-otg.sh source-sense|open-sense' >&2; exit 2; }
[ "$#" = 1 ] || usage
mode=$1
case "$mode" in
    source-sense) word=403d0000 ;;
    open-sense) word=00000000 ;;
    *) usage ;;
esac
[ "$(uname -s)" = Darwin ] && [ "$(id -u)" = 0 ] || stop 'Run as root on the phone.'

# Keep the final newline and bracket each pair with registration, power and
# notification checks. The Type-C row is a prerequisite from the previous
# observation, never a live CC measurement of the new generation.
sample() {
    rows=$(/usr/sbin/sysctl -n kern.nxhost kern.nxadsp_start kern.nxglink_start \
        kern.nxbat_publish kern.nxucsi_start kern.nxpan kern.nxucsi_events \
        kern.nxbat kern.nxtypec kern.nxucsi kern.nxusbinput \
        kern.nxbat kern.nxucsi_events kern.nxpan kern.nxucsi_start \
        kern.nxbat_publish kern.nxhost && printf '#') || return 1
    printf '%s\n' "$rows" | awk -v step="$1" -v want="$word" -v prior="$2" '
    function uint(i,k,lim,   s) {
        s=substr($i,length(k)+2)
        if (index($i,k "=")!=1 || length(s)>10 || s!~/^(0|[1-9][0-9]*)$/ || s+0>lim) exit 1
        return s+0
    }
    function signedval(i,k,   s) {
        s=substr($i,length(k)+2)
        if (index($i,k "=")!=1 || length(s)>11 || s!~/^(0|-?[1-9][0-9]*)$/ ||
            s+0<=-2147483648 || s+0>=2147483647) exit 1
        return s+0
    }
    BEGIN {max=4294967295; split(prior,old," ")}
    NR==18 && $0=="#" {done=1; next}
    NR>17 || length($0)>511 || $0!~/^[a-z0-9=\/_ -]+$/ || $0~/^ |  | $/ {exit 1}
    NR==1 {
        if ($0!="host=idle gen=0 step=none input=0 rail=0 page=000 dma=0 pinned=0 phy=0 err=0 reg=00000000 value=00000000 writes=0 repeater=0 xhc=0 result=0 completions=0 halted=0 mbps=0 config=0") exit 1
        host=$0; next
    }
    NR==17 {if ($0!=host) exit 1; next}
    NR==2 || NR==3 || NR==4 || NR==5 || NR==15 || NR==16 {if ($0!~/^3$/) exit 1; next}
    NR==6 || NR==14 {if ($0!="pan=listening wait=0 notices=0 confirmed=0 err=0") exit 1; next}
    NR==7 {
        if (NF!=16 || $1!="events" || $3!="basic=1" || $4!="ports=1" || $5!="enabled=1" ||
            $10!="cci=20000000" || $13!="busy=0" || $14!="diagnostic=0" ||
            $15!="features=0000" || $16!="am_count=2") exit 1
        gen=uint(2,"gen",2147483647); n=uint(6,"indications",max)
        last=uint(8,"last_gen",max); change=$9
        if (gen<2 || !n || n!=uint(7,"confirmed",max) || !last || last>gen ||
            index(change,"last_status=" substr(want,1,4))!=1 ||
            change!~/^last_status=[a-f0-9]+$/ || length(change)!=20 || substr(change,17,1)!~/^[0-7]$/ ||
            uint(11,"reads",max)<3 || !uint(12,"bells",max)) exit 1
        if (step==0 && gen==2147483647) exit 1
        if (step && (gen!=old[1]+1 || n!=old[3] || last!=old[4] || change!=old[5])) exit 1
        events=$0; next
    }
    NR==13 {if ($0!=events) exit 1; next}
    NR==8 {
        if (NF!=8 || $1!="phase=6" || $3!="usb=0" || $4!="details=1" || $5!="status=2" ||
            uint(2,"percent",100)>100 || uint(6,"uv",2147483646)<1000 ||
            signedval(7,"ua")>0) exit 1
        signedval(8,"decic"); bat=$0
        if (step && ("b"$2$6$7$8)!=old[6]) exit 1
        sig="b"$2$6$7$8; next
    }
    NR==12 {if ($0!=bat) exit 1; next}
    NR==9 {
        if ($1!="typec") exit 1
        for (j=2;j<=NF;j++) {
            if (split($j,f,"=")!=2 || !length(f[2]) || (f[1] in t)) exit 1
            t[f[1]]=f[2]
        }
        if (t["ucsi"]!="1/" want || t["model"]!="5147" || t["kind"]!="02ae" ||
            t["dp"]!="inactive" || t["sink"]!="00" || ("vconn_oc" in t) || ("spmi" in t)) exit 1
        prev=gen-(step!=0)
        if (want=="403d0000") {
            if (t["st"]!="2" || t["attached"]!="yes" || t["power"]!="source" ||
                t["src"]!="08" || t["peer"]!="rd-open" || t["sm"]!="b9" ||
                t["vbus"]!="unknown" || t["data"]!="unknown" || t["cc_match"]!="1" ||
                "g" t["ucsi_gen"]!="g" prev || ("mismatch" in t) ||
                !((t["cc"]=="cc1" && t["misc"]=="c9" && t["in11"]=="0") ||
                  (t["cc"]=="cc2" && t["misc"]=="cb" && t["in11"]=="1"))) exit 1
        } else {
            # Open samples may have an unstable low state nibble. These
            # signatures are diagnostic only. Never establish Safe0V.
            detached=(t["st"]=="2" && t["attached"]=="no" && t["power"]=="none" &&
                      t["vbus"]=="absent" && "g" t["ucsi_gen"]=="g" prev)
            transient=(t["st"]=="-7" && t["attached"]=="unknown" && t["mismatch"]=="sm" &&
                       t["sm_e0_xor"]=="00" && t["sm_low_only"]=="1" &&
                       t["untrusted"]~/^(c2\/c3|c3\/c2|c5\/c6|c6\/c5)$/ &&
                       (t["untrusted_misc"]~/^(00\/00|40\/40)$/ ||
                        (t["untrusted_misc"]=="82/82" && t["cc_open_hint"]=="1")))
            if (!detached && !transient) exit 1
        }
        if (step && t["cc"]!=old[7]) exit 1
        next
    }
    NR==10 {
        if (uint(2,"gen",2147483647)!=gen || $3!="version=0110") exit 1
        win=uint(NF,"window_ms",5000)
        if ($1=="ucsi=ready") {
            if (NF!=6 || $4!="status=" want) exit 1
            age=uint(5,"age_ms",3999)
        } else if (step || NF!=5 || $1!="ucsi=expired" || $4!="err=0") exit 1
        next
    }
    NR==11 {
        pair=uint(2,"gen",max); left=uint(NF,"window_ms",5000)
        if (step!=2) {
            if (NF!=4 || $1!~/^usb_input=(idle|expired)$/ || $3!="err=0" ||
                pair==max || (step && pair!=old[2])) exit 1
        } else {
            if (NF!=6 || $1!="usb_input=ready" || pair!=old[2]+1) exit 1
            uv=uint(3,"uv",2147483646); ua=signedval(4,"ua")
            ms=uint(5,"age_ms",3999)
            if (ms>=age) exit 1
        }
    }
    END {
        if (!done || NR!=18) exit 1
        if (step==0 && (win<2600 || left<2600)) {print "wait"; exit}
        if (step && (win<500 || left<500 || win>old[8] || left>old[8])) exit 1
        if (step==0) printf "%.0f %.0f %.0f %.0f %s %s %s %u\n",gen,pair,n,last,change,sig,t["cc"],win
        if (step==1) print "paired"
        if (step==2) printf "sample gen=%.0f input=%.0f status=%s uv=%.0f ua=%.0f port_ms=%u input_ms=%u host_request=0\n",gen,pair,want,uv,ua,age,ms
    }'
}

left=12
while :; do
    bat=$(/usr/sbin/sysctl -n kern.nxbat) || stop 'Battery unavailable.'
    case "$bat" in
        phase=6\ *) base=$(sample 0 '') || stop 'Need stable discharge and a prior matching connector sample.' ;;
        phase=[1-5]\ *|phase=1[01]\ *) base=wait ;;
        *) stop 'Battery session unavailable.' ;;
    esac
    [ "$base" = wait ] || break
    [ "$left" -gt 0 ] || stop 'No sampling window.'
    left=$((left-1)); sleep 1
done
/usr/sbin/sysctl -w kern.nxucsi_start=1 >/dev/null || stop 'Connector GET rejected.'
left=30
while :; do
    gate=$(/usr/sbin/sysctl -n kern.nxucsi_start) || stop 'No connector gate.'
    case "$gate" in
        3) break ;;
        2) ;;
        *) stop 'Connector GET failed.' ;;
    esac
    [ "$left" -gt 0 ] || stop 'Connector GET timed out.'
    left=$((left-1)); sleep 0.10
done
[ "$(sample 1 "$base")" = paired ] || stop 'Connector or power changed. No USBIN request.'
/usr/sbin/sysctl -w kern.nxusbinput_query=1 >/dev/null || stop 'USBIN GET rejected.'
left=25
while :; do
    row=$(/usr/sbin/sysctl -n kern.nxusbinput) || stop 'No USBIN reply.'
    case "$row" in
        usb_input=ready\ *) break ;;
        usb_input=pending\ *|usb_input=running\ *) ;;
        *) stop 'USBIN GET failed.' ;;
    esac
    [ "$left" -gt 0 ] || stop 'USBIN GET timed out.'
    left=$((left-1)); sleep 0.10
done
result=$(sample 2 "$base") || stop 'Stale or inconsistent pair.'
[ -n "$result" ] || stop 'Empty reply.'
printf '%s\n' "$result"
