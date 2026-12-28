#!/bin/sh
# SPDX-License-Identifier: MIT
# One-shot Aqua LaunchAgent. Run install or remove as the desktop user.
set -eu
set -f
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH
umask 077
label=local.nx729j.scale
dir="$HOME/Library/Application Support/NX729J/Scale"
file="$HOME/Library/LaunchAgents/$label.plist"

select_scale() {
    panel= touch= scale=
    for arg in $1; do
        case "$arg" in
            nx-panel=*) [ -z "$panel" ] || return 1; panel=$arg ;;
            nx-touch=*) [ -z "$touch" ] || return 1; touch=$arg ;;
            offline-legacy-unit-scale=*) [ -z "$scale" ] || return 1; scale=$arg ;;
        esac
    done
    [ "$panel" = nx-panel=4 ] && [ "$touch" = nx-touch=2 ] || return 1
    case "$scale" in
        offline-legacy-unit-scale=2) printf '2x' ;;
        offline-legacy-unit-scale=1) printf '1x' ;;
        *) return 1 ;;
    esac
}

uid=$(id -u)
[ "$uid" != 0 ] && [ "$(uname -s)" = Darwin ] && [ "$#" = 1 ] || exit 2
domain="gui/$uid"
case "$1" in
    apply)
        args=$(sysctl -n kern.bootargs) || exit 1
        mode=$(select_scale "$args") || exit 0
        # WindowServer can be up before the built-in screen is published.
        for wait in 0 2 4 6; do
            sleep "$wait"
            if osascript -l JavaScript "$dir/nx729j-display.js" "$mode"; then
                sleep 1
                result=$(osascript -l JavaScript "$dir/nx729j-display.js" status) || exit 1
                case "$mode $result" in
                    "2x points=1240x558 pixels=2480x1116 scale=2 "*|\
                    "1x points=2480x1116 pixels=2480x1116 scale=1 "*) exit 0 ;;
                    *) exit 1 ;;
                esac
            fi
        done
        exit 1 ;;
    install)
        launchctl print "$domain" >/dev/null
        if launchctl print "$domain/$label" >/dev/null 2>&1; then exit 1; fi
        [ ! -e "$file" ] && [ ! -L "$file" ] || exit 1
        src=$(dirname "$0")
        [ -f "$src/nx729j-display.js" ] || exit 1
        mkdir -p "$HOME/Library/LaunchAgents" "$(dirname "$dir")"
        mkdir "$dir"
        cp "$src/nx729j-display.js" "$dir/nx729j-display.js"
        cp "$0" "$dir/login.sh"
        cat > "$dir/job.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
  <key>Label</key><string>local.nx729j.scale</string>
  <key>LimitLoadToSessionType</key><string>Aqua</string>
  <key>RunAtLoad</key><true/>
  <key>ProgramArguments</key><array>
    <string>/bin/sh</string><string>-c</string>
    <string>exec /bin/sh "$HOME/Library/Application Support/NX729J/Scale/login.sh" apply</string>
  </array>
</dict></plist>
PLIST
        plutil -lint "$dir/job.plist" >/dev/null
        ln "$dir/job.plist" "$file"
        launchctl bootstrap "$domain" "$file" ;;
    remove)
        [ -f "$dir/job.plist" ] && [ "$dir/job.plist" -ef "$file" ] || exit 1
        if launchctl print "$domain/$label" >/dev/null 2>&1; then
            launchctl bootout "$domain/$label"
        fi
        rm "$file" "$dir/job.plist" "$dir/nx729j-display.js" "$dir/login.sh"
        rmdir "$dir" ;;
    *) echo "usage: sh nx729j-login-scale.sh install|remove|apply" >&2; exit 2 ;;
esac
