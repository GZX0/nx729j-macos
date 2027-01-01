#!/bin/sh
# SPDX-License-Identifier: MIT
# Manual, one-shot NX729J USB2 HID test. Run immediately after the matching
# successful audit in the same root shell. Keep the phone awake, connection
# unchanged and HDMI disconnected. No Type-C supply, role or automatic retry.
# Only keep-hub-ports or native-hub --enable-port-power can enable ports on a
# self-powered hub. Disconnect storage and non-input devices first.
# test-otg accepts a bus-powered hub or one direct LS/FS boot HID
# function rated up to 100 mA. test-hub requires a 5 V powered dock.
# An idle pin C or D assignment can coexist with D+/D-. No AUX, PIPE,
# QMP, display, SuperSpeed or assignment change is requested here.
set -efu
unset CDPATH ENV BASH_ENV
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C
IFS=' '
stop() { printf '%s\n' "$1" >&2; exit 1; }
usage() { echo 'Usage: sh nx729j-hid.sh test-otg|test-hub|native-hub [--enable-port-power]|keep-otg|keep-hub|keep-hub-ports' >&2; exit 2; }
native_start=nxnative_start
if [ "$#" = 2 ] && [ "$1" = native-hub ] && [ "$2" = --enable-port-power ]; then
    native_start=nxnative_outlets
    set -- native-hub
fi
[ "$#" = 1 ] || usage
native=0
case "$1" in native-hub) native=1; set -- keep-hub ;; esac
keep=0
outlets=0
case "$1" in keep-hub-ports) outlets=1 ;; esac
case "$1" in keep-*) keep=1 ;; esac
case "$1" in
    test-otg|keep-otg) watch_mode=2; otg=1; helper=./nx729j-otg.sh; action=source-sense ;;
    test-hub|keep-hub|keep-hub-ports) watch_mode=1; otg=0; helper=./nx729j-host.sh; action=sample-input ;;
    *) usage ;;
esac
[ "$(/usr/bin/uname -s)" = Darwin ] && [ "$(/usr/bin/id -u)" = 0 ] ||
    stop 'Run as root on the phone.'
