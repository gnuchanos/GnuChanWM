/*
 * wm_workspace.c — the desktops a window can be on.
 *
 * A workspace is not a window and not a screen: it is a number a window is
 * tagged with, and switching is mapping the frames that carry the new number
 * and unmapping the rest. That is the whole mechanism, and it is why a
 * workspace costs nothing until it has a window on it.
 *
 * There are two reasons a frame can be off screen, and they are not the same:
 *
 *   - minimised: the user put this one window away
 *   - on another workspace: the whole screen changed out from under it
 *
 * Both are "not mapped", so both have to be looked at before a frame is
 * mapped. That is what wm_workspace_apply is for: it is the one place that
 * decides whether a frame should be on screen, and every caller goes through
 * it rather than deciding for itself.
 *
 * There are two ways a window's workspace changes, and they are the mirror
 * image of each other:
 *
 *   wm_workspace_switch   the USER moves: one desk is shown and the others
 *                         are hidden, and the windows do not move at all
 *   wm_workspace_move     a WINDOW moves: the focused one is tagged with
 *                         another desk and the user stays where they are
 *
 * They differ only in which windows change and agree in everything after
 * that, which is why both end at the same place — see workspace_settle().
 *
 * How many there are comes from the script — see wm_workspace_count below —
 * and not from a constant here, so the number of keys the switcher grabs and
 * the number of labels the bar draws are decided in the one place a person
 * writes them down. Both sets of keys are bound from that same number, so a
 * session with four desks has four ways to reach one and four ways to send a
 * window to one.
 */
#include <stdio.h>

#include <X11/Xlib.h>

#include "wm_core.h"
#include "wm_desktop.h"
#include "wm_frame.h"
#include "wm_workspace.h"

int wm_workspace_count(const WmCore *core) {
    if (!core) {
        return 1;
    }
    int count = core->config.workspace_count;
    if (count < 1) {
        count = 1;
    }
    if (count > WM_WORKSPACE_MAX) {
        count = WM_WORKSPACE_MAX;
    }
    return count;
}

void wm_workspace_apply(WmCore *core) {
    WmFrame *focused = NULL;

    for (int i = 0; i < core->frame_count; i++) {
        WmFrame *frame = &core->frames[i];

        int wanted = !frame->minimized &&
                     (frame->sticky || frame->workspace == core->current_workspace);

        /* ONLY the frame is mapped and unmapped, never the client inside it.
         *
         * Windows on other workspaces used to be unmapped, which hid them from
         * the screen but also made them invisible to capture/compositing tools
         * such as OBS (window capture would go black after a layout/workspace
         * switch). Keep those frames mapped and move them off-screen instead:
         * the user cannot see them, but their contents remain available to
         * capture. Minimise still unmaps the frame because a minimised window
         * is intentionally put away by the user/program, not just hidden by a
         * workspace change. */
        XWindowAttributes attributes;
        int shown = 0;
        if (XGetWindowAttributes(core->display, frame->frame, &attributes)) {
            shown = attributes.map_state == IsViewable;
        }

        if (wanted) {
            if (frame->ws_hidden || !shown) {
                if (!shown) {
                    /* Map without raising every window: raising each in table
                       order makes the last-managed window end up on top on
                       every switch. The focused window on this workspace is
                       raised once below. */
                    XMapWindow(core->display, frame->frame);
                }
                XMoveWindow(core->display, frame->frame, frame->x, frame->y);
                frame->ws_hidden = 0;
                wm_frame_draw(core, frame);
            }
        } else if (frame->minimized) {
            frame->ws_hidden = 0;
        } else {
            /* Hidden by workspace: keep mapped for capture, move off-screen. */
            if (!shown) {
                XMapWindow(core->display, frame->frame);
            }
            if (!frame->ws_hidden) {
                XMoveWindow(core->display, frame->frame, -32000, -32000);
                frame->ws_hidden = 1;
            }
        }
    }

    if (core->focused != None) {
        focused = wm_frame_find(core, core->focused);
        if (focused &&
            (focused->workspace == core->current_workspace || focused->sticky) &&
            !focused->minimized) {
            wm_frame_raise(core, focused);
        }
    }

    XFlush(core->display);
}

