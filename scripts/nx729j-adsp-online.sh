#!/bin/sh
# SPDX-License-Identifier: MIT
# Status is read-only. Explicit start modes consume the existing PDC6
# handoff once. Never retry a write or start GLINK, UCSI or host power.
set -eu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C
stop() { printf '%s\n' "$1" >&2; exit 1; }
usage() { echo 'Usage: sh nx729j-adsp-online.sh [status|standard|adaptive]' >&2; exit 2; }
[ "$#" -le 1 ] || usage
case "${1-status}" in
    status) mode=0 ;;
    standard) mode=1 ;;
    adaptive) mode=2 ;;
    *) usage ;;
esac
[ "$(uname -s)" = Darwin ] || stop 'Requires macOS.'
states() {
    rows=$(/usr/sbin/sysctl -n kern.nxipcc_claim kern.nxpdc_parent kern.nxpdc_pin kern.nxpdc_spi \
        kern.nxpdc_enable kern.nxadsp_start kern.nxglink_start kern.nxucsi_start \
        kern.nxbat_start kern.nxbat_publish 2>/dev/null) || return 1
    printf '%s\n' "$rows" | awk 'NF!=1 || $0!~/^[0-4]$/ {bad=1} {v=v $0}
        END {if (bad || NR!=10) exit 1; print v}'
}
policy() {
    if data=$(/usr/sbin/sysctl -n kern.nxload 2>/dev/null); then
        case "$data" in
            'load v=2 mode=0 receipt=none') echo selectable ;;
            'load v=2 mode=1 receipt='*|'load v=2 mode=2 receipt='*) echo claimed ;;
            *) echo unknown ;;
        esac
    else
        echo unavailable
    fi
}
before=$(states) || stop 'Incomplete stage data.'
version=$(policy)
after=$(states) || stop 'Stage read failed.'
[ "$before" = "$after" ] || stop 'Stages changed during observation.'
printf 'stages=%s policy=%s\n' "$before" "$version"
[ "$mode" != 0 ] || exit 0
[ "$(id -u)" = 0 ] || stop 'Manual start requires root.'
[ "$version" = selectable ] && [ "$before" = 2222210040 ] || stop 'No fresh ADSP v2 handoff.'
# Refresh only the already enabled watchdog route. No unverified
# register values or commands pass from the device to the shell.
/usr/sbin/sysctl -w kern.nxprobe=7 >/dev/null 2>&1 || stop 'PDC6 read unavailable.'
pdc=$(/usr/sbin/sysctl -n kern.nxpdc6 2>/dev/null) || stop 'PDC6 status unavailable.'
[ "$pdc" = 'PDC6 masked=1 type_bits=6 enable_bit=1 wdog=71 spis=47 gpios=96 direct=1 spi_ones=2/7 smem=0 change=0 slave=absent veto=0 spi486=edge layout=1 bank_idle=0 guard=1 missing=0 block=none applied=0' ] ||
    stop 'Watchdog handoff changed.'
# nxEnabledRouteReady requires a 500..30000 ms old PDC6 sample.
# Wait locally on the phone, then recheck state without refreshing it.
sleep 1 || stop 'PDC6 observation interrupted.'
[ "$(policy)" = selectable ] && [ "$(states)" = "$before" ] || stop 'Stale handoff.'
/usr/sbin/sysctl -w "kern.nxadsp_start=$mode" >/dev/null 2>&1 || stop 'Start unconfirmed. Inspect status before proceeding.'
printf 'request=%s submitted=1\n' "$mode"
