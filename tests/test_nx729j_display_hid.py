"""No privileges or hardware. Model two consecutive PD and input pairs."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SH = shutil.which("sh") or next((str(p) for p in [Path("C:/Program Files/Git/bin/sh.exe")] if p.is_file()), None)
NAME = 'nx729j-display-hid.sh'
SCRIPT = (ROOT / 'scripts' / NAME).read_text('ascii')
MOCK = r"""
fake_uname() { echo Darwin; }
fake_id() { echo "$user"; }
fake_stat() { echo "$mode"; }
fake_ioreg() {
    [ "$*" = "-p IOService -r -n nx729j-physical-usb2 -w0" ] || exit 73
    echo '+-o nx <class NxNativeController, id 1>'
    echo '+-o input <class NxNativePort, id 2>'
    echo '+-o private_string <class IOUSBHostDevice, id 3>'
    echo '+-o intf <class IOUSBHostInterface, id 4>'
    echo '+-o private_string <class IOUSBHostDevice, id 5>'
    echo '+-o intf <class IOUSBHostInterface, id 6>'
    if [ "${fault-}" != native_no_hid ]; then echo '+-o input <class IOUSBHostHIDDevice, id 7>'; fi
}
fake_sleep() {
    case "$arg" in
        native-*) [ "$1" = 0.2 ] || exit 89 ;;
        listen-*) [ "$1" = 0.10 ] || exit 89 ;;
        *pipe*) [ "$1" = 0.10 ] || exit 89 ;;
        *desktop*|*dock*) [ "$1" = 0.20 ] || exit 89 ;;
        *) [ "$fault" = late ] && [ "$1" = 0.20 ] || exit 89 ;;
    esac
}
fake_sysctl() {
    n=8
    token=4
    case "$arg" in keep-usb2|test-usb2|keep-usb2-ports|native-usb2) token=3 ;; esac
    if [ -f one ]; then n=9; fi
    if [ -f two ]; then n=10; fi
    case "$arg" in
        listen-*)
            case "$*" in
                "-n kern.nxaux_check"|"-n kern.nxaux_probe"|"-n kern.nxdp_pipe_check"|"-n kern.nxdp_pipe_park"|"-n kern.nxdp_hid_check"|"-n kern.nxdp_hid_start"|"-n kern.nxdp_native")
                    echo 0; return 0 ;;
                "-n kern.nxhost")
                    echo "host=idle gen=0 step=none input=0 rail=0 page=000 dma=0 pinned=0 phy=0 err=0 reg=00000000 value=00000000 writes=0 repeater=0 xhc=0 result=0 completions=0 halted=0 mbps=0 config=0"
                    return 0 ;;
                "-n kern.nxhid_watch") echo watch=off; return 0 ;;
                "-n kern.nxpan_refresh_info")
                    if [ -f refreshed ]; then
                        if [ "$fault" = extra ]; then echo "pan_refresh=notified gen=0 base=5 notices=7"
                        else echo "pan_refresh=notified gen=0 base=5 notices=6"; fi
                    elif [ -f previous ]; then
                        if [ "$fault" = mid ]; then echo "pan_refresh=ready gen=8 base=0 notices=6"
                        else echo "pan_refresh=ready gen=8 base=0 notices=5"; fi
                    else echo "pan_refresh=idle gen=0 base=0 notices=5"; fi
                    return 0 ;;
                "-w kern.nxpan_refresh=8") echo refresh >> calls; : > refreshed; return 0 ;;
            esac ;;
    esac
    case "$*" in
        "-n kern.nxnative_outlets") [ "$fault" != outlet_missing ] || return 1; echo 0 ;;
        "-w kern.nxnative_outlets=10") echo powered-native >> calls; : > started ;;
        "-n kern.nxnative_start") [ "$fault" != unavailable ] || return 1; echo 0 ;;
        "-n kern.nxnative")
            if [ ! -f started ]; then echo "native=idle gen=0 phase=0 err=0 port=0"
            elif [ "$fault" = native_stale ]; then echo "native=running gen=9 phase=9 err=0 port=1 claims=3 devices=3 active=3 pipes=5 pending=2 requests=20 completed=18 aborted=0 denied=0 route_err=0 route=00000000 speed=0 unsupported=2 setup=8006 ports=4 addressed=2 isolated=0 selected=2 input=2 lost=0 controls=12 bitmap=1 blocked=2 stale=0 keys=0 mouse=2"
            elif [ "$fault" = native_mixed ]; then echo "native=running gen=10 phase=9 err=0 port=1 claims=3 devices=3 active=3 pipes=5 pending=2 requests=20 completed=19 aborted=0 denied=0 route_err=0 route=00000000 speed=0 unsupported=2 setup=8006 ports=4 addressed=2 isolated=0 selected=2 input=2 lost=0 controls=12 bitmap=1 blocked=2 stale=0 keys=0 mouse=2"
            else echo "native=running gen=10 phase=9 err=0 port=1 claims=3 devices=3 active=3 pipes=5 pending=2 requests=20 completed=18 aborted=0 denied=0 route_err=0 route=00000000 speed=0 unsupported=2 setup=8006 ports=4 addressed=2 isolated=0 selected=2 input=2 lost=0 controls=12 bitmap=1 blocked=2 stale=0 keys=0 mouse=2"; fi ;;
        "-w kern.nxnative_start=10") echo native >> calls; : > started ;;
        "-n kern.nxhid_outlets") [ "$fault" != unavailable ] || return 1; echo 0 ;;
        "-w kern.nxhid_outlets=10") echo ports >> calls; : > started ;;
        "-w kern.nxaux_check=9") echo aux-check >> calls ;;
        "-w kern.nxaux_probe=10") echo aux-read >> calls; : > started ;;
        "-w kern.nxdp_train=10") echo train >> calls; : > started; : > training ;;
        "-w kern.nxdp_pattern=10") echo chart >> calls; : > started; : > chart ;;
        "-w kern.nxdp_scan_check=9") echo inspect >> calls; : > inspect ;;
        "-w kern.nxdp_scan=10") echo scan >> calls; : > started; : > scan ;;
        "-w kern.nxdp_desk_check=9") echo desk-check >> calls; : > inspecting ;;
        "-w kern.nxdp_desktop=10") echo desktop >> calls; : > started ;;
        "-w kern.nxdp_hid_check=9") echo dock-check >> calls; : > docked ;;
        "-w kern.nxdp_hid_start=10") echo dock >> calls; : > started ;;
        "-w kern.nxdp_native=10") echo native-dock >> calls; : > started ;;
        "-w kern.nxdp_pipe_check=9") echo pipe-check >> calls; : > inspected ;;
        "-w kern.nxdp_pipe_park=10") echo park >> calls; : > parked ;;
        "-n kern.nxdp_pipe")
            if [ "$fault" = used ]; then echo "pipe=isolated gen=5"; return 0; fi
            if [ ! -f inspected ]; then echo pipe=idle; return 0; fi
            kind=checked; id=9; pair=4; phase=5; src=0; writes=0; reverse=0; hold=0; recovery=0
            case "$fault" in split|hbr*) src=7;; esac
            if [ "$fault" = flip ]; then reverse=1; fi
            if [ "$fault" = bad ]; then phase=6; fi
            if [ "$fault" = owner ] && [ -f two ]; then id=10; fi
            if [ "$fault" = touched ]; then writes=1; fi
            if [ "$fault" = blocked ]; then kind=blocked; fi
            if [ -f parked ]; then
                if [ "$fault" = delayed ] && [ ! -f returned ]; then
                    : > returned; echo "pipe=running gen=10"; return 0
                fi
                kind=isolated; id=10; pair=5; phase=10; writes=10
                if [ "$src" = 7 ]; then writes=7; fi
                if [ "$fault" = lost ]; then hold=1; fi
                if [ "$fault" = released ]; then recovery=1; fi
                if [ "$fault" = count ]; then writes=9; fi
                if [ "$fault" = other ]; then src=7; writes=7; fi
                if [ "$fault" = old ]; then pair=4; fi
            fi
            echo "pipe=$kind gen=$id input=$pair stage=$phase rail=2 page=000 reg=00000000 value=00000000 from=$src reverse=$reverse writes=$writes recovery=$recovery retained=$hold" ;;
        "-w kern.nxdp_stop=10") echo close >> calls; : > closing ;;
        "-n kern.nxdp_stop") [ "$fault" != nostop ] || return 1;echo 0 ;;
        "-n kern.nxdp_session")
            if [ "$arg" != stop-desktop ] && [ ! -f started ]; then
                if [ -f two ] && [ "$fault" = preempt ]; then echo desk=busy;return 0;fi
                profile=
                case "$fault" in hbr*) profile=" khz=0";; esac
                echo "desk=checked gen=9 state=0 lanes=0 width=0 height=0 hz=0 frames=0 client=0 checks=0 offers=0 latched=0 images=0 blanks=0 rejects=0 fault=0 detached=0 reason=0$profile"
                return 0
            fi
            five="lanes=4 width=1920 height=1080"
            profile=
            case "$fault" in
                split) five="lanes=2 width=1280 height=720";;
                mode) five="lanes=2 width=1920 height=1080";;
                hbr*) five="lanes=2 width=1920 height=1080";profile=" khz=270000";;
            esac
            case "$fault" in
                hbr-slow) profile=" khz=162000";;
                hbr-lost) if [ -f observed ];then profile=;fi;;
                hbr-fast) profile=" khz=540000";;
            esac
            d=presenting;stage=2;detached=0;why=0;checks=1;frames=29;seen=30;g=10;images=7;faulted=0
            if [ -f observed ]; then
                checks=2;frames=92;seen=93
                if [ -f native_view ]; then checks=3;frames=155;seen=156;fi
                case "$arg" in start-native-dock*) : > native_view;; esac
                if [ "$fault" = retained ]; then d=retained;stage=5;fi
            fi
            if [ -f closing ]; then d=stopped;stage=4;detached=1;why=1;fi
            case "$fault" in
                pinned) if [ -f closing ];then d=retained;stage=5;fi ;;
                bad_gen) g=11 ;;
                failure) faulted=1 ;;
                allblank) images=0 ;;
                mismatch) images=9 ;;
                busy) d=blocked;stage=4 ;;
                stall) if [ -f observed ];then d=blocked;fi ;;
            esac
            : > observed
            echo "desk=$d gen=$g state=$stage $five hz=60 frames=$frames client=$seen checks=$checks offers=8 latched=8 images=$images blanks=1 rejects=0 fault=$faulted detached=$detached reason=$why$profile"
            ;;
        "-n kern.nxdp_plane")
            provider=80000003
            if [ "$fault" = dead ]; then provider=dead0002; fi
            if [ "$fault" = handoff ] && [ -f two ]; then provider=80000004; fi
            if [ "$fault" = switched ] && [ -f started ]; then provider=80000005; fi
            common="mdp=90000000 provider=$provider internal=00000002 mux=000f000f reg=00000000 value=00000000"
            if [ -f started ]; then
                a=97; z=168; pages=2028; pinned=0
                if [ "$fault" = wrap ]; then a=4294967290; z=65; fi
                if [ "$fault" = split ]; then pages=900; fi
                if [ "$fault" = wrongmem ]; then pages=2024; fi
                if [ "$fault" = missingframe ]; then z=160; fi
                if [ "$fault" = pinned ]; then pinned=1; fi
                echo "plane=scanned gen=10 input=5 phase=7 $common pages=$pages stores=82 first=$a last=$z frames=71 ticks=120 active=0 released=1 retained=$pinned"
            else
                echo "plane=checked gen=9 input=4 phase=2 $common pages=0 stores=0 first=0 last=0 frames=0 ticks=0 active=0 released=0 retained=0"
            fi ;;
        "-n kern.nxdp_video")
            count=61; width=1920; height=1080; idle=1
            if [ "$fault" = split ]; then width=1280; height=720; fi
            if [ "$fault" = badframes ]; then count=2; fi
            if [ "$fault" = baddim ]; then width=1280; fi
            if [ "$fault" = noidle ]; then idle=0; fi
            source=sent
            if [ -f scan ] && [ "$fault" != wrongsource ]; then source=scanout; fi
            echo "chart=$source gen=10 input=5 stage=7 width=$width height=$height hz=60 frames=$count ticks=120 ready=00000001 events=00000049 idle=$idle restored=1" ;;
        "-n kern.nxdp_link")
            stable=1; remote=1; width=1920; height=1080; lanes=4; status=017777
            if [ "$fault" = split ]; then width=1280; height=720; lanes=2; status=010077; fi
            profile=162000
            case "$fault" in
                hbr*) lanes=2;status=010077;profile=270000;;
            esac
            case "$fault" in
                hbr-slow) profile=162000;;
                hbr-fast) profile=540000;;
                hbr-wrong) width=1280;height=720;;
            esac
            if [ "$fault" = badlanes ]; then lanes=2; fi
            if [ "$fault" = badalignment ]; then status=010077; fi
            if [ "$fault" = nolock ]; then stable=0; fi
            if [ "$fault" = noreturn ]; then remote=0; fi
            echo "rbr=trained gen=10 input=5 stage=10 phase=9 failed=0 khz=$profile width=$width height=$height hz=60 pll=00000001 common=00000003 phy=00000003 main=00000040 tps=4 swing=0 pre=0 cr=1 eq=1 status=$status stable=$stable sent=9 sink_idle=$remote source_idle=1 branches=4 tx_lanes=$lanes" ;;
        "-n kern.nxaux")
            common="rail=2 page=000 reg=00000000 value=00000000 cold=1 parked=1 reverse=0 hw=10020000"
            if [ -f started ]; then
                restore=1
                if [ "$fault" = dirty ]; then restore=0; fi
                label=read; step=dp-aux
                if [ -f training ] && [ "$fault" != oldread ]; then label=trained; step=dp-rbr; fi
                if [ -f chart ]; then label=pattern; step=dp-chart; fi
                if [ -f scan ]; then label=scanout; step=dp-scan; fi
                echo "aux=$label gen=10 input=5 step=$step stage=12 $common writes=1518 restored=$restore frames=66 ok=66 defer=0 stat=00000008 err=0 edid=256 lanes=4 rate=810000 modes=2 width=1920 height=1080 hz=60 converter=0"
            elif [ "$fault" = blocked ]; then echo "aux=blocked gen=9 input=4"
            else
                step=dp-check
                if [ -f inspect ]; then step=dp-inspect; fi
                if [ -f inspecting ]; then step=dp-desk-check; fi
                if [ -f docked ]; then
                    step=dp-dock-check
                    if [ "$fault" != parked ]; then common=$(printf '%s' "$common" | sed 's/parked=1/parked=0/'); fi
                    if [ "$fault" = crosscheck ]; then step=dp-desk-check; fi
                fi
                echo "aux=checked gen=9 input=4 step=$step stage=5 $common writes=0 restored=0 frames=0 ok=0 defer=0 stat=00000000 err=0 edid=0 lanes=0 rate=0 modes=0 width=0 height=0 hz=0 converter=0"
            fi ;;
        "-n kern.nxpan_refresh_info")
            if [ -f refreshed ]; then
                serial=6
                if [ "$fault" = duplicate ]; then serial=5; fi
                if [ "$fault" = broken ]; then echo "pan_refresh=failed gen=0 base=5 notices=5"; return; fi
                echo "pan_refresh=notified gen=0 base=5 notices=$serial"
            elif [ -f two ]; then
                if [ "$fault" = mismatch ]; then n=9; fi
                echo "pan_refresh=ready gen=$n base=0 notices=5"
            elif [ "$fault" = spent ]; then echo "pan_refresh=quiet gen=0 base=5 notices=5"
            else echo "pan_refresh=idle gen=0 base=0 notices=5"; fi ;;
        "-w kern.nxpan_refresh=10") echo refresh >> calls; : > refreshed ;;
        "-n kern.nxalt") echo "alt=dp-hpd-low port=0 events=6" ;;
        "-n kern.nxdp_pipe_check kern.nxdp_pipe_park kern.nxpan kern.nxalt kern.nxpan kern.nxhost"|\
        "-n kern.nxdp_hid_check kern.nxdp_native kern.nxpan kern.nxalt kern.nxpan kern.nxhost"|\
        "-n kern.nxdp_hid_check kern.nxdp_hid_start kern.nxpan kern.nxalt kern.nxpan kern.nxhost"|\
        "-n kern.nxdp_desk_check kern.nxdp_desktop kern.nxpan kern.nxalt kern.nxpan kern.nxhost"|\
        "-n kern.nxdp_scan_check kern.nxdp_scan kern.nxpan kern.nxalt kern.nxpan kern.nxhost"|\
        "-n kern.nxaux_check kern.nxdp_pattern kern.nxpan kern.nxalt kern.nxpan kern.nxhost"|\
        "-n kern.nxaux_check kern.nxdp_train kern.nxpan kern.nxalt kern.nxpan kern.nxhost"|\
        "-n kern.nxaux_check kern.nxaux_probe kern.nxpan kern.nxalt kern.nxpan kern.nxhost"|\
        "-n kern.nxscreen_hid_check kern.nxscreen_hid_start kern.nxpan kern.nxalt kern.nxpan kern.nxhost"|\
        "-n kern.nxdpair_check kern.nxdpair_start kern.nxpan kern.nxalt kern.nxpan kern.nxhost")
            x=5
            if [ "$fault" = changed ] && [ "$n" = 10 ]; then x=6; fi
            case "$arg" in listen-*) if [ -f refreshed ]; then x=6; fi ;; esac
            pan="pan=listening wait=0 notices=$x confirmed=$x err=0"
            alt="alt=dp port=0 events=7 age_ms=410 orientation=normal svid=ff01 mux=2 pin=3 hpd=1 irq_event=0 dp_mux_lanes=4 aux_target=normal gate=hpd gen=$n qmp_plan=dp4 usb_data=host qmp_gen=$n applied=0"
            case "$arg" in listen-*)
                if [ "$fault" != new ]; then alt=$(printf '%s' "$alt" | sed "s/events=7/events=$x/"); fi
                if [ "$fault" = low ]; then alt=$(printf '%s' "$alt" | sed 's/alt=dp/alt=dp-hpd-low/;s/hpd=1/hpd=0/'); fi ;;
            esac
            if [ "$fault" = split ] || [ "$fault" = split-plan ] || [ "$fault" != "${fault#hbr}" ] || { [ "$fault" = reassign ] && [ "$n" = 10 ]; }; then
                alt=$(printf '%s' "$alt" | sed 's/mux=2 pin=3/mux=3 pin=4/;s/dp_mux_lanes=4/dp_mux_lanes=2/')
                if [ "$fault" != split-plan ]; then alt=$(printf '%s' "$alt" | sed 's/qmp_plan=dp4/qmp_plan=usb3-dp2/'); fi
            fi
            if [ "$fault" = pulse ] || { [ "$fault" = late-pulse ] && [ "$n" = 10 ]; }; then
                alt=$(printf '%s' "$alt" | sed 's/irq_event=0/irq_event=1/')
            fi
            if [ "$fault" = expired ] || [ "$token" = 3 ]; then alt='alt=expired port=0 events=7'; fi
            if [ "$fault" = fresh ]; then alt="alt=dp port=0 events=7"; fi
            host="host=idle gen=0 step=none input=0 rail=0 page=000 dma=0 pinned=0 phy=0 err=0 reg=00000000 value=00000000 writes=0 repeater=0 xhc=0 result=0 completions=0 halted=0 mbps=0 config=0"
            printf '%s\n' 0 0 "$pan" "$alt" "$pan" "$host" ;;
        "-w kern.nxscreen_hid_check=9") echo preflight >> calls; : > checked ;;
        "-w kern.nxdpair_check=9") echo pair-check >> calls; : > checked ;;
        "-n kern.nxhost_audit")
            [ -f checked ] || exit 91
            state=checked
            if [ "$token" = 3 ] && [ "$fault" != crossed ]; then state=dpair; fi
            if [ "$fault" = passive ]; then state=observed; fi
            echo "audit=$state gen=9 input=4 step=handoff rail=2 page=000 phy=3 err=0 reg=0013905c value=00000000 writes=0 dma=0 display=cc1" ;;
        "-w kern.nxhid_keep=10") [ -f two ] || exit 96; echo arm >> calls ;;
        "-w kern.nxhid_keep=0") echo cancel >> calls ;;
        "-n kern.nxhid_watch")
            case "$arg" in *pipe*)
                if [ "$fault" = armed ] && [ -f two ]; then echo watch=armed; else echo watch=off; fi
                return 0 ;;
            esac
            if [ -f docked ]; then
                if [ ! -f started ]; then
                    if [ -f two ] && [ "$fault" = armed ]; then echo watch=armed;else echo watch=off;fi
                    return 0
                fi
                token=7
                if [ "$fault" = wrong ]; then token=6; fi
                if [ "$fault" = vacant ]; then
                    if [ -f pulse ]; then r=2;else r=1; : > pulse;fi
                    echo "watch=live root=10 input=5 mode=7 port=$((10+r)) pair=$((5+r)) rounds=$r stop=0 reason=0 inputs=0 kbd_reports=0 mouse_reports=0"
                    return 0
                fi
                if [ "$fault" = detached ] && [ -f pulse ]; then
                    echo "watch=live root=10 input=5 mode=7 port=12 pair=7 rounds=2 stop=0 reason=0 inputs=0 kbd_reports=1 mouse_reports=2"
                    return 0
                fi
                if [ ! -f pulse ]; then
                    : > pulse
                    echo "watch=live root=10 input=5 mode=$token port=11 pair=6 rounds=1 stop=0 reason=0 inputs=2 kbd_reports=1 mouse_reports=2"
                    return 0
                fi
            fi
            if [ -f started ]; then
                r=2
                if [ "$fault" = late ] && [ ! -f inserted ]; then
                    : > inserted
                    echo "watch=live root=10 input=5 mode=$token port=12 pair=7 rounds=2 stop=0 reason=0 inputs=0 kbd_reports=0 mouse_reports=0"
                    return 0
                fi
                if [ "$fault" = serial ]; then r=3; fi
                echo "watch=live root=10 input=5 mode=$token port=12 pair=7 rounds=$r stop=0 reason=0 inputs=2 kbd_reports=0 mouse_reports=4"
                if [ "$fault" = extra ]; then echo stale; fi
            else
                if [ "$fault" = wrong ]; then token=1; fi
                echo "watch=armed root=10 input=5 mode=$token port=10 pair=5 rounds=0 stop=0 reason=0 inputs=0 kbd_reports=0 mouse_reports=0"
            fi ;;
        "-w kern.nxscreen_hid_start=10") echo trial >> calls; : > started ;;
        "-w kern.nxdpair_start=10") echo pair-trial >> calls; : > started ;;
        "-n kern.nxhost")
            [ -f started ] || exit 92
            count=2
            if [ "$fault" = no_hid ]; then count=0; fi
            echo "host=hub gen=10 step=hub input=5 rail=2 page=000 dma=2 pinned=1 phy=5 err=0 reg=00000000 value=00000000 writes=22 repeater=2 xhc=6 result=15 completions=22 halted=1 mbps=480 config=1 hid=1 inputs=$count input_err=0 unresolved=0 kbd_reports=1 mouse_reports=1" ;;
        *) echo unexpected >> calls; exit 99 ;;
    esac
}
"""
WINDOW = r"""
[ -z "$fault" ] && [ "$#" -eq 1 ] || exit 93
read problem < mode
echo "$1" >> calls
pin=c
case "$1" in track) ;; track-pin-d) pin=d ;; *) exit 93 ;; esac
case "$problem" in
    timeout) exit 1 ;;
    short) echo "display_window=ready"; exit ;;
    ok|split|hbr*|new|swapped|generation|pulse)
        cc=cc1; gen=8
        if [ "$problem" = swapped ]; then cc=cc2; fi
        if [ "$problem" = generation ]; then gen=7; fi
        echo "display_window=ready gen=$gen events=5 notices=5 cc=$cc pin=$pin hpd=1 age_ms=602 port_ms=148" ;;
    *)
        : > reacquire
        cc=cc1
        if [ "$problem" = reverse-after ]; then cc=cc2; fi
        echo "display_window=withdrawn gen=6 events=5 notices=5 cause=ucsi-read former=$cc" ;;
