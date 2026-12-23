/*
 * wm_manage.c — takes over new windows, and keeps the frame table true.
 *
 * The root redirects structure, so a client's MapRequest arrives here instead
 * of the server mapping it. What this module decides is whether the window is
 * one to manage at all (a dock or a splash asks not to be) and, when it is,
 * hands it to the frame module, which wraps it in a title bar.
 *
 * Everything after that is bookkeeping: a client that resized, renamed itself
 * or went away has to be reflected in the frame it lives in, or the bar and
 * the window under it stop agreeing.
 *
 * ============================================================================
 * !! PERFORMANS UYARISI — BU DOSYADA BIR CPU DONGUSU TUZAGI VAR !!
 *
 * _NET_WM_STATE bir property'dir ve iki yonlu bir tuzak tasir. WM onu burada
 * OKUR (manage_property) ve wm_frame_set_fullscreen() uzerinden AYNI client'a
 * geri YAZAR (bkz. wm_frame.c: frame_publish_fullscreen_state). Client'a
 * PropertyChangeMask secili oldugu icin (bkz. wm_frame_create), WM'nin KENDI
 * yazmasi yeni bir PropertyNotify uretir ve manage_property() yeniden cagrilir.
 *
 * manage_property() icindeki "wanted != wm_frame_is_fullscreen(frame)" kontrolu
 * KALDIRILIRSA su sonsuz dongu olusur:
 *
 *      oku -> set_fullscreen -> YAZ -> PropertyNotify -> oku -> YAZ -> ...
 *
 * Bu dongu log'suz doner ve oyun/fullscreen bir pencere acikken GnuChanWM ile
 * Xorg'u %80-100 CPU'ya cikarir; masaustu bostayken %0 gorunur (teshis edilen
 * belirti tam buydu). Kontrolu kaldirma.
 *
 * ============================================================================
 * !! IKINCI TUZAK — FULLSCREEN PENCERENIN GEOMETRI ISTEGI REDDEDILIR !!
 *
 * (Bkz. manage_configure icindeki "if (wm_frame_is_fullscreen(frame)) return;")
 *
 * Wine bir oyunu fullscreen acinca, oyun kendini root'ta sanip HER KAREDE
 * kendini (0,0)'a tasir ve ekran boyutuna getirir. Frame'e
 * SubstructureRedirectMask secildigi icin (bkz. wm_frame_create) bu istek
 * buraya ConfigureRequest olarak duser.
 *
 * EGER bu istek UYGULANIRSA: client (0,0)'a gidip frame'in baslik cubugunu ve
 * kenarligini orter ("title bar/border gorunmuyor" hatasi), kabı da ekran
 * boyutuna buyutur. WM her karede geri alirsa oyunla saniyede ~60 kez
 * cekisir ("titreme / yukari asagi oynama / performans bitiyor" hatasi).
 *
 * BU YUZDEN fullscreen pencerenin geometri ConfigureRequest'i REDDEDILIR.
 * Oyun kendi konumunu/boyutunu degistiremez; chrome gorunur kalir ve cekisme
 * olmaz. Stacking istegi geometri degisikliginden bagimsiz ele alinabilir.
 * ============================================================================
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <X11/Xutil.h>

#include "wm_core.h"
#include "wm_frame.h"
#include "wm_frame_internal.h"

/* Whether a window asks not to be managed. A dock or a splash is the program
   telling us it is not a normal client window; a panel with a title bar drawn
   around it is what happens when this test is not made. */
