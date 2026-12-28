/*
 * wm_core.c — the X connection, the atom table, and the event loop.
 *
 * This file does no window management of its own. It claims the display,
 * resolves the atoms once, initialises every registered module, then reads
 * events from the X server and hands each one to every module in turn.
 * Everything a user would call "the window manager" lives in the modules.
 *
 * The loop is not a plain XNextEvent, because two things a desktop needs are
 * not events: a clock has to move, and a settings file has to be noticed when
 * it is saved. So the core waits on the X connection with a timeout — the
 * shortest one any module asked for — and calls the modules' tick callbacks
 * whenever it wakes, whether that was an event or the timeout. A session with
 * no clock and no config still waits forever, which costs nothing.
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <unistd.h>

#include <X11/XKBlib.h>
#include <X11/Xutil.h>

#include "wm_core.h"
#include "wm_spawn.h"

/* Point this session at ONE session bus, before anything is started.
 *
 * A session that begins without DBUS_SESSION_BUS_ADDRESS makes every program
 * that needs the bus autolaunch a PRIVATE one with dbus-launch — and then two
 * programs that must talk to each other do not, because they are on different
 * buses. The screen saver is the case that matters here: it takes the
 * org.freedesktop.ScreenSaver name on ITS bus, and a browser's Inhibit goes out
 * on the browser's, so a film plays with the saver dropped over it while both
 * programs think they did the right thing.
 *
 * systemd already runs the session's bus at $XDG_RUNTIME_DIR/bus. Pointing the
 * environment at it, once, before any module starts a program, is what makes the
 * whole session one session. An environment that already names a bus is left
 * exactly as it is.
 *
 * The check is for a SOCKET and not for any file, because the path is a
 * directory in some setups and a stale address would be worse than none: a
 * program told to use a socket that is not there blocks instead of falling back
 * to its own bus. */
static void core_ensure_session_bus(void) {
    if (getenv("DBUS_SESSION_BUS_ADDRESS") != NULL) {
        return;
    }

    char path[512];
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    int path_length;
    if (runtime != NULL && runtime[0] == '/') {
        path_length = snprintf(path, sizeof(path), "%s/bus", runtime);
    } else {
        path_length = snprintf(path, sizeof(path), "/run/user/%u/bus",
                               (unsigned)getuid());
    }
    if (path_length < 0 || (size_t)path_length >= sizeof(path)) return;

    struct stat info;
    if (stat(path, &info) == 0 && S_ISSOCK(info.st_mode) &&
        info.st_uid == getuid()) {
        char address[600];
        int address_length = snprintf(address, sizeof(address), "unix:path=%s", path);
        if (address_length < 0 || (size_t)address_length >= sizeof(address)) return;
        setenv("DBUS_SESSION_BUS_ADDRESS", address, 1);
        fprintf(stderr, "gnuchanwm: session bus at %s\n", address);
        return;
    }

    /* No systemd bus socket is present — which is what a session started by
       the greeter, rather than by a login that would have made one, looks
       like. Starting a bus here with dbus-launch, and adopting its address, is
       what still gives the whole session ONE bus: the screen saver and the
       browser are BOTH children of this process, so both get the address, and
       the browser's Inhibit then reaches the saver.
     *
     * This is the fix for the fault the socket-only branch above let through.
     * With no address in the environment the two ends went to different buses:
     * the saver autolaunched a private one of its own (libdbus falls back to
     * autolaunch), and the browser — Chromium, inside Qt WebEngine — opened
     * none at all. The saver then held the ScreenSaver name on a bus nothing
     * else was on, the browser's Inhibit went nowhere, and the saver dropped
     * over a playing video while both programs believed they had done the
     * right thing. */
    FILE *launch = popen("dbus-launch --sh-syntax 2>/dev/null", "r");
    if (launch == NULL) {
        return;
    }
    char line[1024];
    while (fgets(line, sizeof(line), launch) != NULL) {
        const char *key = "DBUS_SESSION_BUS_ADDRESS=";
        char *at = strstr(line, key);
        if (at == NULL) {
            continue;
        }
        char *value = at + strlen(key);
        char *quote = strchr(value, '\'');
        if (quote != NULL) {
            value = quote + 1;
            char *stop = strchr(value, '\'');
            if (stop != NULL) {
                *stop = '\0';
            }
        } else {
            char *stop = value;
            while (*stop != '\0' && *stop != '\n') {
                stop++;
            }
            *stop = '\0';
        }
        if (value[0] != '\0') {
            setenv("DBUS_SESSION_BUS_ADDRESS", value, 1);
            fprintf(stderr, "gnuchanwm: session bus at %s\n", value);
        }
        break;
    }
    pclose(launch);
}

Atom wm_atom(WmCore *core, const char *name) {
    return XInternAtom(core->display, name, False);
}

