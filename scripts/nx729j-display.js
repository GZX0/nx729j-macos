// SPDX-License-Identifier: MIT
// osascript -l JavaScript nx729j-display.js [status|1x|2x]
// Run as the logged-in user. Select only an existing CoreGraphics mode.
// Never install an override, alter the EDID or save a permanent preference.
function nativeMode(mode, scale) {
    return (scale === 1 || scale === 2) &&
        mode[2] === 2480 && mode[3] === 1116 &&
        mode[0] * scale === mode[2] && mode[1] * scale === mode[3];
}

function chooseNative(modes, scale, hz) {
    var match = -1;
    for (var i = 0; i < modes.length; i++) {
        if (nativeMode(modes[i], scale) && modes[i][4] === hz) {
            if (match >= 0) throw Error("ambiguous display modes");
            match = i;
        }
    }
    return match;
}

function run(argv) {
    ObjC.import("CoreGraphics");
    ObjC.import("AppKit");
    var command = argv.length === 0 ? "status" : argv[0];
    if (argv.length > 1 || ["status", "1x", "2x"].indexOf(command) < 0)
        throw Error("expected status, 1x or 2x");
    var display = $.CGMainDisplayID();
    if (!Number(display) || !Number($.CGDisplayIsBuiltin(display)) || Number($.NSScreen.screens.count) !== 1)
        throw Error("expected a single built-in screen");
    var old = $.CGDisplayCopyDisplayMode(display);
    var current = [$.CGDisplayModeGetWidth(old), $.CGDisplayModeGetHeight(old),
        $.CGDisplayModeGetPixelWidth(old), $.CGDisplayModeGetPixelHeight(old),
        $.CGDisplayModeGetRefreshRate(old)].map(Number);
    var opts = $.NSMutableDictionary.dictionary;
    opts.setObjectForKey($(true), ObjC.castRefToObject($.kCGDisplayShowDuplicateLowResolutionModes));
    var modes = $.CGDisplayCopyAllDisplayModes(display, opts);
    var count = Number($.CFArrayGetCount(modes));
    if (!count || count > 512) throw Error("unexpected mode count");
    // CFArrayGetValueAtIndex returns an untyped borrowed pointer. Keep modes
    // alive throughout the call. Do not coerce 64-bit pointers to JS numbers.
    var keys = ["Width", "Height", "PixelWidth", "PixelHeight", "RefreshRate"];
    keys.forEach(function (key) {
        ObjC.bindFunction("CGDisplayModeGet" + key,
            [key === "RefreshRate" ? "double" : "unsigned long", ["void *"]]);
    });
    var rows = [];
    for (var i = 0; i < count; i++) {
        var mode = $.CFArrayGetValueAtIndex(modes, i);
        rows.push(keys.map(function (key) { return Number($["CGDisplayModeGet" + key](mode)); }));
    }
    var active = "points=" + current[0] + "x" + current[1] +
        " pixels=" + current[2] + "x" + current[3] +
        " scale=" + $.NSScreen.mainScreen.backingScaleFactor +
        " native1x=" + Number(rows.some(function (m) {return nativeMode(m, 1);})) +
        " native2x=" + Number(rows.some(function (m) {return nativeMode(m, 2);}));
    if (command === "status") return active;
    var scale = command === "2x" ? 2 : 1;
    if (nativeMode(current, scale)) return active;
    if (!rows.some(function (m) {return nativeMode(m, 1);}))
        throw Error("missing native fallback");
    var n = chooseNative(rows, scale, current[4]);
    if (n < 0) throw Error("requested native mode unavailable at the current refresh rate");
    if ($.CGMainDisplayID() !== display) throw Error("display changed");
    ObjC.bindFunction("CGDisplaySetDisplayMode", ["int", ["unsigned int", "void *", "void *"]]);
    var err = $.CGDisplaySetDisplayMode(display, $.CFArrayGetValueAtIndex(modes, n), null);
    if (err) throw Error("CGDisplaySetDisplayMode failed " + err);
    return "requested " + command + " at 2480x1116 pixels. Recheck status.";
}
