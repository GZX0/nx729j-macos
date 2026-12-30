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
    IOUserAudioDevice AppleUSBXHCI IOUSBHostController IOUSBHostDevice \
    IOUSBHostInterface NxPowerSource IOPowerSource IOHIDAmbientLightSensor \
    IOHIDAccelerometer IOHIDGyro IOHIDOrientationSensor \
    IOHIDBiometricService IONFCController IOModemSerialStreamSync AppleCameraInterface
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
for key in nxalt nxucsi nxsensors nxsample nxusbinput
do
    sysctl -n "kern.$key" 2>/dev/null | awk -v k="$key" '
        NR==1 && length<=512 && /^(alt|ucsi|sensors|sample|usb_input)=[a-z0-9-]+( [a-z0-9_]+=[a-z0-9_\/-]+)+$/ {print "cached", k, $0}'
done
# Stage reads return a number. A write to any of these nodes could start
# hardware. Keep the command list literal and never infer a run from a file.
for key in nxpdc_enable nxadsp_start nxglink_start nxucsi_start
do
    sysctl -n "kern.$key" 2>/dev/null | awk -v k="$key" 'NR==1 && /^[0-4]$/ {print "state", k, $1}'
done
cache() {
    if stamp=$(sysctl -n kern.nxcache 2>/dev/null); then
        printf '%s\n' "$stamp" | awk '
            NR==1 && length<=512 && /^cache=1 gen=(0|[1-9][0-9]*) age_ms=(na|[0-9]+)(\/(na|[0-9]+))+$/ {
                sub(/^gen=/, "", $2)
                sub(/^age_ms=/, "", $3)
                if (length($2)>20 || (length($2)==20 && ("g" $2) > "g18446744073709551615") ||
                    split($3, ages, "/")!=18 || ages[10]!="na") exit
                for (i=1; i<=18; ++i)
                    if (ages[i]!="na" && ($2=="0" || ages[i]!~/^(0|[1-9][0-9]*)$/ || ages[i]+0>18446744073709)) exit
                line=$2 " " $3
            }
            END {print (NR==1 && line!="" ? line : "invalid")}'
    else
        echo missing
    fi
}
before=$(cache)
# TSENS began appending 41 comma-separated zones. The generic filter below
# rejects commas by design. Keep the individual sensor list private here,
# and leave group/mask consistency checks to nx729j-live.py --temperature.
temp=$(sysctl -n kern.nxtemp 2>/dev/null | awk '
    NR==1 && length<=512 &&
    /^TSENS st=(ok|partial) units=dC cpu=(na|-?[0-9]+) gpu=(na|-?[0-9]+) cpu0_2=(na|-?[0-9]+) cpu3_6=(na|-?[0-9]+) cpu7=(na|-?[0-9]+) ddr=(na|-?[0-9]+) / &&
    $12~/^valid=[0-9a-f]+\/[0-9a-f]+\/[0-9a-f]+$/ &&
    $14~/^alarm=[0-9a-f]+\/[0-9a-f]+\/[0-9a-f]+$/ {
        for (i=4; i<=9; ++i) {
            split($i,pair,"=")
            if (pair[2]!="na" && (pair[2]+0 < -400 || pair[2]+0 > 1500)) exit
        }
        print $1,$2,$3,$4,$5,$9,$12,$14
    }')
manual=$(for key in nxpanel nxtypec nxcharge nxfan nxgame nxaudio nxbt nxaccessory nxdpsw
do
    sysctl -n "kern.$key" 2>/dev/null | awk -v k="$key" '
        NR==1 && length<512 && /^[a-zA-Z0-9_:-]+( [a-zA-Z0-9_]+=[a-zA-Z0-9_+.\/-]+)+$/ {
            printf "cached %s %s", k, $1
            for (i=2; i<=NF; ++i)
                if (k!="nxpanel" || $i~/^(rc|verified|target|observed|writes|phase|fired|stopped|retries|admit_lanes|edges)=/) printf " %s", $i
            print ""
        }'
done
if [ -n "$temp" ]; then printf 'cached nxtemp %s\n' "$temp"; fi)
after=$(cache)
# Validate both clocks before releasing any manual record. Slot 10
# belongs to a separate asynchronous Bluetooth audit without this age.
printf '%s\n' "$manual" | awk -v first="$before" -v last="$after" '
    BEGIN {
        split("nxpanel nxtypec nxtemp nxfan nxadsp nxgame nxpdc6 nxcharge nxaudio nxbt nxaccessory nxdpsw",keys," ")
        for (i in keys) slot[keys[i]]=i
        legacy=(first=="missing" && last=="missing")
        if (!legacy) {
            if (split(first,a," ")!=2 || split(last,b," ")!=2 || ("g" a[1])!=("g" b[1]) ||
                    split(a[2],left,"/")!=18 || split(b[2],right,"/")!=18) bad=1
            for (i=1;i<=18 && !bad;++i) {
                if ((left[i]=="na")!=(right[i]=="na")) bad=1
                if (left[i]=="na") continue
                elapsed=right[i]-left[i]
                if (!n++ || elapsed<lo) lo=elapsed
                if (elapsed>hi) hi=elapsed
                if (elapsed<0 || hi-lo>1) bad=1
            }
        }
    }
    NF {
        ix=slot[$2]
        if (!ix || (!legacy && ix!=10 && right[ix]=="na")) bad=1
        suffix=ix==10 ? "" : " age_ms=" (legacy ? "unknown" : right[ix])
        line[++count]=$0 suffix
    }
    END {
        if (bad) {print "cache changed or unavailable during snapshot, manual observations withheld"; exit}
        for (i=1;i<=count;++i) print line[i]
    }'
