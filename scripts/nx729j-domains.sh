#!/bin/sh
# SPDX-License-Identifier: MIT
# A single explicit PDR check on the already-running staged ADSP.
# No service activation, firmware, audio path, sensor or USB writes.
set -efu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C
stop() { echo "PDR stopped. $1" >&2; exit 1; }
case "$#:${1-}" in
    1:sensor) id=1 ;;
    1:audio) id=2 ;;
    1:status) id=0 ;;
    *) stop "Usage: sh nx729j-domains.sh status|sensor|audio" ;;
esac
[ "$(uname -s)" = Darwin ] || stop "This command requires the phone."
[ "$id" = 0 ] || [ "$(id -u)" = 0 ] || stop "Explicit requests require root."

# Validate the complete fixed-format record. Never print unexpected wire text.
read_record() {
    line=$(sysctl -n kern.nxdomains) || stop "PDR check unavailable."
    case "$line" in *'
'*) stop "Unexpected record." ;; esac
    set -- $line
    [ "$#" = 6 ] && [ "$1" = pdr=1 ] || stop "Unexpected record."
    sensor=${2#sensor=}; audio=${3#audio=}; ms=${6#window_ms=}
    [ "$2" = "sensor=$sensor" ] && [ "$3" = "audio=$audio" ] &&
        [ "$6" = "window_ms=$ms" ] || stop "Invalid fields."
    case "$ms" in ''|*[!0-9]*|?????*) stop "Invalid window." ;; esac
    [ "$ms" -le 5000 ] || stop "Invalid window."
    case "$4:$5" in error=[0-5]/[0-5]:closed=[01]/[01]) ;; *) stop "Invalid status." ;; esac
    for state in "$sensor" "$audio"; do
        case "$state" in idle|waiting|pending|failed|up|down|early-down|uninitialized|expired) ;;
            *) stop "Invalid state." ;;
        esac
    done
    case "$id" in
        0) echo "$line"; exit 0 ;;
        1) value=$sensor; err=${4%/*}; err=${err#error=}; closed=${5%/*}; closed=${closed#closed=} ;;
        2) value=$audio; err=${4#*/}; closed=${5#*/} ;;
    esac
}
sent=0
n=0
while [ "$n" -lt 17 ]; do
    read_record
    [ "$err" = 0 ] || stop "The worker reported a fault."
    case "$value" in
        up|down|early-down|uninitialized)
            [ "$closed" = 1 ] || stop "Unconfirmed release."
            echo "$line"
            exit 0 ;;
        idle)
            [ "$sent" = 0 ] && [ "$closed" = 0 ] || stop "Request withdrawn."
            if [ "$ms" -ge 1200 ]; then
                sysctl -w "kern.nxdomains_query=$id" >/dev/null || stop "Request declined."
                sent=1
            fi ;;
        pending|waiting) [ "$sent" = 1 ] || stop "Another request is active." ;;
        *) stop "This domain has no current reply." ;;
    esac
    n=$((n+1))
    [ "$n" -ge 17 ] || sleep 1
done
stop "No usable observation within the time limit."
