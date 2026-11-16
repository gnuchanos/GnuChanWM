/*
 * wm_randr.c — keep the desktop geometry in sync with RandR changes.
 *
 * A resolution selected by the user must remain selected. The WM updates its
 * own screen geometry when RandR changes rather than restoring the mode that
 * happened to be active at session startup.
 */
#include <X11/Xlib.h>
#include <X11/extensions/Xrandr.h>

#include "wm_core.h"
#include "wm_frame.h"
#include "wm_randr.h"

static int randr_event_base = 0;
static int randr_ok = 0;

static void randr_update_desktop_size(WmCore *core) {
    XWindowAttributes attributes;
    if (!XGetWindowAttributes(core->display, core->root, &attributes)) {
        return;
    }

    core->width = attributes.width;
    core->height = attributes.height;
    core->desktop_width = attributes.width;
    core->desktop_height = attributes.height;
}

static void randr_current_crtc_size(WmCore *core, int *width, int *height) {
    *width = 0;
    *height = 0;

    XRRScreenResources *resources =
        XRRGetScreenResources(core->display, core->root);
    if (!resources) {
        return;
    }

    for (int i = 0; i < resources->ncrtc; i++) {
        XRRCrtcInfo *info = XRRGetCrtcInfo(core->display, resources,
                                           resources->crtcs[i]);
        if (!info) {
            continue;
        }

        /* The mode dimensions are unrotated. CRTC geometry is the size the
           desktop actually occupies after RandR applies rotation/reflection,
           which is the size frame layout and fullscreen borders must follow. */
        if (info->mode != None && info->width > 0 && info->height > 0) {
            *width = (int)info->width;
            *height = (int)info->height;
        }

        XRRFreeCrtcInfo(info);
        if (*width > 0) {
            break;
        }
    }

    XRRFreeScreenResources(resources);
}

int wm_randr_monitor_at(WmCore *core, int x, int y,
                        int *mx, int *my, int *mw, int *mh) {
    *mx = 0;
    *my = 0;
    *mw = DisplayWidth(core->display, core->screen);
    *mh = DisplayHeight(core->display, core->screen);

    /* XRRGetMonitors is a RandR 1.5 request. Asking for it on a server without
       the extension turns a placement into an error in the log and answers
       nothing, so the screen stands in until the module has said RandR is
       usable. */
    if (!randr_ok) {
        return 0;
    }

    int count = 0;
    XRRMonitorInfo *monitors =
        XRRGetMonitors(core->display, core->root, True, &count);
    if (!monitors || count < 1) {
        if (monitors) {
            XRRFreeMonitors(monitors);
        }
        return 0;
    }

    int found = -1;
    for (int i = 0; i < count; i++) {
        if (x >= monitors[i].x && x < monitors[i].x + monitors[i].width &&
            y >= monitors[i].y && y < monitors[i].y + monitors[i].height) {
            found = i;
            break;
        }
    }

    /* A point in the gap between monitors (or outside them all) belongs to the
       nearest one: a new window opening there still needs a monitor's
       workarea, and the nearest is the one a hand would say it was on. */
    if (found < 0) {
        long long best = -1;
        for (int i = 0; i < count; i++) {
            long long centre_x = monitors[i].x + monitors[i].width / 2;
            long long centre_y = monitors[i].y + monitors[i].height / 2;
            long long dx = centre_x - x;
            long long dy = centre_y - y;
            long long distance = dx * dx + dy * dy;
            if (best < 0 || distance < best) {
                best = distance;
                found = i;
            }
        }
    }

    if (found >= 0) {
        *mx = monitors[found].x;
        *my = monitors[found].y;
        *mw = monitors[found].width;
        *mh = monitors[found].height;
    }
    XRRFreeMonitors(monitors);
    return found >= 0;
}

