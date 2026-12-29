#!/bin/sh
# SPDX-License-Identifier: MIT
# One unprivileged snapshot. No network enumeration, hardware requests or logs.
set -eu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C
[ "$#" -eq 0 ] && [ "$(uname -s)" = Darwin ] || exit 2

board=$(sysctl -n kern.rm8 2>/dev/null | awk 'NR==1 && /^NX729J data writes=[0-9]+ errors=[0-9]+ read_errors=[0-9]+$/ {print}')
[ -n "$board" ] || { echo 'NX729J counters unavailable' >&2; exit 1; }
printf '%s\n' "$board"
sysctl -n kern.wcn 2>/dev/null | awk '
    NR==1 && /^dma=-?[0-9]+ st=-?[0-9]+ ep=[a-f0-9]+ bar=-?[0-9]+ mhi=-?[0-9]+ nw=[0-9]+ err=-?[0-9]+ scans=[0-9]+ bss=[0-9]+ frames=[0-9]+$/ {print "wcn", $0; seen=1}
    END {if (!seen) print "wcn unavailable"}'
sysctl -n kern.nxinput 2>/dev/null | awk '
    /^(touch|keys|display|power)( [a-z_]+=-?[0-9]+)+$/ {print; seen++}
    END {if (seen!=4) print "input incomplete"}'
sysctl -n kern.nxbat 2>/dev/null | awk '
    NR==1 && /^phase=-?[0-9]+ percent=-?[0-9]+ usb=-?[0-9]+ details=[0-9]+$/ {print "battery", $0; seen=1}
    END {if (!seen) print "battery unavailable"}'
pmset -g 2>/dev/null | awk '$1=="displaysleep" && $2~/^[0-9]+$/ {print "displaysleep_min=" $2}'
launchctl print "gui/$(id -u)/local.nx729j.displaykey" 2>/dev/null | awk '
    $1=="state" && $2=="=" && $3=="running" {ok=1}
    END {print "displaykey=" (ok ? "running" : "not-confirmed")}'

# An IOService node is evidence of publication only. A failed query
# must never be confused with a successful query returning zero nodes.
for cls in AppleARMBacklight NativeAdrenoGpuPublished NxTouchScreen \
    ShengEthernet ShengWifiInterface IOBluetoothHCIController \
    IOBluetoothHostControllerTransport IOAudioEngine IOAudioDevice \
    IOUserAudioDevice AppleUSBXHCI IOUSBHostDevice NxPowerSource
do
    if rows=$(ioreg -p IOService -r -c "$cls" -d 1 -w 0 2>/dev/null); then
        printf '%s\n' "$rows" | awk -v c="$cls" '
            /<class / {n++} /[^[:space:]]/ {seen=1}
            END {print "nodes", c, (seen && !n ? "unavailable" : n+0)}'
    else
        echo "nodes $cls unavailable"
    fi
done
ioreg -p IOService -r -c AppleARMBacklight -d 1 -w 0 -l 2>/dev/null | awk '
    $1~/^"NXPanel(DBV|Error|Deferrals)"$/ && $2=="=" && $3~/^-?[0-9]+$/ {print "panel", $1, $3}
    $1=="\"NXPanelBackend\"" && $2=="=" && $3~/^"NX729J-[A-Za-z0-9-]+"$/ {print "panel", $1, $3}'

# These sysctls may describe an earlier manual sample. Missing data on
# older builds is normal. Never issue a probe to fill in a missing value.
for key in nxalt nxucsi
do
    sysctl -n "kern.$key" 2>/dev/null | awk -v k="$key" '
        NR==1 && /^(alt|ucsi)=[a-z0-9-]+( [a-z0-9_]+=[a-z0-9_\/-]+)+$/ {print "cached", k, $0}'
done
for key in nxpanel nxtypec nxcharge nxtemp nxfan nxgame nxaudio nxbt nxaccessory nxdpsw
do
    sysctl -n "kern.$key" 2>/dev/null | awk -v k="$key" '
        NR==1 && /^[a-zA-Z0-9_:-]+( [a-zA-Z0-9_]+=[a-zA-Z0-9_+.\/-]+)+$/ {
            printf "cached %s %s", k, $1
            for (i=2; i<=NF; ++i)
                if (k!="nxpanel" || $i~/^(rc|verified|writes|phase|fired|stopped|retries|admit_lanes|edges)=/) printf " %s", $i
            print ""
        }'
done
