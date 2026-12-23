/*
 * wm_frame.c — the frame a managed window lives in: the table, what a frame is
 * made of, and the changes that move or resize it.
 *
 * The shape of a frame is fixed and simple:
 *
 *     +--------------------------------------+
 *     | title          [-] [ ] [x]           |  WM_TITLE_HEIGHT
 *     +--------------------------------------+
 *     |                                      |
 *     |            the client                |  client_height
 *     |                                      |
 *     +--------------------------------------+
 *
 * The title bar is drawn on the frame itself rather than on a window of its
 * own. One window means one place to click, one exposure to answer and one
 * thing to move, and a bar that is 22 pixels tall needs nothing more.
 *
 * The client is placed at (WM_FRAME_BORDER, WM_TITLE_HEIGHT) inside the frame
 * and is never told about the bar: reparenting is what makes that work. The
 * program still believes it is a window on the root, because the X server
 * translates its coordinates, and every window manager relies on that.
 *
 * --- this file was four files' worth of work and is now four -----------------
 *
 * The frame module grew into one file doing four unrelated things, which is how
 * a change to the way a window is dragged ends up able to break the way one is
 * created. It is split along the lines the code already had:
 *
 *   wm_frame_geometry.c    where the chrome is and how large a frame is, as
 *                          arithmetic over a WmFrame — no window, no display
 *   wm_frame_draw.c        what a frame looks like: the bar, the border, the
 *                          title and the three buttons
 *   wm_frame_interact.c    what a click, a drag, a resize and an exposure do,
 *                          which is the only part that reads X events
 *   wm_frame_fullscreen.c  the two states that change what the client IS:
 *                          fullscreen, and fitted-to-the-frame
 *
 * This file keeps the rest: the frame table, the frame's name, the geometry
 * APPLIED to the windows (frame_apply and the clamps around it), the state
 * changes that only move a window, and creating and destroying a frame. The
 * helpers those files share are declared in wm_frame_internal.h.
 */
/* ============================================================================
 * !! KRITIK UYARILAR — BU IKI HATAYI BIR DAHA CIKARMA !!
 *
 * Bu iki sorun defalarca bildirildi ve ikisi de SU IKI kurala baglidir. Kodda
 * bir sey "sadelestirirken" bunlari bozma.
 *
 * (1) "WINE ILE OYUN ACINCA TITLE BAR VE BORDER GORUNMUYOR."
 *     SEBEP: client, frame'in COCUK penceresidir ve frame'i ORTER. Bir Wine
 *     fullscreen oyunu kendini root'ta sanip her karede (0,0)'a tasinir.
 *     Client (0,0)'da kalirsa frame'in baslik cubugunu ve kenarligini
 *     tamamen kapatir.
 *     KURAL: chrome (baslik + kenarlik) HER pencerede, fullscreen dahil,
 *     KORUNUR. frame_border_of() ve frame_title_of() HER ZAMAN gercek
 *     chrome'u dondurur; HICBIR yerde bu degerleri fullscreen'de sifira
 *     indirme. fullscreen bayragi chrome'u DUSURMEZ.
 *     Ayrica client, frame icinde (border, title) konumunda tutulur; onu
 *     (0,0)'a tasima.
 *
 * (2) "OYUN ACILINCA TITLE BAR DAHIL FLICKER OLUYOR / OYUN KENDI KENDINE
 *     YUKARI ASAGI OYNUYOR / PERFORMANS BITIYOR."
 *     SEBEP: oyun her karede kendi geometrisini (0,0 + ekran boyutu) yeniden
 *     dayatir. WM bunu her karede geri alirsa ikisi saniyede ~60 kez
 *     cekisir; hem titreme hem CPU yuku bundandir.
 *     KURAL: client'in KENDI move/resize'i SUNUCU tarafindan UYGULANMAMALI.
 *     Bu yuzden frame'e SubstructureRedirectMask secilir (bkz. wm_frame_create)
 *     ve gelen ConfigureRequest fullscreen pencerede wm_manage.c'de
 *     REDDEDILIR. Boylece oyun hic hareket edemez; cekisme ve titreme biter.
 *     Fullscreen pencerede client'i "geri koymak" icin frame_apply() (tam
 *     redraw) CAGRIMA — o yolu gerek birakma.
 *
 * (3) "PENCERE COZUNURLUGU SABIT KALSIN, ZORLA BOYUTLANDIRMA."
 *     Fullscreen kabinin boyutu YALNIZCA oyunun degistirdigi MOD
 *     cozunurlugunden gelir (wm_frame_set_fullscreen_size, wm_randr.c cagirir).
 *     Client'in bildirdigi ekran-boyutlu rapor kabı BUYUTMEZ.
 * ============================================================================ */
#include <stdio.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <X11/Xutil.h>
#include <unistd.h>

#include "wm_core.h"
#include "wm_desktop.h"
#include "wm_frame.h"
#include "wm_frame_geometry.h"
#include "wm_frame_internal.h"
#include "wm_randr.h"
#include "wm_workspace.h"

/* The chrome — the border, the title bar and the buttons — and the frame's
   whole size are arithmetic over a WmFrame and live in wm_frame_geometry.c.
   They were in this file and every one of them touched nothing but the frame,
   so they are asked for rather than worked out again here. */

/* --- the table ------------------------------------------------------------ */

WmFrame *wm_frame_find(WmCore *core, Window client) {
    if (client == None) {
        return NULL;
    }
    for (int i = 0; i < core->frame_count; i++) {
        if (core->frames[i].client == client) {
            return &core->frames[i];
        }
    }
    return NULL;
}

WmFrame *wm_frame_find_by_frame(WmCore *core, Window frame) {
    if (frame == None) {
        return NULL;
    }
    for (int i = 0; i < core->frame_count; i++) {
        if (core->frames[i].frame == frame) {
            return &core->frames[i];
        }
    }
    return NULL;
}

/* --- naming --------------------------------------------------------------- */

/* A window's name, from the two places one is written. _NET_WM_NAME is UTF-8
   and is what every toolkit sets today; WM_NAME is the older, Latin-1 one and
   is what a bare X program such as xterm still uses. Reading both is what
   makes the bar say "xterm" rather than "window". */
static void frame_read_name(WmCore *core, WmFrame *frame) {
    frame->name[0] = '\0';
    frame->has_name = 0;

    Atom actual_type = None;
    int actual_format = 0;
    unsigned long items = 0;
    unsigned long after = 0;
    unsigned char *data = NULL;
    Atom utf8 = wm_atom(core, "UTF8_STRING");

    if (XGetWindowProperty(core->display, frame->client, core->net_wm_name,
                           0, 1024, False, utf8, &actual_type, &actual_format,
                           &items, &after, &data) == Success) {
        if (data && actual_type == utf8 && actual_format == 8 && items > 0) {
            snprintf(frame->name, sizeof(frame->name), "%.*s", (int)items,
                     (char *)data);
            frame->has_name = frame->name[0] != '\0';
        }
        if (data) {
            XFree(data);
        }
    }

    if (!frame->has_name) {
        char *legacy = NULL;
        if (XFetchName(core->display, frame->client, &legacy) && legacy) {
            snprintf(frame->name, sizeof(frame->name), "%s", legacy);
            frame->has_name = frame->name[0] != '\0';
            XFree(legacy);
        }
    }

    if (!frame->has_name) {
        snprintf(frame->name, sizeof(frame->name), "window");
    }
}

void wm_frame_update_name(WmCore *core, WmFrame *frame) {
    char previous[sizeof(frame->name)];
    snprintf(previous, sizeof(previous), "%s", frame->name);
    frame_read_name(core, frame);
    if (strcmp(previous, frame->name) != 0) {
        wm_frame_draw(core, frame);
    }
}

/* The drawing — the title bar, the border and the buttons — lives in
   wm_frame_draw.c. It touches nothing but the frame, the style and the
   compositor, so it is kept apart from the window handling here. */

/* --- geometry, applied ---------------------------------------------------- */

/* Tell the client what it actually got. A reparenting window manager is
   required to do this: the client asked for a position and a size and the
   manager gave it a different position, and a toolkit that watches for the
   change draws nothing until it hears about it.
 *
 * A scaled window is not told anything, and that is not an omission: it was
 * never resized. Telling it a size it does not have — the frame's, smaller
 * than the client — would make a program that DOES listen resize itself to fit
 * a picture that is already being made to fit it, and the two would fight.
 * The client keeps believing it is the size it asked for, which is true.
 *
 * This is `frame_notify_configure` rather than a file-static one because
 * wm_frame_interact.c and wm_frame_fullscreen.c resize windows too, and they
 * must send the same notification `frame_apply` sends. */
void frame_notify_configure(WmCore *core, WmFrame *frame) {
    XEvent event;

    if (frame->scaled) {
        return;
    }
    memset(&event, 0, sizeof(event));
    event.xconfigure.type = ConfigureNotify;
    event.xconfigure.display = core->display;
    event.xconfigure.event = frame->client;
    event.xconfigure.window = frame->client;
    /* ICCCM ConfigureNotify reports the client's root-relative position,
       not its offset inside the reparenting frame. Wine uses this geometry to
       translate pointer coordinates. */
    event.xconfigure.x = frame->x + frame_border_of(frame);
    event.xconfigure.y = frame->y + frame_title_of(frame);
    event.xconfigure.width = frame->client_width;
    event.xconfigure.height = frame->client_height;
    event.xconfigure.border_width = 0;
    event.xconfigure.above = None;
    event.xconfigure.override_redirect = False;
    XSendEvent(core->display, frame->client, False, StructureNotifyMask, &event);
}

static void frame_publish_extents_for(WmCore *core, Window client, int border) {
    /* EWMH order is left, right, top, bottom. */
    unsigned long extents[4] = {
        (unsigned long)border,
        (unsigned long)border,
        WM_TITLE_HEIGHT,
        (unsigned long)border,
    };
    XChangeProperty(core->display, client, core->net_frame_extents,
                    XA_CARDINAL, 32, PropModeReplace,
                    (unsigned char *)extents, 4);
}

static void frame_publish_extents(WmCore *core, WmFrame *frame) {
    frame_publish_extents_for(core, frame->client, frame_border_of(frame));
}

void wm_frame_request_extents(WmCore *core, Window client) {
    if (!core || !core->display || client == None) {
        return;
    }

    WmFrame *frame = wm_frame_find(core, client);
    int border = frame ? frame_border_of(frame) : style_border_width(core);
    frame_publish_extents_for(core, client, border);
}

/* Put everything where the frame's own numbers say it goes. Every change goes
   through here, so the frame window, the client inside it and the bar drawn on
   it cannot disagree.
 *
 * This is `frame_apply` rather than a file-static one because
 * wm_frame_interact.c (a resize drag) and wm_frame_fullscreen.c (a scaling
 * toggle, a fullscreen resize) end there too, and every one of them has to
 * move the frame, the client and the bar as ONE change. */
void frame_apply(WmCore *core, WmFrame *frame) {
    /* Workspace-hidden frames stay mapped for capture but are parked
       off-screen. Keep them there even when their size or client layout is
       reapplied, so a background update does not pull them onto the current
       workspace. Logical coordinates in frame->x/frame->y remain unchanged. */
    int frame_x = frame->ws_hidden ? -32000 : frame->x;
    int frame_y = frame->ws_hidden ? -32000 : frame->y;

    XMoveResizeWindow(core->display, frame->frame, frame_x, frame_y,
                      (unsigned int)frame_width(frame),
                      (unsigned int)frame_height(frame));

    /* A scaled window is put back at its corner and NOT resized. Its content
       is drawn at the size its program chose and fitted to the frame, so
       resizing it here would be resizing the very thing being scaled — and
       the whole problem is that the program ignores the resize and draws at
       its own size anyway. Moving it is all that is left to do: the picture
       of it is then drawn into the frame by wm_frame_draw. */
    if (frame->scaled) {
        XMoveWindow(core->display, frame->client,
                    frame_border_of(frame), frame_title_of(frame));
    } else {
        XMoveResizeWindow(core->display, frame->client,
                          frame_border_of(frame), frame_title_of(frame),
                          (unsigned int)frame->client_width,
                          (unsigned int)frame->client_height);
    }
    if (frame->modal_shield != None) {
        XMoveResizeWindow(core->display, frame->modal_shield, 0, 0,
                          (unsigned int)frame_width(frame),
                          (unsigned int)frame_height(frame));
        if (frame->modal_shield_active) {
            XRaiseWindow(core->display, frame->modal_shield);
        }
    }
    wm_frame_draw(core, frame);
}