int wm_state_set_atom(WmCore *core, Window window, Atom state, int on) {
    if (!core || !core->display || window == None || state == None) {
        return -1;
    }

    Atom *states = NULL;
    size_t count = 0;
    size_t capacity = 0;
    long offset = 0;
    unsigned long bytes_after = 0;

    do {
        Atom actual_type = None;
        int actual_format = 0;
        unsigned long nitems = 0;
        unsigned char *data = NULL;
        int status = XGetWindowProperty(core->display, window,
                                       core->net_wm_state, offset, 1024,
                                       False, XA_ATOM, &actual_type,
                                       &actual_format, &nitems, &bytes_after,
                                       &data);
        if (status != Success ||
            (actual_type != None &&
             (actual_type != XA_ATOM || actual_format != 32)) ||
            (bytes_after > 0 && nitems == 0)) {
            fprintf(stderr,
                    "gnuchanwm: cannot read _NET_WM_STATE for window 0x%lx\n",
                    (unsigned long)window);
            if (data) {
                XFree(data);
            }
            free(states);
            return -1;
        }

        if (nitems > 0 && actual_type == XA_ATOM) {
            size_t needed = count + (size_t)nitems;
            if (needed < count || needed > SIZE_MAX / sizeof(*states)) {
                fprintf(stderr,
                        "gnuchanwm: _NET_WM_STATE is too large for window "
                        "0x%lx\n", (unsigned long)window);
                if (data) {
                    XFree(data);
                }
                free(states);
                return -1;
            }
            if (needed > capacity) {
                size_t grown = capacity ? capacity : 16;
                while (grown < needed) {
                    if (grown > SIZE_MAX / 2) {
                        grown = needed;
                        break;
                    }
                    grown *= 2;
                }
                Atom *replacement =
                    realloc(states, grown * sizeof(*states));
                if (!replacement) {
                    fprintf(stderr,
                            "gnuchanwm: cannot allocate _NET_WM_STATE for "
                            "window 0x%lx\n", (unsigned long)window);
                    if (data) {
                        XFree(data);
                    }
                    free(states);
                    return -1;
                }
                states = replacement;
                capacity = grown;
            }

            Atom *atoms = (Atom *)data;
            for (unsigned long i = 0; i < nitems; i++) {
                if (atoms[i] != state) {
                    states[count++] = atoms[i];
                }
            }
        }
        if (data) {
            XFree(data);
        }

        if (bytes_after > 0) {
            if (nitems > (unsigned long)(LONG_MAX - offset)) {
                fprintf(stderr,
                        "gnuchanwm: _NET_WM_STATE offset overflow for "
                        "window 0x%lx\n", (unsigned long)window);
                free(states);
                return -1;
            }
            offset += (long)nitems;
        }
    } while (bytes_after > 0);

    if (on) {
        if (count >= SIZE_MAX / sizeof(*states)) {
            fprintf(stderr,
                    "gnuchanwm: _NET_WM_STATE is too large for window "
                    "0x%lx\n", (unsigned long)window);
            free(states);
            return -1;
        }
        Atom *replacement = realloc(states, (count + 1) * sizeof(*states));
        if (!replacement) {
            fprintf(stderr,
                    "gnuchanwm: cannot allocate _NET_WM_STATE for window "
                    "0x%lx\n", (unsigned long)window);
            free(states);
            return -1;
        }
        states = replacement;
        states[count++] = state;
    }

    if (count > INT_MAX) {
        fprintf(stderr,
                "gnuchanwm: _NET_WM_STATE is too large for window 0x%lx\n",
                (unsigned long)window);
        free(states);
        return -1;
    }
    XChangeProperty(core->display, window, core->net_wm_state, XA_ATOM, 32,
                    PropModeReplace, (unsigned char *)states, (int)count);
    free(states);
    return 0;
}

int wm_state_has_atom(WmCore *core, Window window, Atom state, int *present) {
    if (!core || !core->display || window == None || state == None ||
        !present) {
        return -1;
    }

    *present = 0;
    long offset = 0;
    unsigned long bytes_after = 0;
    do {
        Atom actual_type = None;
        int actual_format = 0;
        unsigned long nitems = 0;
        unsigned char *data = NULL;
        int status = XGetWindowProperty(core->display, window,
                                        core->net_wm_state, offset, 1024,
                                        False, XA_ATOM, &actual_type,
                                        &actual_format, &nitems, &bytes_after,
                                        &data);
        if (status != Success ||
            (actual_type != None &&
             (actual_type != XA_ATOM || actual_format != 32)) ||
            (bytes_after > 0 && nitems == 0)) {
            fprintf(stderr,
                    "gnuchanwm: cannot read _NET_WM_STATE for window 0x%lx\n",
                    (unsigned long)window);
            if (data) {
                XFree(data);
            }
            return -1;
        }

        if (actual_type == XA_ATOM && actual_format == 32 && data) {
            Atom *atoms = (Atom *)data;
            for (unsigned long i = 0; i < nitems; i++) {
                if (atoms[i] == state) {
                    *present = 1;
                    break;
                }
            }
        }
        if (data) {
            XFree(data);
        }
        if (*present) {
            return 0;
        }

        if (bytes_after > 0) {
            if (nitems > (unsigned long)(LONG_MAX - offset)) {
                fprintf(stderr,
                        "gnuchanwm: _NET_WM_STATE offset overflow for "
                        "window 0x%lx\n", (unsigned long)window);
                return -1;
            }
            offset += (long)nitems;
        }
    } while (bytes_after > 0);

    return 0;
}

int wm_client_supports_protocol(WmCore *core, Window window, Atom protocol) {
    if (!core || !core->display || window == None || protocol == None) {
        return 0;
    }

    Atom *protocols = NULL;
    int count = 0;
    if (!XGetWMProtocols(core->display, window, &protocols, &count)) {
        if (protocols) {
            XFree(protocols);
        }
        return 0;
    }

    int supported = 0;
    for (int i = 0; i < count; i++) {
        if (protocols[i] == protocol) {
            supported = 1;
            break;
        }
    }
    if (protocols) {
        XFree(protocols);
    }
    return supported;
}

