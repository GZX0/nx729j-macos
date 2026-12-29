// SPDX-License-Identifier: MIT
// osascript -l JavaScript nx729j-keyboard.js [status|show]
// Operate only on the console user's built-in Accessibility Keyboard.
// No simulated input, login window preferences or authentication settings.
function run(args) {
    if (args.length > 1 || (args.length && args[0] !== "status" && args[0] !== "show"))
        throw Error("expected status or show");
    ObjC.import("Foundation");
    ObjC.import("AppKit");
    ObjC.bindFunction("getuid", ["unsigned int", []]);
    ObjC.bindFunction("geteuid", ["unsigned int", []]);
    var uid = Number($.getuid());
    function consoleOwner() {
        var a = $.NSFileManager.defaultManager.attributesOfItemAtPathError("/dev/console", null);
        return uid > 0 && Number($.geteuid()) === uid &&
            Number(ObjC.unwrap(a.objectForKey($.NSFileOwnerAccountID))) === uid;
    }
    if (!consoleOwner()) throw Error("run as the current console user");
    // Private interface present in 26C5035r. If unavailable, leave the
    // preference alone and use System Settings > Accessibility > Keyboard.
    var fw = $.NSBundle.bundleWithPath("/System/Library/PrivateFrameworks/UniversalAccess.framework");
    if (!fw || !fw.load) throw Error("UniversalAccess unavailable");
    ObjC.bindFunction("UAVirtualKeyboardIsEnabled", ["bool", []]);
    function enabled() { return !!$.UAVirtualKeyboardIsEnabled(); }
    function running() {
        return Number($.NSRunningApplication.runningApplicationsWithBundleIdentifier(
            "com.apple.inputmethod.AssistiveControl").count) > 0;
    }
    if (args[0] === "show" && !enabled()) {
        ObjC.bindFunction("UAVirtualKeyboardSetEnabled", ["void", ["bool"]]);
        if (!consoleOwner()) throw Error("console user changed");
        $.UAVirtualKeyboardSetEnabled(true);
    }
    if (args[0] === "show") {
        for (var i = 0; i < 10 && !(enabled() && running()); ++i)
            $.NSThread.sleepForTimeInterval(0.15);
        if (!enabled()) throw Error("keyboard preference did not turn on");
        // The preference can change while the per-user agent is still
        // stopped. Start Apple's existing job once, without -k or sudo.
        if (!running()) {
            if (!consoleOwner()) throw Error("console user changed");
            var task = $.NSTask.alloc.init;
            task.launchPath = "/bin/launchctl";
            task.arguments = ["kickstart", "gui/" + uid + "/com.apple.AssistiveControl"];
            task.launch;
            task.waitUntilExit;
            if (Number(task.terminationStatus)) throw Error("keyboard job start failed");
            for (var j = 0; j < 20 && !running(); ++j)
                $.NSThread.sleepForTimeInterval(0.15);
        }
        if (!running() || !enabled()) throw Error("keyboard job not ready");
    }
    // A running agent cannot establish whether its panel covers the lock
    // screen or whether the user can see it.
    return "keyboard enabled=" + Number(enabled()) + " agent=" + Number(running());
}