static int manage_is_unmanaged_type(WmCore *core, Window window) {
    XWindowAttributes attributes;
    if (!XGetWindowAttributes(core->display, window, &attributes)) {
        return 1;
    }
    if (attributes.override_redirect) {
        return 1;
    }
    /* A window that is not viewable is not one to decorate: it is either
       already gone or has never been shown. */
    if (attributes.class == InputOnly) {
        return 1;
    }

    Atom dock = wm_atom(core, "_NET_WM_WINDOW_TYPE_DOCK");
    Atom splash = wm_atom(core, "_NET_WM_WINDOW_TYPE_SPLASH");
    Atom desktop = wm_atom(core, "_NET_WM_WINDOW_TYPE_DESKTOP");
    Atom notification = wm_atom(core, "_NET_WM_WINDOW_TYPE_NOTIFICATION");
    Atom tooltip = wm_atom(core, "_NET_WM_WINDOW_TYPE_TOOLTIP");
    Atom popup_menu = wm_atom(core, "_NET_WM_WINDOW_TYPE_POPUP_MENU");
    Atom dropdown_menu = wm_atom(core, "_NET_WM_WINDOW_TYPE_DROPDOWN_MENU");
    Atom combo = wm_atom(core, "_NET_WM_WINDOW_TYPE_COMBO");
    Atom dnd = wm_atom(core, "_NET_WM_WINDOW_TYPE_DND");
    Atom menu = wm_atom(core, "_NET_WM_WINDOW_TYPE_MENU");
    Atom utility = wm_atom(core, "_NET_WM_WINDOW_TYPE_UTILITY");
    Atom dialog = wm_atom(core, "_NET_WM_WINDOW_TYPE_DIALOG");

    Atom actual_type = None;
    int actual_format = 0;
    unsigned long items = 0;
    unsigned long after = 0;
    unsigned char *data = NULL;
    int unmanaged = 0;
    int is_utility = 0;
    int is_dialog = 0;

    if (XGetWindowProperty(core->display, window, core->net_wm_window_type,
                           0, 32, False, XA_ATOM, &actual_type, &actual_format,
                           &items, &after, &data) == Success) {
        if (data && actual_type == XA_ATOM && actual_format == 32) {
            Atom *atoms = (Atom *)data;
            for (unsigned long i = 0; i < items; i++) {
                if (atoms[i] == dock || atoms[i] == splash ||
                    atoms[i] == desktop ||
                    atoms[i] == notification || atoms[i] == tooltip ||
                    atoms[i] == popup_menu || atoms[i] == dropdown_menu ||
                    atoms[i] == combo || atoms[i] == dnd ||
                    atoms[i] == menu) {
                    unmanaged = 1;
                }
                if (atoms[i] == utility) {
                    is_utility = 1;
                }
                if (atoms[i] == dialog) {
                    is_dialog = 1;
                }
            }
        }
        if (data) {
            XFree(data);
        }
    }
    if (unmanaged) {
        return 1;
    }

    /* Steam and similar clients sometimes show notification/toast popups as
       transient UTILITY/DIALOG windows without setting
       _NET_WM_WINDOW_TYPE_NOTIFICATION. Framing them gives them a title bar and
       can interact badly with their own rendering; leaving them unmanaged lets
       the client place and draw them as intended. */
    if (is_utility || is_dialog) {
        Window transient_for = None;
        if (XGetTransientForHint(core->display, window, &transient_for) &&
            transient_for != None) {
            XClassHint class_hint;
            memset(&class_hint, 0, sizeof(class_hint));
            if (XGetClassHint(core->display, window, &class_hint)) {
                int steam_like = 0;
                if (class_hint.res_name &&
                    strcasecmp(class_hint.res_name, "steam") == 0) {
                    steam_like = 1;
                }
                if (class_hint.res_name &&
                    strcasecmp(class_hint.res_name, "steamwebhelper") == 0) {
                    steam_like = 1;
                }
                if (class_hint.res_class &&
                    strcasecmp(class_hint.res_class, "steam") == 0) {
                    steam_like = 1;
                }
                if (class_hint.res_class &&
                    strcasecmp(class_hint.res_class, "steamwebhelper") == 0) {
                    steam_like = 1;
                }
                if (class_hint.res_name) {
                    XFree(class_hint.res_name);
                }
                if (class_hint.res_class) {
                    XFree(class_hint.res_class);
                }
                if (steam_like) {
                    return 1;
                }
            }
        }
    }

    return 0;
}

static void manage_set_modal(WmCore *core, WmFrame *frame, int modal) {
    if (frame->modal == modal) {
        return;
    }

    frame->modal = modal;
    wm_frame_sync_modal_shields(core);
    if (modal) {
        wm_frame_raise(core, frame);
        wm_focus_set(core, frame->client);
    } else if (core->focused == frame->client &&
               frame->transient_for != None) {
        WmFrame *parent = wm_frame_find(core, frame->transient_for);
        if (parent) {
            wm_focus_set(core, parent->client);
        }
    }
}

/* The window states a client opened with.
 *
 * A client may set _NET_WM_STATE before it is mapped. Read fullscreen and
 * modal states together so the initial focus decision already knows whether a
 * transient dialog must keep focus from its parent.
 *
 * The property is read through XA_ATOM, which is what the protocol says the
 * _NET_WM_STATE list is made of. */