esac
"""
SAMPLE = r"""
[ -z "$fault" ] || exit 93
if [ -f reacquire ] && [ ! -f refreshed ]; then
    read problem < mode
    if [ -f first ]; then
        [ "$*" = "sample-follow 7 2" ] || exit 93
        gen=8; p=3; : > previous
    else
        [ "$*" = sample-first ] || exit 93
        gen=7; p=2; : > first
    fi
    echo measure >> calls
    uv=4797000; if [ "$problem" = dip ]; then uv=4652000; fi
    echo "sample gen=$gen input=$p status=406b0000 uv=$uv ua=766000 port_ms=290 input_ms=10 host_request=0"
    echo "pd_cache=ready gen=$gen rdo=12340000 bc=2"
    exit 0
fi
if [ -f one ]; then [ "$*" = "sample-follow 9 4" ] || exit 93
else [ "$*" = sample-first ] || exit 93; fi
read problem < mode
echo measure >> calls
rdo=12340000
if [ "$problem" = nodata ]; then rdo=10340000; fi
uv=4797000
if [ -f one ]; then
    : > two
    gen=10; p=5
    if [ "$problem" = voltage ]; then uv=4652000; fi
    if [ "$problem" = contract ]; then rdo=12340001; fi
    if [ "$problem" = stale ]; then p=4; fi