/* Put every open frame's border at the width the desktop's style now says.
 *
 * A script that changed set_window_border_width() has changed a number the
 * geometry of every frame is computed from, so each frame is told the new
 * width and put back together: the frame window is resized, the client inside
 * it is moved, and the border is drawn again. Frames that are not open are
 * skipped, and a screen with none is a no-op. */
void wm_frame_apply_border(WmCore *core) {
    int width = style_border_width(core);
    core->style.border_width = width;

    for (int i = 0; i < core->frame_count; i++) {
        WmFrame *frame = &core->frames[i];
        int old_x = frame->x;
        int old_y = frame->y;
        int old_border = frame->border;
        int old_client_width = frame->client_width;
        int old_client_height = frame->client_height;
        WmSizeHints hints;
        frame_read_size_hints(core, frame, &hints);

        /* A frame that is put away has no pixels to rearrange; it is given
           the new width and drawn when it comes back. */
        if (frame->minimized) {
            frame->border = width;
            frame_preserve_gravity(frame, hints.win_gravity, old_x, old_y,
                                   old_border, frame_title_of(frame),
                                   old_client_width, old_client_height);
            frame_publish_extents(core, frame);
            continue;
        }

        if (frame->border == width) {
            continue;
        }

        frame->border = width;
        frame_preserve_gravity(frame, hints.win_gravity, old_x, old_y,
                               old_border, frame_title_of(frame),
                               old_client_width, old_client_height);
        frame_publish_extents(core, frame);
        frame_apply(core, frame);
        frame_notify_configure(core, frame);
    }
    XFlush(core->display);
}

void wm_frame_move(WmCore *core, WmFrame *frame, int x, int y) {
    frame->x = x;
    frame->y = y;

    /* A move can take the frame partly or wholly off-screen. X does not have
       to retain those clipped pixels, and a later move back is not guaranteed
       to produce an Expose for every lost part. Repaint the manager-owned
       chrome after the move so the border is complete at the new position.
       Motion events are coalesced by the drag handler, so this is one repaint
       for the newest pointer position rather than work for every stale step. */
    XMoveWindow(core->display, frame->frame, x, y);
    wm_frame_draw(core, frame);
    frame_notify_configure(core, frame);
    XFlush(core->display);
}

/* Write the client's _NET_WM_DESKTOP. It is the workspace the frame is on,
   published on the CLIENT (not the root) so a dock or pager can ask each window
   which desk holds it rather than inferring it. Done when the frame is made and
   again whenever the window is moved between workspaces (wm_workspace.c).
   Sticky windows are visible on every workspace, so they are published as
   0xFFFFFFFF (all desktops). */
void wm_frame_publish_desktop(WmCore *core, WmFrame *frame) {
    long workspace = frame->workspace;
    if (frame->sticky) {
        workspace = 0xFFFFFFFFL;
    } else if (workspace < 0) {
        workspace = 0;
    }
    XChangeProperty(core->display, frame->client, core->net_wm_desktop,
                    XA_CARDINAL, 32, PropModeReplace,
                    (unsigned char *)&workspace, 1);
}

static int frame_index(WmCore *core, WmFrame *frame) {
    if (!core || !frame) {
        return -1;
    }
    for (int i = 0; i < core->frame_count; i++) {
        if (&core->frames[i] == frame) {
            return i;
        }
    }
    return -1;
}

WmFrame *wm_frame_find_by_modal_shield(WmCore *core, Window window) {
    if (!core || window == None) {
        return NULL;
    }
    for (int i = 0; i < core->frame_count; i++) {
        if (core->frames[i].modal_shield == window &&
            core->frames[i].modal_shield_active) {
            return &core->frames[i];
        }
    }
    return NULL;
}

void wm_frame_sync_modal_shields(WmCore *core) {
    if (!core) {
        return;
    }

    unsigned char blocked[WM_MAX_FRAMES] = { 0 };
    for (int i = 0; i < core->frame_count; i++) {
        WmFrame *modal = &core->frames[i];
        if (!modal->modal || modal->minimized ||
            (modal->workspace != core->current_workspace && !modal->sticky)) {
            continue;
        }

        unsigned char visited[WM_MAX_FRAMES] = { 0 };
        WmFrame *parent = wm_frame_find(core, modal->transient_for);
        while (parent) {
            int index = frame_index(core, parent);
            if (index < 0 || visited[index]) {
                break;
            }
            visited[index] = 1;
            blocked[index] = 1;
            parent = wm_frame_find(core, parent->transient_for);
        }
    }

    for (int i = 0; i < core->frame_count; i++) {
        WmFrame *frame = &core->frames[i];
        if (blocked[i] && frame->modal_shield == None) {
            XSetWindowAttributes attributes;
            memset(&attributes, 0, sizeof(attributes));
            attributes.override_redirect = True;
            attributes.event_mask = ButtonPressMask | ButtonReleaseMask |
                                    ButtonMotionMask;
            attributes.do_not_propagate_mask = ButtonPressMask |
                                                ButtonReleaseMask |
                                                ButtonMotionMask;
            frame->modal_shield =
                XCreateWindow(core->display, frame->frame, 0, 0,
                              (unsigned int)frame_width(frame),
                              (unsigned int)frame_height(frame), 0, 0,
                              InputOnly, CopyFromParent,
                              CWOverrideRedirect | CWEventMask |
                                  CWDontPropagate,
                              &attributes);
            if (frame->modal_shield == None) {
                fprintf(stderr,
                        "gnuchanwm: cannot create modal input shield for "
                        "window 0x%lx\n", (unsigned long)frame->client);
                continue;
            }
        }

        if (frame->modal_shield == None) {
            continue;
        }
        if (blocked[i] && !frame->modal_shield_active) {
            XMapRaised(core->display, frame->modal_shield);
            frame->modal_shield_active = 1;
        } else if (!blocked[i] && frame->modal_shield_active) {
            XUnmapWindow(core->display, frame->modal_shield);
            frame->modal_shield_active = 0;
        }
    }
}

static WmFrame *frame_transient_root(WmCore *core, WmFrame *frame) {
    unsigned char visited[WM_MAX_FRAMES] = { 0 };

    while (frame) {
        int index = frame_index(core, frame);
        if (index < 0 || visited[index]) {
            return frame;
        }
        visited[index] = 1;

        WmFrame *parent = wm_frame_find(core, frame->transient_for);
        int parent_index = frame_index(core, parent);
        if (!parent || parent == frame || parent_index < 0 ||
            visited[parent_index]) {
            return frame;
        }
        frame = parent;
    }
    return NULL;
}

static void frame_raise_transient_tree(WmCore *core, WmFrame *frame,
                                       unsigned char *visited) {
    int index = frame_index(core, frame);
    if (index < 0 || visited[index]) {
        return;
    }
    visited[index] = 1;
    XRaiseWindow(core->display, frame->frame);

    for (int i = 0; i < core->frame_count; i++) {
        WmFrame *child = &core->frames[i];
        if (child != frame && child->transient_for == frame->client) {
            frame_raise_transient_tree(core, child, visited);
        }
    }
}

void wm_frame_raise(WmCore *core, WmFrame *frame) {
    if (!core || !frame) {
        return;
    }

    WmFrame *root = frame_transient_root(core, frame);
    unsigned char family_visited[WM_MAX_FRAMES] = { 0 };
    frame_raise_transient_tree(core, root, family_visited);

    /* Keep the specifically raised dialog above its siblings while retaining
       its own nested descendants above it. */
    if (frame != root) {
        unsigned char branch_visited[WM_MAX_FRAMES] = { 0 };
        frame_raise_transient_tree(core, frame, branch_visited);
    }

    /* The bar is left where it is, below the windows. It used to be put back
       on top from here, and that is exactly what trapped a window dragged onto
       the bar: the bar's own raise arrived right after the window's and covered
       it again, so the window could never come out in front. The bar lives at
       the bottom of the stack now (see wm_desktop_lower_bar), so a window moved
       over it covers it and the bar is seen again the moment the window moves
       off. */
    XFlush(core->display);
    core_publish_client_list_stacking(core);
}

static void frame_collect_transient_tree(WmCore *core, WmFrame *frame,
                                         unsigned char *visited,
                                         WmFrame **family, int *count) {
    int index = frame_index(core, frame);
    if (index < 0 || visited[index] || *count >= WM_MAX_FRAMES) {
        return;
    }
    visited[index] = 1;
    family[(*count)++] = frame;

    for (int i = 0; i < core->frame_count; i++) {
        WmFrame *child = &core->frames[i];
        if (child != frame && child->transient_for == frame->client) {
            frame_collect_transient_tree(core, child, visited, family, count);
        }
    }
}

static int frame_family_contains(WmFrame **family, int count, Window window) {
    for (int i = 0; i < count; i++) {
        if (family[i]->frame == window) {
            return 1;
        }
    }
    return 0;
}

static int frame_stack_index(Window *children, unsigned int count,
                             Window window) {
    for (unsigned int i = 0; i < count; i++) {
        if (children[i] == window) {
            return (int)i;
        }
    }
    return -1;
}

static int frame_windows_overlap(WmCore *core, Window first, Window second) {
    XWindowAttributes a;
    XWindowAttributes b;
    if (!XGetWindowAttributes(core->display, first, &a) ||
        !XGetWindowAttributes(core->display, second, &b) ||
        a.map_state != IsViewable || b.map_state != IsViewable) {
        return 0;
    }

    int64_t a_right = (int64_t)a.x + a.width + 2 * a.border_width;
    int64_t a_bottom = (int64_t)a.y + a.height + 2 * a.border_width;
    int64_t b_right = (int64_t)b.x + b.width + 2 * b.border_width;
    int64_t b_bottom = (int64_t)b.y + b.height + 2 * b.border_width;
    return a.x < b_right && b.x < a_right &&
           a.y < b_bottom && b.y < a_bottom;
}

static int frame_conditional_stack_direction(
    WmCore *core, WmFrame *frame, WmFrame *sibling, int stack_mode,
    WmFrame **family, int family_count) {
    Window root_return = None;
    Window parent_return = None;
    Window *children = NULL;
    unsigned int child_count = 0;
    if (!XQueryTree(core->display, core->root, &root_return, &parent_return,
                    &children, &child_count)) {
        return -1;
    }

    int direction = -1;
    int frame_position = frame_stack_index(children, child_count,
                                           frame->frame);
    if (sibling) {
        int sibling_position = frame_stack_index(children, child_count,
                                                 sibling->frame);
        if (frame_position >= 0 && sibling_position >= 0 &&
            frame_windows_overlap(core, frame->frame, sibling->frame)) {
            if (sibling_position > frame_position &&
                (stack_mode == TopIf || stack_mode == Opposite)) {
                direction = Above;
            } else if (sibling_position < frame_position &&
                       (stack_mode == BottomIf || stack_mode == Opposite)) {
                direction = Below;
            }
        }
    } else if (frame_position >= 0) {
        int overlaps_above = 0;
        int overlaps_below = 0;
        for (unsigned int i = 0; i < child_count; i++) {
            Window other = children[i];
            if (other == frame->frame ||
                frame_family_contains(family, family_count, other) ||
                !frame_windows_overlap(core, frame->frame, other)) {
                continue;
            }
            if ((int)i > frame_position) {
                overlaps_above = 1;
            } else {
                overlaps_below = 1;
            }
        }
        if (overlaps_above &&
            (stack_mode == TopIf || stack_mode == Opposite)) {
            direction = Above;
        } else if (overlaps_below &&
                   (stack_mode == BottomIf || stack_mode == Opposite)) {
            direction = Below;
        }
    }

    if (children) {
        XFree(children);
    }
    return direction;
}