static void manage_read_state_hints(WmCore *core, WmFrame *frame) {
    int fullscreen = 0;
    int modal = 0;
    if (wm_state_has_atom(core, frame->client,
                          core->net_wm_state_fullscreen, &fullscreen) != 0 ||
        wm_state_has_atom(core, frame->client,
                          core->net_wm_state_modal, &modal) != 0) {
        return;
    }

    frame->modal = modal;
    wm_frame_sync_modal_shields(core);
    if (fullscreen) {
        wm_frame_set_fullscreen(core, frame, 1);
    }
}

static void manage_map(WmCore *core, Window window) {
    if (manage_is_unmanaged_type(core, window)) {
        /* Mapped as the program asked, with no frame: it said it is not a
           window to decorate. A notification or transient popup should also
           appear above other windows, so it is raised after being mapped. */
        XWindowAttributes attributes;
        if (XGetWindowAttributes(core->display, window, &attributes)) {
            fprintf(stderr,
                    "gnuchanwm: manage: window 0x%lx NOT framed "
                    "(override_redirect=%d, %dx%d)\n",
                    (unsigned long)window, attributes.override_redirect,
                    attributes.width, attributes.height);
        }
        XMapWindow(core->display, window);
        XRaiseWindow(core->display, window);
        return;
    }

    WmFrame *frame = wm_frame_create(core, window);
    if (!frame) {
        /* Already framed, or the table is full. Either way the window is
           mapped so it is not lost. */
        XMapWindow(core->display, window);
        return;
    }

    fprintf(stderr,
            "gnuchanwm: manage: window 0x%lx framed (client %dx%d, "
            "fullscreen-hint read next)\n",
            (unsigned long)window, frame->client_width, frame->client_height);

    /* Initial fullscreen and modal states are read before focus is assigned. */
    manage_read_state_hints(core, frame);

    wm_focus_set(core, window);
}

/* A window the manager created for its own UI — the bar editor — maps without
   a MapRequest, because a client's map is what the server redirects to us and
   ours is not a client's. It still wants exactly the same frame, title bar and
   focus as any other window, so the editor hands it to the same path a new
   client would take rather than drawing a title bar of its own. */
void wm_manage_adopt(WmCore *core, Window window) {
    manage_map(core, window);
}

/* The EWMH fullscreen request, as a client sends it.
 *
 * The message arrives on the ROOT and names the client in its window field; it
 * is a ClientMessage with message_type _NET_WM_STATE, the action in data.l[0],
 * the property being changed in data.l[1] and a second property in data.l[2]
 * (which this manager does not use — it is for a client that wants two states
 * changed at once, and there is only one state here).
 *
 * The action is a small number and not an atom, which is the one part of EWMH
 * that is easy to get wrong:
 *     0 remove, 1 add, 2 toggle.
 * A toggle is answered against the state the window is in NOW, so two toggles
 * never both turn it on.
 *
 * A message about a window this manager does not hold is ignored rather than
 * answered: it is a client that is not managed, and there is nothing to change
 * about it. */
/* The EWMH activation request, as the dock (and any task list or pager) sends
   it. It arrives on the ROOT and names the client in its window field; it is a
   ClientMessage with message_type _NET_ACTIVE_WINDOW, a source indication in
   data.l[0] and a timestamp in data.l[1].
 *
 * Without an answer here, a program that asks this manager to bring a window
 * forward — the dock's category list clicking a row, a task list clicking an
 * entry — is asking nothing: the request is dropped and the window the user
 * chose stays where it is. The manager already knows what "go to this window"
 * means (wm_frame_activate: restore, raise, focus), so this is only the wire
 * that carries the request to it.
 *
 * The source and timestamp are what separate that click from a program trying
 * to raise itself over the window the user is typing in. See the checks in the
 * function below. */