/* Set while the substructure is being claimed, and the answer found while it
   was open.
 *
 * Xlib reports an X error asynchronously, from inside the request that caused
 * it, and XSelectInput has no return value to test — so the only way to learn
 * that another window manager already owns the display is to notice the error
 * as it arrives. The window is the test: claim_open is raised for exactly the
 * one request that can fail this way and lowered again before anything else
 * runs, so a BadAccess seen inside it is that request's and nothing else's.
 * Testing the request code instead would mean naming an X protocol constant
 * that Xlib does not expose, and a key grab refused later in the session — a
 * BadAccess of its own — must not be mistaken for this one. */
static volatile sig_atomic_t claim_open = 0;
static volatile sig_atomic_t claim_refused = 0;

/* Xlib's default reaction to any X error — a BadWindow from a window destroyed
   between two events, a BadAccess from a key another client already owns — is
   to print one line and call exit(). A window manager meets those races
   constantly, so it must not: the error is reported and the WM keeps running.
   Without this, the first lost race kills the session.
 *
 * The one error that is not survivable is BadAccess on the substructure claim:
 * it means a window manager is already running on this display, and two
 * managers fight over every map, configure and unmap until neither works. It
 * is recorded rather than acted on here, because a handler must not end the
 * process; wm_core_init() reads the flag and stops. */
static int core_x_error(Display *display, XErrorEvent *error) {
    if (error->error_code == BadAccess && claim_open) {
        claim_refused = 1;
        return 0;
    }
    /* ChangeWindowAttributes carries XSelectInput and XChangeWindowAttributes;
       the two grab requests have their own protocol request numbers. Unlike
       stale drawables, failures here can leave client input or WM gestures
       broken, so preserve their request/resource details in the log. */
    int input_request = error->request_code == 2 ||
                        error->request_code == 26 ||
                        error->request_code == 28;
    /* Common harmless races during compositor/window teardown. */
    if (error->error_code == BadWindow ||
        error->error_code == BadPixmap || error->error_code == BadDrawable ||
        error->request_code == 132 || error->request_code == 144) {
        if (input_request) {
            char text[256];
            XGetErrorText(display, error->error_code, text, sizeof(text));
            fprintf(stderr,
                    "gnuchanwm: X input request failed: %s "
                    "(request %d.%d, resource 0x%lx)\n",
                    text, error->request_code, error->minor_code,
                    (unsigned long)error->resourceid);
        }
        return 0;
    }
    char text[256];
    text[0] = '\0';
    XGetErrorText(display, error->error_code, text, sizeof(text));
    fprintf(stderr,
            "gnuchanwm: X error: %s (request %d.%d, resource 0x%lx)\n",
            text, error->request_code, error->minor_code,
            (unsigned long)error->resourceid);
    return 0;
}

int wm_register(WmCore *core, const WmModule *module) {
    if (core->modules.count >= WM_MAX_MODULES) {
        fprintf(stderr, "gnuchanwm: too many modules (max %d)\n", WM_MAX_MODULES);
        return -1;
    }
    if (!module || !module->name) {
        return -1;
    }
    core->modules.items[core->modules.count++] = module;
    return 0;
}

/* Rebuild _NET_CLIENT_LIST on the root.
 *
 * The list holds the clients, not the desktop's own frames, and once a client
 * has been reparented it is no longer a child of the root — it lives inside a
 * frame. A walk of the query tree would therefore find nothing, so the frame
 * table is what is asked: it is the only thing that still knows which windows
 * are clients. A task list or a pager is what reads this property, and an
 * empty one is a task list that shows nothing. */
static void core_publish_client_list(WmCore *core) {
    Window clients[WM_MAX_FRAMES];
    int client_count = 0;
    for (int i = 0; i < core->frame_count && i < WM_MAX_FRAMES; i++) {
        clients[client_count++] = core->frames[i].client;
    }
    XChangeProperty(core->display, core->root, core->net_client_list,
                    XA_WINDOW, 32, PropModeReplace,
                    (unsigned char *)clients, client_count);
}

/* Publish managed clients in bottom-to-top root stacking order, as required
   by EWMH. XQueryTree returns children in that order. A WM frame is the root
   child; its client is one level below it, so translate only root children
   that match a live frame and omit bars, menus and unmanaged docks. */
void core_publish_client_list_stacking(WmCore *core) {
    if (!core || !core->display || core->root == None ||
        core->net_client_list_stacking == None) {
        return;
    }

    Window root_return = None;
    Window parent_return = None;
    Window *children = NULL;
    unsigned int child_count = 0;
    if (!XQueryTree(core->display, core->root, &root_return, &parent_return,
                    &children, &child_count)) {
        return;
    }

    Window clients[WM_MAX_FRAMES];
    int client_count = 0;
    for (unsigned int child = 0; child < child_count; child++) {
        for (int i = 0; i < core->frame_count && i < WM_MAX_FRAMES; i++) {
            if (core->frames[i].frame == children[child] &&
                core->frames[i].client != None) {
                clients[client_count++] = core->frames[i].client;
                break;
            }
        }
    }
    if (children) {
        XFree(children);
    }

    XChangeProperty(core->display, core->root,
                    core->net_client_list_stacking, XA_WINDOW, 32,
                    PropModeReplace, (unsigned char *)clients, client_count);
}

