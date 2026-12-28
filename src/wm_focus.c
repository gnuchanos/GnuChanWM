/*
 * wm_focus.c — input focus follows the pointer and the click.
 *
 * The manager is the only thing allowed to move the input focus: a client that
 * calls XSetInputFocus itself is ignored by the server while one is running, so
 * if this module did nothing the keyboard would go nowhere. It keeps
 * core->focused in step with what the server is told, because every other
 * module reads that field to know which window is "the current one".
 *
 * What arrives here is a window the pointer or the click landed on, and that is
 * often a frame — the title bar the manager owns — rather than the client
 * inside it. Focusing a frame would send the keyboard to a window with no
 * input, so every window is resolved to the client it holds before anything is
 * done with it. That resolution is the whole reason this module knows about
 * frames at all.
 *
 * The module also keeps the order the windows were last used in. That order is
 * not the frame table's: the table is creation order, and a user does not work
 * through their windows in the order they were opened. It is kept here because
 * this is the one place that knows a focus change has happened, and it is what
 * the switcher key reads to mean "the window before this one".
 */
#include <stdio.h>
#include <string.h>

#include "wm_core.h"
#include "wm_frame.h"

/* Note that a window is now the most recent one, moving it to the front of the
   order if it was already in it. The order holds each window once: a window
   seen twice would take two presses of the key to pass. */
static void focus_history_push(WmCore *core, Window window) {
    if (window == None) {
        return;
    }

    int found = -1;
    for (int i = 0; i < core->focus_history_count; i++) {
        if (core->focus_history[i] == window) {
            found = i;
            break;
        }
    }
    if (found == 0) {
        return;   /* already the most recent */
    }

    int count = core->focus_history_count;
    if (found > 0) {
        /* Move it up, closing the gap it leaves behind. */
        for (int i = found; i > 0; i--) {
            core->focus_history[i] = core->focus_history[i - 1];
        }
    } else {
        /* A window not in the order goes on the front, and the oldest falls
           off the end when the order is full. The one dropped is the least
           recently used, which is the one no longer worth a key press. */
        if (count == WM_MAX_FRAMES) {
            count--;
        }
        for (int i = count; i > 0; i--) {
            core->focus_history[i] = core->focus_history[i - 1];
        }
        core->focus_history_count = count + 1;
    }
    core->focus_history[0] = window;
}

void wm_focus_forget(WmCore *core, Window window) {
    if (window == None) {
        return;
    }
    for (int i = 0; i < core->focus_history_count; i++) {
        if (core->focus_history[i] != window) {
            continue;
        }
        for (int j = i; j + 1 < core->focus_history_count; j++) {
            core->focus_history[j] = core->focus_history[j + 1];
        }
        core->focus_history_count--;
        return;
    }
}

WmFrame *wm_focus_previous(WmCore *core) {
    /* The front of the order is the window that is focused now, so the
       previous one is the first entry after it that still exists on the
       current workspace. Entries are checked against the frame table because
       a window can be named here after it is gone; this must never offer a
       window the manager no longer has. Staying on the current workspace
       keeps Alt+Tab from jumping to a window the user cannot see on this
       desktop. */
    for (int i = 0; i < core->focus_history_count; i++) {
        Window window = core->focus_history[i];
        if (window == core->focused) {
            continue;
        }
        WmFrame *frame = wm_frame_find(core, window);
        if (frame &&
            (frame->workspace == core->current_workspace || frame->sticky)) {
            return frame;
        }
    }
    return NULL;
}

/* The window that should actually take keyboard focus for one that was entered
   or clicked, or None when the window has no keyboard to take.
 *
 * Three things arrive here and only two of them are windows the keyboard
 * belongs on:
 *
 *   a client        itself                  the keyboard goes there
 *   a frame         the client inside it    the title bar is the manager's own
 *                                           window and has no input of its own
 *   the root        itself                  no window is focused
 *   anything else   None                    the bar, the menu, a dock
 *
 * The last case is the one that matters. The bar and the menu are the
 * manager's own override-redirect windows and they sit above the windows, so
 * moving the pointer onto the bar and off it again is a stream of EnterNotify
 * events naming a window that is not a client. Focusing one would send the
 * keyboard to a window with nothing to type into — and because every focus
 * change redraws the frame that lost it, each pass over the bar repainted
 * whatever window was underneath, which is what made a window that nobody was
 * touching flicker. Returning None drops those events instead: they are the
 * manager's own chrome and the focus simply does not move. */
