#!/bin/sh
# SPDX-License-Identifier: MIT
# One A17 PMIC property in a live periodic battery session. No DSP start.
set -efu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C

usage() {
    echo 'Usage: sh nx729j-power.sh usb-temp|cycles|pmic|smb1|smb2|delta|usb-present|usb-type' >&2
    exit 2
}
stop() { echo "Power sensor stopped. $1" >&2; exit 1; }
[ "$#" -eq 1 ] || usage
case "$1" in
    usb-temp) want=1 ;; cycles) want=2 ;; pmic) want=3 ;; smb1) want=4 ;;
    smb2) want=5 ;; delta) want=6 ;; usb-present) want=7 ;; usb-type) want=8 ;;
    *) usage ;;
esac
[ "$(uname -s)" = Darwin ] && [ "$(id -u)" = 0 ] || stop 'Run explicitly as root on the phone.'

read_power() {
    # Preserve extra newlines so the parser can reject a multi-line response.
    wire=$(sysctl -n kern.nxpower && printf '#') || stop 'Cache unavailable.'
    report=${wire%#}
    parsed=$(printf '%s' "$report" | awk -v want="$want" '
    function field(i,k) {
        if (index($i,k "=")!=1) exit 1
        return substr($i,length(k)+2)
    }
    function num(i,k,limit,   v) {
        v=field(i,k)
        if (length(v)>10 || v!~/^(0|[1-9][0-9]*)$/ || v+0>limit) exit 1
        return v
    }
    function has(m,f) {return f && int(m/2^(f-1))%2}
    NR!=1 || length($0)>112 || $0!~/^[a-z0-9=_ -]+$/ || $0~/^ |  | $/ {exit 1}
    {
        state=field(1,"power"); gen=num(2,"gen",4294967295); f=num(3,"field",8)
        h=field(4,"blocked"); window=num(NF,"window_ms",5000)
        if (h!~/^[0-9a-f][0-9a-f]$/ || state!~/^(idle|failed|expired|pending|running|ready)$/) exit 1
        hex="0123456789abcdef"
        mask=16*(index(hex,substr(h,1,1))-1)+index(hex,substr(h,2,1))-1
        if ((state=="idle")!=(f==0) || has(mask,want) ||
            (state~/^(running|ready|failed)$/ && gen==0) ||
            (state~/^(running|pending)$/ && window!=0) ||
            (state~/^(pending|running|ready)$/ && has(mask,f))) exit 1
        if (state=="ready") {
            raw=field(5,"raw")
            if (NF!=7 || raw!~/^(0|-?[1-9][0-9]*)$/ || length(raw)>11 ||
                raw+0<=-2147483648 || raw+0>=2147483647 ||
                ((f==2 || f==7 || f==8) && raw+0<0) || num(6,"age_ms",3999)>3999) exit 1
        } else {
            if (NF!=6 || (state=="failed")!=(num(5,"err",5)!=0) ||
                (state=="failed" && !has(mask,f))) exit 1
        }
        printf "%s %s %s %s\n",state,gen,f,window
    }') || stop 'Invalid, offline or blocked.'
    set -- $parsed
    [ "$#" -eq 4 ] || stop 'Empty cache.'
    phase=$1 gen=$2 field=$3 window=$4
}
read_power
case "$phase" in idle|failed|ready|expired) ;; *) stop 'Busy.' ;; esac
[ "$gen" != 4294967295 ] && [ "$window" -ge 500 ] || stop 'No sampling window.'
previous=$gen
expected=$((previous+1))
sysctl -w "kern.nxpower_query=$want" >/dev/null || stop 'Request refused.'
remaining=6
while :; do
    read_power
    [ "$field" = "$want" ] || stop 'Field changed.'
    case "$phase" in
        pending) [ "$gen" = "$previous" ] || stop 'Generation changed.' ;;
        running|ready)
            [ "$gen" = "$expected" ] || stop 'Generation changed.'
            if [ "$phase" = ready ]; then
                printf '%s\n' "$report" | awk 'NR==1 {print}'
                exit 0
            fi ;;
        *) stop 'No fresh reading.' ;;
    esac
    [ "$remaining" -gt 0 ] || stop 'Timeout.'
    remaining=$((remaining-1))
    sleep 1
done