static void manage_active_message(WmCore *core, XClientMessageEvent *message) {
    if (message->message_type != core->net_active_window) {
        return;
    }

    /* The message must name the window it is about. A client is free to set
       the event's window field to something else; the protocol says the request
       is for message->window, and checking it costs nothing. */
    if (message->window == None) {
        return;
    }
    WmFrame *frame = wm_frame_find(core, message->window);
    if (!frame) {
        return;
    }

    /* EWMH source indication: 0 is an old client that named no source, 1 is an
       application asking for itself, 2 is a pager or task list acting on the
       user's click. The timestamp is the time of the user event that caused
       the request, and the whole point of it is focus-stealing prevention: a
       program that raises itself must not take the keyboard from the window
       the user is typing in. A pager is the user's own click and is always
       honoured; an application has to carry a timestamp at least as new as the
       last input this manager saw. */
    long source = message->data.l[0];
    Time timestamp = (Time)message->data.l[1];

    if (source != 2) {
        if (timestamp != 0 && core->last_user_time != 0 &&
            (long)(timestamp - core->last_user_time) < 0) {
            fprintf(stderr,
                    "gnuchanwm: ignoring a stale _NET_ACTIVE_WINDOW request "
                    "for 0x%lx (request %lu, last input %lu)\n",
                    (unsigned long)message->window,
                    (unsigned long)timestamp,
                    (unsigned long)core->last_user_time);
            return;
        }
        if (source == 1 && timestamp == 0) {
            /* An application with no timestamp cannot prove the user asked.
               Refusing the request is what keeps a program from taking the
               keyboard merely because it started. Pagers (source 2) do not
               come through this branch. */
            fprintf(stderr,
                    "gnuchanwm: ignoring _NET_ACTIVE_WINDOW for 0x%lx: no "
                    "user timestamp\n", (unsigned long)message->window);
            return;
        }
    }

    wm_frame_activate(core, frame);
}

static void manage_close_message(WmCore *core, XClientMessageEvent *message) {
    if (message->message_type != core->net_close_window ||
        message->format != 32) {
        return;
    }

    WmFrame *frame = wm_frame_find(core, message->window);
    if (frame) {
        wm_frame_close_at(core, frame, (Time)message->data.l[0]);
    }
}

static void manage_change_state_message(WmCore *core,
                                        XClientMessageEvent *message) {
    if (message->message_type != core->wm_change_state ||
        message->format != 32) {
        return;
    }

    WmFrame *frame = wm_frame_find(core, message->window);
    if (!frame) {
        return;
    }

    if (message->data.l[0] == IconicState) {
        wm_frame_minimize(core, frame);
    } else if (message->data.l[0] == NormalState) {
        wm_frame_activate(core, frame);
    }
}

static void manage_state_message(WmCore *core, XClientMessageEvent *message) {
    if (message->message_type != core->net_wm_state ||
        message->format != 32) {
        return;
    }

    WmFrame *frame = wm_frame_find(core, message->window);
    if (!frame) {
        return;
    }

    long action = message->data.l[0];
    if (action < 0 || action > 2) {
        return;
    }

    Atom requested[2] = {
        (Atom)message->data.l[1],
        (Atom)message->data.l[2],
    };
    for (int i = 0; i < 2; i++) {
        if (requested[i] == None || (i == 1 && requested[i] == requested[0])) {
            continue;
        }

        if (requested[i] == core->net_wm_state_fullscreen) {
            int on = action == 0 ? 0
                     : action == 1 ? 1
                                   : !wm_frame_is_fullscreen(frame);
            wm_frame_set_fullscreen(core, frame, on);
        } else if (requested[i] == core->net_wm_state_modal) {
            int on = action == 0 ? 0
                     : action == 1 ? 1
                                   : !frame->modal;
            if (wm_state_set_atom(core, frame->client,
                                  core->net_wm_state_modal, on) == 0) {
                manage_set_modal(core, frame, on);
            }
        }
    }
}

