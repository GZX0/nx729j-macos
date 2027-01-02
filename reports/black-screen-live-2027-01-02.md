# NX729J integrity-fixed live black-screen check

## Observation

- Kernel `Darwin 25.5.0`, boot time reported by the live session at 10:09 UTC.
- `IOConsoleLocked=Yes` and `CGSessionScreenIsLocked=Yes`.
- The lock timestamp is the boot time, so this was an immediate post-boot lock state rather than an idle timeout.
- `AppleARMBacklight` is active. `brightness=1804`, `NXPanelDBV=1920`, and `backlight-control=Yes`.
- `NativeAdrenoGpu` and `AGXAccelerator` are registered.
- `WindowServer`, `loginwindow`, and `corebrightnessd` are running.
- `NativeGOPFramebuffer` is `!registered, !matched`.
- `NativeLegacyDisplay` is active and has a valid internal-panel EDID, but its `NativeDisplay` child is not registered.
- `NativeGOPPresenter` is active.
- `kern.unixnu_disp_diag` reports active DSI counters, but `mfb e1 ... fb=0`, `direct scanout ... total=0`, and `swap stats ... copy=82 blank=1 flips=0`.
- `kern.nxucsi` is offline and `usb=0` remains in the boot arguments. No USB hardware was started.

## Interpretation

The panel and backlight rails are alive. The blank screen is caused by the display publication / locked-console path. The lock state was created at boot and the framebuffer provider never became registered, so a remote brightness write or USB change cannot restore visible pixels.

## Root cause refinement

The live session reports `CGSessionScreenIsLocked=Yes` at the same second as
boot, while `/dev/console` is already `unixnu`, the Aqua session is present,
and `IOPMrootDomain` reports the user active. `kern.unixnu_aks_diag` shows
`lock_state=3`. The macOS soft-lock hook was using its default enabled value
because the boot arguments did not contain `aks-screen-lock=0`. The display
path is alive, but no frame is allowed to open the backlight gate while that
console lock is held.

The source now defaults the macOS soft-lock hook to disabled for this
automatic-login phone. An explicit `aks-screen-lock=1` remains available for
a test image, and manual Lock Screen authentication is unchanged.

## Safe next action

Do not start USB or touch QMP/retimer resources on this boot. A physical unlock attempt is useful only if the panel becomes visible. If the screen stays black, use fastboot to return to the known-good `d0eb069` image. The next development image must keep the corrected container metadata and isolate the display provider from all deferred USB code.