/* Move the keyboard off a window that is no longer on `workspace`.
 *
 * Both of the things that change which workspace a window is on need this: a
 * switch moves the USER away from the window, and a move sends the WINDOW away
 * from the user. Either way the window the keyboard is on is no longer on the
 * screen, and the keyboard has to land on one that is.
 *
 * The window it lands on is the most recently used one that is still here,
 * which is the order the switcher walks and for the same reason: the window
 * the user was in before this one is the one they are most likely to want
 * next, and that order is already kept for exactly this.
 *
 * It runs BEFORE the map and unmap, while every window is still where it was.
 * The search asks whether each candidate is viewable, and that is a question
 * the server answers about the window as it is at that moment — a window that
 * was unmapped a moment ago is reported as not viewable until the server has
 * processed the change, so a focus decided after the unmap would be a focus on
 * nothing. */
static void workspace_focus_stay(WmCore *core, int workspace) {
    Window next = None;

    if (core->focused == None) {
        return;
    }

    WmFrame *focused = wm_frame_find(core, core->focused);
    if (focused &&
        (focused->workspace == workspace || focused->sticky) &&
        !focused->minimized) {
        return;     /* the keyboard is already somewhere it can stay */
    }

    for (int i = 0; i < core->focus_history_count; i++) {
        WmFrame *candidate = wm_frame_find(core, core->focus_history[i]);
        if (candidate &&
            (candidate->workspace == workspace || candidate->sticky) &&
            !candidate->minimized) {
            next = candidate->client;
            break;
        }
    }

    if (next != None) {
        core->focused = 0;
        wm_focus_set(core, next);
    } else {
        /* Nothing here to focus: the keyboard goes to the root, which is where
           it starts and where the key grabs still reach this manager. */
        core->focused = 0;
        XSetInputFocus(core->display, core->root, RevertToPointerRoot,
                       CurrentTime);
    }
}

/* Moving windows on and off screen generates EnterNotify events for the
   pointer's current position. The focus module follows those events, so a
   switch would leave focus on whatever window ended up under the cursor rather
   than the window this workspace remembers. Drop them before returning to the
   event loop; the intended focus is reasserted below. */
static Bool workspace_is_enter_notify(Display *display, XEvent *event,
                                      XPointer arg) {
    (void)display;
    (void)arg;
    return event->type == EnterNotify;
}

/* Show and hide so that exactly `workspace`'s windows are on screen, with the
   keyboard looked after and the bar told that the answer changed.
 *
 * A switch and a move differ in WHICH windows they change and agree in
 * everything after that, so the part they agree on is written once here. */
static void workspace_settle(WmCore *core, int workspace) {
    /* The keyboard first, while every window is still where it was — see
       workspace_focus_stay(). */
    workspace_focus_stay(core, workspace);

    wm_workspace_apply(core);

    /* Reassert focus/raise for the workspace's active window after mapping so
       the window that should be in front stays in front on return. */
    if (core->focused != None) {
        WmFrame *focused = wm_frame_find(core, core->focused);
        if (focused &&
            (focused->workspace == workspace || focused->sticky) &&
            !focused->minimized) {
            wm_frame_raise(core, focused);
            wm_focus_set(core, focused->client);
        }
    }

    /* Tell the root which desktop is current, so a pager or a dock follows the
       switch rather than showing the windows of the desk the user just left.
       It is published for every switch, whether a window moved or not: the
       number the dock reads is the one this writes. */
    core_publish_desktops(core);

    /* The layout widget draws the workspaces and says which one is current, so
       both a switch and a move make it wrong until it is drawn again. It is
       drawn here rather than on a timer because this is the one moment the
       answer changes — and a move changes it too: the window that left the
       screen is one of the windows the bar was drawn from. */
    wm_desktop_repaint(core);

    /* Discard pointer-crossing events generated while windows were moved, then
       reassert the intended focus/raise in case any were processed before we
       got here. */
    {
        XEvent ignored;
        while (XCheckIfEvent(core->display, &ignored, workspace_is_enter_notify,
                             (XPointer)0)) {
        }
    }
    if (core->focused != None) {
        WmFrame *focused = wm_frame_find(core, core->focused);
        if (focused &&
            (focused->workspace == workspace || focused->sticky) &&
            !focused->minimized) {
            wm_frame_raise(core, focused);
            wm_focus_set(core, focused->client);
        }
    }
}