static void frame_restack_family(WmCore *core, WmFrame **family, int count,
                                 int direction, Window sibling) {
    if (sibling != None) {
        XWindowChanges changes;
        changes.stack_mode = direction;
        unsigned int mask = CWStackMode | CWSibling;
        if (direction == Above) {
            for (int i = count - 1; i >= 0; i--) {
                changes.sibling = sibling;
                XConfigureWindow(core->display, family[i]->frame, mask,
                                 &changes);
            }
        } else {
            for (int i = 0; i < count; i++) {
                changes.sibling = sibling;
                XConfigureWindow(core->display, family[i]->frame, mask,
                                 &changes);
            }
        }
    } else if (direction == Above) {
        for (int i = 0; i < count; i++) {
            XRaiseWindow(core->display, family[i]->frame);
        }
    } else {
        for (int i = count - 1; i >= 0; i--) {
            XLowerWindow(core->display, family[i]->frame);
        }
    }
}

void wm_frame_configure_stack(WmCore *core, WmFrame *frame,
                              WmFrame *sibling, int stack_mode) {
    if (!core || !frame ||
        stack_mode < Above || stack_mode > Opposite) {
        return;
    }

    WmFrame *family_root = frame_transient_root(core, frame);
    WmFrame *family[WM_MAX_FRAMES];
    unsigned char visited[WM_MAX_FRAMES] = { 0 };
    int family_count = 0;
    frame_collect_transient_tree(core, family_root, visited, family,
                                 &family_count);
    if (family_count == 0) {
        return;
    }

    WmFrame *sibling_family[WM_MAX_FRAMES];
    int sibling_count = 0;
    if (sibling) {
        WmFrame *sibling_root = frame_transient_root(core, sibling);
        if (sibling_root == family_root) {
            return;
        }
        memset(visited, 0, sizeof(visited));
        frame_collect_transient_tree(core, sibling_root, visited,
                                     sibling_family, &sibling_count);
        if (sibling_count == 0) {
            return;
        }
    }

    int direction = stack_mode;
    if (stack_mode == TopIf || stack_mode == BottomIf ||
        stack_mode == Opposite) {
        direction = frame_conditional_stack_direction(
            core, frame, sibling, stack_mode, family, family_count);
        if (direction < 0) {
            return;
        }
    }

    Window anchor = None;
    if (sibling) {
        anchor = direction == Above
                     ? sibling_family[sibling_count - 1]->frame
                     : sibling_family[0]->frame;
    }
    frame_restack_family(core, family, family_count, direction, anchor);
    XFlush(core->display);
    core_publish_client_list_stacking(core);
}

static void frame_follow_transient_children(WmCore *core, WmFrame *parent,
                                            unsigned char *visited) {
    int parent_index = frame_index(core, parent);
    if (parent_index < 0 || visited[parent_index]) {
        return;
    }
    visited[parent_index] = 1;

    for (int i = 0; i < core->frame_count; i++) {
        WmFrame *child = &core->frames[i];
        if (child == parent || child->transient_for != parent->client ||
            visited[i]) {
            continue;
        }
        int changed = child->workspace != parent->workspace ||
                      child->sticky != parent->sticky;
        child->workspace = parent->workspace;
        child->sticky = parent->sticky;
        if (changed) {
            wm_frame_publish_desktop(core, child);
        }
        frame_follow_transient_children(core, child, visited);
    }
}

void wm_frame_update_hints(WmCore *core, WmFrame *frame) {
    if (!core || !frame) {
        return;
    }

    frame->urgent = 0;
    frame->window_group = None;
    frame->client_leader = None;

    XWMHints *hints = XGetWMHints(core->display, frame->client);
    if (hints) {
        frame->urgent = (hints->flags & XUrgencyHint) != 0;
        if (hints->flags & WindowGroupHint) {
            frame->window_group = hints->window_group;
        }
        XFree(hints);
    }

    Atom leader = wm_atom(core, "WM_CLIENT_LEADER");
    Atom actual_type = None;
    int actual_format = 0;
    unsigned long items = 0;
    unsigned long after = 0;
    unsigned char *data = NULL;
    if (XGetWindowProperty(core->display, frame->client, leader,
                           0, 1, False, XA_WINDOW, &actual_type,
                           &actual_format, &items, &after, &data) == Success &&
        actual_type == XA_WINDOW && actual_format == 32 && items >= 1 &&
        data) {
        frame->client_leader = *(Window *)data;
    }
    if (data) {
        XFree(data);
    }

    if (core->net_wm_state_demands_attention != None) {
        wm_state_set_atom(core, frame->client,
                          core->net_wm_state_demands_attention,
                          frame->urgent);
    }
}

void wm_frame_follow_transients(WmCore *core, WmFrame *frame) {
    if (!core || !frame) {
        return;
    }
    unsigned char visited[WM_MAX_FRAMES] = { 0 };
    frame_follow_transient_children(core, frame, visited);
}

void wm_frame_update_transient(WmCore *core, WmFrame *frame) {
    if (!core || !frame) {
        return;
    }

    Window transient_for = None;
    if (!XGetTransientForHint(core->display, frame->client, &transient_for) ||
        transient_for == frame->client) {
        transient_for = None;
    }
    frame->transient_for = transient_for;

    WmFrame *parent = wm_frame_find(core, transient_for);
    if (!parent || parent == frame) {
        wm_frame_sync_modal_shields(core);
        return;
    }

    int changed = frame->workspace != parent->workspace ||
                  frame->sticky != parent->sticky;
    frame->workspace = parent->workspace;
    frame->sticky = parent->sticky;
    wm_frame_publish_desktop(core, frame);
    wm_frame_follow_transients(core, frame);
    if (changed) {
        wm_workspace_apply(core);
    }
    wm_frame_raise(core, parent);
    wm_frame_raise(core, frame);
    wm_frame_sync_modal_shields(core);
}

/* ---------- size hints: the steps a client asks to be resized in ----------

   A terminal has no size in pixels; it has a grid, and the grid is whole
   character cells. It says so in WM_NORMAL_HINTS: a BASE size, which is the
   window's own chrome, and an INCREMENT, which is one cell. A window manager
   that ignores those numbers and gives the window whatever width the pointer
   asks for produces a size that is not a whole number of cells. The terminal
   draws the cells that fit and leaves the strip past the last one exactly as
   it was — and nothing the program can print reaches that strip, so no
   `clear` and no full-screen program ever repaints it. The text that stood
   there when the window had a different size then stays on the screen for the
   life of the window. Snapping to the hints is what keeps the window a whole
   number of cells.

   The hints are read whenever a size is applied rather than cached: a program
   may change them at any time — a terminal does when its font changes — and
   client ConfigureRequest, pointer resize and maximise all need the latest
   constraints. */
void frame_read_size_hints(WmCore *core, WmFrame *frame, WmSizeHints *hints) {
    XSizeHints raw;
    long supplied = 0;

    memset(hints, 0, sizeof(*hints));
    hints->width_inc = 1;
    hints->height_inc = 1;
    hints->win_gravity = NorthWestGravity;

    if (!XGetWMNormalHints(core->display, frame->client, &raw, &supplied)) {
        return;
    }

    /* The increments are counted FROM the base. A program that names a base
       gives it in PBaseSize; one that gives only a minimum means the minimum
       is the base, which is what the ICCCM says the minimum stands for. */
    if (supplied & PBaseSize) {
        hints->base_width = raw.base_width;
        hints->base_height = raw.base_height;
    } else if (supplied & PMinSize) {
        hints->base_width = raw.min_width;
        hints->base_height = raw.min_height;
    }
    if ((supplied & PResizeInc) && raw.width_inc > 0 && raw.height_inc > 0) {
        hints->width_inc = raw.width_inc;
        hints->height_inc = raw.height_inc;
    }
    if (supplied & PMinSize) {
        hints->min_width = raw.min_width;
        hints->min_height = raw.min_height;
    }
    if ((supplied & PMaxSize) && raw.max_width > 0 && raw.max_height > 0) {
        hints->max_width = raw.max_width;
        hints->max_height = raw.max_height;
    }
    if ((supplied & PAspect) && raw.min_aspect.x > 0 &&
        raw.min_aspect.y > 0 && raw.max_aspect.x > 0 &&
        raw.max_aspect.y > 0 &&
        (int64_t)raw.min_aspect.x * raw.max_aspect.y <=
            (int64_t)raw.max_aspect.x * raw.min_aspect.y) {
        hints->min_aspect_x = raw.min_aspect.x;
        hints->min_aspect_y = raw.min_aspect.y;
        hints->max_aspect_x = raw.max_aspect.x;
        hints->max_aspect_y = raw.max_aspect.y;
    }
    if ((supplied & PWinGravity) &&
        raw.win_gravity >= NorthWestGravity &&
        raw.win_gravity <= StaticGravity) {
        hints->win_gravity = raw.win_gravity;
    }
}

/* Select one dimension on the base/increment grid. `direction` is -1 to round
   down, 1 to round up, and 0 to choose the nearest grid point. */
static int frame_hint_size_direction(int value, int base, int increment,
                                     int minimum, int maximum, int direction) {
    if (base < 0) base = 0;
    if (increment < 1) increment = 1;
    if (minimum < 1) minimum = 1;
    if (maximum < 1) maximum = INT_MAX;
    if (maximum < minimum) minimum = maximum;

    if (value < minimum) value = minimum;
    if (value > maximum) value = maximum;

    int64_t lower_step = 0;
    if (base < minimum) {
        int64_t distance = (int64_t)minimum - base;
        lower_step = (distance + increment - 1) / increment;
    }
    if (base > maximum) {
        return value;
    }

    int64_t upper_step = ((int64_t)maximum - base) / increment;
    if (lower_step > upper_step) {
        return value;
    }

    int64_t distance = (int64_t)value - base;
    int64_t step = distance > 0 ? distance / increment : 0;
    int64_t remainder = distance > 0 ? distance % increment : 0;
    if (direction > 0 && remainder > 0) {
        step++;
    } else if (direction == 0 && remainder * 2 >= increment) {
        step++;
    }
    if (step < lower_step) step = lower_step;
    if (step > upper_step) step = upper_step;
    return (int)((int64_t)base + step * increment);
}

static int frame_aspect_is_valid(int width, int height,
                                 const WmSizeHints *hints) {
    return (int64_t)width * hints->min_aspect_y >=
               (int64_t)height * hints->min_aspect_x &&
           (int64_t)width * hints->max_aspect_y <=
               (int64_t)height * hints->max_aspect_x;
}

static int frame_ratio_target(int dimension, int numerator, int denominator,
                              int round_up) {
    int64_t product = (int64_t)dimension * numerator;
    int64_t target = product / denominator;
    if (round_up && product % denominator != 0) {
        target++;
    }
    return target > INT_MAX ? INT_MAX : (int)target;
}