/* Publish how many desktops there are and which one is current, on the root.
   Both are read by a pager or a dock; the number is a plain cardinal and the
   current one is an index into it. Called at start-up, on every switch, and
   after every reload (the number can change when the script's layout widget
   names a different range). */
void core_publish_desktops(WmCore *core) {
    long count = wm_workspace_count(core);
    long current = core->current_workspace;
    XChangeProperty(core->display, core->root, core->net_number_of_desktops,
                    XA_CARDINAL, 32, PropModeReplace,
                    (unsigned char *)&count, 1);
    XChangeProperty(core->display, core->root, core->net_current_desktop,
                    XA_CARDINAL, 32, PropModeReplace,
                    (unsigned char *)&current, 1);
}

/* Read a window's strut into `values`, preferring the partial form. Returns the
   number of cardinals read — 4 from _NET_WM_STRUT, 12 from the partial one —
   or 0 when the window reserves nothing. The partial form's extra values are
   the spans each edge covers; the first four mean the same thing in both. */
static int workarea_read_strut(WmCore *core, Window window,
                               unsigned long *values) {
    Atom actual_type = None;
    int actual_format = 0;
    unsigned long items = 0;
    unsigned long after = 0;
    unsigned char *data = NULL;

    if (XGetWindowProperty(core->display, window, core->net_wm_strut_partial,
                           0, 12, False, XA_CARDINAL, &actual_type,
                           &actual_format, &items, &after, &data) == Success &&
        data) {
        if (actual_type == XA_CARDINAL && actual_format == 32 && items >= 4) {
            int count = items > 12 ? 12 : (int)items;
            for (int i = 0; i < count; i++) {
                values[i] = ((unsigned long *)data)[i];
            }
            XFree(data);
            return count;
        }
        XFree(data);
        data = NULL;
    }

    if (XGetWindowProperty(core->display, window, core->net_wm_strut,
                           0, 4, False, XA_CARDINAL, &actual_type,
                           &actual_format, &items, &after, &data) == Success &&
        data) {
        if (actual_type == XA_CARDINAL && actual_format == 32 && items >= 4) {
            for (int i = 0; i < 4; i++) {
                values[i] = ((unsigned long *)data)[i];
            }
            XFree(data);
            return 4;
        }
        XFree(data);
    }
    return 0;
}

/* The widest strip every viewable root child reserves on each edge. A dock is
   usually an override-redirect or unmanaged window, so this walks the root's
   children rather than the frame table: the frame table does not hold the very
   windows whose struts matter. */
static void workarea_struts(WmCore *core, int *left, int *right,
                            int *top, int *bottom) {
    *left = 0;
    *right = 0;
    *top = 0;
    *bottom = 0;

    Window root_return = None;
    Window parent_return = None;
    Window *children = NULL;
    unsigned int count = 0;
    if (!XQueryTree(core->display, core->root, &root_return, &parent_return,
                    &children, &count)) {
        return;
    }

    for (unsigned int i = 0; i < count; i++) {
        XWindowAttributes attributes;
        if (!XGetWindowAttributes(core->display, children[i], &attributes)) {
            continue;
        }
        if (attributes.map_state != IsViewable) {
            continue;
        }

        unsigned long values[12] = { 0 };
        if (workarea_read_strut(core, children[i], values) < 4) {
            continue;
        }
        if (values[0] > (unsigned long)*left) {
            *left = (int)values[0];
        }
        if (values[1] > (unsigned long)*right) {
            *right = (int)values[1];
        }
        if (values[2] > (unsigned long)*top) {
            *top = (int)values[2];
        }
        if (values[3] > (unsigned long)*bottom) {
            *bottom = (int)values[3];
        }
    }
    if (children) {
        XFree(children);
    }
}

