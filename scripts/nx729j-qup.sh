#!/bin/sh
# SPDX-License-Identifier: MIT
# Manual NX729J QUP checks. Each action is independent and only submits once.
set -efu
unset ENV BASH_ENV CDPATH
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C
case "$#-${1-}" in
    1-status) /usr/sbin/sysctl -n kern.nxqup; exit 0 ;;
    1-uart) id=1 ;;
    1-left) id=2 ;;
    1-right) id=3 ;;
    1-hub4) id=4 ;;
    1-hub5) id=5 ;;
    1-loopback) id=6 ;;
    *) echo 'Usage: sh nx729j-qup.sh status|uart|left|right|hub4|hub5|loopback' >&2; exit 2 ;;
esac
[ "$(/usr/bin/uname -s)" = Darwin ] && [ "$(/usr/bin/id -u)" = 0 ] || exit 2
[ "$(/usr/sbin/sysctl -n kern.nxqup_start)" = 0 ] || exit 1
/usr/sbin/sysctl -w "kern.nxqup_start=$id" >/dev/null
left=3
while :; do
    row=$(/usr/sbin/sysctl -n kern.nxqup && printf '#') || exit 1
    state=$(printf '%s\n' "$row" | /usr/bin/awk -v q="$id" '
        NR==2 && $0=="#" {trailer=1; next}
        NR!=1 || length($0)>400 || $0~/[^a-z0-9= ]/ || $0~/  |^ | $/ || $2!="request=" q {exit 1}
        NF==2 && $1=="qup=running" {s="running"; next}
        NF!=19 || $1!~/^qup=(done|stopped)$/ {exit 1}
        {
            split("step err retained initial taken cfg hz wrap proto rev tx rx dma irq active writes echo",key," ")
            for(i=3;i<=19;i++) {
                if (index($i,key[i-2] "=")!=1) exit 1
                v=substr($i,length(key[i-2])+2)
                width=(i==6||i==7)?5:i==8?6:i==10?8:i==15?2:i==16?1:i==17?4:0
                if (width) { if(length(v)!=width || v!~/^[0-9a-f]+$/) exit 1 }
                else if (length(v)>10 || v!~/^(0|[1-9][0-9]*)$/ || v+0>4294967295) exit 1
                f[i]=v
            }
            s="stopped"
            if ($1=="qup=done") {
                if (f[3]+0!=11 || f[4]+0 || f[5]+0 || f[11]+0!=(q==1||q==6?2:3) ||
                    f[15]!="00" || f[16]!="0" || f[17]!="0000" || f[18]+0<2 || f[19]+0!=(q==6?8:0)) exit 1
                s="done"
            }
            text=$0
        }
        END { if(!trailer || NR!=2 || !s) exit 1; print s; if(text) print text }
    ') || exit 1
    case "$state" in
        running) [ "$left" -gt 0 ] || exit 1; left=$((left-1)); /bin/sleep 1 ;;
        done*|stopped*)
            printf '%s\n' "$state" | /usr/bin/awk 'NR==2 {print}'
            case "$state" in done*) exit 0 ;; *) exit 1 ;; esac ;;
        *) exit 1 ;;
    esac
done
