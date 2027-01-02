#!/bin/sh
# SPDX-License-Identifier: MIT
# Explicit bounded SSC requests on an ALREADY active ADSP. No background
# service, automatic wake, display setting, remote shell or network action.
set -efu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C

usage() {
    echo "Usage: sh nx729j-sensors.sh discover | read NAME [NAME ...]" >&2
    echo "Names: light proximity accel gyro mag pressure" >&2
    exit 2
}
stop() { echo "SSC stopped. $1" >&2; exit 1; }
[ "$#" -gt 0 ] && [ "$#" -le 7 ] || usage
mode=$1
shift
case "$mode" in
    discover) [ "$#" -eq 0 ] || usage ;;
    read) [ "$#" -gt 0 ] || usage ;;
    *) usage ;;
esac
select_kind() {
    case "$1" in
        light) kind=1 ;; proximity) kind=2 ;; accel) kind=3 ;;
        gyro) kind=4 ;; mag) kind=5 ;; pressure) kind=6 ;;
        *) usage ;;
    esac
    bit=$((1<<(kind-1)))
}
wanted=0
for label in "$@"; do
    select_kind "$label"
    [ $((wanted&bit)) -eq 0 ] || usage
    wanted=$((wanted|bit))
done
[ "$(uname -s)" = Darwin ] && [ "$(id -u)" = 0 ] || stop "Run explicitly as root on the phone."

# Parse only the fixed numeric summaries published by the driver. The
# kernel enforces the grant and rechecks availability under its lock.
read_status() {
    case "$1" in
        metadata) wire=$(sysctl -n kern.nxsensors) || stop "No discovery interface." ;;
        trial) wire=$(sysctl -n kern.nxsample) || stop "No sample interface." ;;
        *) exit 2 ;;
    esac
    if [ "$1" = metadata ] && [ "$wire" = 'sensors=offline sent=0 err=0 window_ms=0' ]; then
        stop "SSC client offline. Check the ADSP link and QRTR service 400 separately from sensor_pd. No retry."
    fi
    checked=$(printf '%s\n' "$wire" | awk -v action="$1" '
    function field(i,key,   v) {
        v=$i
        if (index(v,key "=")!=1) exit 1
        return substr(v,length(key)+2)
    }
    function num(i,key,max,   v) {
        v=field(i,key)
        if (v!~/^(0|[1-9][0-9]*)$/ || length(v)>6 || v+0>max) exit 1
        return v+0
    }
    function mask(i,key,   v) {
        v=field(i,key)
        if (v!~/^[0-3][0-9a-f]$/) exit 1
        return 16*substr(v,1,1)+index("0123456789abcdef",substr(v,2,1))-1
    }
    function has(m,b) {return int(m/b)%2}
    function abs(x) {return x<0?-x:x}
    NR!=1 || length($0)>320 || $0!~/^[a-z0-9=,+_ -]+$/ || $0~/^ |  | $/ {exit 1}
    action=="metadata" {
        state=field(1,"sensors"); sent=num(2,"sent",12)
        if (num(3,"err",0)) exit 1
        win=num(4,"window_ms",5000)
        if (state!="ready") {
            if (NF!=4 || state!~/^(idle|renew|pending|domain|registry|missing|running)$/ ||
                (state!="idle" && state!="renew" && state!="missing" && win) ||
                (state=="renew" && sent<6) || (state=="running" && !sent) ||
                (state!="renew" && state!="running" && sent)) exit 1
            print state,win,0,0,0
            next
        }
        if (NF!=18 || win || mask(5,"done")!=63) exit 1
        p=mask(6,"present"); a=mask(7,"available"); f=mask(8,"physical"); main=mask(9,"primary")
        stream=mask(10,"stream"); change=mask(11,"change"); bad=mask(12,"hlos_bad")
        known=mask(13,"dri_known"); dri=mask(14,"dri"); eligible=mask(15,"eligible")
        if (split(field(16,"models"),model,",")!=6) exit 1
        age=num(17,"age_ms",29999); roundid=num(18,"round",16)
        present=0
        for (i=1;i<=6;i++) {
            b=2^(i-1)
            if (model[i]!~/^(stk3|lsm6|icm4|ak09|lps2|unknown)$/ ||
                (has(stream,b) && has(change,b)) || (has(dri,b) && !has(known,b))) exit 1
            if (has(p,b)) present++
            else if (model[i]!="unknown" || has(a,b) || has(f,b) || has(main,b) ||
                     has(stream,b) || has(change,b) || has(bad,b) || has(known,b)) exit 1
            if (!has(eligible,b)) continue
            if (!has(p,b) || !has(a,b) || !has(f,b) || !has(main,b) || has(bad,b)) exit 1
            if (i<=2 && (!has(change,b) || model[i]!="stk3" ||
                (has(known,b) && has(dri,b)!=(i==2)))) exit 1
            if (i>2 && !has(stream,b)) exit 1
            if ((i==3 || i==4) && (model[i]!~/^(lsm6|icm4)$/ ||
                (has(p,4) && has(p,8) && model[3]!=model[4]))) exit 1
            if ((i==5 && model[i]!="ak09") || (i==6 && model[i]!="lps2")) exit 1
        }
        if (sent!=6+present || !roundid) exit 1
        print state,win,roundid,eligible,age
        next
    }
    action=="trial" {
        state=field(1,"sample"); which=num(2,"kind",6)
        tried=mask(3,"tried"); avail=mask(4,"options"); win=num(5,"window_ms",5000)
        roundid=num(6,"round",16); err=num(7,"err",9)
        stopped=num(8,"stopped",1); closed=num(9,"closed",1); uncertain=num(10,"uncertain",1)
        if (!roundid || err || (win && !avail) || (uncertain && stopped) ||
            (state=="idle")!=(which==0) || (which && (state!="pending")!=has(tried,2^(which-1)))) exit 1
        for (b=1;b<=32;b*=2) if (has(avail,b) && has(tried,b)) exit 1
        if (state=="ready" || state=="expired") {
            if (!stopped || !closed || uncertain) exit 1
        } else if (state=="idle" || state=="pending") {
            if (stopped || closed || uncertain || (state=="pending" && (avail || win))) exit 1
        } else if (state!~/^(arming|collecting|stopping|closing)$/ || avail || win || closed) exit 1
        if (state=="ready") {
            count=num(11,"count",64); quality=num(12,"accuracy",3)
            if (NF!=15 || !count || !quality || split(field(13,"data"),v,",")!=3) exit 1
            for (i=1;i<=3;i++) if (length(v[i])>10 || v[i]!~/^(0|-?[1-9][0-9]*)$/) exit 1
            axis=field(14,"axis"); age=num(15,"age_ms",9999)
            if (axis!~/^(na|[+-][xyz])$/ || (axis!="na" && (which!=3 || count<3 || quality<2))) exit 1
            if ((which<=2 || which==6) && (v[2]+0 || v[3]+0 || v[1]<0)) exit 1
            if ((which==1 && v[1]>250000000) || (which==2 && v[1]>1) ||
                (which==6 && (v[1]<100000 || v[1]>1300000))) exit 1
            if (which>=3 && which<=5) {
                limit=which==3?327680:(which==4?80000:8000000)
                for (i=1;i<=3;i++) if (abs(v[i])>limit) exit 1
            }
            if (axis!="na") {
                k=index("xyz",substr(axis,2,1))
                if (abs(v[k])<8200 || (v[k]<0)!=(substr(axis,1,1)=="-")) exit 1
                norm=0
                for (i=1;i<=3;i++) {
                    if (i!=k && abs(v[i])>3900) exit 1
                    norm+=v[i]*v[i]
                }
                if (norm<8500^2 || norm>11100^2) exit 1
            }
        } else if (NF!=10) exit 1
        print state,win,roundid,tried,avail,which
    }') || stop "Unavailable, failed or inconsistent $1 report. No retry."
    set -- $checked
    [ "$#" -ge 5 ] || stop "Missing status."
    state=$1 window=$2 cycle=$3
    if [ "$#" -eq 5 ]; then eligible=$4 age=$5
    else tried=$4 available=$5 actual=$6; fi
}