void core_publish_workarea(WmCore *core) {
    int screen_width = core->width > 1
                           ? core->width
                           : DisplayWidth(core->display, core->screen);
    int screen_height = core->height > 1
                            ? core->height
                            : DisplayHeight(core->display, core->screen);

    int x = 0;
    int y = 0;
    int width = screen_width;
    int height = screen_height;
    wm_config_workarea(&core->config, screen_width, screen_height,
                       &x, &y, &width, &height);

    int strut_left = 0;
    int strut_right = 0;
    int strut_top = 0;
    int strut_bottom = 0;
    workarea_struts(core, &strut_left, &strut_right,
                    &strut_top, &strut_bottom);

    int left_edge = x > strut_left ? x : strut_left;
    int top_edge = y > strut_top ? y : strut_top;
    int right_edge = x + width;
    if (screen_width - strut_right < right_edge) {
        right_edge = screen_width - strut_right;
    }
    int bottom_edge = y + height;
    if (screen_height - strut_bottom < bottom_edge) {
        bottom_edge = screen_height - strut_bottom;
    }

    /* A dock that reserves the whole screen would leave a negative workarea;
       one pixel is the least that still gives a window a place to be. */
    if (right_edge <= left_edge) {
        right_edge = left_edge + 1;
    }
    if (bottom_edge <= top_edge) {
        bottom_edge = top_edge + 1;
    }
    if (left_edge < 0) {
        left_edge = 0;
    }
    if (top_edge < 0) {
        top_edge = 0;
    }
    if (right_edge > screen_width) {
        right_edge = screen_width;
    }
    if (bottom_edge > screen_height) {
        bottom_edge = screen_height;
    }
    if (right_edge <= left_edge) {
        right_edge = left_edge + 1;
    }
    if (bottom_edge <= top_edge) {
        bottom_edge = top_edge + 1;
    }

    int new_x = left_edge;
    int new_y = top_edge;
    int new_width = right_edge - left_edge;
    int new_height = bottom_edge - top_edge;

    /* Publishing the same rectangle again is common: every Map/Unmap/Destroy
       reaches here, and so do strut property changes that did not move anything.
       Skipping the write avoids pointless property churn and, on busy clients
       like Steam, keeps the event loop from spending its time restating a fact
       nobody changed. */
    if (core->workarea_x == new_x && core->workarea_y == new_y &&
        core->workarea_width == new_width &&
        core->workarea_height == new_height) {
        return;
    }

    core->workarea_x = new_x;
    core->workarea_y = new_y;
    core->workarea_width = new_width;
    core->workarea_height = new_height;

    int desktops = wm_workspace_count(core);
    if (desktops < 1) {
        desktops = 1;
    }
    long *values = calloc((size_t)desktops * 4, sizeof(long));
    if (!values) {
        return;
    }
    for (int i = 0; i < desktops; i++) {
        values[i * 4 + 0] = core->workarea_x;
        values[i * 4 + 1] = core->workarea_y;
        values[i * 4 + 2] = core->workarea_width;
        values[i * 4 + 3] = core->workarea_height;
    }
    XChangeProperty(core->display, core->root, core->net_workarea,
                    XA_CARDINAL, 32, PropModeReplace,
                    (unsigned char *)values, desktops * 4);
    free(values);
}

static void core_publish_supported(WmCore *core) {
    Atom supported[] = {
        core->net_supported,
        core->net_supporting_wm_check,
        core->net_wm_name,
        core->net_active_window,
        core->net_close_window,
        core->net_client_list,
        core->net_client_list_stacking,
        core->net_wm_window_type,
        core->net_frame_extents,
        core->net_request_frame_extents,
        /* _NET_WM_STATE and the individual members implemented by this
           manager. A client checks the state atom as well as the property
           before sending a request. */
        core->net_wm_state,
        core->net_wm_state_fullscreen,
        core->net_wm_state_modal,
        core->net_wm_state_focused,
        core->net_wm_state_demands_attention,
        /* The desktop set, so a pager or dock knows the manager answers
           _NET_CURRENT_DESKTOP and _NET_WM_DESKTOP. */
        core->net_current_desktop,
        core->net_number_of_desktops,
        core->net_wm_desktop,
        /* The workarea a dock reads to place itself, and the two strut
           properties this manager reads from it. All three are advertised
           together: a dock that sees _NET_WORKAREA but not the struts would
           place itself over the bar, and one that sees the struts but not the
           workarea would reserve space nobody publishes. */
        core->net_workarea,
        core->net_wm_strut,
        core->net_wm_strut_partial,
    };
    XChangeProperty(core->display, core->root, core->net_supported,
                    XA_ATOM, 32, PropModeReplace,
                    (unsigned char *)supported,
                    (int)(sizeof(supported) / sizeof(supported[0])));
}

/* Advertise ourselves through _NET_SUPPORTING_WM_CHECK: a small window that
   names us, with the same property on the root pointing at it. This is how a
   desktop environment tells "a window manager is running" from "there is
   none". */
static Window core_create_check_window(WmCore *core) {
    Window check = XCreateSimpleWindow(core->display, core->root,
                                       0, 0, 1, 1, 0, 0, 0);
    const char *name = "GnuChanWM";
    XChangeProperty(core->display, check, core->net_supporting_wm_check,
                    XA_WINDOW, 32, PropModeReplace,
                    (unsigned char *)&check, 1);
    XChangeProperty(core->display, check, core->net_wm_name,
                    core->utf8_string, 8, PropModeReplace,
                    (const unsigned char *)name, (int)strlen(name));
    XChangeProperty(core->display, core->root, core->net_supporting_wm_check,
                    XA_WINDOW, 32, PropModeReplace,
                    (unsigned char *)&check, 1);
    return check;
}

/* Keep the X connection out of every program this session starts.
 *
 * Xlib opens the server's socket without close-on-exec set, so a forked child
 * inherits the descriptor and, once it has exec'd, holds the connection open
 * for as long as it runs. That is not one leaked descriptor: the X server ties
 * a client — and everything the client has claimed, the substructure redirect
 * a window manager holds among it — to the connection, and the connection
 * stays alive while any process has the descriptor. A window manager that
 * exits while a program it started is still running therefore leaves the
 * redirect claimed by a client that no longer exists, and the next session's
 * window manager is refused with BadAccess and quits at once. From the user's
 * side that is a session that starts, goes black and lands back on the login
 * screen — once per attempt. Setting the flag once, here, is what makes the
 * connection end when this process does. */
static void core_close_display_on_exec(WmCore *core) {
    int fd = ConnectionNumber(core->display);
    int flags = fcntl(fd, F_GETFD);
    if (flags < 0) {
        return;
    }
    fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}