static Window focus_target(WmCore *core, Window window) {
    /* Override-redirect windows manage their own focus and stacking. */
    XWindowAttributes attr;
    if (XGetWindowAttributes(core->display, window, &attr)) {
        if (attr.override_redirect) {
            return None;
        }
    }
    
    WmFrame *frame = wm_frame_find_by_frame(core, window);
    if (frame) {
        return frame->client;
    }
    if (wm_frame_find(core, window)) {
        return window;
    }
    
    /* Resolve widget child windows to their managed top-level client. */
    Window walk = window;
    for (int depth = 0; depth < 32 && walk != None && walk != core->root; depth++) {
        if (wm_frame_find(core, walk)) {
            return walk;
        }
        
        /* Walk up the window hierarchy */
        Window root_return = None;
        Window parent_return = None;
        Window *children = NULL;
        unsigned int count = 0;
        if (!XQueryTree(core->display, walk, &root_return, &parent_return,
                        &children, &count)) {
            break;
        }
        if (children) {
            XFree(children);
        }
        if (parent_return == None || parent_return == walk) {
            break;
        }
        walk = parent_return;
    }
    
    if (window == core->root) {
        return window;
    }
    return None;
}

static int focus_modal_visible(WmCore *core, WmFrame *frame) {
    if (!frame || frame->minimized ||
        (frame->workspace != core->current_workspace && !frame->sticky)) {
        return 0;
    }

    XWindowAttributes attributes;
    return XGetWindowAttributes(core->display, frame->client, &attributes) &&
           attributes.map_state == IsViewable;
}

static WmFrame *focus_modal_descendant(WmCore *core, WmFrame *parent,
                                       Window *seen, int *seen_count) {
    if (!parent || *seen_count >= WM_MAX_FRAMES) {
        return NULL;
    }
    for (int i = 0; i < *seen_count; i++) {
        if (seen[i] == parent->client) {
            return NULL;
        }
    }
    seen[(*seen_count)++] = parent->client;

    for (int i = core->frame_count - 1; i >= 0; i--) {
        WmFrame *child = &core->frames[i];
        if (child == parent || child->transient_for != parent->client ||
            !focus_modal_visible(core, child)) {
            continue;
        }
        WmFrame *nested = focus_modal_descendant(core, child, seen, seen_count);
        if (nested) {
            return nested;
        }
        if (child->modal) {
            return child;
        }
    }
    return NULL;
}

static int focus_client(WmCore *core, Window window) {
    XWMHints *hints = XGetWMHints(core->display, window);
    int accepts_input = !hints || !(hints->flags & InputHint) || hints->input;
    if (hints) {
        XFree(hints);
    }

    int takes_focus =
        wm_client_supports_protocol(core, window, core->wm_take_focus);

    if (!accepts_input && !takes_focus) {
        return 0;
    }

    /* Some clients (notably Wine/Proton) advertise InputHint=false but still
       expect the WM to push focus, or fail to act on WM_TAKE_FOCUS. Try
       XSetInputFocus as well for compatibility. */
    if (accepts_input || takes_focus) {
        XSetInputFocus(core->display, window, RevertToPointerRoot, CurrentTime);
    }
    if (takes_focus) {
        XEvent event;
        memset(&event, 0, sizeof(event));
        event.xclient.type = ClientMessage;
        event.xclient.window = window;
        event.xclient.message_type = core->wm_protocols;
        event.xclient.format = 32;
        event.xclient.data.l[0] = (long)core->wm_take_focus;
        event.xclient.data.l[1] = CurrentTime;
        XSendEvent(core->display, window, False, NoEventMask, &event);
    }
    return 1;
}

static void focus_set_net_wm_state_focused(WmCore *core, Window window, int on) {
    if (window == None || window == core->root || core->net_wm_state == None ||
        core->net_wm_state_focused == None) {
        return;
    }

    wm_state_set_atom(core, window, core->net_wm_state_focused, on);
}