static int frame_aspect_candidate(int width, int height,
                                 const WmSizeHints *hints,
                                 int min_width, int min_height,
                                 int max_width, int max_height,
                                 int adjust_width, int target, int direction,
                                 int *candidate_width, int *candidate_height) {
    *candidate_width = width;
    *candidate_height = height;
    if (adjust_width) {
        *candidate_width = frame_hint_size_direction(
            target, hints->base_width, hints->width_inc, min_width,
            max_width, direction);
    } else {
        *candidate_height = frame_hint_size_direction(
            target, hints->base_height, hints->height_inc, min_height,
            max_height, direction);
    }
    if (frame_aspect_is_valid(*candidate_width, *candidate_height, hints)) {
        return 1;
    }

    int below_minimum =
        (int64_t)*candidate_width * hints->min_aspect_y <
        (int64_t)*candidate_height * hints->min_aspect_x;
    int above_maximum =
        (int64_t)*candidate_width * hints->max_aspect_y >
        (int64_t)*candidate_height * hints->max_aspect_x;
    if (below_minimum) {
        if (adjust_width) {
            int target_height = frame_ratio_target(
                *candidate_width, hints->min_aspect_y,
                hints->min_aspect_x, 0);
            *candidate_height = frame_hint_size_direction(
                target_height, hints->base_height, hints->height_inc,
                min_height, max_height, -1);
        } else {
            int target_width = frame_ratio_target(
                *candidate_height, hints->min_aspect_x,
                hints->min_aspect_y, 1);
            *candidate_width = frame_hint_size_direction(
                target_width, hints->base_width, hints->width_inc,
                min_width, max_width, 1);
        }
    } else if (above_maximum) {
        if (adjust_width) {
            int target_height = frame_ratio_target(
                *candidate_width, hints->max_aspect_y,
                hints->max_aspect_x, 1);
            *candidate_height = frame_hint_size_direction(
                target_height, hints->base_height, hints->height_inc,
                min_height, max_height, 1);
        } else {
            int target_width = frame_ratio_target(
                *candidate_height, hints->max_aspect_x,
                hints->max_aspect_y, 0);
            *candidate_width = frame_hint_size_direction(
                target_width, hints->base_width, hints->width_inc,
                min_width, max_width, -1);
        }
    }
    return frame_aspect_is_valid(*candidate_width, *candidate_height, hints);
}

static long double frame_aspect_change(int width, int height,
                                       int candidate_width,
                                       int candidate_height) {
    int64_t width_delta = (int64_t)candidate_width - width;
    int64_t height_delta = (int64_t)candidate_height - height;
    if (width_delta < 0) width_delta = -width_delta;
    if (height_delta < 0) height_delta = -height_delta;
    return (long double)width_delta / width +
           (long double)height_delta / height;
}

/* Apply size bounds and increments to both dimensions, then make the smallest
   one-axis adjustment that satisfies a valid aspect interval. If the aspect
   interval cannot fit the size bounds and increments, retain the bounded,
   increment-aligned size rather than violating those hard limits. */
void frame_hint_geometry(int *width, int *height, const WmSizeHints *hints,
                         int min_width, int min_height, int max_width,
                         int max_height, int snap_down) {
    if (!width || !height || !hints) {
        return;
    }

    int lower_width = hints->min_width;
    int lower_height = hints->min_height;
    if (min_width > lower_width) lower_width = min_width;
    if (min_height > lower_height) lower_height = min_height;

    int upper_width = hints->max_width;
    int upper_height = hints->max_height;
    if (max_width > 0 && (upper_width == 0 || max_width < upper_width)) {
        upper_width = max_width;
    }
    if (max_height > 0 && (upper_height == 0 || max_height < upper_height)) {
        upper_height = max_height;
    }

    int direction = snap_down ? -1 : 0;
    *width = frame_hint_size_direction(
        *width, hints->base_width, hints->width_inc, lower_width,
        upper_width, direction);
    *height = frame_hint_size_direction(
        *height, hints->base_height, hints->height_inc, lower_height,
        upper_height, direction);

    if (hints->min_aspect_x <= 0 || hints->min_aspect_y <= 0 ||
        hints->max_aspect_x <= 0 || hints->max_aspect_y <= 0 ||
        frame_aspect_is_valid(*width, *height, hints)) {
        return;
    }

    int width_candidate = *width;
    int height_candidate = *height;
    int other_width = *width;
    int other_height = *height;
    int first_valid = 0;
    int second_valid = 0;
    int below_minimum =
        (int64_t)*width * hints->min_aspect_y <
        (int64_t)*height * hints->min_aspect_x;

    if (below_minimum) {
        int64_t numerator = (int64_t)*height * hints->min_aspect_x;
        int64_t target_width =
            numerator / hints->min_aspect_y +
            (numerator % hints->min_aspect_y != 0);
        if (target_width > INT_MAX) target_width = INT_MAX;
        first_valid = frame_aspect_candidate(
            *width, *height, hints, lower_width, lower_height, upper_width,
            upper_height, 1, (int)target_width, 1, &width_candidate,
            &height_candidate);

        int64_t target_height =
            ((int64_t)*width * hints->min_aspect_y) / hints->min_aspect_x;
        if (target_height > INT_MAX) target_height = INT_MAX;
        second_valid = frame_aspect_candidate(
            *width, *height, hints, lower_width, lower_height, upper_width,
            upper_height, 0, (int)target_height, -1, &other_width,
            &other_height);
    } else {
        int64_t target_width =
            ((int64_t)*height * hints->max_aspect_x) /
            hints->max_aspect_y;
        if (target_width > INT_MAX) target_width = INT_MAX;
        first_valid = frame_aspect_candidate(
            *width, *height, hints, lower_width, lower_height, upper_width,
            upper_height, 1, (int)target_width, -1, &width_candidate,
            &height_candidate);

        int64_t numerator = (int64_t)*width * hints->max_aspect_y;
        int64_t target_height =
            numerator / hints->max_aspect_x +
            (numerator % hints->max_aspect_x != 0);
        if (target_height > INT_MAX) target_height = INT_MAX;
        second_valid = frame_aspect_candidate(
            *width, *height, hints, lower_width, lower_height, upper_width,
            upper_height, 0, (int)target_height, 1, &other_width,
            &other_height);
    }

    if (first_valid &&
        (!second_valid ||
         frame_aspect_change(*width, *height, width_candidate,
                             height_candidate) <=
             frame_aspect_change(*width, *height, other_width,
                                 other_height))) {
        *width = width_candidate;
        *height = height_candidate;
    } else if (second_valid) {
        *width = other_width;
        *height = other_height;
    }
}

/* The part of the desktop a frame may occupy.
 *
 * The core keeps the answer — the screen less the bars and less client struts —
 * so that placement, maximise, the clamp and _NET_WORKAREA all agree. The
 * fallback recomputes it from the screen if the core has not published one yet
 * (a frame created before the first event of the session). */
static void frame_workarea_at(WmCore *core, int point_x, int point_y,
                              int *x, int *y, int *width, int *height) {
    if (core->workarea_width > 0 && core->workarea_height > 0) {
        wm_randr_workarea_at(core, point_x, point_y, x, y, width, height);
        return;
    }

    int screen_width = core->width > 1
                           ? core->width
                           : DisplayWidth(core->display, core->screen);
    int screen_height = core->height > 1
                            ? core->height
                            : DisplayHeight(core->display, core->screen);
    wm_config_workarea(&core->config, screen_width, screen_height,
                       x, y, width, height);
}

static void frame_workarea(WmCore *core, const WmFrame *frame,
                           int *x, int *y, int *width, int *height) {
    frame_workarea_at(core,
                      frame->x + frame_width(frame) / 2,
                      frame->y + frame_height(frame) / 2,
                      x, y, width, height);
}

/* Keep a frame's TITLE BAR reachable after the client asks to be resized.
 *
 * THE SIZE IS NOT TOUCHED — and that is the correction. This function used to
 * hold the client's size to the workarea, and it was wrong for exactly the
 * case it was written for. A program may ask to be bigger than the screen (the
 * raylib demo opens at 1600x900 on a 1366x768 display); shrinking the CLIENT
 * is not how a window manager answers that. A program that listens rearranges
 * itself and never notices, but a program that does NOT — a GL game, anything
 * drawing at a fixed size — goes on drawing at the size it chose, so the frame
 * shrank and the content did not: the right-hand side and the bottom of the
 * window were outside it and simply not there. The buttons were gone, the map
 * was gone. That is a window that looks broken, and only the scaling key
 * (wm_frame_toggle_scaling) could put it right.
 *
 * Every window manager lets a program open the size it asked for; the part
 * that does not fit is off the screen and the user moves the window to see it.
 * That is what this does now.
 *
 * What is still worth doing is keeping the window from being LOST: a frame
 * whose title bar is off the top or the left cannot be grabbed and dragged
 * back, so it is pulled in by as much as it takes. A window that is merely
 * larger than the screen is left where it is — there is no place to put it
 * where both edges are inside, and moving it would only hide more of it. */
void frame_clamp_to_workarea(WmCore *core, WmFrame *frame) {
    int area_x = 0;
    int area_y = 0;
    int area_width = 0;
    int area_height = 0;

    frame_workarea(core, frame, &area_x, &area_y, &area_width, &area_height);

    frame_clamp_position_to_area(frame, area_x, area_y,
                                 area_width, area_height);
}

/* The largest a client on this desktop may be, and the clamp that holds a
   frame to it. Both are defined with the workarea helpers further down and
   declared here, because the size paths above them are where they are needed
   first. */
void frame_clamp_size_to_screen(WmCore *core, WmFrame *frame);
void frame_clamp_size_to_workarea(WmCore *core, WmFrame *frame);

void wm_frame_resize(WmCore *core, WmFrame *frame, int width, int height) {
    /* A scaled window's frame is the user's to size, not the client's. The
       client is being drawn at the size it chose and the frame is fitted to
       it, so a client that asks to be resized is asking for the one thing
       that would undo the scaling — its content would then be drawn at a size
       nobody is scaling from. The request is dropped here rather than acted
       on, and the window keeps the size the hand gave it. */
    if (frame->scaled) {
        return;
    }

    WmSizeHints hints;
    frame_read_size_hints(core, frame, &hints);
    int old_x = frame->x;
    int old_y = frame->y;
    int old_border = frame->border;
    int old_client_width = frame->client_width;
    int old_client_height = frame->client_height;
    int max_width = 0;
    int max_height = 0;
    frame_size_limits(core, frame, &max_width, &max_height);
    width = width > 1 ? width : frame->client_width;
    height = height > 1 ? height : frame->client_height;
    frame_hint_geometry(&width, &height, &hints, 0, 0, max_width,
                        max_height, 0);
    frame->client_width = width;
    frame->client_height = height;

    /* The size IS held to the desktop, and this is the one thing a window
       manager can do about a window larger than the screen. X keeps no pixels
       for the part that falls past the screen's edge and sends no Expose when
       that part is dragged back into view, so the edge of a window bigger than
       the desktop stays blank until the window is made smaller. A program that
       asks for more than fits is given the fit; a picture that genuinely wants
       the whole of itself is shown with the scaling key, which is what
       wm_frame_toggle_scaling() is for and which this clamp does not touch. */
    frame_clamp_size_to_screen(core, frame);
    frame_preserve_gravity(frame, hints.win_gravity, old_x, old_y,
                           old_border, frame_title_of(frame),
                           old_client_width, old_client_height);
    frame_clamp_to_workarea(core, frame);
    frame_apply(core, frame);
    frame_notify_configure(core, frame);
}

/* A client that moved or resized itself. Its position is meaningless inside a
   frame — the bar lives above it — so only the size is taken and the position
   is put back to where the frame wants it.
 *
 * The position has to be put back, and that is the whole reason this test is
 * not "the size changed". Once a client is reparented it is a GRANDCHILD of
 * the root, and the root's structure redirection only covers the root's own
 * children — so a move the program makes itself is not redirected and does not
 * arrive as a ConfigureRequest. It arrives here, as a ConfigureNotify, with
 * the client already sitting wherever it put itself INSIDE the frame. Only
 * checking the size let that stand: the client slid away from (border, title)
 * and nothing brought it back.
 *
 * That is exactly what a GLFW program does — raylib's SetWindowPosition calls
 * XMoveWindow — so the two courts of the pong demo placed themselves at their
 * requested SCREEN coordinates measured from the frame's corner instead: the
 * Lua court, at x=60 in an 804 pixel frame, drew its court out past its frame,
 * and the Python court at x=880 fell outside the frame completely, leaving its
 * frame showing nothing but the border colour.
 *
 * Nothing is redrawn when nothing changed, which is still what keeps a plain
 * restack from repainting the title bar: a client whose size and place are both
 * already right returns above. */