trusted() {
    [ ! -L "$1" ] || return 1
    attrs=$(/usr/bin/stat -f '%u:%Lp' "$1") || return 1
    case "$attrs" in
        0:[0-7][0145][0145]|0:0[0-7][0145][0145]) return 0 ;;
        *) return 1 ;;
    esac
}
case "$0" in
    /*/nx729j-hid.sh) dir=${0%/*} ;;
    */nx729j-hid.sh) dir=./${0%/*} ;;
    nx729j-hid.sh) dir=. ;;
    *) stop 'Run the installed test by filename.' ;;
esac
[ ! -L "$dir" ] && cd -P -- "$dir" && trusted . &&
    [ -f ./nx729j-hid.sh ] && trusted ./nx729j-hid.sh &&
    [ -f "$helper" ] && trusted "$helper" ||
    stop 'Need both trusted scripts in the same root-owned directory.'

if [ "$keep" = 1 ]; then
    [ -f ./nx729j-hid-watch.inc ] && trusted ./nx729j-hid-watch.inc ||
        stop 'Need the trusted HID renewal helper.'
    . ./nx729j-hid-watch.inc
fi

# Step 0 checks the untouched audit and its still-live port/input pair.
# Step 1 checks a new CC observation of the audit generation, not the old
# CC left by the staged sampler. Step 2 checks a second CC observation
# after exactly one new connector and input request. Only the kernel owns
# the controller and can bind the instantaneous contact to the old audit.
snapshot() {
    cc_key=
    [ "$1" = 0 ] || cc_key=kern.nxtypec
    rows=$(/usr/sbin/sysctl -n kern.nxhid_start kern.nxhost kern.nxhost_audit \
        kern.nxadsp_start kern.nxglink_start kern.nxbat_publish kern.nxucsi_start \
        kern.nxucsi_events kern.nxpan kern.nxbat kern.nxucsi kern.nxusbinput kern.nxalt \
        kern.nxbat kern.nxpan kern.nxucsi_events kern.nxucsi_start kern.nxhost_audit \
        kern.nxhost $cc_key && printf '#') || return 1
    printf '%s\n' "$rows" | /usr/bin/awk -v step="$1" -v old="$2" -v otg="$otg" -v sample="$3" '
    function num(i,k,lo,hi,   v) {
        v=substr($i,length(k)+2)
        if (index($i,k "=")!=1 || length(v)>11 || v!~/^(0|-?[1-9][0-9]*)$/ ||
            v+0<lo || v+0>hi) exit 1
        return v+0
    }
    BEGIN {
        split(old,b," "); split(sample,m," "); max=4294967295
        last=(step==0?20:21); delta=(step==2)
        assignment="none"; pan_age=0
    }
    NR==last && $0=="#" {done=1; next}
    NR>=last || length($0)>511 || $0!~/^[a-z0-9=\/_ -]+$/ || $0~/^ |  | $/ {exit 1}
    NR==1 {if ($0!="0") exit 1; next}
    NR==2 {
        if ($0!="host=idle gen=0 step=none input=0 rail=0 page=000 dma=0 pinned=0 phy=0 err=0 reg=00000000 value=00000000 writes=0 repeater=0 xhc=0 result=0 completions=0 halted=0 mbps=0 config=0") exit 1
        host=$0; next
    }
    NR==3 {
        if (NF!=12+otg || $1!="audit=pass" || $4!="step=handoff" || $5!="rail=2" ||
            $6!="page=000" || $7!="phy=3" || $8!="err=0" ||
            $9!~/^reg=[a-f0-9]+$/ || length($9)!=12 || $10!~/^value=[a-f0-9]+$/ ||
            length($10)!=14 || $11!="writes=0" || $12!="dma=0" ||
            (otg && $13!~/^otg=cc[12]$/)) exit 1
        g=num(2,"gen",2,2147483646); q=num(3,"input",1,max-1)
        pin=(otg?substr($13,5):"-"); audit=$0; next
    }
    (NR>=4 && NR<=7) || NR==17 {if ($0!="3") exit 1; next}
    NR==8 {
        if (NF!=16 || $1!="events" || num(2,"gen",2,2147483647)!=g+delta ||
            $3!="basic=1" || $4!="ports=1" || $5!="enabled=1" || $10!="cci=20000000" ||
            $13!="busy=0" || $14!="diagnostic=0" || $15!="features=0000" || $16!="am_count=2") exit 1
        n=num(6,"indications",0,max); prev=num(8,"last_gen",0,g); raw=$9
        if (n!=num(7,"confirmed",0,max) || raw!~/^last_status=[a-f0-9]+$/ || length(raw)!=20 ||
            substr(raw,17,1)!~/^[0-7]$/ || (!n && (prev || raw!="last_status=00000000")) ||
            (n && !prev) || (otg && (!n || raw!~/^last_status=403d/))) exit 1
        num(11,"reads",3,max); num(12,"bells",0,max); event=$0; next
    }
    NR==9 {
        if (NF!=5 || $1!="pan=listening" || $2!="wait=0" || $5!="err=0") exit 1
        notices=num(3,"notices",0,max-1)
        if (num(4,"confirmed",0,max-1)!=notices || (otg && notices)) exit 1
        pan=$0; next
    }
    NR==10 {
        if (NF!=8 || $1!="phase=6" || $4!="details=1" || num(3,"usb",0,1)!=1-otg) exit 1
        num(2,"percent",20,100); num(6,"uv",1000,2147483646); num(8,"decic",50,420)
        state=num(5,"status",1,4); ua=num(7,"ua",-2147483647,2147483646)
        if ((otg && (state!=2 || ua>0)) || (state==1 && ua<=-1000) || (state==2 && ua>=1000)) exit 1
        bat=$0; next
    }
    NR==11 {
        if (NF!=6 || $1!="ucsi=ready" || num(2,"gen",2,2147483647)!=g+delta || $3!="version=0110") exit 1
        if (otg ? $4!="status=403d0000" : (notices ? $4!="status=406b0000" : $4!~/^status=[48]02b0000$/)) exit 1
        word=substr($4,8); age=num(5,"age_ms",1,(delta?1799:3999))
        num(6,"window_ms",0,5000); next
    }
    NR==12 {
        if (NF!=6 || $1!="usb_input=ready" || num(2,"gen",1,max)!=q+delta) exit 1
        volts=num(3,"uv",4750000,5250000); amps=num(4,"ua",0,(otg?0:2147483646))
        ms=num(5,"age_ms",0,age-1); num(6,"window_ms",0,5000)
        if (delta && (word!=m[3] || volts!=m[4] || amps!=m[5] || age<m[6] || ms<m[7])) exit 1
        next
    }
    NR==13 {
        if (!notices) {
            if ($0!="alt=no-events port=0 events=0") exit 1
        } else {
            # Keep the entire notification consistent across the audit
            # generation and the test. Do not accept a C/D transition
            # with unchanged counters, even at the same orientation.
            pan_age=num(4,"age_ms",1,27999)
            if (NF!=18 || $1!="alt=dp-hpd-low" || $2!="port=0" || num(3,"events",1,max)!=notices ||
                pan_age<=age || $5!~/^orientation=(normal|reverse)$/ ||
                $6!="svid=ff01" || $9!="hpd=0" || $10!="irq_event=0" ||
                $12!="aux_target=" substr($5,13) || $13!="gate=hpd-low" ||
                num(14,"gen",2,2147483647)!=g+delta ||
                $16!="usb_data=host" || num(17,"qmp_gen",2,2147483647)!=g+delta || $18!="applied=0") exit 1
            if ($7=="mux=2" && $8=="pin=3" && $11=="dp_mux_lanes=4" && $15=="qmp_plan=dp4")
                assignment="c"
            else if ($7=="mux=3" && $8=="pin=4" && $11=="dp_mux_lanes=2" && $15=="qmp_plan=usb3-dp2")
                assignment="d"
            else exit 1
            pin=($5=="orientation=normal"?"cc1":"cc2")
        }
        next
    }
    NR==14 {if ($0!=bat) exit 1; next}
    NR==15 {if ($0!=pan) exit 1; next}
    NR==16 {if ($0!=event) exit 1; next}
    NR==18 {if ($0!=audit) exit 1; next}
    NR==19 {if ($0!=host) exit 1; next}
    NR==20 {
        if ($1!="typec") exit 1
        for (j=2;j<=NF;j++) {
            if (split($j,f,"=")!=2 || !length(f[2]) || (f[1] in t)) exit 1
            t[f[1]]=f[2]
        }
        if (t["st"]!="2" || t["attached"]!="yes" || t["dp"]!="inactive" ||
            (assignment=="c" && (t["path"]!="pd-host" || t["gate"]!="ok" ||
                                  t["usb2"]!="1" || t["usb3"]!="0")) ||
            t["ucsi"]!="1/" word || ("g" t["ucsi_gen"])!=sprintf("g%.0f",g+delta) ||
            t["model"]!="5147" || t["kind"]!="02ae" || t["cc_match"]!="1" ||
            ("mismatch" in t) || ("vconn_oc" in t) || ("spmi" in t) ||
            (pin!="-" && pin!=t["cc"]) || t["cc"]!~/^cc[12]$/ ||
            t["in11"]!=(t["cc"]=="cc2"?"1":"0") || t["eusb"]!="unforced" ||
            t["rep"]!="0b0e/80/80/00/00" ||
            !((t["profile"]=="linux" && t["tune"]=="08/03/05") ||
              (t["profile"]=="nx729j" && t["tune"]=="0a/03/04"))) exit 1
        pin=t["cc"]
        if (otg) {
            if (t["power"]!="source" || t["sink"]!="00" || t["src"]!="08" || t["peer"]!="rd-open" ||
                t["sm"]!="b9" || t["vbus"]!="unknown" || t["data"]!="unknown" ||
                t["misc"]!=(pin=="cc1"?"c9":"cb")) exit 1
        } else if (t["power"]!="sink" || t["vbus"]!="present" || t["data"]!="host" ||
            t["sink"]!~/^0[248]$/ || t["src"]!="00" || t["sm"]!~/^[0-3][0-9a-f]$/ || t["sm"]=="00" ||
            (pin=="cc1"?t["misc"]!~/^[2a]9$/:t["misc"]!~/^[2a]b$/)) exit 1
    }
    END {
        if (!done || NR!=last) exit 1
        if (step && (g!=b[1] || q!=b[2] || word!=b[3] || n!=b[4] || prev!=b[5] ||
            raw!=b[6] || notices!=b[7] || (b[8]!="-" && pin!=b[8]) ||
            assignment!=b[9] || pan_age<b[10])) exit 1
        printf "%.0f %.0f %s %.0f %.0f %s %.0f %s %s %u\n",g,q,word,n,prev,raw,notices,pin,assignment,pan_age
    }'
}
probe() {
    /usr/sbin/sysctl -w kern.nxprobe=2 >/dev/null || stop 'CC observation rejected.'
}
first=$(snapshot 0 '' '') || stop 'Need the matching, just-completed audit and 5 V pair.'
probe
before=$(snapshot 1 "$first" '') || stop 'Audit expired or CC did not match.'
# source-sense deliberately refuses an outstanding or still-ready USBIN
# sample. Let the four-second cache expire after refreshing its matching CC.
# This wait sends no commands. The helper checks the unchanged old generation
# before requesting a fresh GET; the kernel checks the event history again.
# sample-input accepts a ready previous pair. Avoid spending the remaining
# lifetime of a powered hub notification on an unnecessary fixed delay.
if [ "$otg" = 1 ]; then /bin/sleep 4; fi
rows=$(/usr/bin/env -i PATH="$PATH" LC_ALL=C /bin/sh "$helper" "$action" &&
       printf '#') || stop 'Fresh input measurement failed.'
sample=$(printf '%s\n' "$rows" | /usr/bin/awk -v old="$before" -v otg="$otg" '
    function num(i,k,lo,hi,   v) {
        v=substr($i,length(k)+2)
        if (index($i,k "=")!=1 || v!~/^(0|[1-9][0-9]*)$/ || length(v)>10 ||
            v+0<lo || v+0>hi) exit 1
        return v+0
    }
    BEGIN {split(old,b," ")}
    NR==3-otg && $0=="#" {done=1; next}
    NR>2-otg || length($0)>192 || $0!~/^[a-z0-9=_ ]+$/ || $0~/^ |  | $/ {exit 1}
    NR==1 {
        if (NF!=9 || $1!="sample" || $4!="status=" b[3] || $9!="host_request=0") exit 1
        gen=num(2,"gen",b[1]+1,b[1]+1); pair=num(3,"input",b[2]+1,b[2]+1)
        uv=num(5,"uv",4750000,5250000); ua=num(6,"ua",0,(otg?0:2147483646))
        age=num(7,"port_ms",1,1799); ms=num(8,"input_ms",0,age-1)
    }
    NR==2 {
        if (NF!=4 || $1!="pd_cache=ready" || num(2,"gen",gen,gen)!=gen ||
            $3!~/^rdo=[0-9a-f]+$/ || length($3)!=12 || $4!~/^bc=[0-3]$/) exit 1
    }
    END {
        if (!done || NR!=3-otg) exit 1
        printf "%.0f %.0f %s %.0f %.0f %u %u\n",gen,pair,b[3],uv,ua,age,ms
    }') || stop 'Expected the next connector and USBIN pair, with unchanged attachment.'
probe
final=$(snapshot 2 "$before" "$sample") || stop 'Contact or power changed. No HID request.'
[ -n "$final" ] || stop 'Missing final contact. No HID request.'
set -- $sample
[ "$#" = 7 ] || stop 'Missing sample.'
if [ "$native" = 1 ]; then
    [ "$otg" = 0 ] && native_available || stop 'Physical host controller unavailable or already used.'
    if [ "$native_start" = nxnative_outlets ]; then
        [ "$(/usr/sbin/sysctl -n kern.nxnative_outlets)" = 0 ] || stop 'Native port power unavailable.'
    fi
elif [ "$outlets" = 1 ]; then
    [ "$otg" = 0 ] && [ "$(/usr/sbin/sysctl -n kern.nxhid_outlets)" = 0 ] ||
        stop 'No external outlet provider.'
fi
if [ "$keep" = 1 ]; then
    watch_arm "$1" "$2" "$watch_mode" || stop 'Cannot arm HID renewal for this pair.'
fi
if [ "$native" = 1 ]; then
    /usr/sbin/sysctl -w "kern.$native_start=$1" >/dev/null || stop 'Native HID rejected. No retry sent.'
elif [ "$outlets" = 1 ]; then
    /usr/sbin/sysctl -w "kern.nxhid_outlets=$1" >/dev/null || stop 'Outlet HID rejected. No retry sent.'
else
    /usr/sbin/sysctl -w "kern.nxhid_start=$1" >/dev/null || stop 'HID request rejected. No retry sent.'
fi

if [ "$keep" = 1 ]; then
    if [ "$native" = 1 ]; then
        native_observe "$1" "$2" "$watch_mode" && exit 0
    else
        watch_observe "$1" "$2" "$watch_mode" && exit 0
    fi
    /usr/sbin/sysctl -w kern.nxhid_keep=0 >/dev/null 2>&1 || :
    stop 'No confirmed continuous input. Check nxhid_watch and nxhost before further tests.'
fi

result() {
    wire=$(/usr/sbin/sysctl -n kern.nxhost && printf '#') || return 1
    printf '%s\n' "$wire" | /usr/bin/awk -v gen="$1" -v pair="$2" -v otg="$otg" '
    NR==2 && $0=="#" {done=1; next}
    NR!=1 || length($0)>511 || $0!~/^[a-z0-9=_ -]+$/ || $0~/^ |  | $/ {exit 1}
    $0=="host=busy" {out="pending"; next}
    {
        if ($2!="gen=" gen) exit 1
        if ($1=="host=running" && NF==20 && $3=="step=none" && $4=="input=0") {
            out="pending"; next
        }
        if (NF!=26 || $1!~/^host=(hub|direct|retry|stopped|retained)$/ || $4!="input=" pair ||
            $6!~/^page=[0-9a-f]+$/ || length($6)!=8 || $9!~/^phy=[0-9]+$/ ||
            $11!~/^reg=[0-9a-f]+$/ || length($11)!=12 || $12!~/^value=[0-9a-f]+$/ || length($12)!=14 ||
            $21!="hid=1" || $22!~/^inputs=[0-8]$/ || $24!~/^unresolved=[01]$/) exit 1
        split("host gen step input rail page dma pinned phy err reg value writes repeater xhc result completions halted mbps config hid inputs input_err unresolved kbd_reports mouse_reports",keys," ")
        if ($1=="host=direct") {
            if (otg!=1 || $3!="step=direct" || $16!="result=22" ||
                ($19!="kbps=1500" && $19!="kbps=12000") || $22!~/^inputs=[12]$/) exit 1
            keys[19]="kbps"
        }
        for (j=1;j<=26;j++) {
            if (index($j,keys[j] "=")!=1) exit 1
            if (j==1 || j==3 || j==6 || j==11 || j==12) continue
            v=substr($j,length(keys[j])+2)
            if (length(v)>11 || v!~/^(0|-?[1-9][0-9]*)$/ || v+0>4294967295 ||
                (v+0<0 && j!=5 && j!=7 && j!=14) || v+0< -2147483648 || (j==20 && v+0>255)) exit 1
        }
        if ($3!~/^step=[a-z0-9_-]+$/) exit 1
        out=$0
    }
    END {if (!done || NR!=2 || !out) exit 1; print out}'
}
left=40
while :; do
    line=$(result "$1" "$2") || stop 'HID result unavailable or inconsistent. No retry sent.'
    case "$line" in
        pending) ;;
        *)
            printf '%s\n' "$line"
            # inputs counts discovered interfaces. The two report counts
            # separately record input traffic. No key or motion data here.
            case "$line" in
                host=direct\ *' step=direct '*' rail=2 page=000 dma=2 pinned=1 '*' err=0 '*' result=22 '*' halted=1 kbps='*' config='[1-9]*' hid=1 inputs='[12]' input_err=0 unresolved=0 kbd_reports='*' mouse_reports='*) exit 0 ;;
                host=hub\ *' step=hub '*' rail=2 page=000 dma=2 pinned=1 '*' err=0 '*' result=15 '*' halted=1 mbps=480 config='[1-9]*' hid=1 inputs='[1-8]' input_err=0 unresolved=0 kbd_reports='*' mouse_reports='*) exit 0 ;;
                *) exit 1 ;;
            esac ;;
    esac
    [ "$left" -gt 0 ] || stop 'HID trial still pending. No retry sent.'
    left=$((left-1))
    /bin/sleep 0.10
done
