#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Run only as the owner of the current Aqua desktop.
set -eu
umask 077
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C
uid=$(id -u)
[ "$uid" != 0 ] && [ "$(uname -s)" = Darwin ] && [ "$#" = 1 ] || exit 2
domain="gui/$uid"
label=local.nx729j.displaykey
dir="$HOME/Library/Application Support/NX729J/DisplayKey"
file="$HOME/Library/LaunchAgents/$label.plist"
case "$1" in
    check)
        "$(dirname "$0")/nx729j-display-key" --check ;;
    install|install-menu)
        src="$(dirname "$0")/nx729j-display-key"
        [ -x "$src" ] && [ ! -L "$src" ] || exit 1
        menu="$(dirname "$0")/nx729j-power-menu.js"
        if [ "$1" = install-menu ]; then
            [ -f "$menu" ] && [ ! -L "$menu" ] || exit 1
        fi
        [ "$(stat -f %u /dev/console)" = "$uid" ] || exit 1
        [ "$("$src" --check)" = kern.nxtaps=supported ] || {
            echo 'This kernel has no display-key support. No changes made.' >&2
            exit 1
        }
        launchctl print "$domain" >/dev/null
        if launchctl print "$domain/$label" >/dev/null 2>&1; then exit 1; fi
        [ ! -e "$file" ] && [ ! -L "$file" ] || exit 1
        mkdir -p "$HOME/Library/LaunchAgents" "$(dirname "$dir")"
        mkdir "$dir"
        cleanup() {
            if [ -f "$dir/job.plist" ] && [ "$file" -ef "$dir/job.plist" ]; then
                rm "$file"
            fi
            rm -f "$dir/job.plist" "$dir/nx729j-display-key" "$dir/login.sh" "$dir/menu.js"
            rmdir "$dir"
        }
        trap cleanup EXIT
        cp "$src" "$dir/nx729j-display-key"
        chmod 700 "$dir/nx729j-display-key"
        cp "$0" "$dir/login.sh"
        cat > "$dir/job.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
  <key>Label</key><string>local.nx729j.displaykey</string>
  <key>LimitLoadToSessionType</key><string>Aqua</string>
  <key>RunAtLoad</key><true/>
  <key>ProgramArguments</key><array>
    <string>/bin/sh</string><string>-c</string>
    <string>exec "$HOME/Library/Application Support/NX729J/DisplayKey/nx729j-display-key"</string>
  </array>
</dict></plist>
PLIST
        if [ "$1" = install-menu ]; then
            cp "$menu" "$dir/menu.js"
            chmod 600 "$dir/menu.js"
            plutil -replace ProgramArguments.2 -string 'exec "$HOME/Library/Application Support/NX729J/DisplayKey/nx729j-display-key" --menu' "$dir/job.plist"
        fi
        plutil -lint "$dir/job.plist" >/dev/null
        ln "$dir/job.plist" "$file"
        launchctl bootstrap "$domain" "$file"
        trap - EXIT ;;
    remove)
        [ ! -L "$file" ] && [ -f "$dir/job.plist" ] && [ "$dir/job.plist" -ef "$file" ] || exit 1
        if launchctl print "$domain/$label" >/dev/null 2>&1; then
            launchctl bootout "$domain/$label"
        fi
        if [ -f "$dir/menu.js" ] && grep -q -- '--menu' "$dir/job.plist"; then rm "$dir/menu.js"; fi
        rm "$file" "$dir/job.plist" "$dir/nx729j-display-key" "$dir/login.sh"
        rmdir "$dir" ;;
    *) echo "usage: sh nx729j-login-key.sh check|install|install-menu|remove" >&2; exit 2 ;;
esac
