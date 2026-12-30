// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run only by the opt-in Aqua agent upon a fresh power-button release.
// No synthetic HID, elevated commands or immediate shutdown/restart events.
// NxButtonPoll keeps the last SPMI error even after a successful read.
// 1 and 2 are br_wait_status results. Other failures (including HID)
// must not be treated as a recovered observer. Never rely on age alone.
function nxMenuState(text) {
    var lines = text.split(/[\r\n]+/);
    var keys = /^keys st=5 samples=(\d+) reports=(\d+) readerr=(\d+) err=([012])$/.exec(lines[1]);
    var panel = /^display off=0 validated=\d+ copy=[1-9]\d* blank=(\d+) retired=[1-9]\d* transfers=\d+ err=0$/.exec(lines[2]);
    var press = /^power down=(\d+) up=(\d+) sleep_taps=\d+$/.exec(lines[3]);
    if (lines.length !== 4 || !keys || !panel || !press || press[1] !== press[2] ||
        Number(keys[1]) > 4294967295 || Number(keys[2]) > 4294967295 ||
        Number(keys[3]) > 4294967295 || (keys[4] !== "0" && !Number(keys[3])))
        throw Error("display or keys unavailable");
    return {samples: Number(keys[1]), recovered: keys[4] !== "0",
        signature: [keys[2], keys[3], keys[4], panel[1], lines[3]].join("/")};
}
function nxMenuStable(a, b) {
    var advance = (b.samples - a.samples) >>> 0;
    // Sampling is paced at 10 ms. Reject a stalled worker, resets,
    // an intervening key or display event and any new bus error.
    if (a.signature !== b.signature || advance < 2 || advance > 50)
        throw Error("key sample changed or stale");
    return b.signature;
}
function run(args) {
    if (args.length !== 1 || !/^[1-9][0-9]{0,9}$/.test(args[0]) ||
        Number(args[0]) > 4294967295) return;
    ObjC.import("Foundation");
    var app = Application.currentApplication();
    app.includeStandardAdditions = true;
    // Take all session fields from one registry snapshot. Fail closed for
    // multiple sessions, missing lock info, loginwindow or user switches.
    var status = [
        "set -eu",
        "PATH=/usr/bin:/bin:/usr/sbin:/sbin",
        "export PATH LC_ALL=C",
        "uid=$(id -u)",
        "[ \"$uid\" != 0 ] && [ \"$uid\" = \"$(id -ru)\" ] && [ \"$uid\" = \"$(stat -f %u /dev/console)\" ] || exit 1",
        "data=$(ioreg -a -l -d1)",
        "field() { printf %s \"$data\" | plutil -extract \"$1\" raw -o - -; }",
        "[ \"$(field IOConsoleLocked)\" = false ]",
        "[ \"$(field IOConsoleUsers)\" = 1 ]",
        "[ \"$(field IOConsoleUsers.0.kCGSSessionOnConsoleKey)\" = true ]",
        "[ \"$(field IOConsoleUsers.0.kCGSessionLoginDoneKey)\" = true ]",
        "[ \"$(field IOConsoleUsers.0.kCGSSessionUserIDKey)\" = \"$uid\" ]",
        "sysctl -n kern.nxinput"
    ].join("\n");
    function active() {
        var first = nxMenuState(app.doShellScript(status));
        if (!first.recovered) return first.signature;
        $.NSThread.sleepForTimeInterval(0.06);
        return nxMenuStable(first, nxMenuState(app.doShellScript(status)));
    }
    function ask(message, buttons) {
        var start = Date.now();
        var reply = app.displayDialog(message, {withTitle: "电源选项", buttons: buttons,
            defaultButton: "取消", cancelButton: "取消", givingUpAfter: 12});
        var elapsed = Date.now() - start;
        if (reply.gaveUp !== false || elapsed < 0 || elapsed > 12000) return "";
        return reply.buttonReturned;
    }
    var baseline = active();
    if (app.doShellScript("/usr/sbin/sysctl -n kern.nxholds") !== args[0]) return;
    app.activate();
    var choice = ask("请选择操作。12 秒内未选择将自动取消。", ["取消", "重新启动…", "关机…"]);
    if ((choice !== "重新启动…" && choice !== "关机…") || active() !== baseline) return;
    var label = choice === "关机…" ? "关机" : "重新启动";
    if (ask("请先保存工作。继续后，系统的" + label + "确认框可能自动倒计时。",
            ["取消", "继续" + label]) !== "继续" + label || active() !== baseline) return;
    // AERegistry.h: kAEShowShutdownDialog and kAEShowRestartDialog only.
    // If loginwindow rejects the event, never fall back to a direct action.
    var descriptor = $.NSAppleEventDescriptor;
    var target = descriptor.descriptorWithBundleIdentifier("com.apple.loginwindow");
    var event = descriptor.appleEventWithEventClassEventIDTargetDescriptorReturnIDTransactionID(
        0x61657674, choice === "关机…" ? 0x7273646e : 0x72727374, target, -1, 0);
    var error = Ref();
    event.sendEventWithOptionsTimeoutError(1, 2, error);
    if (error[0]) throw Error("loginwindow rejected the confirmation request");
}