int wm_core_init(WmCore *core) {
    memset(core, 0, sizeof(*core));

    /* Before anything this session will start: give it one bus to share. */
    core_ensure_session_bus();

    core->display = XOpenDisplay(NULL);
    if (!core->display) {
        fprintf(stderr, "gnuchanwm: cannot open the X display. Is DISPLAY set?\n");
        return -1;
    }

    /* DETECTABLE AUTO-REPEAT, asked for once and for the whole session.
     *
     * By default the server reports a key that is held down as a stream of
     * RELEASE and PRESS pairs — the release half is the repeat. Every handler
     * that watches a key's release then has to guess which releases are real,
     * and the switcher gets that guess wrong: it reads a repeat as the hand
     * letting go and commits, so a key held for a moment opens and closes the
     * switcher over and over.
     *
     * With this on, a held key reports ONLY presses and the release that
     * arrives is the one the hand made. The guess disappears rather than being
     * made more carefully, which is the whole point — and the arrow keys stop
     * being reordered, because nothing is peeking at the queue to tell a repeat
     * apart any more.
     *
     * A server without XKB answers no and leaves the old behaviour in place;
     * the handlers keep their own fallback for that case. */
    Bool detectable = False;
    XkbSetDetectableAutoRepeat(core->display, True, &detectable);

    core->screen = DefaultScreen(core->display);
    core->root = RootWindow(core->display, core->screen);
    core_close_display_on_exec(core);
    core->running = 1;
    core->width = DisplayWidth(core->display, core->screen);
    core->height = DisplayHeight(core->display, core->screen);
    core->desktop_width = core->width;
    core->desktop_height = core->height;

    /* The palette and the font are the desktop's whole appearance, and the
       one graphics context is what every module draws with. They are made
       here, once, before any module can ask for them. */
    if (wm_style_load(&core->style, core->display, core->screen) != 0) {
        fprintf(stderr, "gnuchanwm: cannot resolve the desktop style\n");
        XCloseDisplay(core->display);
        core->display = NULL;
        return -1;
    }
    core->gc = XCreateGC(core->display, core->root, 0, NULL);
    if (core->gc == NULL) {
        fprintf(stderr, "gnuchanwm: cannot create a graphics context\n");
        XCloseDisplay(core->display);
        core->display = NULL;
        return -1;
    }

    /* Installed before any request that can fail: from here on an X error is
       a line in the log and nothing more. */
    XSetErrorHandler(core_x_error);

    core->net_supported = wm_atom(core, "_NET_SUPPORTED");
    core->net_supporting_wm_check = wm_atom(core, "_NET_SUPPORTING_WM_CHECK");
    core->net_wm_name = wm_atom(core, "_NET_WM_NAME");
    core->net_active_window = wm_atom(core, "_NET_ACTIVE_WINDOW");
    core->net_close_window = wm_atom(core, "_NET_CLOSE_WINDOW");
    core->net_client_list = wm_atom(core, "_NET_CLIENT_LIST");
    core->net_client_list_stacking =
        wm_atom(core, "_NET_CLIENT_LIST_STACKING");
    core->net_wm_window_type = wm_atom(core, "_NET_WM_WINDOW_TYPE");
    core->net_wm_window_type_dock = wm_atom(core, "_NET_WM_WINDOW_TYPE_DOCK");
    core->net_frame_extents = wm_atom(core, "_NET_FRAME_EXTENTS");
    core->net_request_frame_extents =
        wm_atom(core, "_NET_REQUEST_FRAME_EXTENTS");
    core->net_wm_state = wm_atom(core, "_NET_WM_STATE");
    core->net_wm_state_fullscreen =
        wm_atom(core, "_NET_WM_STATE_FULLSCREEN");
    core->net_wm_state_modal = wm_atom(core, "_NET_WM_STATE_MODAL");
    core->net_wm_state_focused =
        wm_atom(core, "_NET_WM_STATE_FOCUSED");
    core->net_wm_state_demands_attention =
        wm_atom(core, "_NET_WM_STATE_DEMANDS_ATTENTION");
    core->net_workarea = wm_atom(core, "_NET_WORKAREA");
    core->net_wm_strut = wm_atom(core, "_NET_WM_STRUT");
    core->net_wm_strut_partial = wm_atom(core, "_NET_WM_STRUT_PARTIAL");
    core->net_current_desktop = wm_atom(core, "_NET_CURRENT_DESKTOP");
    core->net_number_of_desktops = wm_atom(core, "_NET_NUMBER_OF_DESKTOPS");
    core->net_wm_desktop = wm_atom(core, "_NET_WM_DESKTOP");
    core->wm_state = wm_atom(core, "WM_STATE");
    core->wm_change_state = wm_atom(core, "WM_CHANGE_STATE");
    core->wm_protocols = wm_atom(core, "WM_PROTOCOLS");
    core->wm_delete_window = wm_atom(core, "WM_DELETE_WINDOW");
    core->wm_take_focus = wm_atom(core, "WM_TAKE_FOCUS");  /* CRITICAL FOR WINE */
    core->utf8_string = wm_atom(core, "UTF8_STRING");

    /* Claim the substructure: from now on the X server routes every map,
       configure and unmap of a top-level window through us.
     *
     * Selecting it is also how we tell that another WM is not already running.
     * The server answers with BadAccess and redirects nothing, and because the
     * reply is asynchronous there is no return value to test: the error
     * handler above records it in claim_refused as it arrives, and XSync()
     * is what forces that answer to have come back before the flag is read.
     * Without this test a second WM would start, find no windows to manage,
     * and fight the first one for every event — which is worse than not
     * starting, because it looks like a working session that drops windows. */
    claim_refused = 0;
    claim_open = 1;
    XSelectInput(core->display, core->root, WM_EVENT_MASK);
    XSync(core->display, False);
    claim_open = 0;

    if (claim_refused) {
        fprintf(stderr,
                "gnuchanwm: another window manager already owns this display; "
                "not starting a second one.\n");
        XCloseDisplay(core->display);
        core->display = NULL;
        return -1;
    }

    core->check_window = core_create_check_window(core);
    core_publish_supported(core);
    core_publish_client_list(core);
    core_publish_client_list_stacking(core);
    /* How many desktops there are, and which is current, published before
       anything can be placed on one. A dock reads these to decide which
       workspace to show. */
    core_publish_desktops(core);
    core_publish_workarea(core);

    return 0;
}

