#!/bin/sh
# SPDX-License-Identifier: MIT
# Opt-in one-shot LaunchDaemon for the staged NX729J ADSP profile.
# No client commands, UCSI, PAN, USB host or charger control.
set -eu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C
umask 077
[ "$#" = 0 ] && [ "$(id -u)" = 0 ] && [ "$(uname -s)" = Darwin ] || exit 1
cd /Library/PrivilegedHelperTools/org.unixnu.nx729j.battery
[ ! -e disabled ] && [ ! -e in-flight ] || exit 0
note() { printf '%s\n' "$1" >status.next && mv -f status.next status; }
stop() { note "stopped-$1"; exit 1; }
get() { /usr/sbin/sysctl -n "$@" 2>/dev/null; }
submit() {
    [ ! -e disabled ] && /usr/sbin/sysctl -w "$1" >/dev/null 2>&1 || stop "$2"
}
states() {
    rows=$(get kern.nxipcc_claim kern.nxpdc_parent kern.nxpdc_pin kern.nxpdc_spi \
        kern.nxpdc_enable kern.nxadsp_start kern.nxglink_start kern.nxucsi_start \
        kern.nxbat_start kern.nxbat_publish) || return 1
    printf '%s\n' "$rows" | awk '$0!~/^[0-5]$/ {bad=1} {v=v $0}
        END {if (bad || NR!=10) exit 1; print v}'
}
expect() { [ "$(states)" = "$1" ] || stop stage; }
source_count() {
    data=$(/usr/sbin/ioreg -r -c NxPowerSource -w0) || return 1
    printf '%s\n' "$data" | awk '/<class NxPowerSource,/ {n++} END {print n+0}'
}
published() {
    [ "$(source_count)" = 1 ] && /usr/bin/pmset -g batt | awk '/[0-9]+%/ {ok=1} END {exit !ok}'
}
profile() {
    # The installer records the kernel identity on the verified image.
    # The handlers also independently enforce NxAdspOnline.h.
    [ -s kernel.id ] && [ "$(get kern.uuid kern.version)" = "$(cat kernel.id)" ] || return 1
    args=$(get kern.bootargs) || return 1
    printf '%s\n' "$args" | awk '
        BEGIN {n=split("-nxr nx-panel=4 adsp=2 nx-co=1 battery=2 usb=0 audio=0 gpu-metal=1 fb-gpu=0 nx-bl=1 wifi=5 nx-touch=2 data-persist=2",keys," ")}
        {for(i=1;i<=NF;i++) {
            split($i,k,"="); names[k[1]]++; args[$i]++
            if(k[1]~/^(nx-batt-ps|adsp-fw|data-reset|nx-rsc-owner|nx-acm)$/) bad=1
        }}
        END {for(i=1;i<=n;i++) {
            split(keys[i],k,"="); if(args[keys[i]]!=1 || names[k[1]]!=1) bad=1
        } exit bad+0}' || return 1
    case "$(get kern.nxhost)" in host=*) ;; *) return 1 ;; esac
    case "$(get kern.nxpan_rx)" in 'pan_rx=1 '*) ;; *) return 1 ;; esac
    case "$(get kern.nxucsi_events)" in 'events gen='*) ;; *) return 1 ;; esac
    case "$(get kern.nxrot)" in 'nxrot v=1 '*) ;; *) return 1 ;; esac
}
wifi() {
    # Only a data interface on this phone is needed. No SSH, internet,
    # Tailscale, cable, SSID lookup, scans or network changes.
    /sbin/ifconfig en0 | awk '
        /^en0:/ && /[<,]UP[,>]/ {up=1}
        $1=="inet" && $2!~/^(0\.|127\.|169\.254\.)/ && $2~/^[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+$/ {ip=1}
        $1=="status:" && $2=="active" {active=1}
        END {exit !(up && active && ip)}' || return 1
    get kern.unixnu_wifi_diag | awk '
        NR==1 && /^wifi: st=17 ep=110717cb mhi=21 nw_st=4 / && / err=0( |$)/ {ok=1}
        END {exit !ok}' || return 1
    # The original 2aaa477 predates the supplemental read-only check.
    if [ -f require-wcn-ready ]; then [ "$(get kern.nxwcn_ready)" = 1 ] || return 1; fi
}
pdc() {
    note "$1"
    expect "$2"
    submit kern.nxprobe=7 probe
    [ "$(get kern.nxpdc6)" = "$3" ] || stop "$1-sample"
    sleep 1
    expect "$2"
    submit "kern.nxpdc_$1=1" "$1"
}
peer() {
    case "$(get kern.nxload)" in
        'load v=2 mode=2 receipt=0 phase=5 why=0 '*' gate=pass post=63 delta=0') ;;
        *) return 1 ;;
    esac
    get kern.rm8 | awk -v phase="$1" '
        /^adsp / {
            adsp++
            if ($0~/^adsp st=1[123] err=0 slave=[0-9]+ items=[a-f0-9]+ aoss=[a-f0-9]+ rsc=30000 tcs=1$/) {
                split($4,a,"=")
                if (a[2]<2147483648 && a[2]%4==2 && (($2=="st=11")==(phase=="ready"))) good=1
            }
        }
        /^fw / {fw++; if ($0=="fw st=2 err=0 dtb_kib=12 dsp_kib=66048 lcx=7 lmx=4") loaded=1}
        /^tcs1 / {bad=1}
        END {exit !(adsp==1 && fw==1 && good && loaded && !bad)}'
}
sample() {
    get kern.nxbat | awk '
        NR==1 && /^phase=6 percent=[0-9]+ usb=[01] details=1 status=[1-4] uv=[0-9]+ ua=-?[0-9]+ decic=-?[0-9]+$/ {
            for(i=2;i<=8;i++) {split($i,a,"="); v[i]=a[2]+0}
            ok=v[2]<=100 && v[6]>=1000 && v[6]<2147483647 && v[7]>-2147483648 && v[7]<2147483647 && v[8]>-2147483648 && v[8]<2147483647
            if (v[5]==1 && (!v[3] || v[7]<=-1000)) ok=0
            if (v[5]==2 && v[7]>=1000) ok=0
        }
        END {exit !(NR==1 && ok)}'
}
wait_for() {
    i=0
    while [ "$i" -lt "$2" ]; do
        s=$(states) || stop read
        case "$1:$s" in
            adsp:222223103[01]) peer ready && return 0 ;;
            glink:2222233[01]31) peer glink && sample && return 0 ;;
            publish:2222233[01]33) published && return 0 ;;
            *:222224*|*:2222234*|*:*5) stop "$1-failed" ;;
        esac
        i=$((i+1))
        sleep 1
    done
    stop "$1-timeout"
}