void wm_randr_workarea_at(WmCore *core, int x, int y,
                          int *wx, int *wy, int *ww, int *wh) {
    int area_x = core->workarea_x;
    int area_y = core->workarea_y;
    int area_width = core->workarea_width;
    int area_height = core->workarea_height;

    if (area_width < 1 || area_height < 1) {
        area_x = 0;
        area_y = 0;
        area_width = DisplayWidth(core->display, core->screen);
        area_height = DisplayHeight(core->display, core->screen);
    }

    int monitor_x = 0;
    int monitor_y = 0;
    int monitor_width = 0;
    int monitor_height = 0;
    if (!wm_randr_monitor_at(core, x, y, &monitor_x, &monitor_y,
                             &monitor_width, &monitor_height)) {
        *wx = area_x;
        *wy = area_y;
        *ww = area_width;
        *wh = area_height;
        return;
    }

    int left = area_x > monitor_x ? area_x : monitor_x;
    int top = area_y > monitor_y ? area_y : monitor_y;
    int right = area_x + area_width;
    if (monitor_x + monitor_width < right) {
        right = monitor_x + monitor_width;
    }
    int bottom = area_y + area_height;
    if (monitor_y + monitor_height < bottom) {
        bottom = monitor_y + monitor_height;
    }

    /* A dock that reserves a whole monitor leaves no intersection. Falling back
       to the monitor itself is better than a negative rectangle: the window
       still has somewhere to go, and the dock is the thing overlapping it. */
    if (right <= left || bottom <= top) {
        left = monitor_x;
        top = monitor_y;
        right = monitor_x + monitor_width;
        bottom = monitor_y + monitor_height;
    }

    *wx = left;
    *wy = top;
    *ww = right - left;
    *wh = bottom - top;
}

static void randr_event(WmCore *core, XEvent *event) {
    if (!randr_ok) {
        return;
    }

    int type = event->type - randr_event_base;
    if (type == RRScreenChangeNotify) {
        XRRUpdateConfiguration(event);
    }

    if (type == RRScreenChangeNotify || type == RRNotify) {
        int old_width = core->width;
        int old_height = core->height;
        randr_update_desktop_size(core);

        /* A game changing the mode can generate a burst of RandR notifications.
           Walking every root child for struts and rewriting properties on each
           one stalls the server long enough to look like a freeze, so the
           expensive work runs only when the desktop geometry actually changed. */
        if (core->width != old_width || core->height != old_height) {
            core_publish_workarea(core);
        }

        int width = 0;
        int height = 0;
        randr_current_crtc_size(core, &width, &height);
        if (width > 1 && height > 1) {
            wm_frame_set_fullscreen_size(core, width, height);
        }
        return;
    }

    if (event->type == ConfigureNotify &&
        event->xconfigure.window == core->root) {
        if (core->width == event->xconfigure.width &&
            core->height == event->xconfigure.height) {
            return;
        }
        core->width = event->xconfigure.width;
        core->height = event->xconfigure.height;
        core->desktop_width = event->xconfigure.width;
        core->desktop_height = event->xconfigure.height;
        core_publish_workarea(core);
    }
}

static int randr_init(WmCore *core) {
    int error_base = 0;
    int major = 0;
    int minor = 0;

    if (!XRRQueryExtension(core->display, &randr_event_base, &error_base)) {
        return 0;
    }
    if (!XRRQueryVersion(core->display, &major, &minor) ||
        !(major > 1 || (major == 1 && minor >= 2))) {
        return 0;
    }

    XRRSelectInput(core->display, core->root,
                   RRScreenChangeNotifyMask | RRCrtcChangeNotifyMask);
    randr_ok = 1;
    return 0;
}

static void randr_cleanup(WmCore *core) {
    (void)core;
    randr_ok = 0;
}

const WmModule wm_randr_module = {
    .name = "randr",
    .init = randr_init,
    .event = randr_event,
    .tick = NULL,
    .interval_ms = 0,
    .cleanup = randr_cleanup,
};
