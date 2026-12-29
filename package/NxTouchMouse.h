// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#ifdef __cplusplus
class IOService;
namespace nxgoodix { struct Point; }
extern "C" {
// The caller has loaded IOHIDFamily and supplies its IOHIDResource service.
int nx_touch_mouse_start(IOService *resource);
int nx_screen_attach(IOService *resource);
unsigned nx_screen_stage(void);
int nx_screen_update(const nxgoodix::Point *points, unsigned count);
void nx_screen_cancel(void);
// A checksum-valid all-up scan while blank or recovering from a failed lift.
void nx_screen_rest_release(void);
int nx_keys_attach(IOService *resource);
void nx_buttons_begin(void);
int nx_keys_sample(unsigned mask, bool valid);
#endif

// One complete GT9916 scan, in portrait sensor units. Only count==0 means a
// genuine lift. A bad read must cancel the gesture instead of emulating lift.
int nx_touch_mouse_update(unsigned count, int x, int y, unsigned id);
void nx_touch_mouse_cancel(void);

#ifdef __cplusplus
}
#endif
