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
# A live PD monitor can carry USB2 on its independent pair. Never use
# default native input entry for OTG, a camera, port switching or video.
# Separate grants can cover desktop or protected port power, never both.
# A replug uses the existing owner and is checked by the replug worker.
native_available() {
    [ "$(/usr/sbin/sysctl -n kern.nxnative_start)" = 0 ] || return 1
    case "$(/usr/sbin/sysctl -n kern.nxnative)" in
        "native=idle gen=0 phase=0 err=0 "*) return 0 ;;
        *) return 1 ;;
    esac
}
native_driver() {
    # Never print the tree. Count only services below this physical bus.
    rows=$(/usr/sbin/ioreg -p IOService -r -n nx729j-physical-usb2 -w0 |
        /usr/bin/awk '
        /<class NxNativeController,/ {hc++}
        /<class NxNativePort,/ {port++}
        /<class IOUSBHostDevice,/ {device++}
        /<class IOUSBHostInterface,/ {iface++}
        /<class (IOUSBHostHIDDevice|AppleUSBHostHIDDevice|IOUSBHIDDriver|AppleUserUSBHostHIDDevice),/ {hid++}
        END {if (hc!=1 || port!=1 || device<2 || device>5 || iface<2 || !hid) exit 1
             print "usb_devices=" device " usb_interfaces=" iface " hid_services=" hid}') || return 1
    printf '%s\n' "$rows"
}
native_counters() {
    data=$(/usr/sbin/sysctl -n kern.nxnative && printf '#') || return 1
    printf '%s\n' "$data" | /usr/bin/awk -v gen="$1" '
        NR==2 && $0=="#" {done=1;next}
        NR!=1 || NF!=31 || $0!~/^[a-z0-9=_ ]+$/ || $0~/^ |  | $/ ||
        $1!="native=running" || $2!="gen=" gen || $4!="err=0" {exit 1}
        {
            split("native gen phase err port claims devices active pipes pending requests completed aborted denied route_err route speed unsupported setup ports addressed isolated selected input lost controls bitmap blocked stale keys mouse",names," ")
            for (i=2;i<=31;i++) {
                if (index($i,names[i] "=")!=1) exit 1
                x=substr($i,length(names[i])+2)
                if (i==16 || i==19) {
                    if (length(x)!=(i==16?8:4) || x!~/^[0-9a-f]+$/) exit 1
                } else if (length(x)>10 || x!~/^(0|[1-9][0-9]*)$/ || x+0>4294967295) exit 1
                n[i]=x+0
            }
            if (n[3]>9 || n[5]>1 || n[6]<n[7] || n[7]<n[8] || n[8]>5 || n[10]>32 ||
                n[11]!=n[10]+n[12] || n[24]>8 || n[20]>30 || n[23]>n[21] ||
                (n[20]>15 && (!n[21] || n[24]>6))) exit 1
            if (n[3]==9 && n[5] && n[8]>=2 && n[9]>=2 && n[12] && n[20] && n[23] && n[24]) a=$0
        }
        END {if (!done || NR!=2) exit 1;print a?a:"waiting"}'
}
native_observe() {
    first=$(watch_observe "$1" "$2" "$3") || return 1
    extra=12
    while [ "$extra" -gt 0 ]; do
        observed=$(native_counters "$1") || return 1
        if [ "$observed" != waiting ] && registry=$(native_driver); then
            last=$(watch_state "$1" "$2" "$3") || return 1
            case "$last" in
                watch=*) printf '%s\n' "$last" "$observed" "$registry"; return 0 ;;
            esac
        fi
        extra=$((extra-1))
        /bin/sleep 0.2
    done
    return 1
}
