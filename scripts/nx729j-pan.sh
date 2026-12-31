#!/bin/sh
# SPDX-License-Identifier: MIT
# Observe port-0 PMIC Alt Mode notifications. A subscription lasts until
# reboot. Never start ADSP, submit a UCSI request or program the port.
set -efu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C

stop() { printf '%s\n' "$1" >&2; exit 1; }
usage() { echo 'Usage: sh nx729j-pan.sh [status|subscribe]' >&2; exit 2; }
[ "$#" -le 1 ] || usage
case "${1-status}" in
    status) subscribe=0 ;;
    subscribe)
        [ "$(uname -s)" = Darwin ] && [ "$(id -u)" = 0 ] ||
            stop 'subscribe requires root on macOS.'
        subscribe=1 ;;
    *) usage ;;
esac

# Keep the terminating newline. Each named control must return exactly
# one line, even when the next control in the sequence is unavailable.
nl='
'
cache() {
    raw=$(/usr/sbin/sysctl -n "$1" 2>/dev/null && printf '#') || stop "$1 unavailable."
    case "$raw" in *"$nl#") raw=${raw%"$nl#"} ;; *) stop "Invalid $1 line." ;; esac
    case "$raw" in ''|*"$nl"*) stop "Invalid $1 line." ;; esac
}

# Only emit checked, fixed-layout records. The ALT routing suffix is a
# plan, never a claim that pins were switched or a display was trained.
checked() {
    cache "$1"
    printf '%s\n' "$raw" | awk -v key="$1" '
    function field(i,k) {
        if (index($i,k "=")!=1) exit 1
        return substr($i,length(k)+2)
    }
    function number(i,k,limit,   v) {
        v=field(i,k)
        if (v!~/^(0|[1-9][0-9]*)$/ || length(v)>10 || v+0>limit) exit 1
        return v+0
    }
    function signed_value(i,k,   v) {
        v=field(i,k)
        if (v!~/^(0|-?[1-9][0-9]*)$/ || length(v)>11 || v+0<=-2147483648 || v+0>=2147483647) exit 1
        return v+0
    }
    NR!=1 || length($0)>511 || $0!~/^[a-z0-9=_ -]+$/ || $0~/^ |  | $/ {exit 1}
    key=="kern.nxpan" {
        state=field(1,"pan"); wait=number(2,"wait",1)
        n=number(3,"notices",4294967295); c=number(4,"confirmed",4294967295); err=number(5,"err",5)
        if (NF!=5 || state!~/^(offline|off|pending|enabling|listening|failed)$/ ||
            c>n || n-c>8 || (state=="failed")!=(err!=0) ||
            (state~/^(off|pending)$/ && (wait || n)) ||
            (state=="enabling" && (c || (n && !wait))) ||
            (state=="listening" && wait && n==c) ||
            (state~/^(offline|failed)$/ && wait)) exit 1
        print; next
    }
    key=="kern.nxalt" {
        state=field(1,"alt"); events=number(3,"events",4294967295)
        if ($2!="port=0") exit 1
        if (state~/^(offline|no-events|expired)$/) {
            if (NF!=3 || (state=="no-events" && events) || (state=="expired" && !events)) exit 1
            print; next
        }
        if (!events || number(4,"age_ms",29999)<0) exit 1
        if (state=="invalid") {
            if (NF!=5 || $5!~/^reason=(mux|svid|orientation|pin|irq|change|frame)$/) exit 1
            print; next
        }
        dir=field(5,"orientation"); sid=field(6,"svid"); mux=number(7,"mux",4)
        pin=number(8,"pin",6); hpd=number(9,"hpd",1); irq=number(10,"irq_event",1)
        lanes=number(11,"dp_mux_lanes",4); dp=(mux==2 || mux==3)
        if (NF!=18 || length(sid)!=4 || sid!~/^[0-9a-f]+$/ ||
            (mux ? dir!~/^(normal|reverse)$/ : dir!="none") ||
            (mux && dp!=(sid=="ff01")) || (irq && !hpd)) exit 1
        if (dp) {
            if (state!=(hpd ? "dp" : "dp-hpd-low") ||
                (mux==2 && (lanes!=4 || (pin!=3 && pin!=5))) ||
                (mux==3 && (lanes!=2 || (pin!=4 && pin!=6)))) exit 1
        } else if (pin || hpd || irq || lanes ||
                   state!=(mux==0 ? "disconnected" : mux==1 ? "usb" : "tunnel")) exit 1
        aux=field(12,"aux_target"); gate=field(13,"gate"); gen=number(14,"gen",4294967295)
        plan=field(15,"qmp_plan"); data=field(16,"usb_data"); qgen=number(17,"qmp_gen",4294967295)
        if ($18!="applied=0") exit 1
        if (gate=="ack" || (dp && gate~/^(assignment|ucsi|partner)$/)) {
            if (aux!="unknown" || gen || qgen) exit 1
        } else if (dp) {
            if (gate!=(hpd ? "hpd" : "hpd-low") || aux!=dir || !gen) exit 1
        } else if (gate!="no-dp" || aux!="isolated" || gen) exit 1
        if (!qgen) {
            if (plan!="none" || data!="none") exit 1
        } else if (dp) {
            if (qgen!=gen || plan!=(mux==2 ? "dp4" : "usb3-dp2") || data!~/^(none|host)$/) exit 1
        } else if (mux!=1 || sid!="0000" || plan!="usb3" || data!~/^(device|host)$/) exit 1
        print; next
    }
    key=="kern.nxbat" {
        # Match nx_battery::Reading::publishable, including signed current
        # at mA precision. External power and the data role are independent.
        if (NF!=8 || $1!="phase=6" || $4!="details=1") exit 1
        pct=number(2,"percent",100); usb=number(3,"usb",1); state=number(5,"status",4)
        uv=signed_value(6,"uv"); ua=signed_value(7,"ua"); temp=signed_value(8,"decic")
        if (!state || uv<1000 || (state==1 && (!usb || ua<=-1000)) || (state==2 && ua>=1000)) exit 1
        next
    }
    key=="kern.nxucsi" {
        # An expired successful generation permits subscription only.
        # Its stale status is never reused to select a role.
        if (!number(2,"gen",4294967295) || $3!~/^version=(0110|0120)$/ ||
            number(NF,"window_ms",5000)<=1500) exit 1
        if ($1=="ucsi=ready") {
            status=field(4,"status")
            if (NF!=6 || length(status)!=8 || status!~/^[0-9a-f]+$/) exit 1
            age=number(5,"age_ms",3999)
        } else if (NF!=5 || $1!="ucsi=expired" || $4!="err=0") exit 1
        next
    }
    {exit 1}' || stop "Invalid or unavailable $1 report."
}