void wm_frame_sync(WmCore *core, WmFrame *frame) {
    XWindowAttributes attributes;
    if (!XGetWindowAttributes(core->display, frame->client, &attributes)) {
        return;
    }

    /* A scaled window resizes itself as much as it likes: the content is drawn
       at whatever size the program chose, and that size is what is scaled FROM.
       So the client's new size is taken as the window's NATURAL size — the size
       its content is drawn at — and the frame is not touched. Its own picture
       is not thrown away here either: the compositor watches ConfigureNotify
       for the same client and drops the pixmap it can no longer use, which is
       where that belongs, because the pixmap is its to keep.

       Nothing is returned early even when neither moved nor resized is set for
       a scaled window, because the compositor still has to be asked to draw it
       again. */
    if (frame->scaled) {
        if (attributes.width > 1) {
            frame->natural_width = attributes.width;
        }
        if (attributes.height > 1) {
            frame->natural_height = attributes.height;
        }
        /* A move is not taken from a scaled window: it believes it is a window
           on the root, and the frame is where it actually is. Letting its own
           idea of where it is move the frame would let a program that draws
           wherever it likes drag its own title bar around. */
        wm_frame_draw(core, frame);
        return;
    }

    /* A fullscreen-like window keeps its chrome and its place, and the client's
       own MOVE is refused.

       That refusal is the whole fix for "the title bar disappeared". A Wine
       game that went fullscreen drags itself to (0,0) on every frame — it
       believes it is a window on the root and wants the screen's corner. This
       manager took that as a SCREEN place and moved the FRAME so the client
       would sit at (0,0); the frame went to (-border, -title), which pushed the
       frame's own title bar up off the top of the screen. The window then had
       no title bar and no close button, and nothing could bring them back.

       A fullscreen window is a container like any other (diagram.md: a window
       is never the screen), so its frame is placed by the manager and stays
       where it is: the client's move is dropped and the client is put back
       inside the frame at (border, title), which is where its pixels are drawn
       anyway. Only the SIZE is taken from the client — clamped to the desktop —
       so a game that resized itself is followed. Its chrome is never dropped. */
    if (frame->fullscreen) {
        /* The size the frame is about to be given. It comes from the resolution
           the client asked for when it changed the display mode (see
           wm_frame_set_fullscreen_size); when none was seen it is the client's
           own reported size. Wine's outer window is the size of the SCREEN it
           saw, so the asked-for resolution — not that — is what the container
           follows; taking the screen-sized report would leave the game a small
           picture in a field of black.

           The comparison is OLD against NEW after the clamps, and not the
           wanted size against the stored one. The wanted size may be larger
           than the workarea allows, so it is clamped; a test against the
           un-clamped wanted size would then be true on every single sync — the
           clamp lands on one value, the wanted size stays another — and the
           frame would be resized on every event the client sends, which is a
           busy loop that pegs a core for as long as the game runs. Comparing
           the frame's size before and after the clamp has no such gap. */
        int old_width = frame->client_width;
        int old_height = frame->client_height;

        if (frame->fullscreen_width > 1) {
            frame->client_width = frame->fullscreen_width;
        }
        if (frame->fullscreen_height > 1) {
            frame->client_height = frame->fullscreen_height;
        }
        frame_clamp_size_to_workarea(core, frame);
        frame_clamp_to_workarea(core, frame);

        /* The container's size comes from the RESOLUTION the game asked for by
           changing the display mode (wm_frame_set_fullscreen_size), never from
           the client's own screen-sized report. So the window stays the size
           the game chose, and it is not stretched back out to the screen. */
        if (frame->client_width != old_width ||
            frame->client_height != old_height) {
            frame_apply(core, frame);
            return;
        }

        /* The client is put back at its corner whenever the game has moved or
           resized it away — which a Wine fullscreen game does on every drawn
           frame, because it believes it is an ordinary window on the root and
           keeps restoring its own (0,0) screen-sized geometry.
         *
         * THE CHROME AND THE COST ARE BOTH WHY THIS IS A BARE MOVE. The client
           is a CHILD of the frame, so a client at (0,0) the size of the screen
           is drawn OVER the frame: it covers the title bar and the border
           completely, and the window cannot be grabbed or closed. Putting it
           back is what keeps the chrome visible. Doing it with frame_apply()
           instead — the earlier version — also rebuilt and redrew the title bar
           on every one of those frames, which is what turned a running game
           into a core-burning tug of war. XMoveResizeWindow moves the client
           and NOTHING is redrawn: the bar has not changed and has no reason to
           be drawn again, so a game's re-assertions cost a move each and the
           picture stays put. */
        if (attributes.x != frame_border_of(frame) ||
            attributes.y != frame_title_of(frame) ||
            attributes.width != frame->client_width ||
            attributes.height != frame->client_height) {
            XMoveResizeWindow(core->display, frame->client,
                              frame_border_of(frame), frame_title_of(frame),
                              (unsigned int)frame->client_width,
                              (unsigned int)frame->client_height);
            XFlush(core->display);
        }
        return;
    }

    int moved = attributes.x != frame_border_of(frame) ||
                attributes.y != frame_title_of(frame);
    int resized = attributes.width != frame->client_width ||
                  attributes.height != frame->client_height;
    if (!moved && !resized) {
        return;
    }

    if (resized) {
        if (attributes.width > 1) {
            frame->client_width = attributes.width;
        }
        if (attributes.height > 1) {
            frame->client_height = attributes.height;
        }

        /* A window that resized ITSELF is held to the screen exactly as one
           whose resize the manager was asked for: it is the same window either
           way, and a window bigger than the screen has the same blank edge
           whichever path made it that size. */
        frame_clamp_size_to_screen(core, frame);
    }

    /* Where the frame sits once the client's move, if any, is honoured.
     *
     * A move is TAKEN, not undone, and it is taken as a SCREEN place. The
     * server reports the client's new place relative to its parent, which is
     * the frame — but the program has no idea it is inside a frame. It
     * believes it is a window on the root, so the coordinates it asked for are
     * the coordinates it wanted ON THE SCREEN, and the frame is put where the
     * client would then sit where it asked: the client's own place less the
     * frame's chrome.
     *
     * Reading it as a delta from where the client already was would not
     * survive a client that asks twice — every move measured from the place
     * the previous one was taken to, so the window walks across the screen by
     * the sum of its own coordinates. It is read as an absolute place, which
     * is what raylib's SetWindowPosition relies on.
     *
     * THE CLAMP RUNS BEFORE THE COMPARISON, and that ordering is the whole of
     * this fix. A game that re-places itself at the screen corner every drawn
     * frame — SDL and Wine both do — asks for a frame place of (0 - border,
     * 0 - title). The workarea clamp then pulls that back to (0, 0), which is
     * where the frame already was. Comparing the UN-clamped wish (-border)
     * against the frame's stored place (0) is true on every single frame, so
     * the frame was rebuilt — the title bar redrawn with a fresh pixmap and a
     * fresh Xft pass — sixty times a second for as long as the game ran: a
     * window manager pegging a core, and the X server behind it, for nothing.
     * Clamping first and comparing what the clamp produced leaves the honest
     * answer, which is "nothing moved", and nothing is redrawn. */
    int old_x = frame->x;
    int old_y = frame->y;

    if (moved) {
        frame->x = attributes.x - frame_border_of(frame);
        frame->y = attributes.y - frame_title_of(frame);
    }
    frame_clamp_to_workarea(core, frame);

    /* The frame is put back together — the client moved, the title bar redrawn
       — only when its size changed or its PLACE really moved. When the place
       is the same, the client is put back in its corner and NOTHING is
       redrawn: the cheap move of one window, no pixmap, no text. */
    if (resized || frame->x != old_x || frame->y != old_y) {
        frame_apply(core, frame);
        return;
    }

    XMoveWindow(core->display, frame->client,
                frame_border_of(frame), frame_title_of(frame));
    XFlush(core->display);
}

/* The area a maximised window gets: the screen less the bar. Read from the
   core rather than from the frame, because the frame is what is being changed
   to match it, and taken through wm_config_workarea() so a maximised window
   and a newly opened one agree about where the desktop ends. Without this a
   maximised window covers the bar, and the bar is the one thing on this
   desktop that has to stay reachable — there is no panel behind it. */
static void frame_screen_size(WmCore *core, const WmFrame *frame,
                              int *x, int *y, int *width, int *height) {
    frame_workarea(core, frame, x, y, width, height);
}

/* The largest a client on this desktop may be: THE SCREEN less the frame's own
   chrome.
 *
 * It was the WORKAREA — the screen less the bar — and that was wrong, and it
 * is the whole of "the screen gets smaller". A game that asks for the screen's
 * height was given the screen's height less the bar's, so it came up short by
 * a strip, noticed, asked again, and never got what it asked for. The bar is
 * not the game's problem; a window is allowed to be as tall as the display it
 * is on and to cover the bar while it is there, which is what a big window has
 * always done.
 *
 * The limit still exists, and for the reason it always did: X keeps no pixels
 * for the part of a window that falls past the screen's edge and raises no
 * Expose when that part is dragged back in, so a window larger than the screen
 * has a blank edge that never repaints. A window AT the screen's size has no
 * such edge. The two are not the same size and this is the line between them.
 *
 * A MAXIMISED window is a different thing and is not routed through here — see
 * wm_frame_maximize(), which asks for the workarea deliberately, because a
 * maximised window is meant to stop at the bar. */
void frame_size_limits(WmCore *core, const WmFrame *frame,
                       int *max_width, int *max_height) {
    int screen_width = core->width > 1 ? core->width
                                       : DisplayWidth(core->display,
                                                      core->screen);
    int screen_height = core->height > 1 ? core->height
                                         : DisplayHeight(core->display,
                                                         core->screen);

    int wide = screen_width - 2 * frame_border_of(frame);
    int tall = screen_height - frame_title_of(frame) - frame_border_of(frame);
    *max_width = wide > 1 ? wide : 1;
    *max_height = tall > 1 ? tall : 1;
}

void frame_clamp_size_to_screen(WmCore *core, WmFrame *frame) {
    int max_width = 0;
    int max_height = 0;

    frame_size_limits(core, frame, &max_width, &max_height);
    if (frame->client_width > max_width) {
        frame->client_width = max_width;
    }
    if (frame->client_height > max_height) {
        frame->client_height = max_height;
    }
}

/* Cap a FULLSCREEN window's client to the WORKAREA less the chrome.
 *
 * The ordinary size limit (frame_clamp_size_to_screen) is the SCREEN less the
 * chrome, which lets a window's bottom edge sit past the desktop bar. That edge
 * is then off the visible area, and X keeps no pixels there and raises no
 * Expose when it is dragged back — the strip stays unpainted, which is the
 * "black screen at the bottom" that was reported. The WORKAREA is the part of
 * the screen a window can actually show, so a fullscreen window is capped to it
 * and its whole frame — title bar and bottom border included — stays on screen. */
void frame_clamp_size_to_workarea(WmCore *core, WmFrame *frame) {
    int area_x = 0;
    int area_y = 0;
    int area_width = 0;
    int area_height = 0;

    frame_screen_size(core, frame, &area_x, &area_y, &area_width, &area_height);

    int max_width = area_width - 2 * frame_border_of(frame);
    int max_height = area_height - frame_title_of(frame)
                     - frame_border_of(frame);
    if (max_width < 1) {
        max_width = 1;
    }
    if (max_height < 1) {
        max_height = 1;
    }
    if (frame->client_width > max_width) {
        frame->client_width = max_width;
    }
    if (frame->client_height > max_height) {
        frame->client_height = max_height;
    }
}

