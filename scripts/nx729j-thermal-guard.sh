#!/bin/sh
# SPDX-License-Identifier: MIT
# Gate one pending operation on a new TSENS snapshot. This does not stop
# work already running, own the fan, or change any hardware threshold.
set -efu
unset CDPATH ENV BASH_ENV
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C
stop() { printf 'thermal=stop reason=%s\n' "$1" >&2; exit 1; }
[ "$#" = 0 ] || { echo 'Usage: sh nx729j-thermal-guard.sh' >&2; exit 2; }
[ "$(/usr/bin/uname -s)" = Darwin ] && [ "$(/usr/bin/id -u)" = 0 ] || stop platform

# nxprobe=3 is the sole action. Each synchronous probe, including a failed
# one, advances the shared generation. Age starts before sampling.
before=$(/usr/sbin/sysctl -n kern.nxcache) || stop before
/usr/sbin/sysctl -w kern.nxprobe=3 >/dev/null || stop probe
sample=$(/usr/sbin/sysctl -n kern.nxtemp) || stop sample
after=$(/usr/sbin/sysctl -n kern.nxcache) || stop after
printf '%s\n' "$before" "$sample" "$after" | /usr/bin/awk '
function fail(reason) {
    print "thermal=stop reason=" reason
    bad=1
    exit 1
}
# Limit arithmetic to exactly representable integers, including gen+1.
function natural(s) { return length(s)<=15 && s ~ /^(0|[1-9][0-9]*)$/ }
function cache(    g,a,i) {
    g=substr($2,5)
    if (NF!=3 || $1!="cache=1" || $2!~/^gen=/ || !natural(g) ||
        $3!~/^age_ms=/ || split(substr($3,8),a,"/")!=18 || a[10]!="na") fail("cache")
    for (i=1;i<=18;i++) if (a[i]!="na" && !natural(a[i])) fail("cache")
    if (NR==1) gen=g+0
    else {
        if (g+0!=gen+1) fail("generation")
        if (a[3]=="na" || a[3]+0>1000) fail("age")
        age=a[3]+0
    }
}
function peak(bank,lo,hi,    i,t) {
    t=zone[bank,lo]
    for (i=lo+1;i<=hi;i++) if (zone[bank,i]>t) t=zone[bank,i]
    return t
}
function check(    b,j,t,v,m,rows,fields,n,trips,lo,hi,c0,d0,d1,d2) {
    if (NF!=19 || $1!="TSENS" || $2!="st=ok" || $3!="units=dC" ||
        $10!="mapped=7" || $11!="ready=7" || $12!="valid=ffff/ffff/1ff" ||
        $13!="enabled=ffff/ffff/1ff" || $18!="applied=0") fail("coverage")
    if ($14!~/^alarm=/ || split(substr($14,7),m,"/")!=3 ||
        $15!~/^v=/ || split(substr($15,3),v,"/")!=3 ||
        $19!~/^zones=/ || split(substr($19,7),rows,"/")!=3) fail("format")
    hottest=-401
    for (b=0;b<3;b++) {
        t=m[b+1]
        if (length(t)>4 || t!~/^(0|[1-9a-f][0-9a-f]*)$/ ||
            (b==2 && (length(t)>3 || (length(t)==3 && substr(t,1,1)!="1")))) fail("mask")
        if (t!="0") alarm=1
        if (length(v[b+1])!=8 || v[b+1]!~/^2[0-9a-f]+$/) fail("version")
        n=split(rows[b+1],fields,",")
        if (n!=(b==2 ? 9 : 16)) fail("slots")
        for (j=0;j<n;j++) {
            t=fields[j+1]
            if (length(t)>4 || t!~/^(0|-?[1-9][0-9]*)$/ || t+0 < -400 || t+0 > 1500)
                fail("temperature")
            zone[b,j]=t+0
            if (t+0>hottest) { hottest=t+0; slot=b "." j }
        }
    }
    d0=peak(1,1,3); d1=peak(0,5,12); d2=peak(0,13,15)
    cpu=d0
    if (cpu<d1) cpu=d1
    if (cpu<d2) cpu=d2
    gpu=peak(2,1,8); c0=zone[1,1]
    if ($4!="cpu=" cpu || $5!="gpu=" gpu || $6!="cpu0_2=" d0 ||
        $7!="cpu3_6=" d1 || $8!="cpu7=" d2 || $9!="ddr=" zone[1,9] ||
        $16!="cpu0=" c0) fail("summary")
    # Linux CPU0 policy preview only. One sample cannot resolve hysteresis.
    split("480 580 680 780 850",trips," ")
    lo=hi=0
    for (j=1;j<=5;j++) {
        if (c0>=trips[j]+0) lo++
        if (c0>=trips[j]-30) hi++
    }
    curve=lo "/" hi
    if ($17!="fan_curve=" curve) fail("curve")
}
length($0)>511 || $0~/[^ -~]/ || $0~/^ |  | $/ { fail("format") }
NR==1 || NR==3 { cache(); next }
NR==2 { check(); next }
{ fail("rows") }
END {
    if (bad) exit 1
    if (NR!=3) fail("rows")
    # Conservative local test policy while the motor is not controlled.
    # This is the first GPU passive trip and the CPU0 fan top step.
    reason=alarm ? "alarm" : hottest>=850 ? "temperature" : "ok"
    printf "thermal=%s reason=%s age_ms=%d zones=41 cpu=%.1fC gpu=%.1fC hottest=%.1fC tsens=%s fan_curve=%s applied=0\n", \
        (reason=="ok" ? "pass" : "stop"),reason,age,cpu/10,gpu/10,hottest/10,slot,curve
    if (reason!="ok") exit 3
}'
