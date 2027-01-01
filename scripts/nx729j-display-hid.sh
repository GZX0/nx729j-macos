#!/bin/sh
# SPDX-License-Identifier: MIT
# Explicit USB2 HID, DPTX0 AUX read or RBR test on a powered monitor.
# Pin C uses four DP lanes. The explicit -pin-d display actions use two.
# park-pipe is a separate request on an otherwise unused USB-only PHY.
# It leaves the controller halted on UTMI. Only a new check can start DP.
# listen-* waits for a new DP event. Only a proven same-GET withdrawal
# may request one new subscription. Success only runs the chosen check.
# train-link reports synchronization only.
# Only test-pattern may request the built-in P0 video generator.
# test-scanout uses a separate two-sample grant and private DPU memory.
# start-desktop must receive a latched compositor image and advancing
# hardware and gate counters. stop-desktop cancels only that generation.
# start-dock requires a powered HS hub with boot input or a verified free port,
# an already isolated PIPE and two real supply renewals under mode 7.
# The AUX path uses neither xHC nor HID. It never starts automatically.
# The independent-pair test never derives a direction or lane assignment
# from expired display notifications. Both paths require two live pairs.
# Never called by the passive observer, battery service or an HPD callback.
# Only explicit -ports options may operate protected external hub sockets.
# Disconnect storage and non-input devices before using those options.
set -efu
unset CDPATH ENV BASH_ENV
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C
IFS=' '
stop() { printf '%s\n' "$1" >&2; exit 1; }
usage() { echo 'Usage: sh nx729j-display-hid.sh test-pin-c|test-pin-d|test-usb2|native-pin-c [--enable-port-power]|native-pin-d [--enable-port-power]|native-usb2 [--enable-port-power]|keep-pin-c|keep-pin-d|keep-usb2|keep-usb2-ports|keep-pin-c-ports|keep-pin-d-ports|refresh-pan|listen-aux[-pin-d]|listen-pipe[-pin-d]|listen-dock[-pin-d]|check-aux[-pin-d]|probe-aux[-pin-d]|train-link[-pin-d]|test-pattern[-pin-d]|check-scanout[-pin-d]|test-scanout[-pin-d]|check-desktop[-pin-d]|start-desktop[-pin-d]|check-dock[-pin-d]|start-dock[-pin-d]|start-native-dock[-pin-d]|check-pipe[-pin-d]|park-pipe[-pin-d]|stop-desktop' >&2; exit 2; }
native_start=nxnative_start
if [ "$#" = 2 ] && [ "$2" = --enable-port-power ]; then
    case "$1" in
        native-pin-c|native-pin-d|native-usb2) native_start=nxnative_outlets; set -- "$1" ;;
        *) usage ;;
    esac
fi
[ "$#" = 1 ] || usage
native=0
case "$1" in
    native-pin-c) native=1; set -- keep-pin-c ;;
    native-pin-d) native=1; set -- keep-pin-d ;;
    native-usb2) native=1; set -- keep-usb2 ;;
    start-native-dock) native=1; set -- start-dock ;;
    start-native-dock-pin-d) native=1; set -- start-dock-pin-d ;;
esac
keep=0
outlets=0
case "$1" in keep-*-ports) outlets=1 ;; esac
aux=0
scan=0
desktop=0
duplex=0
pipe=0
refresh=0
listen=0
listen_gen=0
pin_d=0
case "$1" in
    test-pin-d|keep-pin-d|keep-pin-d-ports) pin_d=1 ;;
    check-aux-pin-d|probe-aux-pin-d|train-link-pin-d|test-pattern-pin-d|check-scanout-pin-d|test-scanout-pin-d|check-desktop-pin-d|start-desktop-pin-d|check-dock-pin-d|start-dock-pin-d|check-pipe-pin-d|park-pipe-pin-d|listen-aux-pin-d|listen-pipe-pin-d|listen-dock-pin-d)
        pin_d=1; set -- "${1%-pin-d}" ;;
esac
case "$1" in
    keep-*) keep=1 ;;
    listen-aux) listen=1; set -- check-aux ;;
    listen-pipe) listen=1; set -- check-pipe ;;
    listen-dock) listen=1; set -- check-dock ;;
esac
case "$1" in
    refresh-pan) refresh=1 ;;
    stop-desktop) desktop=2 ;;
    check-pipe|park-pipe) aux=$1; pipe=1; independent=0; preflight=nxdp_pipe_check; start=nxdp_pipe_park ;;
    check-dock|start-dock) aux=$1; scan=1; desktop=1; duplex=1; independent=0; preflight=nxdp_hid_check; start=nxdp_hid_start ;;
    check-desktop|start-desktop) aux=$1; scan=1; desktop=1; independent=0; preflight=nxdp_desk_check; start=nxdp_desktop ;;
    check-scanout|test-scanout) aux=$1; scan=1; independent=0; preflight=nxdp_scan_check; start=nxdp_scan ;;
    test-pattern) aux=$1; independent=0; preflight=nxaux_check; start=nxdp_pattern ;;
    train-link) aux=$1; independent=0; preflight=nxaux_check; start=nxdp_train ;;
    check-aux|probe-aux) aux=$1; independent=0; preflight=nxaux_check; start=nxaux_probe ;;
    test-pin-c|keep-pin-c|keep-pin-c-ports|test-pin-d|keep-pin-d|keep-pin-d-ports) watch_mode=4; independent=0; preflight=nxscreen_hid_check; start=nxscreen_hid_start; want=checked ;;
    test-usb2|keep-usb2|keep-usb2-ports) watch_mode=3; independent=1; preflight=nxdpair_check; start=nxdpair_start; want=dpair ;;
    *) usage ;;