/* Run every module's init, in the order they were registered. This is a step
   of its own because the core has to exist before a module can be registered
   on it, and a module's init needs the display that wm_core_init() opened —
   so the two cannot be the same call. */
int wm_core_start(WmCore *core) {
    for (int i = 0; i < core->modules.count; i++) {
        const WmModule *module = core->modules.items[i];
        /* Include the module whose init is being attempted: it may have made
           partial resources before reporting failure, and its cleanup owns
           releasing those alongside the modules that already started. */
        core->initialized_module_count = i + 1;
        if (module->init && module->init(core) != 0) {
            fprintf(stderr, "gnuchanwm: module '%s' failed to start\n", module->name);
            return -1;
        }
    }
    core_publish_client_list(core);
    core_publish_client_list_stacking(core);
    fprintf(stderr, "gnuchanwm: running with %d module(s)\n", core->modules.count);
    return 0;
}

/* The shortest interval any module asked for, in milliseconds, or -1 when no
   module wants time. The caller waits that long before giving up on the
   display, which is what lets a clock move on an idle session. */
static int core_tick_interval(WmCore *core) {
    int shortest = -1;
    for (int i = 0; i < core->modules.count; i++) {
        const WmModule *module = core->modules.items[i];
        if (!module->tick || module->interval_ms <= 0) {
            continue;
        }
        int interval = module->interval_ms;
        if (interval > WM_MAX_TICK_MS) {
            interval = WM_MAX_TICK_MS;
        }
        if (shortest < 0 || interval < shortest) {
            shortest = interval;
        }
    }
    return shortest;
}

static void core_call_ticks(WmCore *core) {
    for (int i = 0; i < core->modules.count; i++) {
        const WmModule *module = core->modules.items[i];
        if (module->tick) {
            module->tick(core);
        }
    }
}

static int core_debug_enabled(void) {
    const char *value = getenv("GNUCHANWM_DEBUG");
    return value && value[0] && strcmp(value, "0") != 0;
}

/* One opt-in event trace keeps the default session quiet. The caller can set
   GNUCHANWM_DEBUG=1 before starting the WM to inspect routing and geometry. */
static void core_debug_event(const XEvent *event) {
    if (!core_debug_enabled()) return;

    Window window = None;
    int x = 0, y = 0, width = 0, height = 0;
    unsigned int state = 0;
    unsigned long detail = 0;
    switch (event->type) {
    case KeyPress: case KeyRelease:
        window = event->xkey.window; x = event->xkey.x; y = event->xkey.y;
        state = event->xkey.state; detail = event->xkey.keycode;
        break;
    case ButtonPress: case ButtonRelease:
        window = event->xbutton.window; x = event->xbutton.x; y = event->xbutton.y;
        state = event->xbutton.state; detail = event->xbutton.button;
        break;
    case MotionNotify:
        window = event->xmotion.window; x = event->xmotion.x; y = event->xmotion.y;
        state = event->xmotion.state;
        break;
    case EnterNotify: case LeaveNotify:
        window = event->xcrossing.window; x = event->xcrossing.x; y = event->xcrossing.y;
        state = event->xcrossing.state; detail = event->xcrossing.mode;
        break;
    case ConfigureRequest:
        window = event->xconfigurerequest.window; x = event->xconfigurerequest.x;
        y = event->xconfigurerequest.y; width = event->xconfigurerequest.width;
        height = event->xconfigurerequest.height;
        detail = event->xconfigurerequest.value_mask;
        break;
    case ConfigureNotify:
        window = event->xconfigure.window; x = event->xconfigure.x;
        y = event->xconfigure.y; width = event->xconfigure.width;
        height = event->xconfigure.height;
        break;
    case FocusIn: case FocusOut:
        window = event->xfocus.window; detail = event->xfocus.mode;
        break;
    case MapRequest: window = event->xmaprequest.window; break;
    case MapNotify: window = event->xmap.window; break;
    case UnmapNotify: window = event->xunmap.window; break;
    case DestroyNotify: window = event->xdestroywindow.window; break;
    case PropertyNotify: window = event->xproperty.window; detail = event->xproperty.atom; break;
    case ClientMessage: window = event->xclient.window; detail = event->xclient.message_type; break;
    case CreateNotify: window = event->xcreatewindow.window; break;
    case ReparentNotify: window = event->xreparent.window; break;
    default: break;
    }
    fprintf(stderr, "gnuchanwm: debug event=%d window=0x%lx detail=%lu "
                    "state=0x%x xy=%d,%d size=%dx%d\n",
            event->type, (unsigned long)window, detail, state, x, y, width, height);
}

