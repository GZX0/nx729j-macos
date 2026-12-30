#!/bin/sh
# SPDX-License-Identifier: MIT
# Read cached reports by default. An explicit sample requests one UCSI
# observation. Only the full battery session permits a local Type-C
# cross-check. Never request a role swap.
set -eu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C

fail() {
    printf '%s\n' "$1" >&2
    exit 1
}
usage() {
    echo 'Usage: sh nx729j-usb-role.sh [status|sample]' >&2
    exit 2
}
cached() {
    if line=$(/usr/sbin/sysctl -n "$1" 2>/dev/null); then
        printf 'cached %s %s\n' "$1" "$line"
    else
        printf 'cached %s unavailable\n' "$1"
    fi
}

[ "$#" -le 1 ] || usage
case "${1-status}" in
    status)
        cached kern.nxucsi
        cached kern.nxtypec
        cached kern.nxalt
        cached kern.nxpan
        cached kern.nxdpsw
        exit 0 ;;
    sample) ;;
    *) usage ;;
esac
[ "$(uname -s)" = Darwin ] && [ "$(id -u)" = 0 ] || fail 'sample requires root on macOS.'

# Accept one line with one state and a canonical generation. Never eval
# kernel output or let a second field override an earlier observation.
# A diagnostic session must stay diagnostic throughout the query.
diagnostic=
read_ucsi() {
    report=$(/usr/sbin/sysctl -n kern.nxucsi 2>/dev/null) || fail 'UCSI query interface unavailable.'
    parsed=$(printf '%s\n' "$report" | awk '
        NR != 1 || $1 !~ /^ucsi=(offline|idle|pending|running|ready|expired|failed)$/ ||
            $2 !~ /^gen=(0|[1-9][0-9]*)$/ {exit 1}
        {
            g=substr($2,5)
            if (length(g)>10 || g+0>4294967295) exit 1
            for(i=3;i<=NF;i++) {
                if ($i~/^(ucsi|gen)=/) exit 1
                if ($i~/^status=/) {count++; v=substr($i,8)}
                if ($i~/^diagnostic(=|$)/) {
                    if (i!=NF || $i!="diagnostic=1") exit 1
                    diag=1
                }
                if ($i~/^window_ms=/) {
                    if (++windows>1 || $i!~/^window_ms=(0|[1-9][0-9]*)$/) exit 1
                    ms=substr($i,11)
                    if (length(ms)>4 || ms+0>5000) exit 1
                }
            }
            if ($1=="ucsi=ready" && (count!=1 || length(v)!=8 || v!~/^[[:xdigit:]]+$/)) exit 1
            print (diag ? 1 : 0),(windows ? ms : "-"),substr($1,6),g,($1=="ucsi=ready" ? tolower(v) : "-")
        }') || fail 'Invalid UCSI report.'
    reported_mode=${parsed%% *}
    [ -z "$diagnostic" ] || [ "$diagnostic" = "$reported_mode" ] || fail 'UCSI diagnostic mode changed.'
    diagnostic=$reported_mode
    parsed=${parsed#* }
    window=${parsed%% *}
    parsed=${parsed#* }
    phase=${parsed%% *}
    pair=${parsed#* }
    generation=${pair%% *}
    status_word=${pair#* }
}

read_ucsi
case "$phase" in
    idle|expired|ready) ;;
    *) fail "UCSI unavailable for a new query ($phase)." ;;
esac
previous=$generation
[ "$previous" != 4294967295 ] || fail 'UCSI generation exhausted.'
# Only poll the cached report. Do not repeat the command if another
# request wins the window or the battery service has stopped.
wait_left=12
while [ "$window" != - ] && [ "$window" -lt 500 ]; do
    [ "$wait_left" -gt 0 ] || fail 'No quiet interval between battery samples.'
    wait_left=$((wait_left - 1))
    sleep 1
    read_ucsi
    case "$phase" in
        offline) [ "$window" = 0 ] || fail 'Port service offline.' ;;
        idle|expired|ready)
            [ "$generation" = "$previous" ] && [ "$window" != - ] || fail 'Port query changed while waiting.' ;;
        *) fail 'Port query unavailable while waiting.' ;;
    esac