esac
[ "$(/usr/bin/uname -s)" = Darwin ] && [ "$(/usr/bin/id -u)" = 0 ] ||
    stop 'Requires root on the phone.'
trusted() {
    [ ! -L "$1" ] || return 1
    attrs=$(/usr/bin/stat -f '%u:%Lp' "$1") || return 1
    case "$attrs" in
        0:[0-7][0145][0145]|0:0[0-7][0145][0145]) return 0 ;;
        *) return 1 ;;
    esac
}
case "$0" in
    /*/nx729j-display-hid.sh) dir=${0%/*} ;;
    */nx729j-display-hid.sh) dir=./${0%/*} ;;
    nx729j-display-hid.sh) dir=. ;;
    *) stop 'Run by filename.' ;;
esac
[ ! -L "$dir" ] && cd -P -- "$dir" && trusted . &&
    [ -f ./nx729j-display-hid.sh ] && trusted ./nx729j-display-hid.sh &&
    [ -f ./nx729j-host.sh ] && trusted ./nx729j-host.sh ||
    stop 'Need both trusted scripts in the same root-owned directory.'

if [ "$keep" = 1 ] || [ "$duplex" = 1 ]; then
    [ -f ./nx729j-hid-watch.inc ] && trusted ./nx729j-hid-watch.inc ||
        stop 'Need the trusted HID renewal helper.'
    . ./nx729j-hid-watch.inc
fi
if [ "$duplex" = 1 ] && [ "$native" = 1 ]; then
    start=nxdp_native
    native_available || stop 'Need an unused physical controller and a powered hub with a keyboard or mouse.'
fi

# Require the selected current assignment before the first GET. Only kernel
# state is authoritative. The generation and power checks are repeated
# under lock, at the PMIC contact, during handoff and throughout input.
signal() {
    rows=$(/usr/sbin/sysctl -n "kern.$preflight" "kern.$start" kern.nxpan \
        kern.nxalt kern.nxpan kern.nxhost && printf '#') || return 1
    printf '%s\n' "$rows" | /usr/bin/awk -v gen="$1" -v independent="$independent" -v service="$aux" -v split_lanes="$pin_d" '
    NR==7 && $0=="#" {done=1; next}
    NR>6 || $0!~/^[a-z0-9=_ -]+$/ || $0~/^ |  | $/ {exit 1}
    NR<3 {if ($0!="0") exit 1; next}
    NR==3 {
        if (NF!=5 || $1!="pan=listening" || $2!="wait=0" || $5!="err=0" ||
            $3!~/^notices=[1-9][0-9]*$/ || $4!="confirmed=" substr($3,9)) exit 1
        pan=$0; next
    }
    NR==4 && independent {
        # No HPD, mux or orientation is consumed. Reject a new notification.
        # The kernel independently requires a quiet period and a fresh PD
        # contract with the USB communications bit for every access.
        if (NF!=3 || $1!="alt=expired" || $2!="port=0" || $3!~/^events=[1-9][0-9]*$/) exit 1
        tag="pending " $3 " " pan; next
    }
    NR==4 {
        if (NF!=18 || $1!="alt=dp" || $2!="port=0" || $3!~/^events=[1-9][0-9]*$/ ||
            $4!~/^age_ms=[0-9]+$/ || substr($4,8)+0>=27000 ||
            $5!~/^orientation=(normal|reverse)$/ || $6!="svid=ff01" ||
            $7!=(split_lanes?"mux=3":"mux=2") || $8!=(split_lanes?"pin=4":"pin=3") || $9!="hpd=1" ||
            ($10!="irq_event=0" && (service=="0" || service=="check-dock" || service=="start-dock" || service=="check-pipe" || service=="park-pipe" || $10!="irq_event=1")) ||
            $11!=(split_lanes?"dp_mux_lanes=2":"dp_mux_lanes=4") || $18!="applied=0") exit 1
        if (gen && ($12!="aux_target=" substr($5,13) || $13!="gate=hpd" ||
            $14!="gen=" gen || $15!=(split_lanes?"qmp_plan=usb3-dp2":"qmp_plan=dp4") ||
            $16!="usb_data=host" || $17!="qmp_gen=" gen)) exit 1
        side=($5=="orientation=normal"?"cc1":"cc2")
        tag=side " " $3 " " $10 " " pan; next
    }
    NR==5 {if ($0!=pan) exit 1; next}
    NR==6 {if (NF!=20 || $1!="host=idle" || $2!="gen=0" || $8!="pinned=0" || $13!="writes=0") exit 1}
    END {if (!done || NR!=7 || !tag) exit 1; print tag}'
}
measure() {
    rows=$(/usr/bin/env -i PATH="$PATH" LC_ALL=C /bin/sh ./nx729j-host.sh "$@" &&
           printf '#') || return 1
    printf '%s\n' "$rows" | /usr/bin/awk '
    function get(i,key,lo,hi,  v) {
        v=substr($i,length(key)+2)
        if (index($i,key "=")!=1 || v!~/^(0|[1-9][0-9]*)$/ ||
            length(v)>10 || v+0<lo || v+0>hi) exit 1
        return v+0
    }
    NR==3 && $0=="#" {done=1; next}
    NR>2 || $0!~/^[a-z0-9=_ ]+$/ || $0~/^ |  | $/ {exit 1}
    NR==1 {
        if (NF!=9 || $1!="sample" || $4!="status=406b0000" || $9!="host_request=0") exit 1
        g=get(2,"gen",3,2147483647); p=get(3,"input",1,4294967295)
        get(5,"uv",4750000,5250000); get(6,"ua",0,2147483646)
        get(8,"input_ms",0,get(7,"port_ms",1,1800)-1); next
    }
    NR==2 {
        if (NF!=4 || $1!="pd_cache=ready" || get(2,"gen",g,g)!=g ||
            $3!~/^rdo=[0-9a-f]+$/ || length($3)!=12 || $3=="rdo=00000000" || $4!~/^bc=[0-3]$/) exit 1
        contract=$3 "-" $4
    }
    END {if (!done || NR!=3 || !contract) exit 1; printf "%.0f %.0f %s\n",g,p,contract}'
}
read_one() {
    row=$(/usr/sbin/sysctl -n "$1" && printf '#') || return 1
    printf '%s\n' "$row" | /usr/bin/awk '
    NR==1 && NF && length($0)<512 && $0~/^[a-z0-9=_ -]+$/ && $0!~/^ |  | $/ {line=$0; next}
    NR==2 && $0=="#" {done=1; next}
    {exit 1}
    END {if (!done || NR!=2 || !length(line)) exit 1; print line}'
}

desk_row() {
    printf '%s\n' "$1" | /usr/bin/awk -v expected="$2" -v split_lanes="$pin_d" -v op="$3" -v prior="$4" '
    BEGIN {split("gen state lanes width height hz frames client checks offers latched images blanks rejects fault detached reason khz",k)}
    NR!=1 || (NF!=18 && NF!=19) {exit 1}
    {
        for (j=2;j<=NF;j++) {
            if (index($j,k[j-1]"=")!=1) exit 1
            n=substr($j,length(k[j-1])+2)
            if (n!~/^(0|[1-9][0-9]*)$/ || length(n)>10 || n+0>4294967295) exit 1
            v[j]=n+0
        }
        if (v[2]<3 || v[2]>2147483647 || (expected && v[2]!=expected)) exit 1
        if (op=="check") {
            if ($1!="desk=checked") exit 1
            for (j=3;j<=NF;j++) if (v[j]) exit 1
        } else if (op=="stop") {
            if (($1!="desk=presenting" && $1!="desk=waiting" && $1!="desk=publishing") ||
                (v[3]!=1 && v[3]!=2) || v[17] || v[18]) exit 1
        } else if (op=="closed") {
            if ($1!="desk=stopped" || v[3]!=4 || !v[17] || v[18]!=1) exit 1
        } else {
            rate=NF==19?v[19]:162000
            if ($1!="desk=presenting" || v[3]!=2 || v[4]!=(split_lanes?2:4) ||
                !((v[5]==1280 && v[6]==720 && rate==162000) ||
                  (v[5]==1920 && v[6]==1080 && rate==(split_lanes?270000:162000))) ||
                (v[7]!=50 && v[7]!=60) || !v[8] || !v[9] || !v[10] || !v[13] || v[15] ||
                v[16] || v[17] || v[18] || v[11]<v[12] || v[11]>v[12]+1 || v[12]<v[13] ||
                v[13]+v[14]>v[11] || v[13]+v[14]<v[12] || v[12]>v[8]) exit 1
            if (length(prior)) {
                if (split(prior,b," ")!=NF || (NF==19 && $19!=b[19])) exit 1
                for (j=2;j<=7;j++) if ($j!=b[j]) exit 1
                for (j=8;j<=14;j++) {
                    old=substr(b[j],length(k[j-1])+2)+0
                    if (v[j]<old || (j<=10 && v[j]==old)) exit 1
                }
            }
        }
        printf "%.0f\n",v[2]
    }
    END {if (NR!=1) exit 1}'
}
desk_observe() {
    countdown=60
    driver_wait=12
    baseline=
    while [ "$countdown" -gt 0 ]; do
        snapshot=$(read_one kern.nxdp_session) || return 1
        case "$snapshot" in
            "desk=preparing gen=$1 "*|"desk=publishing gen=$1 "*|"desk=waiting gen=$1 "*|desk=busy) ;;
            "desk=presenting gen=$1 "*)
                if [ "$duplex" = 1 ]; then
                    observed=$(watch_state "$1" "$2" 7) || return 1
                    case "$observed" in waiting|watch=*" mode=7 "*) ;; *) return 1 ;; esac
                fi
                if [ "$native" = 1 ]; then
                    # Count only HID interfaces wired to this physical bus.
                    # Allow asynchronous IOUSBHostFamily matching, then
                    # require two consistent views and compositor progress.
                    native_line=$(native_counters "$1") || return 1
                    native_seen=0
                    if [ "$native_line" != waiting ] && [ "$observed" != waiting ]; then
                        count=${observed#* inputs=}; count=${count%% *}
                        case " $native_line " in
                            *" input=$count "*)
                                if registry=$(native_driver); then native_seen=1; fi ;;
                        esac
                    fi
                    if [ "$native_seen" != 1 ]; then
                        # Once the physical engine has enumerated input,
                        # bound the extra wait for the system HID class.
                        if [ "$native_line" != waiting ] && [ "$observed" != waiting ]; then
                            driver_wait=$((driver_wait-1))
                            [ "$driver_wait" -gt 0 ] || return 1
                        fi
                        desk_row "$snapshot" "$1" run '' >/dev/null || return 1
                        baseline=
                        countdown=$((countdown-1))
                        /bin/sleep 0.20
                        continue
                    fi
                fi
                if [ -z "$baseline" ]; then
                    desk_row "$snapshot" "$1" run '' >/dev/null || return 1
                    baseline=$snapshot
                elif { [ "$duplex" = 0 ] || [ "$observed" != waiting ]; } &&
                     desk_row "$snapshot" "$1" run "$baseline" >/dev/null; then
                    if [ "$duplex" = 1 ]; then
                        case " $observed " in
                            *" inputs=0 "*) echo 'Desktop active. Hub has no keyboard or mouse attached.' >&2 ;;
                        esac
                        printf '%s\n' "$observed"
                        if [ "$native" = 1 ]; then printf '%s\n' "$native_line" "$registry"; fi
                    fi
                    printf '%s\n' "$snapshot"
                    return 0
                fi ;;
            *) return 1 ;;
        esac
        countdown=$((countdown-1))
        /bin/sleep 0.20
    done
    return 1
}
if [ "$desktop" = 2 ]; then
    live=$(read_one kern.nxdp_session) || stop 'Cannot read external session.'
    serial=$(desk_row "$live" 0 stop '') || stop 'No active external session.'
    /usr/sbin/sysctl -w "kern.nxdp_stop=$serial" >/dev/null || stop 'Session changed before stop.'
    left=30
    while [ "$left" -gt 0 ]; do
        row=$(read_one kern.nxdp_session) || break
        if desk_row "$row" "$serial" closed '' >/dev/null; then
            printf '%s\n' "$row"
            exit 0
        fi
        case "$row" in desk=retained*|desk=blocked*) break ;; esac
        left=$((left-1)); /bin/sleep 0.20
    done
    stop 'External shutdown unconfirmed. Check nxdp_session and nxdp_plane.'
fi

# Re-request the existing port-0 subscription only. Never send a second
# enable on failure. A successful receipt is distinct from a new notice.
if [ "$listen" = 1 ]; then
    [ -f ./nx729j-display-window.sh ] && trusted ./nx729j-display-window.sh ||
        stop 'Need the matching trusted window observer.'
    [ "$(read_one kern.nxhid_watch)" = watch=off ] &&
        [ "$(read_one "kern.$preflight")" = 0 ] && [ "$(read_one "kern.$start")" = 0 ] ||
        stop 'Check unavailable or input already in progress.'
    case "$(read_one kern.nxhost)" in
        "host=idle gen=0 step=none input=0 rail=0 page=000 dma=0 pinned=0 phy=0 err=0 reg=00000000 value=00000000 writes=0 repeater=0 xhc=0 result=0 completions=0 halted=0 mbps=0 config=0") ;;
        *) stop 'Host was already used.' ;;
    esac
    observer=track
    if [ "$pin_d" = 1 ]; then observer=track-pin-d; fi
    receipt=$(/usr/bin/env -i PATH="$PATH" LC_ALL=C /bin/sh ./nx729j-display-window.sh "$observer" &&
        printf '#') || stop 'No coherent signal window.'
    match=$(printf '%s\n' "$receipt" | /usr/bin/awk -v d="$pin_d" '
        NR==2 && $0=="#" {done=1; next}
        NR!=1 || length($0)>256 || $0~/^ |  | $/ || $0!~/^[a-z0-9=_ -]+$/ ||
        $2!~/^gen=[1-9][0-9]*$/ || $3!~/^events=[1-9][0-9]*$/ || $4!~/^notices=[1-9][0-9]*$/ {exit 1}
        {
            g=substr($2,5)+0; e=substr($3,8)+0; n=substr($4,9)+0
            if (g<3 || g>=2147483647 || n>=4294967295 || e!=n) exit 1
            if (NF==6 && $1=="display_window=withdrawn" && $5=="cause=ucsi-read" && $6~/^former=cc[12]$/) {
                side=substr($6,8); revoked=1
            }
            else if (NF==9 && $1=="display_window=ready" && $5~/^cc=cc[12]$/ && $6==(d?"pin=d":"pin=c") &&
                $7=="hpd=1" && $8~/^age_ms=[1-9][0-9]*$/ && $9~/^port_ms=[0-9]+$/ &&
                substr($8,8)+0<27000 && substr($9,9)+0<substr($8,8)+0 && substr($9,9)+0<2000)
                side=substr($5,4)
            else exit 1
        }
        END {if (!done || !side || NR!=2) exit 1; printf "%.0f %.0f %s %d\n",g,n,side,revoked+0}') ||
        stop 'Invalid display observation.'
    set -- $match
    listen_gen=$1; listen_event=$2; listen_cc=$3
    refresh=$4
fi

if [ "$refresh" = 1 ]; then
    state=$(read_one kern.nxpan_refresh_info) || stop 'Refresh provider unavailable.'
    case "$state" in
        "pan_refresh=idle gen=0 base=0 notices="*|"pan_refresh=ready gen="*) ;;
        *) stop 'Refresh already issued, pending, or unavailable.' ;;
    esac
    first=$(measure sample-first) || stop 'First display pair rejected.'
    set -- $first
    g=$1; p=$2; pd=$3
    if [ "$listen" = 1 ]; then
        [ "$g" -eq "$((listen_gen+1))" ] || stop 'Unexpected GET after withdrawal.'
    fi
    second=$(measure sample-follow "$g" "$p") || stop 'Second display pair rejected.'
    set -- $second
    [ "$1" = "$((g+1))" ] && [ "$2" = "$((p+1))" ] && [ "$3" = "$pd" ] ||
        stop 'Attachment or generation changed.'
    state=$(read_one kern.nxpan_refresh_info) || stop 'Refresh state unavailable.'
    case "$state" in
        "pan_refresh=ready gen=$1 base=0 notices="*) base=${state##*=} ;;
        *) stop 'Display not qualified for refresh.' ;;
    esac
    case "$base" in ''|0*|*[!0-9]*) stop 'Invalid notice serial.' ;; esac
    if [ "$listen" = 1 ]; then
        [ "$base" = "$listen_event" ] && [ "$(read_one kern.nxhid_watch)" = watch=off ] ||
            stop 'Display changed before resubscription.'
    fi
    /usr/sbin/sysctl -w "kern.nxpan_refresh=$1" >/dev/null || stop 'Refresh rejected. No retry.'
    left=64
    while :; do
        state=$(read_one kern.nxpan_refresh_info) || stop 'Refresh observation lost.'
        case "$state" in
            "pan_refresh=notified gen=0 base=$base notices="*)
                serial=${state##*=}
                case "$serial" in ''|0*|*[!0-9]*) stop 'Invalid serial.' ;; esac
                [ "$serial" -gt "$base" ] || stop 'No new notification.'
                printf '%s\n' "$state"
                if [ "$listen" = 1 ]; then
                    [ "$serial" -eq "$((base+1))" ] || stop 'More than one display edge.'
                    listen_event=$serial
                    listen_gen=$1
                    /bin/sleep 0.10
                    break
                fi
                # This can be a detach or a low HPD as well. Observe it,
                # never start another command, PHY, or controller here.
                read_one kern.nxalt || stop 'New notification unavailable.'
                exit 0 ;;
            "pan_refresh=pending "*|"pan_refresh=enabling "*|"pan_refresh=acking "*|"pan_refresh=quiet "*) ;;
            *) stop "No new PAN evidence. $state" ;;
        esac
        [ "$left" -gt 0 ] || stop "No confirmed notification in this window. $state"
        left=$((left-1)); /bin/sleep 0.10
    done
fi

# Cached local result only. Check the exact response for this generation.
# No EDID bytes, serial numbers or sink strings are printed or saved.
aux_result() {
    left=32
    while :; do
        row=$(read_one kern.nxaux) || return 1
        case "$row" in
            aux=busy|"aux=running gen=$1") ;;
            *)
                printf '%s\n' "$row" | /usr/bin/awk -v g="$1" -v i="$2" -v side="$side" -v stage="$3" -v scan="$scan" -v desk="$desktop" -v both="$duplex" '
                NF!=28 || $1!="aux=" stage || $2!="gen=" g || $3!="input=" i ||
                $6!="rail=2" || $7!="page=000" || $8!="reg=00000000" || $9!="value=00000000" ||
                $10!~/^cold=[01]$/ || $11!~/^parked=[01]$/ ||
                $12!="reverse=" (side=="cc2"?1:0) || $13!~/^hw=1[0-9a-f]+$/ || length($13)!=11 ||
                $20!="err=0" {exit 1}
                stage=="checked" {
                    if ($4!=(both?"step=dp-dock-check":desk?"step=dp-desk-check":scan?"step=dp-inspect":"step=dp-check") ||
                        (both && $11!="parked=0") || $5!="stage=5" || $14!="writes=0" ||
                        $15!="restored=0" || $16!="frames=0" || $17!="ok=0" || $18!="defer=0" ||
                        $19!="stat=00000000" || $21!="edid=0" || $22!="lanes=0" ||
                        $23!="rate=0" || $24!="modes=0" || $25!="width=0" || $26!="height=0" ||
                        $27!="hz=0" || $28!="converter=0") exit 1
                    print; next
                }
                $4!=(stage=="scanout"?"step=dp-scan":stage=="pattern"?"step=dp-chart":stage=="trained"?"step=dp-rbr":"step=dp-aux") || $5!="stage=12" || $14!~/^writes=[1-9][0-9]*$/ ||
                $15!="restored=1" || $16!~/^frames=[1-9][0-9]*$/ || $17!~/^ok=[1-9][0-9]*$/ ||
                $18!~/^defer=[0-9]+$/ || substr($16,8)+0!=substr($17,4)+substr($18,7) ||
                $19!="stat=00000008" || $21!~/^edid=(128|256|384|512)$/ ||
                $22!~/^lanes=[124]$/ || $23!~/^rate=(162|270|540|810)000$/ ||
                $24!~/^modes=[1-9][0-9]*$/ || $25!~/^width=[1-9][0-9]*$/ ||
                $26!~/^height=[1-9][0-9]*$/ || $27!~/^hz=[1-9][0-9]*$/ ||
                $28!~/^converter=[01]$/ {exit 1}
                {print}' || { printf '%s\n' "$row" >&2; return 1; }
                return 0 ;;
        esac
        [ "$left" -gt 0 ] || return 1
        left=$((left-1)); /bin/sleep 0.10
    done
}

plane_result() {
    row=$(read_one kern.nxdp_plane) || return 1
    printf '%s\n' "$row" | /usr/bin/awk -v g="$1" -v i="$2" -v stage="$3" -v before="$4" -v link="$5" '
    NR!=1 || NF!=19 || $1!="plane=" stage || $2!="gen=" g || $3!="input=" i ||
    length($5)!=12 || $5!~/^mdp=900[0-9a-f]+$/ || $6!~/^provider=800000[0-9a-f][0-9a-f]$/ ||
    $7!~/^internal=[0-9a-f]+$/ || length($7)!=17 || $7=="internal=00000000" ||
    $8!~/^mux=(00000000|0000000f|000f000f)$/ || $9!="reg=00000000" || $10!="value=00000000" ||
    $17!="active=0" || $19!="retained=0" {exit 1}
    stage=="checked" {
        if ($4!="phase=2" || $11!="pages=0" || $12!="stores=0" || $13!="first=0" || $14!="last=0" ||
            $15!="frames=0" || $16!="ticks=0" || $18!="released=0") exit 1
        print; next
    }
    {
        split(before,b," ");split(link,l," ")
        for (j=5;j<=8;j++) if ($j!=b[j]) exit 1
        if ($4!="phase=7" || $12!~/^stores=[1-9][0-9]*$/ || $13!~/^first=[0-9]+$/ ||
            $14!~/^last=[0-9]+$/ || $15!~/^frames=[1-9][0-9]*$/ || $16!="ticks=120" || $18!="released=1") exit 1
        if (l[8]=="width=1920" && l[9]=="height=1080" &&
            ((l[26]=="tx_lanes=4" && l[7]=="khz=162000") || (l[26]=="tx_lanes=2" && l[7]=="khz=270000"))) pages=2028
        else if (l[8]=="width=1280" && l[9]=="height=720" && l[7]=="khz=162000") pages=900
        else exit 1
        a=substr($13,7)+0; z=substr($14,6)+0; frames=substr($15,8)+0
        if ($11!="pages=" pages || l[10]!~/^hz=(50|60)$/ || a>=4294967296 || z>=4294967296 ||
            frames<48 || frames>110 || z-a+(z<a?4294967296:0)!=frames) exit 1
        print
    }
    END {if (NR!=1) exit 1}'
}
pipe_result() {
    left=20
    while :; do
        row=$(read_one kern.nxdp_pipe) || return 1
        case "$row" in
            pipe=busy|"pipe=running gen=$1") ;;
            *)
                printf '%s\n' "$row" | /usr/bin/awk -v g="$1" -v i="$2" -v side="$side" -v stage="$3" -v prior="$4" '
                NR!=1 || NF!=13 || $1!="pipe=" stage || $2!="gen=" g || $3!="input=" i ||
                $4!=(stage=="checked"?"stage=5":"stage=10") || $5!="rail=2" || $6!="page=000" ||
                $7!="reg=00000000" || $8!="value=00000000" || $9!~/^from=[07]$/ ||
                $10!="reverse=" (side=="cc2"?1:0) || $12!="recovery=0" || $13!="retained=0" {exit 1}
                stage=="checked" {if ($11!="writes=0") exit 1; print; next}
                {split(prior,old," "); if ($9!=old[9] || $11!=($9=="from=0"?"writes=10":"writes=7")) exit 1; print}
                END {if (NR!=1) exit 1}' || { printf '%s\n' "$row" >&2; return 1; }
                return 0 ;;
        esac
        [ "$left" -gt 0 ] || return 1
        left=$((left-1)); /bin/sleep 0.10
    done
}
tag=$(signal 0) || stop 'Need an idle controller and the matching display state.'
if [ "$pipe" = 1 ]; then
    [ "$(read_one kern.nxhid_watch)" = watch=off ] || stop 'An input session is already active.'
    case "$(read_one kern.nxdp_pipe)" in
        pipe=idle|pipe=checked\ *|pipe=blocked\ *) ;;
        *) stop 'PIPE unavailable or already used.' ;;
    esac
fi
side=${tag%% *}
if [ "$listen" = 1 ]; then
    [ "$side" = cc1 ] || [ "$side" = cc2 ] || stop 'Display polarity unavailable.'
    # Historical CC may veto a changed cable. Only the current, fully
    # confirmed sample can actually select polarity or lane assignment.
    [ "$listen_cc" = "$side" ] || stop 'Display orientation changed.'
    [ "$tag" = "$side events=$listen_event irq_event=0 pan=listening wait=0 notices=$listen_event confirmed=$listen_event err=0" ] &&
        [ "$(read_one kern.nxhid_watch)" = watch=off ] ||
        stop 'New event does not match the selected display.'
fi
first=$(measure sample-first) || stop 'First PD and USB input pair rejected.'
set -- $first
g=$1; p=$2; pd=$3
if [ "$listen" = 1 ]; then
    [ "$g" -eq "$((listen_gen+1))" ] || stop 'Unexpected GET before display inspection.'
fi
if [ "$pipe" = 1 ]; then
    case "$pd" in rdo=[1-7][2367abef]??????-bc=[0-3]) ;; *) stop 'PD contract does not allow USB data.' ;; esac
fi
[ "$(signal "$g")" = "$tag" ] || stop 'Display changed before preflight.'
/usr/sbin/sysctl -w "kern.$preflight=$g" >/dev/null || stop 'Preflight rejected.'
if [ "$pipe" = 1 ]; then
    checked=$(pipe_result "$g" "$p" checked '') || stop 'No halted USB-only PIPE handoff.'
    printf '%s\n' "$checked"
    [ "$aux" != check-pipe ] || exit 0
    second=$(measure sample-follow "$g" "$p") || stop 'Second PIPE pair rejected.'
    set -- $second
    [ "$1" = "$((g+1))" ] && [ "$2" = "$((p+1))" ] && [ "$3" = "$pd" ] &&
        [ "$(read_one kern.nxhid_watch)" = watch=off ] &&
        [ "$(read_one kern.nxdp_pipe)" = "$checked" ] && [ "$(signal "$1")" = "$tag" ] ||
        stop 'Connector or ownership changed before PIPE release.'
    /usr/sbin/sysctl -w "kern.$start=$1" >/dev/null || stop 'PIPE release rejected.'
    pipe_result "$1" "$2" isolated "$checked" || stop 'PIPE release unconfirmed. Do not repeat.'
    exit 0
fi
if [ "$aux" != 0 ]; then
    checked=$(aux_result "$g" "$p" checked) || stop 'DPTX0 preflight did not pass.'
    printf '%s\n' "$checked"
    if [ "$scan" = 1 ]; then
        plane=$(plane_result "$g" "$p" checked '' '') || stop 'DPU preflight did not pass.'
        printf '%s\n' "$plane"
        [ "$aux" != check-scanout ] || exit 0
        if [ "$desktop" = 1 ]; then
            prep=$(read_one kern.nxdp_session) && desk_row "$prep" "$g" check '' >/dev/null &&
                [ "$(read_one kern.nxdp_stop)" = 0 ] || stop 'No matching external display service.'
            printf '%s\n' "$prep"
            if [ "$duplex" = 1 ]; then
                [ "$(read_one kern.nxhid_watch)" = watch=off ] || stop 'An input session is already active.'
            fi
            case "$aux" in check-desktop|check-dock) exit 0 ;; esac
        fi
    fi
    [ "$aux" != check-aux ] || exit 0
    second=$(measure sample-follow "$g" "$p") || stop 'Second display pair rejected.'
    set -- $second
    [ "$1" = "$((g+1))" ] && [ "$2" = "$((p+1))" ] && [ "$3" = "$pd" ] &&
        [ "$(signal "$1")" = "$tag" ] && [ "$(read_one kern.nxaux)" = "$checked" ] ||
        stop 'Display changed after preflight.'
    if [ "$scan" = 1 ]; then
        [ "$(read_one kern.nxdp_plane)" = "$plane" ] || stop 'DPU owner changed after preflight.'
    fi
    if [ "$desktop" = 1 ]; then
        [ "$(read_one kern.nxdp_session)" = "$prep" ] || stop 'Desktop preparation changed.'
        if [ "$duplex" = 1 ]; then
            [ "$(read_one kern.nxhid_watch)" = watch=off ] || stop 'Input lease changed.'
            if [ "$native" = 1 ]; then native_available || stop 'Physical controller already used.'; fi
        fi
    fi
    /usr/sbin/sysctl -w "kern.$start=$1" >/dev/null || stop 'Display request rejected.'
    if [ "$desktop" = 1 ]; then
        desk_observe "$1" "$2" && exit 0
        /usr/sbin/sysctl -w "kern.nxdp_stop=$1" >/dev/null 2>&1 || :
        read_one kern.nxdp_session >&2 || :
        stop 'No confirmed desktop presentation. Check nxdp_session and nxdp_plane before retrying.'
    fi
    if [ "$aux" = train-link ] || [ "$aux" = test-pattern ] || [ "$scan" = 1 ]; then
        wanted=trained
        if [ "$scan" = 1 ]; then wanted=scanout; fi
        if [ "$aux" = test-pattern ]; then wanted=pattern; fi
        aux_result "$1" "$2" "$wanted" || {
            if [ "$aux" = test-pattern ] || [ "$scan" = 1 ]; then read_one kern.nxdp_video >&2 || :; fi
            if [ "$scan" = 1 ]; then read_one kern.nxdp_plane >&2 || :; fi
            read_one kern.nxdp_link >&2 || :
            stop 'Training or release incomplete. Do not repeat.'
        }
        row=$(read_one kern.nxdp_link) || stop 'No final training result.'
        printf '%s\n' "$row" | /usr/bin/awk -v g="$1" -v i="$2" -v split_lanes="$pin_d" '
        NR!=1 || NF!=26 || $1!="rbr=trained" || $2!="gen=" g || $3!="input=" i ||
        $4!="stage=10" || $5!="phase=9" || $6!="failed=0" ||
        $7!=((split_lanes && $8=="width=1920" && $9=="height=1080" && $10~/^hz=(50|60)$/)?"khz=270000":"khz=162000") ||
        $8!~/^width=[1-9][0-9]*$/ || $9!~/^height=[1-9][0-9]*$/ || $10!~/^hz=[1-9][0-9]*$/ ||
        $11!~/^pll=[0-9a-f]+[13579bdf]$/ || $12!~/^common=[0-9a-f]+[37bf]$/ ||
        $13!~/^phy=[0-9a-f]+[37bf]$/ || $14!~/^main=[0-9a-f]+$/ ||
        $15!~/^tps=[234]$/ || $16!~/^swing=[0-3]$/ || $17!~/^pre=[0-3]$/ ||
        $18!~/^cr=([1-9]|10)$/ || $19!~/^eq=[1-6]$/ ||
        $20!~/^status=[0-9a-f][13579bdf][0-9a-f][0-9a-f][7f][7f]$/ ||
        (!split_lanes && substr($20,10,2)!~/^[7f][7f]$/) || $26!=(split_lanes?"tx_lanes=2":"tx_lanes=4") ||
        $21!="stable=1" || $22!~/^sent=[1-9][0-9]*$/ || $23!="sink_idle=1" ||
        $24!="source_idle=1" || $25!="branches=4" {exit 1}
        {print}
        END {if (NR!=1) exit 1}' || stop 'Inconsistent training status.'
        if [ "$aux" = test-pattern ] || [ "$scan" = 1 ]; then
            video=$(read_one kern.nxdp_video) || stop 'No final video result.'
            printf '%s\n' "$video" | /usr/bin/awk -v g="$1" -v i="$2" -v link="$row" -v scan="$scan" '
            BEGIN {split(link,l," ")}
            NR!=1 || NF!=13 || $1!=(scan?"chart=scanout":"chart=sent") || $2!="gen=" g || $3!="input=" i ||
            $4!="stage=7" || $5!=l[8] || $6!=l[9] || $7!=l[10] ||
            $8!~/^frames=[1-9][0-9]*$/ || substr($8,8)+0<12 || $9!="ticks=120" ||
            $10!~/^ready=[0-9a-f]+[13579bdf]$/ || $11!="events=00000049" ||
            $12!="idle=1" || $13!="restored=1" {exit 1}
            {print}
            END {if (NR!=1) exit 1}' || stop 'Incomplete or inconsistent video completion.'
            if [ "$scan" = 1 ]; then
                plane_result "$1" "$2" scanned "$plane" "$row" || stop 'Missing DPU frames or incomplete release.'
            fi
        fi
    else
        aux_result "$1" "$2" read || stop 'AUX read did not complete. Do not repeat.'
    fi
    exit 0
fi
left=15
while :; do
    checked=$(read_one kern.nxhost_audit) || stop 'Invalid preflight response.'
    case "$checked" in
        audit=busy|"audit=running gen=$g") ;;
        "audit=$want gen=$g input=$p step=handoff rail=2 page=000 phy=3 err=0 reg="????????" value="????????" writes=0 dma=0 display=cc"[12])
            if [ "$independent" = 0 ]; then
                [ "${checked##*display=}" = "$side" ] || stop 'Different display direction.'
            fi
            set -- $checked
            [ "$#" = 13 ] || stop 'Malformed preflight.'
            case "${9#reg=}${10#value=}" in *[!a-f0-9]*) stop 'Malformed preflight register.' ;; esac
            break ;;
        *) printf '%s\n' "$checked"; stop 'USB2 preflight blocked.' ;;
    esac
    [ "$left" -gt 0 ] || stop 'Preflight still pending.'
    left=$((left-1)); /bin/sleep 0.10
done

second=$(measure sample-follow "$g" "$p") || stop 'Second PD and USB input pair rejected.'
set -- $second
[ "$1" = "$((g+1))" ] && [ "$2" = "$((p+1))" ] && [ "$3" = "$pd" ] &&
    [ "$(signal "$1")" = "$tag" ] && [ "$(read_one kern.nxhost_audit)" = "$checked" ] ||
    stop 'Preflight no longer covers this generation.'
if [ "$native" = 1 ]; then
    native_available || stop 'Physical host controller unavailable or already used.'
    start=$native_start
    if [ "$start" = nxnative_outlets ]; then
        [ "$(read_one kern.nxnative_outlets)" = 0 ] || stop 'Native port power unavailable.'
    fi
elif [ "$outlets" = 1 ]; then
    [ "$(read_one kern.nxhid_outlets)" = 0 ] || stop 'External outlet control unavailable.'
    start=nxhid_outlets
fi
if [ "$keep" = 1 ]; then
    watch_arm "$1" "$2" "$watch_mode" || stop 'Cannot arm HID renewal for this pair.'
fi
/usr/sbin/sysctl -w "kern.$start=$1" >/dev/null || stop 'HID trial rejected.'
if [ "$keep" = 1 ]; then
    if [ "$native" = 1 ]; then
        native_observe "$1" "$2" "$watch_mode" && exit 0
    else
        watch_observe "$1" "$2" "$watch_mode" && exit 0
    fi
    /usr/sbin/sysctl -w kern.nxhid_keep=0 >/dev/null 2>&1 || :
    stop 'No confirmed continuous input. Check nxhid_watch and nxhost before further tests.'
fi
left=35
while :; do
    result=$(read_one kern.nxhost) || stop 'HID response unavailable.'
    case "$result" in
        host=busy|"host=running gen=$1 "*) ;;
        *)
            printf '%s\n' "$result"
            printf '%s\n' "$result" | /usr/bin/awk -v g="$1" -v p="$2" '
            NF!=26 || $1!="host=hub" || $2!="gen=" g || $3!="step=hub" || $4!="input=" p ||
            $5!="rail=2" || $6!="page=000" || $7!="dma=2" || $8!="pinned=1" || $10!="err=0" ||
            $16!="result=15" || $18!="halted=1" || $19!="mbps=480" || $20!~/^config=[1-9][0-9]*$/ ||
            $21!="hid=1" || $22!~/^inputs=[1-8]$/ || $23!="input_err=0" || $24!="unresolved=0" ||
            $25!~/^kbd_reports=[0-9]+$/ || $26!~/^mouse_reports=[0-9]+$/ {exit 1}'
            exit 0 ;;
    esac
    [ "$left" -gt 0 ] || stop 'Trial pending. Do not retry.'
    left=$((left-1)); /bin/sleep 0.10
done