void wm_frame_maximize(WmCore *core, WmFrame *frame) {
    if (frame->maximized) {
        /* The same button puts it back where it was. */
        frame->maximized = 0;
        frame->x = frame->restore_x;
        frame->y = frame->restore_y;
        frame->client_width = frame->restore_width;
        frame->client_height = frame->restore_height;
        frame_apply(core, frame);
        frame_notify_configure(core, frame);
        return;
    }

    frame->restore_x = frame->x;
    frame->restore_y = frame->y;
    frame->restore_width = frame->client_width;
    frame->restore_height = frame->client_height;

    /* The workarea, not the screen: a maximised window stops at the bar. Its
       client still has the title bar above it, so the client's height gives
       back the title bar's room as well. */
    int area_x = 0;
    int area_y = 0;
    int area_width = 0;
    int area_height = 0;
    frame_screen_size(core, frame, &area_x, &area_y, &area_width, &area_height);

    frame->maximized = 1;
    /* Keep a 5px margin to all sides so the window still covers the screen
       visually but does not slide under the top bar or squeeze against the
       desktop edge. */
    int inset = 5;
    frame->x = area_x + inset;
    frame->y = area_y + inset;
    frame->client_width = area_width - 2 * frame_border_of(frame) - 2 * inset;
    frame->client_height = area_height - frame_title_of(frame)
                           - frame_border_of(frame) - 2 * inset;
    if (frame->client_width < 1) frame->client_width = 1;
    if (frame->client_height < 1) frame->client_height = 1;

    /* The size is snapped DOWN to the client's size constraints.
     *
     * A maximised window almost never lands on a whole number of the client's
     * cells: the workarea is some arbitrary number of pixels and a terminal's
     * cell is another, so `area / cell` leaves a remainder. The client is told
     * the whole cells it has and draws into them, and the remainder is a strip
     * of background it never paints — the blank column down the right edge and
     * the blank row along the bottom that "nano does not scale" is. Snapping
     * DOWN (not to nearest) keeps the window inside the workarea the maximise
     * was asked to fit, and leaves the remainder outside the frame where it
     * belongs: on the desktop, not inside the window.
     *
     * A client that named no increments has a step of one pixel and passes
     * through unchanged, unless its maximum size is smaller than the area. */
    WmSizeHints hints;
    frame_read_size_hints(core, frame, &hints);
    frame_hint_geometry(&frame->client_width, &frame->client_height, &hints,
                        1, 1, frame->client_width, frame->client_height, 1);

    frame_apply(core, frame);
    frame_notify_configure(core, frame);
    wm_frame_raise(core, frame);
    wm_focus_set(core, frame->client);
}

/* The next window that is still on screen, after the given one and wrapping
   around.
 *
 * This is not the order the switcher key walks: that one goes through the
 * recent-focus order and may land on a minimised window, because it has to be
 * able to reach them. Here the window the keyboard is on is being taken away,
 * so the focus has to land on something the user can see - and walking on to
 * the window just put away would make the minimise button undo itself. */
static WmFrame *frame_next_visible(WmCore *core, Window client) {
    int start = -1;
    for (int i = 0; i < core->frame_count; i++) {
        if (core->frames[i].client == client) {
            start = i;
            break;
        }
    }

    for (int step = 1; step <= core->frame_count; step++) {
        int i = (start + step) % core->frame_count;
        if (i < 0) {
            i += core->frame_count;
        }
        if (!core->frames[i].minimized &&
            (core->frames[i].workspace == core->current_workspace ||
             core->frames[i].sticky)) {
            return &core->frames[i];
        }
    }
    return NULL;
}

static void frame_set_wm_state(WmCore *core, WmFrame *frame, long state) {
    if (!core || !frame || frame->client == None || core->wm_state == None) {
        return;
    }

    long value[2] = { state, None };
    XChangeProperty(core->display, frame->client, core->wm_state,
                    core->wm_state, 32, PropModeReplace,
                    (unsigned char *)value, 2);
}

static int frame_lifecycle_seen(Window *seen, int seen_count, Window client) {
    for (int i = 0; i < seen_count; i++) {
        if (seen[i] == client) {
            return 1;
        }
    }
    return 0;
}

static void frame_minimize_tree(WmCore *core, WmFrame *frame, Window *seen,
                                int *seen_count, int by_parent) {
    if (!frame || *seen_count >= WM_MAX_FRAMES ||
        frame_lifecycle_seen(seen, *seen_count, frame->client)) {
        return;
    }

    seen[(*seen_count)++] = frame->client;
    for (int i = 0; i < core->frame_count; i++) {
        WmFrame *child = &core->frames[i];
        if (child != frame && child->transient_for == frame->client) {
            frame_minimize_tree(core, child, seen, seen_count, 1);
        }
    }

    if (frame->minimized) {
        return;
    }
    frame->minimized_by_parent = by_parent;
    frame->minimized = 1;
    frame->ws_hidden = 0;
    frame_set_wm_state(core, frame, IconicState);
    XUnmapWindow(core->display, frame->frame);

    /* The keyboard cannot stay on a window that is not on the screen, so it
       goes to one that still is. */
    if (core->focused == frame->client) {
        core->focused = 0;
        WmFrame *next = frame_next_visible(core, frame->client);
        if (next) {
            wm_frame_activate(core, next);
        } else {
            wm_focus_clear(core);
        }
    }
    XFlush(core->display);
}

void wm_frame_minimize(WmCore *core, WmFrame *frame) {
    if (!core || !frame) {
        return;
    }

    Window seen[WM_MAX_FRAMES];
    int seen_count = 0;
    frame_minimize_tree(core, frame, seen, &seen_count, 0);
    wm_frame_sync_modal_shields(core);
}

static int frame_restore_one(WmCore *core, WmFrame *frame) {
    if (!frame->minimized) {
        frame->minimized_by_parent = 0;
        return 1;
    }
    /* A frame on another desk is not the one on screen. Clearing `minimized`
       here used to leave the flag off while the window stayed unmapped, so the
       next `wanted` check in wm_workspace_apply() would never map it either —
       the window was restored only in the manager's own bookkeeping.
       wm_frame_activate() switches to the frame's desk first and calls this
       again, so the flag is cleared on the one path that can actually show
       it. */
    if (frame->workspace != core->current_workspace) {
        return 0;
    }
    frame->minimized = 0;
    frame->minimized_by_parent = 0;
    frame->ws_hidden = 0;
    if (frame->modal_shield != None) {
        XMoveResizeWindow(core->display, frame->modal_shield, 0, 0,
                          (unsigned int)frame_width(frame),
                          (unsigned int)frame_height(frame));
    }
    XMoveWindow(core->display, frame->frame, frame->x, frame->y);
    XMapRaised(core->display, frame->frame);
    frame_set_wm_state(core, frame, NormalState);

    /* A window that was put away comes back whole. The frame and the client
       inside it are both mapped by the server with one call, but the bar's
       picture is the manager's, so it is drawn again. */
    wm_frame_draw(core, frame);
    return 1;
}

static void frame_restore_transients(WmCore *core, WmFrame *parent,
                                     Window *seen, int *seen_count) {
    if (!parent || parent->minimized || *seen_count >= WM_MAX_FRAMES ||
        frame_lifecycle_seen(seen, *seen_count, parent->client)) {
        return;
    }
    seen[(*seen_count)++] = parent->client;

    for (int i = 0; i < core->frame_count; i++) {
        WmFrame *child = &core->frames[i];
        if (child == parent || child->transient_for != parent->client) {
            continue;
        }
        if (child->minimized_by_parent &&
            !frame_restore_one(core, child)) {
            continue;
        }
        if (!child->minimized) {
            frame_restore_transients(core, child, seen, seen_count);
        }
    }
}

void wm_frame_restore(WmCore *core, WmFrame *frame) {
    if (!core || !frame || !frame_restore_one(core, frame)) {
        return;
    }

    Window seen[WM_MAX_FRAMES];
    int seen_count = 0;
    frame_restore_transients(core, frame, seen, &seen_count);
    wm_frame_sync_modal_shields(core);
    XFlush(core->display);
}

void wm_frame_activate(WmCore *core, WmFrame *frame) {
    wm_focus_activate(core, frame);
}

/* The scaling toggle and the fullscreen state live in wm_frame_fullscreen.c:
   they change what the client IS, unlike the state changes above, which only
   change where it is. The clicks, drags and resizes live in
   wm_frame_interact.c, which is the only file of the frame that reads X
   events. */

/* --- creating and destroying ---------------------------------------------- */

