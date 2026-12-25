// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#ifdef __cplusplus
class IOService;
extern "C" {
// The caller has loaded IOHIDFamily and supplies its IOHIDResource service.
int nx_touch_mouse_start(IOService *resource);
#endif

// One complete GT9916 scan, in portrait sensor units. Only count==0 means a
// genuine lift. A bad read must cancel the gesture instead of emulating lift.
int nx_touch_mouse_update(unsigned count, int x, int y, unsigned id);
void nx_touch_mouse_cancel(void);

#ifdef __cplusplus
}
#endif