static void manage_configure(WmCore *core, XConfigureRequestEvent *request) {
    WmFrame *frame = wm_frame_find(core, request->window);

    if (frame) {
        int size_requested = (request->value_mask & (CWWidth | CWHeight)) != 0;
        int geometry_locked = wm_frame_is_fullscreen(frame) || frame->scaled;

        /* Position and client border width belong to the frame. Fullscreen
           clients also cannot resize themselves over the chrome, and scaled
           clients keep the source size their picture is drawn from. */
        if (size_requested && !geometry_locked) {
            int width = (request->value_mask & CWWidth)
                            ? request->width : frame->client_width;
            int height = (request->value_mask & CWHeight)
                             ? request->height : frame->client_height;
            wm_frame_resize(core, frame, width, height);
        }

        /* ConfigureRequest sibling IDs refer to clients before reparenting.
           Restack their root-level frames instead, and ignore siblings that
           are not managed peers or that name the requesting client itself. */
        if ((request->value_mask & CWStackMode) &&
            request->detail >= Above && request->detail <= Opposite) {
            WmFrame *sibling = NULL;
            if (request->value_mask & CWSibling) {
                sibling = wm_frame_find(core, request->above);
            }
            if (!(request->value_mask & CWSibling) ||
                (sibling && sibling != frame)) {
                wm_frame_configure_stack(core, frame, sibling,
                                         request->detail);
            }
        }

        /* Refused geometry needs a synthetic ConfigureNotify so toolkits do
           not keep waiting for a position or border change the WM owns.
           Accepted resizes already notify from wm_frame_resize(). */
        int placement_refused =
            (request->value_mask & (CWX | CWY | CWBorderWidth)) != 0;
        int resize_applied = size_requested && !geometry_locked;
        if ((placement_refused || (size_requested && geometry_locked)) &&
            !resize_applied) {
            frame_notify_configure(core, frame);
        }
        XFlush(core->display);
        return;
    }

    /* Not managed: honour what the client asks for, so a window that is not
       ours to place still lands where it meant to. */
    XWindowChanges changes;
    changes.x = request->x;
    changes.y = request->y;
    changes.width = request->width;
    changes.height = request->height;
    changes.border_width = request->border_width;
    changes.sibling = request->above;
    changes.stack_mode = request->detail;

    XConfigureWindow(core->display, request->window,
                     (unsigned int)request->value_mask, &changes);
    XFlush(core->display);
}

static void manage_unmap(WmCore *core, Window window) {
    WmFrame *frame = wm_frame_find(core, window);
    if (!frame) {
        return;
    }

    /* A reparented client is unmapped by the server as part of being
       reparented. Both notifications are ours, not the program's; consume
       only this client's pending notifications so another client's event
       cannot discard them. */
    if (frame->ignore_unmaps > 0) {
        frame->ignore_unmaps--;
        return;
    }

    /* A client may unmap and remap before both notifications are processed.
       In that case the stale unmap must not withdraw its now-visible frame. */
    XWindowAttributes attributes;
    if (!XGetWindowAttributes(core->display, window, &attributes)) {
        /* DestroyNotify owns removal of a client that vanished before this
           query. Do not try to reparent a dead X window from its stale unmap. */
        return;
    }
    if (attributes.map_state == IsViewable) {
        return;
    }

    if (!frame->dragging) {
        wm_frame_destroy(core, frame, 0);
    }
}

static void manage_destroy(WmCore *core, Window window) {
    WmFrame *frame = wm_frame_find(core, window);
    if (frame) {
        wm_frame_destroy(core, frame, 1);
    }
}

static void manage_property(WmCore *core, XPropertyEvent *event) {
    WmFrame *frame = wm_frame_find(core, event->window);
    if (!frame) {
        return;
    }

    if (event->atom == core->net_wm_name) {
        wm_frame_update_name(core, frame);
        return;
    }

    if (event->atom == XA_WM_TRANSIENT_FOR) {
        wm_frame_update_transient(core, frame);
        return;
    }
    if (event->atom == XA_WM_HINTS ||
        event->atom == wm_atom(core, "WM_CLIENT_LEADER")) {
        wm_frame_update_hints(core, frame);
        return;
    }

    /* A client may set _NET_WM_STATE itself instead of sending the message,
       and the protocol allows both. Reading the property again is what keeps a
       client that took that path from being held at the wrong size, and it is
       read rather than assumed because the client may be CLEARING the state as
       well as setting it — a game that closed its own menu and wants its title
       bar back sets the property to the empty list, and there is no message
       coming. */
    if (event->atom == core->net_wm_state) {
        int wanted_fullscreen = 0;
        int wanted_modal = 0;
        if (wm_state_has_atom(core, frame->client,
                              core->net_wm_state_fullscreen,
                              &wanted_fullscreen) != 0 ||
            wm_state_has_atom(core, frame->client, core->net_wm_state_modal,
                              &wanted_modal) != 0) {
            return;
        }

        /* ONLY WHEN IT DIFFERS from the state the frame already holds.
         *
         * This test is the whole of the fix for a busy loop that pegged a core
         * and the X server for as long as any window was fullscreen — the
         * "the game does not flow any more" failure. The manager ANSWERS a
         * fullscreen request by writing this same _NET_WM_STATE property back
         * onto the client (see frame_publish_fullscreen_state), which is what
         * a toolkit actually waits for. Its own write is a PropertyNotify like
         * any other, though, and this window has PropertyChangeMask selected
         * (wm_frame_create), so the property change arrives right back here.
         * The old code then called wm_frame_set_fullscreen() again, which
         * wrote the property again, which notified again — a value written,
         * re-read, rewritten, with nothing in between to break the cycle. It
         * ran at the speed of the X server and never printed a line, which is
         * why it looked like a mystery. When the property already says what
         * the frame already is, there is nothing to change and nothing to
         * write, and the cycle stops after the single answer the client was
         * waiting for. */
        if (wanted_modal != frame->modal) {
            manage_set_modal(core, frame, wanted_modal);
        }
        if (wanted_fullscreen != wm_frame_is_fullscreen(frame)) {
            wm_frame_set_fullscreen(core, frame, wanted_fullscreen);
        }
    }
}