snapshot() {
    pan=$(checked kern.nxpan) || exit 1
    alt=$(checked kern.nxalt) || exit 1
}
if [ "$subscribe" = 0 ]; then
    snapshot
    printf '%s\n' "$pan" "$alt"
    exit 0
fi

snapshot
[ "$pan" = 'pan=off wait=0 notices=0 confirmed=0 err=0' ] || stop 'PAN is not off.'
case "$alt" in 'alt=offline '*) stop 'Alt Mode channel offline.' ;; esac
for key in kern.nxadsp_start kern.nxglink_start kern.nxucsi_start; do
    cache "$key"
    [ "$raw" = 3 ] || stop "$key is not complete."
done
checked kern.nxbat
checked kern.nxucsi
/usr/sbin/sysctl -w kern.nxpan_enable=1 >/dev/null 2>&1 || stop 'PAN request rejected. No retry sent.'

# The enable receipt moves Enabling to Listening. Early notifications
# may still have outstanding ACKs. Poll only cached records, never write
# again, and do not infer a USB role or a video link from a receipt.
remaining=6
previous=0
while :; do
    pan=$(checked kern.nxpan) || exit 1
    set -- $pan
    case "$1" in
        pan=pending) state=1 ;;
        pan=enabling) state=2 ;;
        pan=listening) state=3 ;;
        pan=failed) stop "PAN subscription failed ($5). No retry sent." ;;
        *) stop 'PAN channel unavailable. No retry sent.' ;;
    esac
    [ "$state" -ge "$previous" ] || stop 'PAN state changed. No retry sent.'
    previous=$state
    if [ "$state" = 3 ] && [ "$2" = wait=0 ] && [ "${3#notices=}" = "${4#confirmed=}" ]; then
        alt=$(checked kern.nxalt) || exit 1
        case "$alt" in 'alt=offline '*) stop 'Alt Mode channel offline.' ;; esac
        printf '%s\n' "$pan" "$alt"
        echo 'PAN subscription confirmed. After a new notification, run staged-sample manually. No USB role or video link verified.'
        exit 0
    fi
    [ "$remaining" -gt 0 ] || stop 'PAN receipt or ACKs unconfirmed. No retry sent.'
    remaining=$((remaining-1))
    sleep 1
done
