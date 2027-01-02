#!/bin/sh
# SPDX-License-Identifier: MIT
# Read cached reports by default. An explicit sample requests one UCSI
# observation. Only the full battery session permits a local Type-C
# cross-check. Both staged modes require an already running ADSP and GLINK.
# staged-notify opts into completion notifications on the first query only.
# Never start either service, fall back to another API or request a role swap.
set -eu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C

fail() {
    printf '%s\n' "$1" >&2
    exit 1
}
usage() {
    echo 'Usage: sh nx729j-usb-role.sh [status|sample|staged-sample|staged-notify]' >&2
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
notify=0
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
    staged-notify) staged=1; notify=1 ;;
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
next_generation=
read_ucsi() {
    report=$(/usr/sbin/sysctl -n kern.nxucsi 2>/dev/null) || fail 'UCSI query interface unavailable.'
    parsed=$(printf '%s\n' "$report" | awk -v staged="$staged" '
        function uint32(f,key,   v) {
            if (index(f,key "=")!=1) return 0
            v=substr(f,length(key)+2)
            return v~/^(0|[1-9][0-9]*)$/ && length(v)<=10 && v+0<=4294967295
        }
        function word(f,key,   v) {
            if (index(f,key "=")!=1) return 0
            v=substr(f,length(key)+2)
            return length(v)==8 && v~/^[0-9a-f]+$/
        }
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
            if (staged || $1=="ucsi=failed") {
                # Exact NxUcsiBridge.inc format. Only a fresh UCSI 1.1/1.2
                # result can be matched with a second PMIC observation.
                if (windows!=1 || (diag && ms+0>1000) || $3!~/^version=(0000|0110|0120)$/) exit 1
                if ($1=="ucsi=failed") {
                    # Older kernels lack the trace. Never accept a partial
                    # trace or reflect arbitrary sysctl text in SSH errors.
                    if ($4!~/^err=[1-7]$/ || $5!~/^window_ms=/) exit 1
                    if (NF==14+diag) {
                        if ($6!~/^step=([0-9]|1[0-8])$/ || !uint32($7,"elapsed_ms") ||
                            !word($8,"cci") || $9!~/^get_rx=[01]$/ || $10!~/^ack_rx=[01]$/ ||
                            !uint32($11,"reads") || !uint32($12,"notify") ||
                            !word($13,"bell_type") || !word($14,"bell_cci")) exit 1
                    } else if (NF!=5+diag) exit 1
                    split("link timeout protocol version occupied rejected send",errors," ")
                    printf "%d %s failed %s %s %s (%s)",diag+0,ms,$2,$3,$4,errors[substr($4,5)]
                    for (i=6;i<=NF-diag;i++) printf " %s",$i
                    print ""
                    next
                } else if ($1=="ucsi=ready") {
                    if (NF!=6+diag || $3=="version=0000" || $4!~/^status=/ ||
                        $5!~/^age_ms=(0|[1-9][0-9]*)$/ || $6!~/^window_ms=/) exit 1
                    age=substr($5,8)
                    if (length(age)>4 || age+0>=4000 || (diag && ms+0==0)) exit 1
                } else if (NF!=5+diag || $4!="err=0" || $5!~/^window_ms=/) exit 1
            }
            # Keep older sample output usable. A new path tuple, however,
            # requires two complete, fresh UCSI reports even outside staged mode.
            timed=($1=="ucsi=ready" && NF==5+windows+diag && $3~/^version=(0110|0120)$/ &&
                   $4~/^status=/ && $5~/^age_ms=(0|[1-9][0-9]*)$/ && length($5)<=11 &&
                   substr($5,8)+0<4000)
            print (diag ? 1 : 0),(windows ? ms : "-"),substr($1,6),g,($1=="ucsi=ready" ? tolower(v) : "-"), \
                  (staged || timed ? substr($3,9) : "-"), (timed ? substr($5,8) : "-")
        }') || fail 'Invalid UCSI report.'
    reported_mode=${parsed%% *}
    [ -z "$diagnostic" ] || [ "$diagnostic" = "$reported_mode" ] || fail 'UCSI diagnostic mode changed.'
    diagnostic=$reported_mode
    parsed=${parsed#* }
    window=${parsed%% *}
    parsed=${parsed#* }
    phase=${parsed%% *}
    parsed=${parsed#* }
    if [ "$phase" = failed ]; then
        [ -z "$next_generation" ] || [ "${parsed%% *}" = "gen=$next_generation" ] ||
            fail 'UCSI failed with a conflicting generation. No retry sent.'
        fail "UCSI query failed. $parsed. No retry sent."
    fi
    age=${parsed##* }
    parsed=${parsed% *}
    version=${parsed##* }
    pair=${parsed% *}
    generation=${pair%% *}
    status_word=${pair#* }
}

check_notify_idle() {
    [ "$notify" = 0 ] || { [ "$diagnostic" = 0 ] && [ "$phase" = idle ] &&
        [ "$generation" = 0 ] && [ "$version" = 0000 ]; } ||
        fail 'staged-notify requires an idle first query on a full PMIC session.'
}

read_ucsi
check_notify_idle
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
    check_notify_idle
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
    [ "$notify" = 0 ] || [ "$gate" = 1 ] || fail 'staged-notify requires UCSI gate 1.'
    # Revalidate after reading the gates. Do not replay an accepted or
    # rejected command, even if the worker loses its last millisecond.
    read_ucsi
    check_notify_idle
    case "$phase" in idle|expired|ready) ;; *) fail 'Port no longer available.' ;; esac
    [ "$generation" = "$previous" ] && [ "$window" -ge 500 ] || fail 'UCSI generation or window changed.'
    if [ "$notify" = 1 ]; then
        /usr/sbin/sysctl -w kern.nxucsi_start=5 >/dev/null || fail 'Staged UCSI notification request rejected. No retry sent.'
    else
        /usr/sbin/sysctl -w kern.nxucsi_start=1 >/dev/null || fail 'Staged UCSI query rejected.'
    fi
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
            4) read_ucsi; fail 'Staged UCSI request failed without a matching failure report. No retry sent.' ;;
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
if [ "$diagnostic" = 1 ]; then
    printf '%s\n' "$report"
    echo 'UCSI diagnostic succeeded. Local Type-C check skipped. USB role and enumeration remain unverified.'
    exit 0
fi
observed=$pair
observed_version=$version
observed_age=$age
/usr/sbin/sysctl -w kern.nxprobe=2 >/dev/null || fail 'Type-C observation failed.'
port=$(/usr/sbin/sysctl -n kern.nxtypec 2>/dev/null) || fail 'Type-C report unavailable.'
if [ "$staged" = 1 ]; then
    read_stages
    [ "$gate" = 3 ] || fail 'Cannot cross-check. Staged UCSI state changed.'
fi
read_ucsi
[ "$phase" = ready ] && [ "$observed" = "$pair" ] || fail 'Cannot cross-check. UCSI changed or expired.'
timed=0
if [ "$observed_version" = "$version" ] && [ "$observed_age" != - ] && [ "$age" != - ] &&
   [ "$observed_age" -le "$age" ]; then
    timed=1
elif [ "$staged" = 1 ]; then
    fail 'Cannot cross-check. UCSI version or sample time changed.'
fi
# The ucsi= field echoes the cached word even when the PMIC disagrees.
# Compare attachment and VBUS direction separately. A PD dock can supply
# the phone while the phone remains the USB host, or vice versa.
printf '%s\n' "$port" | awk -v expected="$status_word" -v staged="$staged" -v gen="$generation" -v timed="$timed" '
    function nibble(i) {return index("0123456789abcdef",substr(expected,i,1))-1}
    function byteval(s,    hex) {
        if (s!~/^[0-9a-f][0-9a-f]$/) return -1
        hex="0123456789abcdef"
        return 16*(index(hex,substr(s,1,1))-1)+index(hex,substr(s,2,1))-1
    }
    # Mirror nx_qmp::Contact::matches using POSIX awk. MISC[7] alone
    # cannot identify moisture. Do not mistake source Rp for a data role.
    function contact_ok(    misc,sm,sink,src) {
        misc=byteval(field["misc"]); sm=byteval(field["sm"])
        sink=byteval(field["sink"]); src=byteval(field["src"])
        if (misc%64!=(field["cc"]=="cc2" ? 43 : 41) || int(misc/64)%2!=source ||
            sm<=0 || sm>=64) return 0
        if (source) return sink==0 && (src==4 || src==8 || src==36 || src==40)
        return src==0 && (sink==2 || sink==4 || sink==8) && \
               (mode!=4 || sink==4) && (mode!=5 || sink==2)
    }
    function same_sample() {
        return timed && pin && ("ucsi_gen" in field) && \
               field["model"]~/^5147$/ && field["kind"]=="02ae"
    }
    function path_ok(    path,why,hs,ss,want) {
        if (!same_sample()) return 0
        path=field["path"]; why=field["gate"]; hs=field["usb2"]; ss=field["usb3"]
        if (field["attached"]=="yes" && !contact_ok()) return 0
        if (path=="blocked")
            return hs~/^0$/ && ss~/^0$/ && \
                   why~/^(pending|ucsi|changed|no-usb|partner|power|pan|pan-ack|alt|order|mux|pmic|direction|cc)$/
        if (field["attached"]!="yes" || hs!~/^1$/ || ss!~/^[01]$/) return 0
        want=(field["data"]=="device" ? "device" : source ? "source-host" : "pd-host")
        # NxHostPath also vetoes power-direction and operating-mode changes.
        if (path!=want || nibble(5)%2 || int(nibble(8)/4)%2) return 0
        # Without a mux event the only candidate is the independent USB2
        # pair. Require a quiescent connector and no local or partner ALT.
        if (why=="usb2-only")
            return !fault && ss~/^0$/ && field["dp"]=="inactive" && \
                   int(nibble(3)/4)%2==0 && substr(expected,5)~/^0000$/
        if (why!="ok") return 0
        # Four-lane DP occupies all high-speed pairs, leaving USB2.
        return ss=="1" || (field["data"]=="host" && mode==3 && int(nibble(3)/4)%2)
    }
    function matched(ok) {
        if (!ok || (has_path && !path_ok())) exit 1
        printf "typec attached=%s cc=%s power=%s vbus=%s data=%s", \
               field["attached"],field["cc"],field["power"],field["vbus"],field["data"]
        if (has_path)
            printf " path=%s gate=%s usb2=%s usb3=%s\nUSB path fields describe protocol candidates only.", \
                   field["path"],field["gate"],field["usb2"],field["usb3"]
        print ""
        exit 0
    }
    # A first notification request on an unplugged NX729J returned a
    # complete UCSI GET but c3/c2 in the two PMIC samples. Preserve the
    # cross-check failure. Neither word establishes VBUS or attachment.
    NR==1 && staged && timed && expected=="00000000" && $1=="typec" && $2=="st=-7" {
        prefix="typec st=-7 attached=unknown cc=unknown power=unknown vbus=unknown data=unknown dp=inactive ucsi=1/00000000"
        prefix=prefix " model=5147 kind=02ae sink=00 sm=00 misc=00 peer=unknown src=00 eusb=unknown rep=0000/00/00/00/00"
        prefix=prefix " ccmode=unknown term=unknown mismatch=sm untrusted="
        if (index($0,prefix)==1) {
            tail=substr($0,length(prefix)+1)
            transient=(tail~/^(c2\/c3|c3\/c2|c5\/c6|c6\/c5) sm_e0_xor=00 sm_low_only=1 untrusted_misc=(00\/00|40\/40|82\/82 cc_open_hint=1)$/)
        }
    }
    NR==1 && $1=="typec" && $2=="st=2" {
        for(i=3;i<=NF;i++) {
            if ($i~/^st=/ || $i~/^vconn_oc(=|$)/ || $i=="ucsi_gen") bad=1
            if ($i~/^(spmi|apid|ppid|reg|mismatch|untrusted)(=|$)/) fault=1
            if ($i~/^(path|gate|usb2|usb3)(=|$)/) has_path=1
            if ($i~/^(attached|cc|power|vbus|data|dp|ucsi|ucsi_gen|in11|cc_match|path|gate|usb2|usb3|model|kind|misc|sm|sink|src)(=|$)/) {
                if (split($i,p,"=")!=2 || p[1] in field) bad=1
                field[p[1]]=p[2]
            }
        }
    }
    END {
        if (NR==1 && transient) exit 44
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
            matched(field["attached"]=="no" && field["cc"]=="none" && field["power"]=="none" &&
                    field["vbus"]=="absent" && field["data"]=="none")
        }
        source=nibble(3)%2
        if (field["attached"]!="yes" || field["cc"]!~/^cc[12]$/ || field["vbus"]!="present" ||
            field["power"]!=(source ? "source" : "sink")) exit 1
        if (pin && (field["cc_match"]!="1" || field["in11"]!=(field["cc"]=="cc2" ? "1" : "0"))) exit 1
        # USB capability and partner type describe data, not VBUS.
        partner=int(nibble(1)/2)
        mode=nibble(4)%8
        if (!(int(nibble(3)/2)%2) || !mode || mode>5) exit 1
        # A reported partner with latched change flags is diagnostic only.
        # Use fixed exit codes and never echo an untrusted driver string.
        if (nibble(5)>=4 || nibble(6)>=8 || nibble(6)%2 || nibble(7)>=8) {
            if (expected~/^[24]02b5a44$/ && !fault && field["data"]=="unknown" &&
                field["dp"]=="inactive" && field["path"]=="blocked" && path_ok())
                exit (partner==1 ? 41 : 42)
            exit 1
        }
        if (partner==1) matched(field["data"]=="device" && (!source || mode==3))
        if (partner==2 || partner==4) matched(field["data"]=="host" && (source || mode==3))
        # A17 USB-A cable. BC operating mode and the USB capability bit
        # alone cannot identify a DFP, even if both CC samples agree.
        # Retain a nonzero exit for callers requiring a resolved role.
        if (expected=="002a0000" && !fault && field["data"]=="unknown" &&
            field["dp"]=="inactive" && field["path"]=="blocked" &&
            field["gate"]~/^(partner|pending)$/ && path_ok()) exit 43
        exit 1
    }' || {
    case "$?" in
        41) fail 'Cannot cross-check. UCSI reports a DFP partner. Connector status change flags are still set.' ;;
        42) fail 'Cannot cross-check. UCSI reports a UFP partner. Connector status change flags are still set.' ;;
        43) fail 'BC input detected. UCSI partner type 0 leaves USB data role unresolved. No route selected.' ;;
        44) fail 'UCSI GET completed with no reported partner. PMIC state changed between reads. VBUS and physical attachment remain unverified. No route selected or retry sent.' ;;
        *) fail 'Cannot cross-check. Type-C and UCSI disagree or the USB data role is unresolved.' ;;
    esac
}
printf 'Snapshots agree on UCSI gen=%s status=%s. USB enumeration remains unverified.\n' "$generation" "$status_word"