static int manage_init(WmCore *core) {
    /* Windows that existed before this manager started — ones the server
       mapped itself — are taken over here, because their MapRequest has
       already happened and will not come again. */
    Window root_return, parent_return;
    Window *children = NULL;
    unsigned int count = 0;
    if (XQueryTree(core->display, core->root, &root_return, &parent_return,
                   &children, &count)) {
        for (unsigned int i = 0; i < count; i++) {
            XWindowAttributes attributes;
            if (!XGetWindowAttributes(core->display, children[i], &attributes)) {
                continue;
            }
            if (attributes.override_redirect ||
                attributes.map_state != IsViewable) {
                continue;
            }
            manage_map(core, children[i]);
        }
        if (children) {
            XFree(children);
        }
    }
    return 0;
}

static void manage_event(WmCore *core, XEvent *event) {
    switch (event->type) {
    case MapRequest:
        manage_map(core, event->xmaprequest.window);
        break;
    case ConfigureRequest:
        manage_configure(core, &event->xconfigurerequest);
        break;
    case UnmapNotify:
        /* Synthetic events are ones we sent ourselves, and they are already
           accounted for. */
        if (!event->xunmap.send_event) {
            manage_unmap(core, event->xunmap.window);
        }
        break;
    case DestroyNotify:
        manage_destroy(core, event->xdestroywindow.window);
        break;
    case PropertyNotify:
        manage_property(core, &event->xproperty);
        break;
    case ClientMessage:
        if (event->xclient.message_type == core->net_request_frame_extents &&
            event->xclient.format == 32) {
            wm_frame_request_extents(core, event->xclient.window);
        } else if (event->xclient.message_type == core->net_active_window) {
            manage_active_message(core, &event->xclient);
        } else if (event->xclient.message_type == core->net_close_window) {
            manage_close_message(core, &event->xclient);
        } else if (event->xclient.message_type == core->wm_change_state) {
            manage_change_state_message(core, &event->xclient);
        } else if (event->xclient.message_type == core->wm_protocols &&
                   (Atom)event->xclient.data.l[0] == core->wm_delete_window) {
            WmFrame *frame = wm_frame_find(core, event->xclient.window);
            if (frame) {
                wm_frame_close(core, frame);
            }
        } else {
            manage_state_message(core, &event->xclient);
        }
        break;
    case ConfigureNotify:
        /* A real notification about a managed client means it moved or resized
           itself. A synthetic one is the frame module telling the client what
           it got, and reacting to that would be a loop. */
        if (!event->xconfigure.send_event &&
            event->xconfigure.event == event->xconfigure.window) {
            WmFrame *frame = wm_frame_find(core, event->xconfigure.window);
            if (frame) {
                wm_frame_sync(core, frame);
            }
        }
        break;
    default:
        break;
    }
}

const WmModule wm_manage_module = {
    .name = "manage",
    .init = manage_init,
    .event = manage_event,
    .cleanup = NULL,
};

/* Kept for the focus module, which only wants a window redrawn once the focus
   it just set has moved. The drawing is the frame's. */
void wm_manage_frame(WmCore *core, Window window) {
    WmFrame *frame = wm_frame_find(core, window);
    if (frame) {
        wm_frame_draw(core, frame);
    }
}
