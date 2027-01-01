# SPDX-License-Identifier: MIT
# Sourced by explicit keep-* and display hub commands from a trusted directory.
# Bind to the measured pair before the existing single start. A read of
# the status never opens a port or extends a deadline.
watch_arm() {
    /usr/sbin/sysctl -w "kern.nxhid_keep=$1" >/dev/null || return 1
    state=$(/usr/sbin/sysctl -n kern.nxhid_watch && printf '#') || return 1
    printf '%s\n' "$state" | /usr/bin/awk -v g="$1" -v p="$2" -v m="$3" '
      NR==1 && $0=="watch=armed root=" g " input=" p " mode=" m " port=" g " pair=" p \
          " rounds=0 stop=0 reason=0 inputs=0 kbd_reports=0 mouse_reports=0" {valid=1}
      NR==2 && $0=="#" {done=1}
      END {exit !(NR==2 && valid && done)}'
}
watch_state() {
    state=$(/usr/sbin/sysctl -n kern.nxhid_watch && printf '#') || return 1
    printf '%s\n' "$state" | /usr/bin/awk -v g="$1" -v p="$2" -v m="$3" '
            function num(i,k,   v) {
                v=substr($i,length(k)+2)
                if (index($i,k "=")!=1 || length(v)>10 || v!~/^(0|[1-9][0-9]*)$/ || v+0>4294967295) exit 1
                return v+0
            }
            NR==2 && $0=="#" {done=1; next}
            NR!=1 || NF!=12 || $0!~/^[a-z0-9=_ ]+$/ || $0~/^ |  | $/ ||
              $1!~/^watch=(armed|live|port|input)$/ || $2!="root=" g || $3!="input=" p || $4!="mode=" m ||
              $8!="stop=0" || $9!="reason=0" {exit 1}
            {
                r=num(7,"rounds"); count=num(10,"inputs")
                if (num(5,"port")!=g+r || num(6,"pair")!=p+r || count>8 || ($1=="watch=armed" && (count || r || m==7))) exit 1
                num(11,"kbd_reports"); num(12,"mouse_reports")
                if (r>=2 && (count || m==7)) out=$0
                else if (r && !count && m!=2 && m!=7) out="empty"
            }
            END {if (!done || NR!=2) exit 1; print out?out:"waiting"}'
}
watch_observe() {
    left=60
    empty=0
    while [ "$left" -gt 0 ]; do
        line=$(watch_state "$1" "$2" "$3") || return 1
        if [ "$line" = empty ]; then
            if [ "$empty" = 0 ]; then
                empty=1
                left=130
                printf '%s\n' 'Hub running. Waiting for a keyboard or mouse.' >&2
            fi
        elif [ "$line" != waiting ]; then
            printf '%s\n' "$line"
            return 0
        fi
        left=$((left-1))
        /bin/sleep 0.20
    done
    return 1
}
