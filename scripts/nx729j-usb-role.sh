#!/bin/sh
# SPDX-License-Identifier: MIT
# Read cached reports by default. An explicit sample requests one UCSI
# observation. Only the full battery session permits a local Type-C
# cross-check. staged-sample requires an already running ADSP and GLINK.
# Never start either service, fall back to another API or request a role swap.
set -eu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C

fail() {
    printf '%s\n' "$1" >&2
    exit 1
}
usage() {
    echo 'Usage: sh nx729j-usb-role.sh [status|sample|staged-sample]' >&2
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
    sample) staged=0 ;;
    staged-sample) staged=1 ;;
    *) usage ;;
esac
[ "$(uname -s)" = Darwin ] && [ "$(id -u)" = 0 ] || fail 'sample requires root on macOS.'

expect_control() {
    value=$(/usr/sbin/sysctl -n "$1" 2>/dev/null) || fail "$1 unavailable."
    [ "$value" = "$2" ] || fail "Unexpected $1 state."
}
read_stages() {
    expect_control kern.nxadsp_start 3
    expect_control kern.nxglink_start 3
    gate=$(/usr/sbin/sysctl -n kern.nxucsi_start 2>/dev/null) || fail 'Staged UCSI interface unavailable.'
}

# Accept one line with one state and a canonical generation. Never eval
# kernel output or let a second field override an earlier observation.
# A diagnostic session must stay diagnostic throughout the query.
diagnostic=
read_ucsi() {
    report=$(/usr/sbin/sysctl -n kern.nxucsi 2>/dev/null) || fail 'UCSI query interface unavailable.'
    parsed=$(printf '%s\n' "$report" | awk -v staged="$staged" '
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
            if (staged) {
                # Exact NxUcsiBridge.inc format. Only a fresh UCSI 1.1/1.2
                # result can be matched with a second PMIC observation.
                if (windows!=1 || (diag && ms+0>1000) || $3!~/^version=(0000|0110|0120)$/) exit 1
                if ($1=="ucsi=ready") {
                    if (NF!=6+diag || $3=="version=0000" || $4!~/^status=/ ||
                        $5!~/^age_ms=(0|[1-9][0-9]*)$/ || $6!~/^window_ms=/) exit 1
                    age=substr($5,8)
                    if (length(age)>4 || age+0>=4000 || (diag && ms+0==0)) exit 1
                } else if (NF!=5+diag || $4!="err=0" || $5!~/^window_ms=/) exit 1
            }
            print (diag ? 1 : 0),(windows ? ms : "-"),substr($1,6),g,($1=="ucsi=ready" ? tolower(v) : "-"), \
                  (staged ? substr($3,9) : "-"), (staged && $1=="ucsi=ready" ? age : "-")
        }') || fail 'Invalid UCSI report.'
    reported_mode=${parsed%% *}
    [ -z "$diagnostic" ] || [ "$diagnostic" = "$reported_mode" ] || fail 'UCSI diagnostic mode changed.'
    diagnostic=$reported_mode
    parsed=${parsed#* }
    window=${parsed%% *}
    parsed=${parsed#* }
    phase=${parsed%% *}
    parsed=${parsed#* }
    age=${parsed##* }
    parsed=${parsed% *}
    version=${parsed##* }
    pair=${parsed% *}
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
# Preflight only the controls this session can use.
if [ "$diagnostic" != 1 ]; then
    expect_control kern.nxprobe 0
fi
if [ "$staged" = 1 ]; then
    read_stages
    case "$gate" in 1|3) ;; *) fail 'UCSI not available for a staged request.' ;; esac
    # Revalidate after reading the gates. Do not replay an accepted or
    # rejected command, even if the worker loses its last millisecond.
    read_ucsi
    case "$phase" in idle|expired|ready) ;; *) fail 'Port no longer available.' ;; esac
    [ "$generation" = "$previous" ] && [ "$window" -ge 500 ] || fail 'UCSI generation or window changed.'
    /usr/sbin/sysctl -w kern.nxucsi_start=1 >/dev/null || fail 'Staged UCSI query rejected.'
else
    expect_control kern.nxucsi_query 0
    /usr/sbin/sysctl -w kern.nxucsi_query=1 >/dev/null || fail 'UCSI query rejected.'
fi
remaining=6
next_generation=$((previous + 1))
while :; do
    if [ "$staged" = 1 ]; then
        read_stages
        case "$gate" in
            2|3) ;;
            1) fail 'No confirmed UCSI result. Local queue may have expired. Check status before a new manual sample. No retry sent.' ;;
            *) fail 'Staged UCSI request failed.' ;;
        esac
    fi
    read_ucsi
    case "$phase" in
        ready)
            [ "$generation" = "$next_generation" ] || fail 'Stale or conflicting UCSI generation.'
            # Publishing the new report precedes the worker committing gate 3.
            if [ "$staged" = 0 ] || [ "$gate" = 3 ]; then break; fi ;;
        pending|running)
            if [ "$staged" = 1 ]; then
                [ "$gate" = 2 ] && { [ "$generation" = "$previous" ] || [ "$generation" = "$next_generation" ]; } ||
                    fail 'Conflicting staged UCSI request.'
            fi ;;
        *) fail "UCSI query ended without a new report ($phase)." ;;
    esac
    [ "$remaining" -gt 0 ] || fail 'UCSI query timed out.'
    remaining=$((remaining - 1))
    sleep 1