WmFrame *wm_frame_create(WmCore *core, Window client) {
    if (wm_frame_find(core, client) != NULL) {
        return NULL;
    }
    if (core->frame_count >= WM_MAX_FRAMES) {
        fprintf(stderr, "gnuchanwm: too many windows (max %d)\n", WM_MAX_FRAMES);
        return NULL;
    }

    XWindowAttributes attributes;
    if (!XGetWindowAttributes(core->display, client, &attributes)) {
        return NULL;
    }
    if (attributes.override_redirect) {
        return NULL;
    }

    /* A client whose depth or visual differs from the screen's default cannot
       be reparented into a default-depth frame: XReparentWindow refuses the
       mismatch with BadMatch. Such a window is framed at its own visual and
       depth instead (with a private colormap and GC), which is what depth-32
       ARGB clients need and also covers other visuals the server hands out.
       Only a window with no usable visual is left unmapped-as-framed. */
    Visual *frame_visual = DefaultVisual(core->display, core->screen);
    int frame_depth = DefaultDepth(core->display, core->screen);
    if (attributes.depth != frame_depth ||
        attributes.visual != frame_visual) {
        if (!attributes.visual) {
            fprintf(stderr,
                    "gnuchanwm: manage: window 0x%lx has depth %d but no "
                    "visual; mapped directly\n",
                    (unsigned long)client, attributes.depth);
            XMapWindow(core->display, client);
            XFlush(core->display);
            return NULL;
        }
        frame_visual = attributes.visual;
        frame_depth = attributes.depth;
    }

    WmFrame *frame = &core->frames[core->frame_count];
    memset(frame, 0, sizeof(*frame));
    frame->client = client;
    wm_workspace_place(core, frame);

    /* Honour _NET_WM_DESKTOP if the client set it before mapping.
     * A session manager restoring windows, or a launcher that knows which
     * workspace a program belongs to, sets this property before the MapRequest.
     * Without this the window always lands on the current workspace, ignoring
     * the placement hint.
     * 0xFFFFFFFF means "all desktops"; such windows are kept sticky and shown
     * on every workspace. */
    {
        Atom actual_type = None;
        int actual_format = 0;
        unsigned long items = 0;
        unsigned long after = 0;
        unsigned char *prop_data = NULL;
        if (XGetWindowProperty(core->display, client, core->net_wm_desktop,
                               0, 1, False, XA_CARDINAL, &actual_type,
                               &actual_format, &items, &after,
                               &prop_data) == Success) {
            if (prop_data && actual_type == XA_CARDINAL &&
                actual_format == 32 && items >= 1) {
                unsigned long requested = *(unsigned long *)prop_data;
                int count = wm_workspace_count(core);
                if (requested == 0xFFFFFFFFUL) {
                    frame->sticky = 1;
                } else if ((long)requested >= 0 && (long)requested < count) {
                    frame->workspace = (int)requested;
                }
            }
            if (prop_data) {
                XFree(prop_data);
            }
        }
    }

    /* The desk the window landed on is published on the client itself, so a
       dock reading _NET_WM_DESKTOP can tell which workspace it belongs to.
       Sticky windows are published as all-desktops. */
    wm_frame_publish_desktop(core, frame);
    frame->client_width = attributes.width > 1 ? attributes.width : 80;
    frame->client_height = attributes.height > 1 ? attributes.height : 24;
    frame->border = style_border_width(core);

    XSizeHints normal_hints;
    long supplied_hints = 0;
    long position_flags = 0;
    int requested_x = 0;
    int requested_y = 0;
    memset(&normal_hints, 0, sizeof(normal_hints));
    if (XGetWMNormalHints(core->display, client, &normal_hints,
                          &supplied_hints)) {
        position_flags = supplied_hints & (USPosition | PPosition);
        requested_x = normal_hints.x;
        requested_y = normal_hints.y;
    }

    Window transient_client = None;
    WmFrame *transient_parent = NULL;
    if (!(position_flags & (USPosition | PPosition)) &&
        XGetTransientForHint(core->display, client, &transient_client) &&
        transient_client != client) {
        transient_parent = wm_frame_find(core, transient_client);
    }

    /* Unhinted ordinary windows open on the pointer's monitor. A transient
       without an explicit position is centred over its managed parent.
       USPosition/PPosition wins over both policies and describes the client's
       root position, which is translated into the frame's outer position. */
    int pointer_x = 0;
    int pointer_y = 0;
    {
        Window root_return = None;
        Window child_return = None;
        int window_x = 0;
        int window_y = 0;
        unsigned int mask = 0;
        if (!XQueryPointer(core->display, core->root, &root_return,
                           &child_return, &pointer_x, &pointer_y,
                           &window_x, &window_y, &mask)) {
            pointer_x = core->width > 1 ? core->width / 2
                                        : DisplayWidth(core->display,
                                                       core->screen) / 2;
            pointer_y = core->height > 1 ? core->height / 2
                                         : DisplayHeight(core->display,
                                                         core->screen) / 2;
        }
    }

    int monitor_x = 0;
    int monitor_y = 0;
    int monitor_width = 0;
    int monitor_height = 0;
    (void)wm_randr_monitor_at(core, pointer_x, pointer_y, &monitor_x,
                              &monitor_y, &monitor_width, &monitor_height);
    int centered_x = monitor_x + (monitor_width - frame_width(frame)) / 2;
    int centered_y = monitor_y + (monitor_height - frame_height(frame)) / 2;
    frame_initial_position(frame, position_flags, requested_x, requested_y,
                           transient_parent, centered_x, centered_y);

    /* The size the client asked for: the size its content is drawn at, and the
       size scaling puts the window back to — see wm_frame_toggle_scaling().
       The size is no longer cut down to the workarea on the way in, so for a
       window that has not resized itself since, this IS its size; a window
       that does resize itself has this updated by wm_frame_sync(). */
    frame->natural_width = frame->client_width;
    frame->natural_height = frame->client_height;

    /* A window's TITLE BAR is kept clear of the bar and on the screen. The
       screen's top-left corner is not where a window belongs when a bar is
       along the top: the frame's title bar would open underneath the strip and
       the window could not be dragged out from under it.

       Only a window that would land outside is moved. A window that fits where
       it asked to be is left exactly there, because a manager that repositions
       a window the user's program placed deliberately is a manager that makes
       every program's own saved geometry meaningless. The SIZE is not touched
       — see the note below. */
    int area_x = 0;
    int area_y = 0;
    int area_width = 0;
    int area_height = 0;
    int placement_x = frame->x + frame_width(frame) / 2;
    int placement_y = frame->y + frame_height(frame) / 2;
    if (!(position_flags & (USPosition | PPosition)) && !transient_parent) {
        placement_x = pointer_x;
        placement_y = pointer_y;
    } else if (!(position_flags & (USPosition | PPosition))) {
        placement_x = transient_parent->x + frame_width(transient_parent) / 2;
        placement_y = transient_parent->y + frame_height(transient_parent) / 2;
    }
    frame_workarea_at(core, placement_x, placement_y,
                      &area_x, &area_y, &area_width, &area_height);

    if (frame->x < area_x) {
        frame->x = area_x;
    }
    if (frame->y < area_y) {
        frame->y = area_y;
    }
    /* PENCERE EKRANA SIGDIRILIR.

       ESKI DAVRANIS VE NEDEN YANLISTI: pencere, program ne istediyse O
       boyutta birakiliyordu; ekrana sigmayan kisim ekranin disinda kaliyordu
       ve "kullanici pencereyi kaydirip gorur" varsayiliyordu. Bu varsayim
       X'te TUTMAZ: ekranin disina tasan pikseller icin X sunucusu arka bellek
       tutmaz, pencere yukari kaydirildiginda o bolge icin Expose uretilmez ve
       alt kenar — BORDER'I DAHIL — bos/siyah kalir. Kullanici bunu "pencerenin
       alti siliniyor, scale yapana kadar duzelmiyor" diye bildirdi ve
       gozlem TAM OLARAK dogru: olceklenmis bir pencerenin cercevesi elle
       kucultuldugu icin ekrana sigar ve sorun gorunmez.

       Neden boyut kirpmak SIMDI dogru: eski not "GL oyunu kendi boyutunda
       cizmeye devam eder" diyordu, ama bu ancak pencere EKRANDAN BUYUK
       birakilirsa sorun olur. Ekrana sigdirilan bir pencerede cerceve de
       kuculur; icerik cerceveye sigar ve hicbir sey disarida kalmaz. Zaten
       bunu yapmayan bir program icin OLCEKLEME anahtari var
       (wm_frame_toggle_scaling) ve o yol da ekrana sigdirmanin USTUNE kurulur.

       Kirpilan sey YALNIZCA buyukluktur; programin kendi bildirdigi natural
       boyut da AYNI sayiya cekilir, yoksa sonradan acilan olcekleme pencereyi
       yeniden ekranin disina tasirdi. */
    frame_clamp_size_to_screen(core, frame);
    if (frame->client_width < 1) {
        frame->client_width = 1;
    }
    if (frame->client_height < 1) {
        frame->client_height = 1;
    }
    /* Now that the size can no longer exceed the desktop, pulling the right
       and bottom edges inside actually moves the frame instead of being
       refused: frame_clamp_to_workarea() declines to move a window too big to
       fit, and after the clamp above there is none. A window the program
       opened larger than the screen therefore lands with all four edges
       visible rather than with its bottom-right off the screen. Done before
       the natural size is recorded, so the two agree — a scaling press later
       must put the window back to a size the desktop can show. */
    frame_clamp_to_workarea(core, frame);
    frame->natural_width = frame->client_width;
    frame->natural_height = frame->client_height;

    /* Create the frame window.
     *
     * An ARGB client has to live inside a parent of its own depth — the server
     * refuses the reparent otherwise — so a depth-32 frame is made at the
     * client's visual, with a colormap and a GC of its own. The drawing code
     * uses those instead of the screen-wide core->gc; see wm_frame_draw.c.
     *
     * The frame's background is transparent (pixel 0, alpha 0) so the client's
     * own translucent pixels blend with the desktop through a compositor.
     * Every decoration pixel is painted opaquely by wm_frame_draw(); only the
     * client's rectangle is left clear. */
    frame->visual = frame_visual;
    frame->depth = frame_depth;
    frame->gc = None;
    frame->frame_colormap = DefaultColormap(core->display, core->screen);
    frame->frame_colormap_owned = 0;

    if (frame_depth != DefaultDepth(core->display, core->screen) ||
        frame_visual != DefaultVisual(core->display, core->screen)) {
        frame->frame_colormap = XCreateColormap(core->display, core->root,
                                                frame_visual, AllocNone);
        if (frame->frame_colormap == None) {
            fprintf(stderr,
                    "gnuchanwm: manage: cannot make a colormap for window "
                    "0x%lx; mapped directly\n", (unsigned long)client);
            XMapWindow(core->display, client);
            XFlush(core->display);
            return NULL;
        }
        frame->frame_colormap_owned = 1;

        XSetWindowAttributes frame_attributes;
        memset(&frame_attributes, 0, sizeof(frame_attributes));
        frame_attributes.background_pixel = 0;
        frame_attributes.border_pixel = 0;
        frame_attributes.colormap = frame->frame_colormap;
        frame->frame = XCreateWindow(
            core->display, core->root, frame->x, frame->y,
            (unsigned int)frame_width(frame),
            (unsigned int)frame_height(frame), 0,
            (unsigned int)frame_depth, InputOutput, frame_visual,
            CWBackPixel | CWBorderPixel | CWColormap, &frame_attributes);
        if (frame->frame != None) {
            frame->gc = XCreateGC(core->display, frame->frame, 0, NULL);
        }
    } else {
        frame->frame = XCreateSimpleWindow(
            core->display, core->root, frame->x, frame->y,
            (unsigned int)frame_width(frame),
            (unsigned int)frame_height(frame),
            0, 0, core->style.panel);
    }
    if (frame->frame == None) {
        if (frame->frame_colormap_owned) {
            XFreeColormap(core->display, frame->frame_colormap);
            frame->frame_colormap = None;
            frame->frame_colormap_owned = 0;
        }
        return NULL;
    }
    if (frame->gc == None && frame_depth != DefaultDepth(core->display,
                                                         core->screen)) {
        /* A 32-bit frame without its own GC would draw with core->gc, which
           belongs to the default depth; that raises BadMatch on the first
           fill. Fail closed rather than leave a window that cannot be drawn. */
        XDestroyWindow(core->display, frame->frame);
        frame->frame = None;
        XFreeColormap(core->display, frame->frame_colormap);
        frame->frame_colormap = None;
        frame->frame_colormap_owned = 0;
        return NULL;
    }
    /* The frame is override-redirect, and this has to be set before it is
       mapped. The root redirects structure, so a normal window's map comes
       back to us as a MapRequest; without this the manager would receive a
       request for its own frame and wrap the frame in another frame, for
       ever. An override-redirect window is what the server maps without
       asking, which is exactly what the manager's own chrome has to be. */
    XSetWindowAttributes override_attributes;
    memset(&override_attributes, 0, sizeof(override_attributes));
    override_attributes.override_redirect = True;
    /* A button press the client did not select must not bubble into the frame:
       its ButtonPressMask is only for the title bar and frame controls. */
    override_attributes.do_not_propagate_mask = ButtonPressMask;
    /* The bar is not cleared between redraws: every pixel of it is painted in
       wm_frame_draw, into the copy, before the copy is put up. Letting the
       server clear it first would defeat that and bring the flicker back. */
    override_attributes.bit_gravity = NorthWestGravity;
    /* THE FRAME KEEPS ITS OWN PIXELS. A frame that another window covers and
       then uncovers — the switcher's overlay rising and falling over it is the
       usual way — would otherwise have the uncovered part filled with the
       frame's background colour until wm_frame_draw runs again, and against a
       terminal that is a visible flash of the panel colour. BackingStore
       Always makes the server keep the frame's pixels, so uncovering restores
       what was drawn rather than painting a hole. */
    override_attributes.backing_store = Always;
    XChangeWindowAttributes(core->display, frame->frame,
                            CWOverrideRedirect | CWBitGravity | CWBackingStore |
                                CWDontPropagate,
                            &override_attributes);

    /* The bar is drawn on the frame, so the frame is what is clicked, dragged
       and exposed. It also watches for the pointer entering it, because moving
       onto a title bar is how a user chooses a window, and focus follows the
       pointer. EnterNotify does not propagate up the tree, so each window that
       should react to the pointer has to ask for it itself. */
    XSelectInput(core->display, frame->frame,
                 ExposureMask | ButtonPressMask | ButtonReleaseMask |
                 PointerMotionMask | EnterWindowMask |
                 SubstructureRedirectMask);

    /* SubstructureRedirectMask on the FRAME, and this is what stops a game
       from shaking its own title bar.

       The client is a CHILD of the frame. With the redirect selected on the
       frame, the client's own XMoveWindow/XResizeWindow calls are NOT applied
       by the server — they arrive here as ConfigureRequest events instead, and
       wm_manage.c answers them. A Wine fullscreen game re-places itself at the
       screen corner and re-sizes itself to the screen on every drawn frame;
       without this redirect those moves take effect, the manager moves the
       client back, and the two trade the window back and forth sixty times a
       second — the picture slides up and down and the title bar flickers,
       which is the fault this removes.

       With it, the client's moves never happen at all: the client is put at
       (border, title) once and stays exactly there, so the chrome is never
       covered and nothing flickers. The redirect costs nothing for a program
       that never moves itself, which is almost all of them. */

    /* The client is watched for its name, its size, and the pointer arriving
       on it. Without EnterWindowMask here the pointer would focus nothing when
       it moved straight onto the program's own window.

       !! PERFORMANS UYARISI — PropertyChangeMask BIR DONGU KAYNAGIDIR !!
       Bu maskeyi secmek, WM'nin BU client'in property'lerine YAPTIGI her
       yazmanin da bir PropertyNotify olarak geri gelmesi demektir. WM
       _NET_WM_STATE'i hem OKUR (manage_property) hem YAZAR
       (frame_publish_fullscreen_state). Eger yazma "durum gercekten degisti mi"
       kontrolu olmadan yapilirsa sonsuz YAZ -> BILDIR -> YAZ dongusu olusur ve
       fullscreen bir pencere acikken CPU somurulur (bkz. wm_frame_fullscreen.c
       icindeki frame_publish_fullscreen_state uyarisi). Maskeyi buradan
       KALDIRMA — _NET_WM_STATE degisimlerini kacirirsin; bunun yerine yazma
       yolunu koru. */
    /* Keep whatever mask the window already has. For a normal client that mask
       belongs to another X client and is unaffected by the change below, but
       the bar editor is OUR window: we created it with ButtonPress, KeyPress
       and Expose selected, then handed it to this same framing path. Replacing
       its mask here made every click and keystroke in the editor disappear —
       the WM had asked the server not to tell it about them. OR the bits we
       need instead, so both the editor and the frame get their events. */
    XWindowAttributes existing;
    long keep_mask = 0;
    if (XGetWindowAttributes(core->display, client, &existing)) {
        keep_mask = existing.your_event_mask;
    }
    XSetWindowAttributes client_attributes;
    memset(&client_attributes, 0, sizeof(client_attributes));
    client_attributes.event_mask =
        keep_mask | PropertyChangeMask | StructureNotifyMask | EnterWindowMask;
    /* Openbox uses the same boundary: pointer events that the application did
       not select must stop at its top-level window instead of propagating to
       the root, where the WM's desktop click handler would consume them. */
    client_attributes.do_not_propagate_mask =
        ButtonPressMask | ButtonReleaseMask | ButtonMotionMask;
    XChangeWindowAttributes(core->display, client,
                            CWEventMask | CWDontPropagate,
                            &client_attributes);

    /* Ordinary client clicks belong to the client and are never grabbed by the
       manager. This is important for toolkits that implement controls, popup
       menus, and pointer capture themselves. Only the explicit Alt+button
       window-management shortcuts below are intercepted.

       Alt+left and Alt+right are the manager's — move and resize — and they
       need grabs of their own on the program's window, because without one the
       press goes straight to the program and the manager never hears it.

       The grab is taken for the modifier combination and not for the button
       alone. Only an Alt+button press activates these grabs; an ordinary
       application click never enters the window manager's grab path.

       The event mask is not just the press. Once a passive button grab has
       activated, its event mask is what is reported for the whole grab, and
       the grab lasts until the button comes back up. So asking for motion and
       release here is what makes the window follow the pointer: without them
       the grab exists but delivers nothing after the first press, and the
       window only moves as far as the first motion event before the pointer
       leaves it.

       Every lock combination is grabbed beside the bare one, so a session with
       CapsLock or NumLock on still moves windows. */
    for (unsigned int locks = 0; locks < 4; locks++) {
        unsigned int modifiers = Mod1Mask;
        if (locks & 1) modifiers |= LockMask;
        if (locks & 2) modifiers |= Mod2Mask;

        XGrabButton(core->display, Button1, modifiers, client, False,
                    ButtonPressMask | PointerMotionMask | ButtonReleaseMask,
                    GrabModeSync, GrabModeAsync, None, None);
        XGrabButton(core->display, Button3, modifiers, client, False,
                    ButtonPressMask | PointerMotionMask | ButtonReleaseMask,
                    GrabModeSync, GrabModeAsync, None, None);
    }

    /* A safety net: if this window manager dies, the X server puts the client
       back on the root instead of leaving it inside a window nobody owns. */
    XAddToSaveSet(core->display, client);

    /* A mapped client's reparent produces an UnmapNotify for both the old
       parent's SubstructureNotify selection and the client's StructureNotify
       selection. Track those notifications on this frame so interleaved
       unmaps from other clients cannot consume the wrong count. */
    if (attributes.map_state == IsViewable) {
        frame->ignore_unmaps = 2;
    }

    /* WM_STATE says "this window is managed", and it is the test a task list,
       a pager or any other watcher uses to tell a client from the chrome.
       The protocol requires it of a reparenting manager, and without it
       _NET_CLIENT_LIST stays empty however many windows are open. */
    frame_set_wm_state(core, frame, NormalState);

    XSetWindowBorderWidth(core->display, client, 0);
    XReparentWindow(core->display, client, frame->frame,
                    frame_border_of(frame), frame_title_of(frame));
    XMapWindow(core->display, client);
    XMapWindow(core->display, frame->frame);

    core->frame_count++;

    wm_frame_update_transient(core, frame);
    for (int i = 0; i < core->frame_count; i++) {
        WmFrame *child = &core->frames[i];
        if (child != frame && child->transient_for == client) {
            wm_frame_update_transient(core, child);
        }
    }

    frame_publish_extents(core, frame);
    frame_notify_configure(core, frame);
    frame_read_name(core, frame);
    wm_frame_update_hints(core, frame);
    wm_frame_read_icon(core, frame);
    wm_frame_draw(core, frame);
    return frame;
}

