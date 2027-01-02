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
    1-read-left) id=7 ;;
    1-read-right) id=8 ;;
    1-read-right-motor) id=9 ;;
    1-read-left-motor) id=10 ;;
    1-read-amps) id=11 ;;
    *) echo 'Usage: sh nx729j-qup.sh status|uart|left|right|hub4|hub5|loopback|read-left|read-right|read-right-motor|read-left-motor|read-amps' >&2; exit 2 ;;
esac
[ "$(/usr/bin/uname -s)" = Darwin ] && [ "$(/usr/bin/id -u)" = 0 ] || exit 2
[ "$(/usr/sbin/sysctl -n kern.nxqup_start)" = 0 ] || exit 1
/usr/sbin/sysctl -w "kern.nxqup_start=$id" >/dev/null
left=3
while :; do
    row=$(/usr/sbin/sysctl -n kern.nxqup && printf '#') || exit 1
    state=$(printf '%s\n' "$row" | /usr/bin/awk -v q="$id" '
        NR==2 && $0=="#" {trailer=1; next}
        NR!=1 || length($0)>480 || $0~/[^a-z0-9= ]/ || $0~/  |^ | $/ || $2!="request=" q {exit 1}
        NF==2 && $1=="qup=running" {s="running"; next}
        NF!=(q>6?32:19) || $1!~/^qup=(done|stopped)$/ {exit 1}
        {
            split("step err retained initial taken cfg hz wrap proto rev tx rx dma irq active writes echo supply mv lines drive level mux gates device txns touched retired chip state",key," ")
            for(i=3;i<=NF;i++) {
                if (index($i,key[i-2] "=")!=1) exit 1
                v=substr($i,length(key[i-2])+2)
                width=(i==6||i==7)?5:i==8?6:i==10?8:i==15?2:i==16?1:i==17?4:i==31?8:(i>=23&&i<=26)?1:0
                if (width) { if(length(v)!=width || v!~/^[0-9a-f]+$/) exit 1 }
                else if (length(v)>10 || v!~/^(0|[1-9][0-9]*)$/ || v+0>4294967295) exit 1
                f[i]=v
            }
            s="stopped"
            if ($1=="qup=done") {
                crystal=(f[8]~/^00000[01]$/ || (q<=5 && f[8]~/^10000[01]$/)) && f[9]==19200000
                fractional=(q==1 || q==6) && f[8]~/^002601$/ && f[9]==7372800
                if (!crystal && !fractional) exit 1
                if (f[3]+0!=11 || f[4]+0 || f[5]+0 || f[11]+0!=(q==1||q==6?2:3) ||
                    f[15]!="00" || f[16]!="0" || f[17]!="0000" || f[18]+0<2 || f[19]+0!=(q==6?8:0)) exit 1
                if (q>6) {
                    bit=q==7?"1":q==8?"2":q==10?"8":"4"
                    if (f[9]!=19200000 || f[22]!=3 || f[25]!=bit || f[26]!=bit || f[27]!=0 ||
                        f[28]!=(q<=8?8:4) || f[29]!=1 || f[30]!=1) exit 1
                    if (q<=8) {
                        if (f[20]!=12 || f[21]<2960 || f[21]>3008 || f[21]%8 || f[23]!=0 ||
                            f[24]!=0 || f[31]!="20226205" || f[32]>2) exit 1
                    } else {
                        if (f[20]!=0 || f[21]!=0 || f[23]!=(q==10?"2":"d")) exit 1
                        if (q==11) {
                            if (f[24]!~/^[01]$/ || substr(f[31],3,2)!="74" ||
                                substr(f[31],7,2)!="74" || f[32]!=0) exit 1
                        } else if (f[31]!="00009270" || f[32]>=255 ||
                              (q==9?f[24]!~/^[159d]$/:f[24]!="2")) exit 1
                    }
                }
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