done
printf '%s\n' "$report"
if [ "$diagnostic" = 1 ]; then
    echo 'UCSI diagnostic succeeded. Local Type-C check skipped. USB role and enumeration remain unverified.'
    exit 0
fi
observed=$pair
observed_version=$version
observed_age=$age
/usr/sbin/sysctl -w kern.nxprobe=2 >/dev/null || fail 'Type-C observation failed.'
port=$(/usr/sbin/sysctl -n kern.nxtypec) || fail 'Type-C report unavailable.'
printf '%s\n' "$port"
if [ "$staged" = 1 ]; then
    read_stages
    [ "$gate" = 3 ] || fail 'Cannot cross-check. Staged UCSI state changed.'
fi
read_ucsi
[ "$phase" = ready ] && [ "$observed" = "$pair" ] || fail 'Cannot cross-check. UCSI changed or expired.'
if [ "$staged" = 1 ]; then
    [ "$observed_version" = "$version" ] && [ "$observed_age" -le "$age" ] ||
        fail 'Cannot cross-check. UCSI version or sample time changed.'
fi
# The ucsi= field echoes the cached word even when the PMIC disagrees.
# Compare attachment and VBUS direction separately. A PD dock can supply
# the phone while the phone remains the USB host, or vice versa.
printf '%s\n' "$port" | awk -v expected="$status_word" -v staged="$staged" -v gen="$generation" '
    function nibble(i) {return index("0123456789abcdef",substr(expected,i,1))-1}
    NR==1 && $1=="typec" && $2=="st=2" {
        for(i=3;i<=NF;i++) {
            if ($i~/^st=/ || $i~/^vconn_oc(=|$)/ || $i=="ucsi_gen") bad=1
            if ($i~/^(attached|cc|power|vbus|data|ucsi|ucsi_gen|in11|cc_match)=/) {
                if (split($i,p,"=")!=2 || p[1] in field) bad=1
                field[p[1]]=p[2]
            }
        }
    }
    END {
        if (NR!=1 || bad || tolower(field["ucsi"])!=("1/" expected) || nibble(5)>=8) exit 1
        # A new plug can produce the identical status word. On kernels
        # which export it, require the generation captured around SPMI.
        if ("ucsi_gen" in field && ("g" field["ucsi_gen"])!=("g" gen)) exit 1
        # Older kernels omit both fields. Never combine a cached DPSW
        # sample from a different command with this connector report.
        pin=("in11" in field) || ("cc_match" in field)
        if (staged && !pin) exit 1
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
