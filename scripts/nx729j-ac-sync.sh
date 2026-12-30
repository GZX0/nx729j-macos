#!/bin/sh
# One foreground session on the NX729J daily profile. No persistent agent.
# Write only the sample request. The kernel chooses the input from SPMI.
set -eu
test "$#" -eq 0 || exit 64
test "$(/usr/bin/id -u)" = 0 || exit 77
test "$(/usr/sbin/sysctl -n kern.nxbat_start)" = 0 || exit 69
test "$(/usr/sbin/sysctl -n kern.nxbat_publish)" = 0 || exit 69
case "$(/usr/sbin/sysctl -n kern.nxacsync)" in
    -1|0|1) ;;
    *) exit 69 ;;
esac
sample=0
while test "$sample" -lt 30; do
    /usr/sbin/sysctl -w kern.nxacsync=1 >/dev/null
    sample=$((sample+1))
    value=$(/usr/sbin/sysctl -n kern.nxacsync)
    case "$value" in
        -1) path=pending ;;
         0) path=battery ;;
         1) path=usb ;;
         *) exit 65 ;;
    esac
    # powerd can lag the asynchronous root notification or have no pack
    # service yet. Never echo device names or equate its AC label to charging.
    summary=$(LC_ALL=C /usr/bin/pmset -g batt 2>/dev/null | /usr/bin/head -n 1)
    case "$summary" in
        "Now drawing from 'AC Power'") system=ac ;;
        "Now drawing from 'Battery Power'") system=battery ;;
        *) system=unknown ;;
    esac
    printf 'sample=%d input=%s pmset=%s\n' "$sample" "$path" "$system"
    if test "$sample" -lt 30; then /bin/sleep 2; fi
done
test "$value" != -1 || exit 75