profile || stop profile
case "$(states)" in
    2222233[0134]33)
        published || stop inconsistent
        note already-live
        exit 0 ;;
    0000000010) ;;
    *) stop nonempty ;;
esac
[ "$(get kern.nxload)" = 'load v=2 mode=0 receipt=none' ] || stop mode
note waiting-wifi
while :; do
    [ ! -e disabled ] || exit 0
    if wifi; then
        sleep 3
        if wifi; then break; fi
    fi
    sleep 10
done
expect 0000000010
[ "$(source_count)" = 0 ] && [ "$(get kern.nxload)" = 'load v=2 mode=0 receipt=none' ] || stop duplicate
# Persist before the first action. An interruption, failed request or panic
# leaves the marker in place across boots. No automatic hardware retries.
mkdir in-flight || exit 1
note claim
sync
wifi || stop wifi
expect 0000000010
submit kern.nxipcc_claim=1 claim
expect 2000000010
note parent
submit kern.nxpdc_parent=1 parent
pdc pin 2200000040 'PDC6 masked=1 type_bits=4 enable_bit=0 wdog=71 spis=47 gpios=96 direct=1 spi_ones=3/7 smem=0 change=0 slave=absent veto=0 applied=0'
pdc spi 2220000040 'PDC6 masked=1 type_bits=6 enable_bit=0 wdog=71 spis=47 gpios=96 direct=1 spi_ones=3/7 smem=0 change=0 slave=absent veto=0 spi486=ones layout=1 bank_idle=1 guard=1 missing=0 block=none applied=0'
pdc enable 2222000040 'PDC6 masked=1 type_bits=6 enable_bit=0 wdog=71 spis=47 gpios=96 direct=1 spi_ones=2/7 smem=0 change=0 slave=absent veto=0 spi486=edge layout=1 bank_idle=1 guard=1 missing=0 block=none applied=0'
note adsp
expect 2222210040
wifi && [ ! -e disabled ] || stop wifi
/bin/sh ./nx729j-adsp-online.sh adaptive >/dev/null 2>&1 || stop adsp
wait_for adsp 30
note glink
case "$(states)" in 222223103[01]) ;; *) stop stage ;; esac
submit kern.nxglink_start=1 glink
wait_for glink 48
note publish
[ "$(source_count)" = 0 ] || stop duplicate
case "$(states)" in 2222233[01]31) ;; *) stop stage ;; esac
submit kern.nxbat_publish=1 publish
wait_for publish 40
note live
rmdir in-flight