void wm_focus_set(WmCore *core, Window window) {
    if (window == None) {
        return;
    }

    /* Clicking the desktop means "no window has the keyboard", not "the root
       window is the active window". EWMH readers — a task list, a pager —
       expect _NET_ACTIVE_WINDOW to name a client or to be absent; publishing
       the root's id there made every reader treat the desktop as a window and
       left core->focused pointing at something no frame could ever match. */
    if (window == core->root) {
        wm_focus_clear(core);
        return;
    }

    WmFrame *requested = wm_frame_find(core, window);
    if (requested) {
        Window seen[WM_MAX_FRAMES];
        int seen_count = 0;
        WmFrame *modal =
            focus_modal_descendant(core, requested, seen, &seen_count);
        if (modal) {
            wm_frame_raise(core, modal);
            window = modal->client;
        }
    }

    XWindowAttributes attributes;
    if (!XGetWindowAttributes(core->display, window, &attributes)) {
        return;
    }
    if (attributes.map_state != IsViewable) {
        return;
    }

    /* Windows on other workspaces are kept mapped off-screen for capture, so
       IsViewable alone is not enough. Never give keyboard focus to a window the
       user cannot see on the current workspace. */
    {
        WmFrame *frame = wm_frame_find(core, window);
        if (frame && frame->workspace != core->current_workspace && !frame->sticky) {
            return;
        }
    }

    if (core->focused == window) {
        return;
    }

    if (!focus_client(core, window)) {
        return;
    }

    Window previous = core->focused;
    core->focused = window;

    /* A window that has just been focused is no longer "the one you sent
       away". Super+Shift+N marks a window so it can be found again on the desk
       it went to — see WmFrame.moved — and focusing it is exactly the act of
       having found it, so the mark comes off here.
     *
     * It is cleared before the redraw below rather than after, because that
     * redraw is what puts the border back to the ordinary colour: clearing it
     * afterwards would leave the mark on screen until something else happened
     * to repaint the window. */
    {
        WmFrame *arrived = wm_frame_find(core, window);
        if (arrived && arrived->moved) {
            arrived->moved = 0;
        }
        if (arrived && arrived->urgent) {
            arrived->urgent = 0;
            wm_state_set_atom(core, window,
                              core->net_wm_state_demands_attention, 0);
        }
    }

    /* The window just focused is now the most recently used one, so it goes to
       the front of the order before anything reads it. */
    focus_history_push(core, window);

    /* Tell the window and everyone watching which window is active. This is
       what a task list highlights and what makes a window title bold. */
    XChangeProperty(core->display, core->root, core->net_active_window,
                    XA_WINDOW, 32, PropModeReplace,
                    (unsigned char *)&window, 1);
    focus_set_net_wm_state_focused(core, previous, 0);
    focus_set_net_wm_state_focused(core, window, 1);

    /* Redraw both the window that lost the focus and the one that gained it:
       the bar and the outline of each are drawn in the colour that says which
       is which, so a change of focus is a change to two windows. */
    wm_manage_frame(core, window);
    if (previous != None) {
        wm_manage_frame(core, previous);
    }
}

void wm_focus_click(WmCore *core, Window window) {
    wm_focus_set(core, window);
}

void wm_focus_clear(WmCore *core) {
    if (!core || core->display == NULL) {
        return;
    }

    Window previous = core->focused;
    if (previous == None || previous == core->root) {
        core->focused = None;
        XSetInputFocus(core->display, core->root, RevertToPointerRoot,
                       CurrentTime);
        XDeleteProperty(core->display, core->root, core->net_active_window);
        return;
    }

    core->focused = None;
    XSetInputFocus(core->display, core->root, RevertToPointerRoot,
                   CurrentTime);
    XDeleteProperty(core->display, core->root, core->net_active_window);
    focus_set_net_wm_state_focused(core, previous, 0);
    wm_manage_frame(core, previous);
}

void wm_focus_activate(WmCore *core, WmFrame *frame) {
    if (!core || !frame) {
        return;
    }

    for (int depth = 0; frame && frame->minimized_by_parent &&
                         depth < WM_MAX_FRAMES; depth++) {
        WmFrame *parent = wm_frame_find(core, frame->transient_for);
        if (!parent || !parent->minimized) {
            break;
        }
        frame = parent;
    }

    if (frame->workspace != core->current_workspace) {
        wm_workspace_switch(core, frame->workspace);
    }
    if (frame->minimized) {
        wm_frame_restore(core, frame);
        XSync(core->display, False);
    }

    /* Raising a window can generate EnterNotify under a stationary pointer.
       Such crossings must not undo an explicit keyboard/dock activation. */
    Window root_return, child_return;
    int rx, ry, wx, wy;
    unsigned int mask;
    if (XQueryPointer(core->display, core->root, &root_return, &child_return,
                      &rx, &ry, &wx, &wy, &mask)) {
        core->focus_crossing_guard = 1;
        core->focus_guard_x = rx;
        core->focus_guard_y = ry;
    }
    wm_frame_raise(core, frame);
    wm_focus_set(core, frame->client);
}

static int focus_init(WmCore *core) {
    /* Focus the root on start: with no window focused, key events go to the
       root and the key module's grabs still reach us. */
    XSetInputFocus(core->display, core->root, RevertToPointerRoot, CurrentTime);
    core->focused = 0;
    return 0;
}