done
# Preflight only the controls this session can use. Reading returns zero.
for control in kern.nxucsi_query kern.nxprobe; do
    if [ "$diagnostic" = 1 ] && [ "$control" = kern.nxprobe ]; then continue; fi
    value=$(/usr/sbin/sysctl -n "$control" 2>/dev/null) || fail "$control unavailable."
    [ "$value" = 0 ] || fail "Unexpected $control interface."
done
/usr/sbin/sysctl -w kern.nxucsi_query=1 >/dev/null || fail 'UCSI query rejected.'
remaining=6
while :; do
    read_ucsi
    case "$phase" in
        ready)
            [ "$generation" = "$((previous + 1))" ] || fail 'Stale or conflicting UCSI generation.'
            break ;;
        pending|running)
            [ "$remaining" -gt 0 ] || fail 'UCSI query timed out.'
            remaining=$((remaining - 1))
            sleep 1 ;;
        *) fail "UCSI query ended without a new report ($phase)." ;;
    esac
done
printf '%s\n' "$report"
if [ "$diagnostic" = 1 ]; then
    echo 'UCSI diagnostic succeeded. Local Type-C check skipped. USB role and enumeration remain unverified.'
    exit 0
fi
observed=$pair
/usr/sbin/sysctl -w kern.nxprobe=2 >/dev/null || fail 'Type-C observation failed.'
port=$(/usr/sbin/sysctl -n kern.nxtypec) || fail 'Type-C report unavailable.'
printf '%s\n' "$port"
read_ucsi
[ "$phase" = ready ] && [ "$observed" = "$pair" ] || fail 'Cannot cross-check. UCSI changed or expired.'
# The ucsi= field echoes the cached word even when the PMIC disagrees.
# Compare attachment and VBUS direction separately. A PD dock can supply
# the phone while the phone remains the USB host, or vice versa.
printf '%s\n' "$port" | awk -v expected="$status_word" '
    function nibble(i) {return index("0123456789abcdef",substr(expected,i,1))-1}
    NR==1 && $1=="typec" && $2=="st=2" {
        for(i=3;i<=NF;i++) {
            if ($i~/^st=/) bad=1
            if ($i~/^(attached|cc|power|vbus|data|ucsi|in11|cc_match)=/) {
                if (split($i,p,"=")!=2 || p[1] in field) bad=1
                field[p[1]]=p[2]
            }
        }
    }
    END {
        if (NR!=1 || bad || tolower(field["ucsi"])!=("1/" expected) || nibble(5)>=8) exit 1
        # Older kernels omit both fields. Never combine a cached DPSW
        # sample from a different command with this connector report.
        pin=("in11" in field) || ("cc_match" in field)
        if (pin && (field["in11"]!~/^(0|1|na)$/ || field["cc_match"]!~/^(0|1|na)$/)) exit 1
        if (nibble(4)<8) {
            if (pin && field["cc_match"]!="na") exit 1
            exit !(field["attached"]=="no" && field["cc"]=="none" && field["power"]=="none" &&
                   field["vbus"]=="absent" && field["data"]=="none")
        }
        # Reject a port-change indication even on earlier kernels that
        # still label this sample as host. Match View::sameAttachment.
        if (nibble(5)>=4 || nibble(6)>=8 || nibble(6)%2 || nibble(7)>=8) exit 1
        source=nibble(3)%2
        if (field["attached"]!="yes" || field["cc"]!~/^cc[12]$/ || field["vbus"]!="present" ||
            field["power"]!=(source ? "source" : "sink")) exit 1
        if (pin && (field["cc_match"]!="1" || field["in11"]!=(field["cc"]=="cc2" ? "1" : "0"))) exit 1
        # USB capability and partner type describe data, not VBUS.
        partner=int(nibble(1)/2)
        mode=nibble(4)%8
        if (!(int(nibble(3)/2)%2) || !mode || mode>5) exit 1
        if (partner==1) exit !(field["data"]=="device" && (!source || mode==3))
        if (partner==2 || partner==4) exit !(field["data"]=="host" && (source || mode==3))
        exit 1
    }' ||
    fail 'Cannot cross-check. Type-C and UCSI disagree or the USB data role is unresolved.'
printf 'Snapshots agree on UCSI gen=%s status=%s. USB enumeration remains unverified.\n' "$generation" "$status_word"
