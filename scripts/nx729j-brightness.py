#!/usr/bin/env python3
"""Generate a self-contained, click-to-adjust AppleScript for NX729J."""
from pathlib import Path
import sys


def controller(source):
    """Use the same hardware checks as SSH. Do not bundle other probes."""
    prefix = source.split('case "${1-}" in\n')
    tail = source.split("# Skip any request for DSI traffic")
    guard = source.split('if [ "$node" = kern.nxbright_delta ]; then\n')
    if (len(prefix) != 2 or len(tail) != 2 or "panel_values()" not in tail[1]
            or len(guard) != 2 or '\nfi\n' not in guard[1]):
        raise ValueError("review the updated panel command first")
    check = 'if [ "$node" = kern.nxbright_delta ]; then\n' + guard[1].split('\nfi\n')[0] + '\nfi\n'
    panel = prefix[0] + check + "# Skip any request for DSI traffic" + tail[1]
    # Translate only the two explicit range rejections, after full validation.
    # A stopped controller or a failed readback must continue to be fatal.
    if panel.count("|| panel_limit") != 2:
        raise ValueError("review the updated brightness limits first")
    return '''set -eu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH LC_ALL=C
[ "$(id -u)" = 0 ] && [ "$(uname -s)" = Darwin ] && [ "$#" = 1 ] || exit 2
case "$1" in up|down|restore) ;; *) exit 2 ;; esac
run_panel() (
panel_limit() { echo limit; exit 0; }
''' + panel + '''
)
initial=$(run_panel panel)
case "$initial" in
    "DSI0 gate=ready stopped=0 rc=0 base=0 verified=0 packets=0 writes=0 rx=0/0 "*)
        run_panel capture >/dev/null ;;
    "DSI0 gate=ready stopped=0 rc=0 "*) ;;
    *) exit 1 ;;
esac
# One explicit action. No automatic retry or restore on a failed write.
if [ "$1" = restore ]; then
    result=$(run_panel restore)
else
    result=$(run_panel "$1" 32)
fi
printf '%s\\n' "$result" | awk '
    END {
        if ($0=="limit") {print "limit"; exit 0}
        if ($5 !~ /^base=[0-9]+$/ || $6 !~ /^verified=[0-9]+$/) exit 1
        print substr($6,10) " / " substr($5,6)
    }'
'''


def apple_script(script):
    literal = script.replace("\\", "\\\\").replace('"', '\\"')
    return '''on run
    set programText to "''' + literal + '''"
    set noteText to "面板测试工具。每档 32，最多调暗 4 档。可随时恢复初始亮度。"
    repeat
        set answerList to choose from list {"调暗一档", "调亮一档", "恢复初始亮度"} with title "硬件亮度" with prompt noteText OK button name "执行" cancel button name "关闭"
        if answerList is false then return
        set choiceText to item 1 of answerList
        if choiceText is "调暗一档" then
            set actionName to "down"
        else if choiceText is "调亮一档" then
            set actionName to "up"
        else if choiceText is "恢复初始亮度" then
            set actionName to "restore"
        else
            return
        end if
        try
            set responseText to do shell script ("/bin/sh -c " & quoted form of programText & " nxpanel " & actionName) with administrator privileges
            if responseText is "limit" then
                if actionName is "down" then
                    set noteText to "已到测试下限，未继续调暗。可以调亮或恢复初始亮度。"
                else
                    set noteText to "已到测试上限，未继续调亮。可以调暗或恢复初始亮度。"
                end if
            else
                set noteText to "面板当前值 / 初始值为 " & responseText
                if responseText is "1920 / 2048" then set noteText to noteText & "。已到测试下限。"
            end if
        on error number errNum
            if errNum is not -128 then
                display alert "未能确认亮度" message "请确认屏幕已点亮且授权成功。操作已停止，请勿连续重试。"
            end if
            return
        end try
    end repeat
end run
'''


if __name__ == "__main__":
    base = Path(__file__).with_name("nx729j-hardware.sh").read_text(encoding="utf-8")
    sys.stdout.buffer.write(apple_script(controller(base)).encode("utf-8"))