void wm_focus_sanitize(WmCore *core) {
    if (!core || core->focused == None || core->focused == core->root) {
        return;
    }

    XWindowAttributes attributes;
    int viewable = XGetWindowAttributes(core->display, core->focused, &attributes) &&
                   attributes.map_state == IsViewable;
    WmFrame *focused = wm_frame_find(core, core->focused);
    int on_workspace = !focused ||
                       ((focused->workspace == core->current_workspace || focused->sticky) &&
                        !focused->minimized);
    if (viewable && on_workspace) {
        return;
    }

    /* The focused client is gone, no longer on screen, or lives on another
       workspace (kept mapped off-screen for capture). Move focus to a sane
       window so keyboard handling does not remain tied to a stale client.
       Keep core->focused set until wm_focus_previous() has skipped this stale
       entry; clearing it first makes the history choose the same window again. */
    Window stale = core->focused;
    WmFrame *next = wm_focus_previous(core);
    if (next) {
        /* The previous window may be minimized. Activation restores it before
           setting focus, whereas wm_focus_set() alone correctly rejects its
           unmapped client. */
        wm_frame_activate(core, next);
        return;
    }

    wm_focus_clear(core);
    if (!wm_frame_find(core, stale)) {
        wm_focus_forget(core, stale);
    }
}

static void focus_tick(WmCore *core) {
    wm_focus_sanitize(core);
}

static void focus_event(WmCore *core, XEvent *event) {
    switch (event->type) {
    case EnterNotify: {
        if (core->focus_crossing_guard) {
            if (event->xcrossing.x_root == core->focus_guard_x &&
                event->xcrossing.y_root == core->focus_guard_y)
                break;
            core->focus_crossing_guard = 0;
        }
        /* Focus follows the pointer, but only on a real crossing into the
           window. NotifyInferior means the pointer moved inside the window's
           own descendants, not into the window itself — refocusing there makes
           focus jump back while the user is already working in the window.
           Virtual crossings are the pointer moving "through" because stacking
           changed, not because the hand moved to this window.
         *
         * A fullscreen window keeps focus while the pointer wanders: games and
         * Wine/Proton often run without a pointer grab, so the cursor can leave
         * the window and EnterNotify on root would otherwise steal keyboard focus.
         * Explicit clicks and key actions still change focus. */
        if (core->config.focus_follows_mouse &&
            event->xcrossing.mode == NotifyNormal &&
            event->xcrossing.detail != NotifyInferior &&
            event->xcrossing.detail != NotifyVirtual) {
            Window target = focus_target(core, event->xcrossing.window);
            if (target != None) {
                WmFrame *focused = wm_frame_find(core, core->focused);
                if (focused && wm_frame_is_fullscreen(focused) &&
                    target != core->focused) {
                    break;
                }
                wm_focus_set(core, target);
            }
        }
        break;
    }
    case ButtonPress: {
        WmFrame *shielded = wm_frame_find_by_modal_shield(
            core, event->xbutton.window);
        if (shielded) {
            wm_focus_set(core, shielded->client);
            break;
        }

        /* A click with a button the script did NOT call "select" is not the
           manager's: "none" leaves it to the program under the pointer, and
           the menu, paste and workspace actions are answered by their own
           modules. Only a select click focuses and raises here. */
        if (wm_config_mouse_action(&core->config, event->xbutton.button) !=
            WM_MOUSE_SELECT) {
            break;
        }
        Window client = focus_target(core, event->xbutton.window);
        if (client == None) {
            /* Some games/fullscreen apps use override-redirect or otherwise
               unmanaged windows. An explicit click should still be able to give
               them keyboard focus. */
            XWindowAttributes attr;
            Window target = event->xbutton.window;
            if (XGetWindowAttributes(core->display, target, &attr) &&
                attr.map_state == IsViewable && attr.width >= 200 && attr.height >= 200) {
                client = target;
            }
        }
        wm_focus_click(core, client);
        /* Clicking a window brings it forward, which is what makes a stack of
           windows usable: without this the one that was opened last is on top
           for ever. */
        WmFrame *frame = wm_frame_find(core, client);
        if (frame) {
            wm_frame_raise(core, frame);
        }
        break;
    }
    case UnmapNotify:
    case DestroyNotify:
        /* A client that disappears (e.g. minimized to tray, withdrawn, or
           closed rapidly) must not leave stale keyboard focus behind. */
        wm_focus_sanitize(core);
        break;
    default:
        break;
    }
}

const WmModule wm_focus_module = {
    .name = "focus",
    .init = focus_init,
    .event = focus_event,
    .tick = focus_tick,
    .interval_ms = 250,
    .cleanup = NULL,
};