static void core_dispatch(WmCore *core, XEvent *event) {
    core_debug_event(event);
    /* Remember when the user last did something. _NET_ACTIVE_WINDOW requests
       carry the timestamp of the event that caused them, and comparing the two
       is what tells a dock click (new) from a program raising itself (old). */
    switch (event->type) {
    case KeyPress:
        core->last_user_time = event->xkey.time;
        break;
    case ButtonPress:
    case ButtonRelease:
        core->last_user_time = event->xbutton.time;
        break;
    case MotionNotify:
        core->last_user_time = event->xmotion.time;
        break;
    case EnterNotify:
    case LeaveNotify:
        core->last_user_time = event->xcrossing.time;
        break;
    default:
        break;
    }

    for (int i = 0; i < core->modules.count; i++) {
        const WmModule *module = core->modules.items[i];
        if (module->event) {
            module->event(core, event);
        }
    }

    /* A window that was just mapped, unmapped or destroyed changes the client
       list. It is republished AFTER the modules have handled the event, not
       before: the frame table is what the list is built from, and it is the
       manage module that adds a frame on MapNotify and removes one on
       UnmapNotify/DestroyNotify. Publishing first would put a window that is
       already gone in the list (and leave the new one out) until some later
       event happened to correct it. */
    if (event->type == MapNotify || event->type == UnmapNotify ||
        event->type == DestroyNotify) {
        core_publish_client_list(core);
        core_publish_client_list_stacking(core);
        /* Recomputing the workarea means walking every root child and reading
           strut properties: expensive, and on a busy client (Steam, or a game
           creating helper windows) it blocks the event loop long enough to look
           like a freeze. A dock that changes the reserved space does so by
           setting or clearing its strut, which arrives as PropertyNotify below;
           so ordinary map/unmap/destroy traffic does not force a full scan. */
    }

    /* A strut is a property, and a dock is free to change it after it has been
       mapped: a panel that grows when its tray fills is the usual case. */
    if (event->type == PropertyNotify &&
        (event->xproperty.atom == core->net_wm_strut ||
         event->xproperty.atom == core->net_wm_strut_partial)) {
        core_publish_workarea(core);
    }
}

/* Read and dispatch exactly one event, after waiting for the modules that
   asked for time.
 *
 * The wait is a select() on the X connection rather than a blocking
 * XNextEvent, and the difference is the whole reason this is not one line: a
 * clock that only moved when a window was clicked would not be a clock. The
 * callbacks run after the wait, not before, so an event that arrives while
 * the display is quiet is dispatched as soon as it does rather than after the
 * next tick.
 *
 * A signal interrupts the wait — that is how the loop is asked to stop — and
 * the interrupted wait ends the step: the flag the handler set is read by the
 * caller, which is what lets the session close its display cleanly rather than
 * mid-tick. Every other failure of the wait ends it too, for the same reason a
 * failure is not a reason to ask again: a loop that retried would be a loop
 * that spins. */
void wm_core_step(WmCore *core) {
    int interval = core_tick_interval(core);

    /* Collect any program this session started that has since finished, so it
       does not sit in the process table as a zombie. Cheap when nothing has
       exited, and the loop runs often, so a child is collected within a step
       or two of ending. */
    wm_spawn_reap();

    int fd = ConnectionNumber(core->display);

    while (XPending(core->display) == 0) {
        /* The set and the timeout are built again on every pass, because
           select() writes to both of them: it clears the bit of every
           descriptor that was not ready and leaves whatever time it did not
           use in the timeout. Waiting again with what it left behind would ask
           about no descriptor at all, so the wait would return at once — and
           every later pass would be a pass of a loop that never blocks. An
           idle session would then spin one core of the machine for as long as
           nothing happened, which is what made a still desktop crawl. */
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(fd, &readable);

        struct timeval timeout;
        struct timeval *wait = NULL;
        if (interval >= 0) {
            timeout.tv_sec = interval / 1000;
            timeout.tv_usec = (interval % 1000) * 1000;
            wait = &timeout;
        }

        int ready = select(fd + 1, &readable, NULL, NULL, wait);
        if (ready > 0) {
            break;
        }
        if (ready < 0) {
            /* A signal interrupting the wait is how the loop is asked to
               stop, and any other failure is not something to wait on again:
               either way the wait ends and the loop goes back to reading the
               display instead of asking about it in a spin. */
            break;
        }
        /* The display was quiet for as long as the shortest interval allowed:
           this is the tick. */
        core_call_ticks(core);
        if (!core->running) {
            return;
        }
    }

    if (XPending(core->display) == 0) {
        return;
    }

    XEvent event;
    XNextEvent(core->display, &event);
    core_dispatch(core, &event);
}

void wm_core_run(WmCore *core) {
    while (core->running) {
        wm_core_step(core);
    }
}

void wm_core_shutdown(WmCore *core) {
    for (int i = core->initialized_module_count - 1; i >= 0; i--) {
        const WmModule *module = core->modules.items[i];
        if (module->cleanup) {
            module->cleanup(core);
        }
    }
    if (core->display) {
        if (core->gc != NULL) {
            XFreeGC(core->display, core->gc);
            core->gc = NULL;
        }
        if (core->check_window != None) {
            XDestroyWindow(core->display, core->check_window);
            core->check_window = None;
        }
        wm_style_free(&core->style, core->display);
        XCloseDisplay(core->display);
        core->display = NULL;
    }
}
