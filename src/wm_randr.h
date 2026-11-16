/*
 * wm_randr.h — keep a game from resizing the whole desktop.
 *
 * A Direct3D game that cannot get the fullscreen state the EWMH way reaches
 * for the DISPLAY instead: it changes the X server's mode, and the whole
 * desktop is resized under the window manager. From the user's side that is
 * the screen shrinking and everything on it being squashed — which is exactly
 * what a Wine game going fullscreen does on a manager that does not answer it.
 *
 * The module answers it by remembering the mode the desktop started on and
 * putting it back the moment something changes it. See wm_randr.c.
 */
#ifndef GNUCHANWM_RANDR_H
#define GNUCHANWM_RANDR_H

#include "wm_module.h"

/* The monitor under a point, in root coordinates. Returns 1 and fills the
   rectangle when RandR knows about a monitor there, and 0 with the whole
   screen when it does not (no RandR, or before the first monitor query). */
int wm_randr_monitor_at(WmCore *core, int x, int y,
                        int *mx, int *my, int *mw, int *mh);

/* The published workarea restricted to the monitor under a point. A window on
   a second monitor must not be clamped to the first one's bar or to the
   virtual screen's far edge; this is the one computation placement, maximise
   and fullscreen share. */
void wm_randr_workarea_at(WmCore *core, int x, int y,
                          int *wx, int *wy, int *ww, int *wh);

extern const WmModule wm_randr_module;

#endif /* GNUCHANWM_RANDR_H */