void wm_workspace_switch(WmCore *core, int workspace) {
    if (workspace < 0 || workspace >= wm_workspace_count(core)) {
        return;
    }
    if (workspace == core->current_workspace) {
        return;
    }

    core->current_workspace = workspace;
    workspace_settle(core, workspace);

    fprintf(stderr, "gnuchanwm: workspace %d of %d\n",
            workspace, wm_workspace_count(core));
}

void wm_workspace_move(WmCore *core, int workspace) {
    WmFrame *frame;

    if (workspace < 0 || workspace >= wm_workspace_count(core)) {
        return;
    }
    if (core->focused == None) {
        return;
    }

    frame = wm_frame_find(core, core->focused);
    if (!frame) {
        return;
    }
    /* Sending a window to the desk it is already on is not a move, and doing
       the work anyway would unmap and remap the window the user is typing in
       — seen from the outside as that window blinking for no reason. */
    if (frame->workspace == workspace) {
        return;
    }

    /* The window is tagged with the desk it is going to, and marked as having
       been put there. The mark is what the frame draws it in a colour of its
       own for — see wm_frame_draw — so a hand that has sent three windows to
       three desks can still see which they were after the fact. It is cleared
       when the window is next focused, because by then the user has found it
       again and the mark has done its job. */
    frame->workspace = workspace;
    frame->moved = 1;
    /* The client's own desktop property is updated with it, so a dock reading
       _NET_WM_DESKTOP sees the window on the desk it was sent to and not on
       the one it left. */
    wm_frame_publish_desktop(core, frame);

    /* And the user goes with it. This is the half that makes the key worth
       pressing: a window sent to a desk the user is not on is a window that
       vanished, and the next thing they do is switch to find it. Doing both is
       what every desktop's "move to workspace N" does, and leaving the second
       half out is what made this one feel like the window had been lost.

       wm_workspace_switch() is what does the rest — the map and unmap, the
       keyboard, the bar — and it is called rather than repeated here so a move
       and a switch cannot come to differ in any of it. It returns early for
       the desk the user is already on, which is the case where the window went
       to where they already were. */
    wm_workspace_switch(core, workspace);

    fprintf(stderr, "gnuchanwm: window '%s' moved to workspace %d of %d\n",
            frame->has_name && frame->name[0] ? frame->name : "window",
            workspace, wm_workspace_count(core));
}

void wm_workspace_step(WmCore *core, int steps) {
    int count = wm_workspace_count(core);
    if (count <= 1) {
        return;
    }

    /* Wrapping by modulo, with the count added first so a negative step is
       still a walk forward round the ring: stepping back one from the first
       workspace has to land on the last one, not on a number below zero. */
    int next = (core->current_workspace + steps) % count;
    if (next < 0) {
        next += count;
    }
    wm_workspace_switch(core, next);
}

void wm_workspace_place(WmCore *core, struct WmFrame *frame) {
    if (!frame) {
        return;
    }
    frame->workspace = core->current_workspace;
}

static int workspace_init(WmCore *core) {
    core->current_workspace = 0;
    /* Publish the starting desktop and the count as soon as the module starts,
       so a program that reads them before the first switch finds an answer
       rather than a missing property. */
    core_publish_desktops(core);
    return 0;
}

const WmModule wm_workspace_module = {
    .name = "workspace",
    .init = workspace_init,
    .event = NULL,
    .tick = NULL,
    .interval_ms = 0,
    .cleanup = NULL,
};
