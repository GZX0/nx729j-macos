// Exercise the JXA entry point in a sandbox without a window server or Apple events.
"use strict";
const assert = require("node:assert/strict");
const vm = require("node:vm");
const fs = require("node:fs");
const path = require("node:path");
const source = fs.readFileSync(path.resolve(__dirname, "../scripts/nx729j-power-menu.js"), "utf8");

function exercise(options = {}) {
    const prompts = [], sent = [];
    let checks = 0;
    const app = {
        activate() {},
        doShellScript(command) {
            if (command === "/usr/sbin/sysctl -n kern.nxholds") return options.serial || "65";
            for (const field of ["IOConsoleLocked", "IOConsoleUsers", "kCGSSessionOnConsoleKey",
                                 "kCGSessionLoginDoneKey", "kCGSSessionUserIDKey", "/dev/console"]) {
                assert(command.includes(field));
            }
            ++checks;
            if (options.lockedAt === checks) throw Error("locked");
            const samples = options.stalled ? 604 : (604 + checks * 6);
            const errors = options.newErrorAt === checks ? 3 : options.readerr || 0;
            return ["touch", "keys st=5 samples=" + samples + " reports=16 readerr=" + errors + " err=" + (options.err || 0),
                    "display off=0 validated=12 copy=12 blank=" + (options.blankAt === checks ? 2 : 1) +
                    " retired=12 transfers=12 err=0", "power down=2 up=2 sleep_taps=1"].join("\r");
        },
        displayDialog(_, args) {
            assert.equal(args.defaultButton, "取消");
            assert.equal(args.cancelButton, "取消");
            assert.equal(args.givingUpAfter, 12);
            prompts.push(args.buttons);
            const choice = (options.choices || [2, 1])[prompts.length - 1];
            return {buttonReturned: args.buttons[choice], gaveUp: options.timeoutAt === prompts.length};
        }
    };
    const descriptor = {
        descriptorWithBundleIdentifier(id) { assert.equal(id, "com.apple.loginwindow"); return id; },
        appleEventWithEventClassEventIDTargetDescriptorReturnIDTransactionID(cls, event, id, reply, txn) {
            assert.equal(cls, 0x61657674);
            assert.equal(id, "com.apple.loginwindow");
            assert.equal(reply, -1);
            assert.equal(txn, 0);
            return {sendEventWithOptionsTimeoutError(mode, timeout) {
                assert.equal(mode, 1);
                assert.equal(timeout, 2);
                sent.push(event);
            }};
        }
    };
    const ctx = vm.createContext({
        Application: {currentApplication: () => app}, ObjC: {import() {}},
        $: {NSAppleEventDescriptor: descriptor, NSThread: {sleepForTimeInterval(s) { assert.equal(s, 0.06); }}}, Ref: () => []
    });
    vm.runInContext(source, ctx);
    if (options.lockedAt) assert.throws(() => ctx.run(["65"]), /locked/);
    else if (options.reject) assert.throws(() => ctx.run(["65"]), /keys unavailable|key sample changed/);
    else ctx.run(options.args || ["65"]);
    assert.equal(prompts.length, options.prompts === undefined ? 2 : options.prompts);
    assert.deepEqual(sent, options.sent || []);
}
exercise({args: ["05"], prompts: 0});
exercise({serial: "0", prompts: 0});
exercise({lockedAt: 1, prompts: 0});
exercise({lockedAt: 2, prompts: 1});
exercise({lockedAt: 3});
exercise({blankAt: 2, prompts: 1});
exercise({blankAt: 3});
exercise({choices: [0], prompts: 1});
exercise({choices: [1, 0]});
exercise({timeoutAt: 1, prompts: 1});
exercise({timeoutAt: 2});
exercise({choices: [1, 1], sent: [0x72727374]});
exercise({sent: [0x7273646e]});
for (const err of [1, 2]) {
    exercise({readerr: 2, err, choices: [0], prompts: 1});
    exercise({readerr: 2, err, choices: [1, 1], sent: [0x72727374]});
    exercise({readerr: 2, err, timeoutAt: 1, prompts: 1});
    exercise({readerr: 2, err, serial: "0", prompts: 0});
    exercise({readerr: 2, err, stalled: true, reject: true, prompts: 0});
    exercise({readerr: 2, err, lockedAt: 2, prompts: 0});
    exercise({readerr: 2, err, lockedAt: 4, prompts: 1});
    exercise({readerr: 2, err, lockedAt: 6});
    for (const at of [2, 4, 6]) {
        exercise({readerr: 2, err, newErrorAt: at, reject: true, prompts: at/2 - 1});
        exercise({readerr: 2, err, blankAt: at, reject: true, prompts: at/2 - 1});
    }
    exercise({readerr: 0, err, reject: true, prompts: 0});
}
for (const err of [-1, 3, -536870212]) exercise({readerr: 2, err, reject: true, prompts: 0});
exercise({readerr: 4294967296, err: 2, reject: true, prompts: 0});