else
    : > one
    gen=9; p=4
fi
echo "sample gen=$gen input=$p status=406b0000 uv=$uv ua=766000 port_ms=290 input_ms=10 host_request=0"
echo "pd_cache=ready gen=$gen rdo=$rdo bc=2"
"""

@unittest.skipUnless(SH, "requires POSIX sh")
class DisplayHid(unittest.TestCase):
    def simulate(self, fault, want, trace, *, arg="test-pin-c", user="0", mode="0:600", power=False):
        source = SCRIPT
        for name in ("uname","id","stat","sleep","sysctl"):
            prefix = "/usr/sbin/" if name=="sysctl" else "/bin/" if name=="sleep" else "/usr/bin/"
            source = source.replace(prefix+name, "fake_"+name)
        self.assertNotIn("/usr/sbin/sysctl", source)
        with tempfile.TemporaryDirectory(dir=ROOT if os.name=="nt" else None) as tmp:
            kit=Path(tmp)
            (kit/NAME).write_bytes((MOCK+source).encode("ascii"))
            watch=(ROOT/"scripts/nx729j-hid-watch.inc").read_text("ascii")
            (kit/"nx729j-hid-watch.inc").write_bytes(watch.replace("/usr/sbin/sysctl","fake_sysctl")
                .replace("/usr/sbin/ioreg","fake_ioreg").replace("/bin/sleep","fake_sleep").encode("ascii"))
            (kit/"nx729j-host.sh").write_bytes(SAMPLE.encode("ascii"))
            (kit/"nx729j-display-window.sh").write_bytes(WINDOW.encode("ascii"))
            (kit/"mode").write_bytes((fault+"\n").encode())
            (kit/"calls").write_bytes(b"")
            p=subprocess.run([SH, NAME, arg]+(["--enable-port-power"] if power else []), text=True, capture_output=True, cwd=kit,
                             env=dict(os.environ, fault=fault, mode=mode, user=user, arg=arg),timeout=50)
            self.assertEqual((p.returncode,(kit/"calls").read_text().split()), (want,trace.split()),
                             f"{fault} {p.stderr} {p.stdout}")
            self.assertNotIn("private_string",p.stdout+p.stderr)
            if not want and arg.startswith("start-native-dock"):
                for token in ("usb_devices=2 usb_interfaces=2 hid_services=1","desk=presenting","native=running gen=10","mode=7"):
                    self.assertIn(token,p.stdout)
            if not want and arg.startswith("native-"):
                self.assertIn("usb_devices=2 usb_interfaces=2 hid_services=1",p.stdout)
            if not want:
                expects={"refresh-pan":"alt=dp-hpd-low","check-aux":"aux=checked","probe-aux":"width=1920","train-link":"rbr=trained","test-pattern":"chart=sent"}
                expects.update({"check-scanout":"plane=checked","test-scanout":"plane=scanned"})
                expects.update({"check-desktop":"desk=checked","start-desktop":"desk=presenting","stop-desktop":"desk=stopped"})
                expects.update({"check-dock":"desk=checked","start-dock":"mode=7"})
                expects.update({"check-pipe":"pipe=checked","park-pipe":"pipe=isolated"})
                expects.update({"listen-pipe":"pipe=checked","listen-aux":"aux=checked","listen-dock":"desk=checked"})
                if arg.startswith("start-dock"):
                    self.assertIn("desk=presenting",p.stdout)
                    if fault in ("vacant","detached"):
                        self.assertIn("inputs=0",p.stdout)
                        self.assertIn("no keyboard or mouse",p.stderr)
                self.assertIn(expects.get(arg.removesuffix("-pin-d"),"inputs=2"),p.stdout)

    def test_aux(self):
        self.simulate("ok",0,"measure aux-check",arg="check-aux")
        self.simulate("blocked",1,"measure aux-check",arg="probe-aux")
        self.simulate("ok",0,"measure aux-check measure aux-read",arg="probe-aux")
        self.simulate("dirty",1,"measure aux-check measure aux-read",arg="probe-aux")
        for fault in ("voltage","contract","stale","changed"):
            self.simulate(fault,1,"measure aux-check measure",arg="probe-aux")
        self.simulate("expired",1,"",arg="probe-aux")

    def test_assigned_pair(self):
        self.simulate("split",0,"measure aux-check",arg="check-aux-pin-d")
        self.simulate("split",0,"measure aux-check measure aux-read",arg="probe-aux-pin-d")
        self.simulate("split",0,"measure aux-check measure train",arg="train-link-pin-d")
        self.simulate("split",0,"measure aux-check measure chart",arg="test-pattern-pin-d")
        self.simulate("hbr",0,"measure aux-check measure train",arg="train-link-pin-d")
        self.simulate("hbr",0,"measure aux-check measure chart",arg="test-pattern-pin-d")
        for fault in ("hbr-slow","hbr-fast","hbr-wrong"):
            self.simulate(fault,1,"measure aux-check measure train",arg="train-link-pin-d")
        self.simulate("ok",1,"",arg="test-pattern-pin-d")
        self.simulate("split",1,"",arg="train-link")
        for fault in ("badlanes","badalignment"):
            self.simulate(fault,1,"measure aux-check measure train",arg="train-link")

    def test_acknowledged_attention(self):
        self.simulate("pulse",0,"measure aux-check measure aux-read",arg="probe-aux")
        self.simulate("pulse",0,"measure aux-check measure chart",arg="test-pattern")
        self.simulate("late-pulse",1,"measure aux-check measure",arg="probe-aux")
        self.simulate("pulse",1,"",arg="test-pin-c")

    def test_training(self):
        self.simulate("ok",0,"measure aux-check measure train",arg="train-link")
        for fault in ("nolock","oldread","dirty","noreturn"):
            self.simulate(fault,1,"measure aux-check measure train",arg="train-link")
        for fault in ("voltage","contract","stale","changed"):
            self.simulate(fault,1,"measure aux-check measure",arg="train-link")
        self.simulate("expired",1,"",arg="train-link")

    def test_scanout(self):
        self.simulate("ok",0,"measure inspect",arg="check-scanout")
        self.simulate("split",0,"measure inspect",arg="check-scanout-pin-d")
        self.simulate("ok",1,"",arg="test-scanout-pin-d")
        self.simulate("dead",1,"measure inspect",arg="test-scanout")
        self.simulate("handoff",1,"measure inspect measure",arg="test-scanout")
        trace="measure inspect measure scan"
        self.simulate("ok",0,trace,arg="test-scanout")
        self.simulate("wrap",0,trace,arg="test-scanout")
        self.simulate("pulse",0,trace,arg="test-scanout")
        self.simulate("split",0,trace,arg="test-scanout-pin-d")
        self.simulate("hbr",0,trace,arg="test-scanout-pin-d")
        for fault in ("pinned","missingframe","wrongsource","wrongmem","switched","baddim","badlanes","dirty"):
            with self.subTest(fault=fault):
                self.simulate(fault,1,trace,arg="test-scanout")

    def test_desktop(self):
        self.simulate("ok",0,"measure desk-check",arg="check-desktop")
        self.simulate("ok",1,"",arg="start-desktop-pin-d")
        self.simulate("nostop",1,"measure desk-check",arg="start-desktop")
        self.simulate("preempt",1,"measure desk-check measure",arg="start-desktop")
        trace="measure desk-check measure desktop"
        self.simulate("ok",0,trace,arg="start-desktop")
        self.simulate("split",0,trace,arg="start-desktop-pin-d")
        self.simulate("hbr",0,trace,arg="start-desktop-pin-d")
        for fault in ("hbr-slow","hbr-lost","hbr-fast"):
            self.simulate(fault,1,trace+" close",arg="start-desktop-pin-d")
        for fault in ("retained","bad_gen","failure","allblank","mismatch","mode","busy","stall"):
            with self.subTest(fault=fault):
                self.simulate(fault,1,trace+" close",arg="start-desktop")
        self.simulate("ok",0,"close",arg="stop-desktop")
        self.simulate("busy",1,"",arg="stop-desktop")
        self.simulate("pinned",1,"close",arg="stop-desktop")

    def test_native_desktop(self):
        trace="measure dock-check measure native-dock"
        action="start-native-dock"
        for fault in ("ok","split","hbr"):
            arg=action+("-pin-d" if fault!="ok" else "")
            self.simulate(fault,0,trace,arg=arg)
        self.simulate("unavailable",1,"",arg=action)
        self.simulate("armed",1,"measure dock-check measure",arg=action)
        self.simulate("native_stale",1,trace+" close",arg=action)
        self.simulate("native_mixed",1,trace+" close",arg=action)
        self.simulate("native_no_hid",1,trace+" close",arg=action)
        self.simulate("failure",1,trace+" close",arg=action)
        self.simulate("wrong",1,trace+" close",arg=action)

    def test_display_with_hid(self):
        self.simulate("ok",0,"measure dock-check",arg="check-dock")
        self.simulate("split",0,"measure dock-check",arg="check-dock-pin-d")
        self.simulate("pulse",1,"",arg="start-dock")
        for fault in ("parked","crosscheck","nostop"):
            self.simulate(fault,1,"measure dock-check",arg="start-dock")
        for fault in ("armed","late-pulse","voltage","changed"):
            self.simulate(fault,1,"measure dock-check measure",arg="start-dock")
        trace="measure dock-check measure dock"
        self.simulate("ok",0,trace,arg="start-dock")
        self.simulate("split",0,trace,arg="start-dock-pin-d")
        self.simulate("hbr",0,trace,arg="start-dock-pin-d")
        for fault in ("vacant","detached","late"):
            self.simulate(fault,0,trace,arg="start-dock")
        for fault in ("serial","extra","wrong","bad_gen","allblank","retained"):
            with self.subTest(fault=fault):
                self.simulate(fault,1,trace+" close",arg="start-dock")

    def test_observe_then_inspect(self):
        self.simulate("ok",0,"track measure pipe-check",arg="listen-pipe")
        self.simulate("ok",0,"track measure dock-check",arg="listen-dock")
        self.simulate("split",0,"track-pin-d measure aux-check",arg="listen-aux-pin-d")
        for fault in ("timeout","short","swapped","new","pulse"):
            self.simulate(fault,1,"track",arg="listen-pipe")
        self.simulate("generation",1,"track measure",arg="listen-pipe")
        self.simulate("dip",1,"track measure",arg="listen-pipe")
        self.simulate("mid",1,"track measure measure",arg="listen-pipe")
        trace="track measure measure refresh"
        self.simulate("extra",1,trace,arg="listen-pipe")
        self.simulate("reverse-after",1,trace,arg="listen-pipe")
        self.simulate("low",1,trace,arg="listen-pipe")
        self.simulate("repair",0,trace+" measure pipe-check",arg="listen-pipe")
        self.simulate("repair",0,trace+" measure dock-check",arg="listen-dock")

    def test_park_pipe(self):
        self.simulate("ok",0,"measure pipe-check",arg="check-pipe")
        self.simulate("split",0,"measure pipe-check",arg="check-pipe-pin-d")
        for fault in ("pulse","expired","used","split"):
            self.simulate(fault,1,"",arg="park-pipe")
        self.simulate("nodata",1,"measure",arg="park-pipe")
        for fault in ("flip","bad","touched","blocked"):
            self.simulate(fault,1,"measure pipe-check",arg="park-pipe")
        for fault in ("voltage","contract","stale","owner","changed","armed","late-pulse"):
            self.simulate(fault,1,"measure pipe-check measure",arg="park-pipe")
        trace="measure pipe-check measure park"
        self.simulate("delayed",0,trace,arg="park-pipe")
        self.simulate("split",0,trace,arg="park-pipe-pin-d")
        for fault in ("lost","released","count","other","old"):
            self.simulate(fault,1,trace,arg="park-pipe")

    def test_pattern(self):
        self.simulate("ok",0,"measure aux-check measure chart",arg="test-pattern")
        for fault in ("badframes","noidle","baddim","nolock","noreturn"):
            self.simulate(fault,1,"measure aux-check measure chart",arg="test-pattern")
        self.simulate("expired",1,"",arg="test-pattern")

    def test_refresh(self):
        self.simulate("ok",0,"measure measure refresh",arg="refresh-pan")
        self.simulate("spent",1,"",arg="refresh-pan")
        for fault in ("mismatch","voltage","contract","stale"):
            self.simulate(fault,1,"measure measure",arg="refresh-pan")
        for fault in ("duplicate","broken"):
            self.simulate(fault,1,"measure measure refresh",arg="refresh-pan")

    def test_split_dock(self):
        self.simulate("split",0,"measure preflight measure trial",arg="test-pin-d")
        self.simulate("split",0,"measure preflight measure arm trial",arg="keep-pin-d")
        self.simulate("split",0,"measure preflight measure arm ports",arg="keep-pin-d-ports")
        self.simulate("split",1,"",arg="check-aux")
        self.simulate("split",1,"",arg="test-pin-c")
        self.simulate("ok",1,"",arg="test-pin-d")
        self.simulate("split-plan",1,"measure",arg="test-pin-d")
        self.simulate("reassign",1,"measure preflight measure",arg="test-pin-c")

    def test_renewal(self):
        for arg,check,start in (("keep-usb2","pair-check","pair-trial"),("keep-pin-c","preflight","trial")):
            pre=f"measure {check} measure"
            self.simulate("ok",0,f"{pre} arm {start}",arg=arg)
            self.simulate("late",0,f"{pre} arm {start}",arg=arg)
            self.simulate("wrong",1,pre+" arm",arg=arg)
            self.simulate("voltage",1,pre,arg=arg)
            for fault in ("serial","extra"):
                self.simulate(fault,1,f"{pre} arm {start} cancel",arg=arg)

    def test_native(self):
        for arg,check,valid in (("native-pin-c","preflight","ok"),("native-pin-d","preflight","split"),
                                ("native-usb2","pair-check","ok")):
            pre=f"measure {check} measure"
            self.simulate(valid,0,pre+" arm native",arg=arg)
            self.simulate(valid,0,pre+" arm powered-native",arg=arg,power=True)
        self.simulate("outlet_missing",1,"measure preflight measure",arg="native-pin-c",power=True)
        for bad in ("start-dock","start-native-dock","start-native-dock-pin-d","test-pin-c","keep-usb2"):
            self.simulate("ok",2,"",arg=bad,power=True)
        for fault in ("native_stale","native_mixed","native_no_hid"):
            self.simulate(fault,1,"measure preflight measure arm native cancel",arg="native-pin-c")
        self.simulate("unavailable",1,"measure preflight measure",arg="native-pin-c")
        self.simulate("ok",2,"",arg="native-pin-c-ports")

    def test_external_outlets(self):
        for arg,check in (("keep-usb2-ports","pair-check"),("keep-pin-c-ports","preflight")):
            pre=f"measure {check} measure"
            self.simulate("ok",0,f"{pre} arm ports",arg=arg)
            self.simulate("unavailable",1,pre,arg=arg)
            self.simulate("voltage",1,pre,arg=arg)
        self.simulate("ok",2,"",arg="probe-aux-ports")

    def test_explicit(self):
        self.simulate("ok",2,"",arg="audit-display")
        self.simulate("ok",1,"",user="501")
        self.simulate("ok",1,"",mode="0:666")
        self.simulate("expired",1,"")

    def test_quiet_pair(self):
        self.simulate("ok",0,"measure pair-check measure pair-trial",arg="test-usb2")
        self.simulate("fresh",1,"",arg="test-usb2")
        for fault in ("passive","crossed"):
            self.simulate(fault,1,"measure pair-check",arg="test-usb2")
        for fault in ("changed","voltage","contract","stale"):
            self.simulate(fault,1,"measure pair-check measure",arg="test-usb2")

    def test_only_checked_pair(self):
        self.simulate("passive",1,"measure preflight")
        for fault in ("changed","voltage","contract","stale"):
            with self.subTest(fault=fault):
                self.simulate(fault,1,"measure preflight measure")

    def test_distinguish_hub_and_hid(self):
        for fault,rc in (("ok",0),("no_hid",1)):
            self.simulate(fault,rc,"measure preflight measure trial")