void wm_frame_destroy(WmCore *core, WmFrame *frame, int client_gone) {
    /* A window that was fullscreen is told it is not, before it is given back
       or destroyed. The state lives in the CLIENT's own property, and a client
       that outlives this manager — one that is put back on the root below —
       would otherwise still be carrying "I am fullscreen" and would ask the
       next manager for a screen it already gave back, or draw itself at the
       screen's size inside whatever frame it was put in. */
    if (frame->fullscreen) {
        frame_publish_fullscreen_state(core, frame, 0);
        frame->fullscreen = 0;
    }

    /* The icon is this process's pixmap, not the client's, so it does not go
       away with the client and is freed here by the code that made it. */
    wm_frame_free_icon(core, frame);
    if (!client_gone) {
        frame_set_wm_state(core, frame, WithdrawnState);
        /* Put the client back where the desktop found it, so a program that
           outlives this window manager is not left fatherless. */
        XRemoveFromSaveSet(core->display, frame->client);

        /* AND TAKE BACK THE PASSIVE GRABS TAKEN ON IT, which is not tidiness.
         *
         * wm_frame_create() puts a passive button grab on every client it
         * manages, and X ties a grab to the window it was taken on, not to the
         * manager that took it. A client that outlives its frame — this branch
         * exactly: the frame is going, the program is not — therefore keeps a
         * synchronous grab over a window the frame table no longer holds, and
         * the next click on it activates a grab the manager can no longer
         * recognise. Nothing answers it, so the server holds the pointer for
         * the rest of the session: the desktop stops responding to the mouse
         * and the program under it stops too. Releasing the grabs here, before
         * the client goes back to the root, is what makes that window the
         * server's own again — as if it had never been managed. */
        XUngrabButton(core->display, Button1, AnyModifier, frame->client);
        XUngrabButton(core->display, Button3, AnyModifier, frame->client);

        XDeleteProperty(core->display, frame->client, core->net_frame_extents);
        XDeleteProperty(core->display, frame->client, core->net_wm_desktop);
        XReparentWindow(core->display, frame->client, core->root,
                        frame->x + frame_border_of(frame),
                        frame->y + frame_title_of(frame));
    }
    if (frame->buffer != None) {
        XFreePixmap(core->display, frame->buffer);
        frame->buffer = None;
    }
    if (frame->gc != None) {
        XFreeGC(core->display, frame->gc);
        frame->gc = None;
    }
    if (frame->frame != None) {
        XDestroyWindow(core->display, frame->frame);
        frame->frame = None;
    }
    if (frame->frame_colormap_owned && frame->frame_colormap != None) {
        XFreeColormap(core->display, frame->frame_colormap);
        frame->frame_colormap = None;
        frame->frame_colormap_owned = 0;
    }

    /* If the window being destroyed had keyboard focus, move focus to another
       window before removing it from the tables. Leaving focus on a dead
       client can leave the session without a focused window and, in some
       cases, make input handling behave badly after a client (such as Steam)
       closes several windows in quick succession. */
    int was_focused = (core->focused == frame->client);
    if (was_focused) {
        core->focused = 0;
    }

    for (int i = 0; i < core->frame_count; i++) {
        if (&core->frames[i] != frame &&
            core->frames[i].transient_for == frame->client) {
            if (core->frames[i].minimized_by_parent) {
                wm_frame_restore(core, &core->frames[i]);
                core->frames[i].minimized_by_parent = 0;
            }
            core->frames[i].transient_for = None;
        }
    }

    /* A window that is gone must leave the focus order too, or the switcher
       would try to activate a window the server no longer has. */
    wm_focus_forget(core, frame->client);

    Window refocus = None;
    if (was_focused) {
        WmFrame *next = wm_focus_previous(core);
        if (next) {
            refocus = next->client;
        }
    }

    /* Take the frame out of the table by moving the last one into its place.
       Order does not matter here, and this keeps the array packed. */
    int index = (int)(frame - core->frames);
    core->frames[index] = core->frames[core->frame_count - 1];
    core->frame_count--;

    wm_frame_sync_modal_shields(core);

    if (was_focused) {
        if (refocus != None) {
            WmFrame *next = wm_frame_find(core, refocus);
            if (next) {
                /* The most recently used window may be minimized. Activate it
                   so it is mapped before wm_focus_set() checks visibility. */
                wm_frame_activate(core, next);
            } else {
                XSetInputFocus(core->display, core->root, RevertToPointerRoot,
                               CurrentTime);
                XDeleteProperty(core->display, core->root,
                                core->net_active_window);
            }
        } else {
            XSetInputFocus(core->display, core->root, RevertToPointerRoot,
                           CurrentTime);
            XDeleteProperty(core->display, core->root, core->net_active_window);
        }
    }
    XFlush(core->display);
}

void wm_frame_close(WmCore *core, WmFrame *frame) {
    wm_frame_close_at(core, frame, CurrentTime);
}

void wm_frame_close_at(WmCore *core, WmFrame *frame, Time timestamp) {
    if (!core || !frame) {
        return;
    }

    if (wm_client_supports_protocol(core, frame->client,
                                    core->wm_delete_window)) {
        /* Ask, so the program can save its work and its own prompt appears. */
        XEvent event;
        memset(&event, 0, sizeof(event));
        event.xclient.type = ClientMessage;
        event.xclient.window = frame->client;
        event.xclient.message_type = core->wm_protocols;
        event.xclient.format = 32;
        event.xclient.data.l[0] = (long)core->wm_delete_window;
        event.xclient.data.l[1] = (long)timestamp;
        XSendEvent(core->display, frame->client, False, NoEventMask, &event);
    } else {
        /* A program that cannot be asked has no other way to be stopped. */
        XKillClient(core->display, frame->client);
    }
    XFlush(core->display);
}