# At most one discovery. Never re-open a changed or expired round midway.
read_status metadata
if [ "$state" != ready ]; then
    waits=12
    while :; do
        case "$state" in idle|renew|missing) ;; *) stop "Discovery is already in progress." ;; esac
        [ "$window" -lt 500 ] || break
        [ "$waits" -gt 0 ] || stop "No discovery window."
        waits=$((waits-1))
        sleep 1
        read_status metadata
    done
    sysctl -w kern.nxsensors_query=1 >/dev/null || stop "Discovery refused."
    waits=6
    while :; do
        read_status metadata
        case "$state" in
            ready) break ;;
            pending|domain|registry|running) ;;
            missing) stop "Registry not ready. No device lookup or trial sent." ;;
            *) stop "Discovery did not start." ;;
        esac
        [ "$waits" -gt 0 ] || stop "No discovery result."
        waits=$((waits-1))
        sleep 1
    done
fi
printf '%s\n' "$wire"
[ "$mode" != discover ] || exit 0
[ $((wanted&eligible)) -eq "$wanted" ] && [ "$age" -lt 26000 ] || stop "Requested set not eligible."
round=$cycle
seen=-1
for label in "$@"; do
    select_kind "$label"
    waits=12
    while :; do
        read_status trial
        [ "$round" -eq "$cycle" ] || stop "Discovery round changed."
        case "$state" in idle|ready|expired) ;; *) stop "Another trial is active." ;; esac
        if [ "$seen" -eq -1 ]; then seen=$tried; fi
        [ "$seen" -eq "$tried" ] && [ $((tried&wanted)) -eq 0 ] &&
            [ $((available&eligible)) -eq "$available" ] || stop "Another trial intervened."
        if [ "$window" -ge 500 ] && [ $((available&wanted)) -eq "$wanted" ]; then break; fi
        [ "$waits" -gt 0 ] || stop "No safe trial window."
        waits=$((waits-1))
        sleep 1
    done
    token=$((round*512+seen*8+kind))
    sysctl -w "kern.nxsample_query=$token" >/dev/null || stop "Trial refused."
    waits=6
    while :; do
        read_status trial
        [ "$round" -eq "$cycle" ] && [ "$actual" -eq "$kind" ] || stop "Unexpected trial."
        case "$state" in
            pending) [ "$tried" -eq "$seen" ] || stop "Changed trial set." ;;
            arming|collecting|stopping|closing|ready)
                [ "$tried" -eq $((seen|bit)) ] || stop "Changed trial set."
                [ "$state" != ready ] || break ;;
            *) stop "Trial incomplete." ;;
        esac
        [ "$waits" -gt 0 ] || stop "Stop not confirmed."
        waits=$((waits-1))
        sleep 1
    done
    printf '%s %s\n' "$label" "$wire"
    seen=$tried
    wanted=$((wanted-bit))
done
