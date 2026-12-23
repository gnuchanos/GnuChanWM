#include "../wm_core.h"
#include "../wm_frame.h"
#include "../wm_frame_geometry.h"
#include "../wm_frame_internal.h"

#include <assert.h>
#include <string.h>
#include <X11/extensions/XTest.h>

static Window focused_client;

void wm_frame_draw(WmCore *core, WmFrame *frame) {
    (void)core;
    (void)frame;
}

void wm_focus_set(WmCore *core, Window window) {
    (void)core;
    focused_client = window;
}

void wm_focus_clear(WmCore *core) {
    (void)core;
}

void wm_focus_activate(WmCore *core, WmFrame *frame) {
    for (int depth = 0; frame && frame->minimized_by_parent &&
                         depth < WM_MAX_FRAMES; depth++) {
        WmFrame *parent = wm_frame_find(core, frame->transient_for);
        if (!parent || !parent->minimized) {
            break;
        }
        frame = parent;
    }
    if (frame->minimized) {
        wm_frame_restore(core, frame);
    }
    wm_frame_raise(core, frame);
    wm_focus_set(core, frame->client);
}

void wm_workspace_switch(WmCore *core, int workspace) {
    (void)core;
    (void)workspace;
}

void wm_frame_free_icon(WmCore *core, WmFrame *frame) {
    (void)core;
    (void)frame;
}

void frame_publish_fullscreen_state(WmCore *core, WmFrame *frame, int on) {
    (void)core;
    (void)frame;
    (void)on;
}

void wm_focus_forget(WmCore *core, Window window) {
    (void)core;
    (void)window;
}

WmFrame *wm_focus_previous(WmCore *core) {
    (void)core;
    return NULL;
}

static void create_frame(WmCore *core, int index, int x) {
    WmFrame *frame = &core->frames[index];
    frame->x = x;
    frame->y = 20;
    frame->border = 2;
    frame->client_width = 116;
    frame->client_height = 76;
    frame->workspace = 0;
    frame->frame = XCreateSimpleWindow(core->display, core->root, x, 20,
                                       120, 100, 0, 0, 0);
    frame->client = XCreateSimpleWindow(core->display, frame->frame, 2, 22,
                                        116, 76, 0, 0, 0);
    XMapWindow(core->display, frame->client);
    XMapWindow(core->display, frame->frame);
}

static int frame_is_viewable(WmCore *core, WmFrame *frame) {
    XWindowAttributes attributes;
    assert(XGetWindowAttributes(core->display, frame->frame, &attributes));
    return attributes.map_state == IsViewable;
}

static long client_wm_state(WmCore *core, WmFrame *frame) {
    Atom actual_type = None;
    int actual_format = 0;
    unsigned long count = 0;
    unsigned long bytes_after = 0;
    unsigned char *data = NULL;
    assert(XGetWindowProperty(core->display, frame->client, core->wm_state,
                              0, 2, False, core->wm_state, &actual_type,
                              &actual_format, &count, &bytes_after,
                              &data) == Success);
    assert(actual_type == core->wm_state);
    assert(actual_format == 32);
    assert(count == 2);
    long state = ((long *)data)[0];
    XFree(data);
    return state;
}

static int stack_position(Display *display, Window parent, Window window) {
    Window root = None;
    Window query_parent = None;
    Window *children = NULL;
    unsigned int count = 0;
    assert(XQueryTree(display, parent, &root, &query_parent, &children,
                      &count));
    int position = -1;
    for (unsigned int i = 0; i < count; i++) {
        if (children[i] == window) {
            position = (int)i;
            break;
        }
    }
    if (children) {
        XFree(children);
    }
    return position;
}

int main(void) {
    Display *display = XOpenDisplay(NULL);
    assert(display != NULL);

    WmCore core = {0};
    core.display = display;
    core.screen = DefaultScreen(display);
    XSetWindowAttributes attributes = {0};
    attributes.override_redirect = True;
    core.root = XCreateWindow(display, RootWindow(display, core.screen),
                              0, 0, 800, 600, 0, CopyFromParent,
                              InputOutput, CopyFromParent, CWOverrideRedirect,
                              &attributes);
    assert(core.root != None);
    XMapWindow(display, core.root);
    core.current_workspace = 0;
    core.frame_count = 5;
    core.wm_state = XInternAtom(display, "WM_STATE", False);

    for (int i = 0; i < core.frame_count; i++) {
        create_frame(&core, i, 20 + i * 130);
    }
    core.frames[1].transient_for = core.frames[0].client;
    core.frames[2].transient_for = core.frames[1].client;
    core.frames[4].transient_for = core.frames[3].client;
    Window unrelated = XCreateSimpleWindow(display, core.root, 700, 20,
                                             80, 60, 0, 0, 0);
    XMapWindow(display, unrelated);
    XSync(display, False);

    wm_frame_raise(&core, &core.frames[2]);
    XSync(display, False);
    int parent_position =
        stack_position(display, core.root, core.frames[0].frame);
    int child_position =
        stack_position(display, core.root, core.frames[1].frame);
    int grandchild_position =
        stack_position(display, core.root, core.frames[2].frame);
    int unrelated_position = stack_position(display, core.root, unrelated);
    assert(parent_position >= 0);
    assert(parent_position < child_position);
    assert(child_position < grandchild_position);
    assert(unrelated_position < grandchild_position);

    Window widget = XCreateSimpleWindow(display, core.frames[1].client,
                                        4, 50, 50, 20, 0, 0, 0);
    XMapWindow(display, widget);
    Display *client_display = XOpenDisplay(NULL);
    assert(client_display != NULL);
    XSelectInput(client_display, widget,
                 ButtonPressMask | ButtonReleaseMask);

    core.frames[2].modal = 1;
    wm_frame_sync_modal_shields(&core);
    XSync(display, False);
    assert(core.frames[0].modal_shield_active);
    assert(core.frames[1].modal_shield_active);
    assert(!core.frames[2].modal_shield_active);
    assert(frame_is_viewable(&core, &core.frames[0]));
    assert(frame_is_viewable(&core, &core.frames[1]));
    XWindowAttributes shield_attributes;
    assert(XGetWindowAttributes(display, core.frames[1].modal_shield,
                               &shield_attributes));
    assert(shield_attributes.map_state == IsViewable);
    assert(shield_attributes.x == 0 && shield_attributes.y == 0);
    assert(shield_attributes.width == frame_width(&core.frames[1]));
    assert(shield_attributes.height == frame_height(&core.frames[1]));
    assert(stack_position(display, core.frames[1].frame,
                          core.frames[1].client) <
           stack_position(display, core.frames[1].frame,
                          core.frames[1].modal_shield));

    XEvent event;
    while (XPending(display)) {
        XNextEvent(display, &event);
    }

    memset(&event, 0, sizeof(event));
    event.xbutton.type = ButtonPress;
    event.xbutton.display = display;
    event.xbutton.window = core.frames[1].modal_shield;
    event.xbutton.root = RootWindow(display, core.screen);
    event.xbutton.button = Button1;
    event.xbutton.same_screen = True;
    assert(XSendEvent(display, core.frames[1].modal_shield, False,
                      NoEventMask, &event));
    XSync(display, False);
    XSync(client_display, False);
    assert(XCheckTypedWindowEvent(display, core.frames[1].modal_shield,
                                  ButtonPress, &event));
    assert(!XCheckWindowEvent(client_display, widget,
                              ButtonPressMask | ButtonReleaseMask, &event));

    Window pointer_child = None;
    int root_x = 0;
    int root_y = 0;
    assert(XTranslateCoordinates(client_display, widget,
                                 RootWindow(client_display, core.screen),
                                 5, 5, &root_x, &root_y, &pointer_child));
    assert(XTestFakeMotionEvent(display, core.screen, root_x, root_y,
                                CurrentTime));
    assert(XTestFakeButtonEvent(display, Button1, True, CurrentTime));
    assert(XTestFakeButtonEvent(display, Button1, False, CurrentTime));
    XSync(display, False);
    XSync(client_display, False);
    assert(XCheckTypedWindowEvent(display, core.frames[1].modal_shield,
                                  ButtonPress, &event));
    assert(!XCheckWindowEvent(client_display, widget,
                              ButtonPressMask | ButtonReleaseMask, &event));

    core.frames[2].modal = 0;
    wm_frame_sync_modal_shields(&core);
    XSync(display, False);
    assert(XTestFakeMotionEvent(display, core.screen, root_x, root_y,
                                CurrentTime));
    assert(XTestFakeButtonEvent(display, Button1, True, CurrentTime));
    assert(XTestFakeButtonEvent(display, Button1, False, CurrentTime));
    XSync(display, False);
    XSync(client_display, False);
    assert(XCheckTypedWindowEvent(client_display, widget, ButtonPress, &event));
    assert(XCheckTypedWindowEvent(client_display, widget, ButtonRelease, &event));

    XCloseDisplay(client_display);

    wm_frame_minimize(&core, &core.frames[0]);
    XSync(display, False);
    for (int i = 0; i < 3; i++) {
        assert(core.frames[i].minimized);
        assert(frame_is_viewable(&core, &core.frames[i]) == 0);
        assert(client_wm_state(&core, &core.frames[i]) == IconicState);
    }
    assert(!core.frames[0].minimized_by_parent);
    assert(core.frames[1].minimized_by_parent);
    assert(core.frames[2].minimized_by_parent);

    focused_client = None;
    wm_frame_activate(&core, &core.frames[2]);
    XSync(display, False);
    assert(focused_client == core.frames[0].client);
    for (int i = 0; i < 3; i++) {
        assert(!core.frames[i].minimized);
        assert(!core.frames[i].minimized_by_parent);
        assert(frame_is_viewable(&core, &core.frames[i]));
        assert(client_wm_state(&core, &core.frames[i]) == NormalState);
    }

    wm_frame_minimize(&core, &core.frames[4]);
    assert(core.frames[4].minimized);
    assert(!core.frames[4].minimized_by_parent);
    wm_frame_minimize(&core, &core.frames[3]);
    assert(core.frames[3].minimized);
    assert(core.frames[4].minimized);
    assert(!core.frames[4].minimized_by_parent);
    wm_frame_restore(&core, &core.frames[3]);
    XSync(display, False);
    assert(!core.frames[3].minimized);
    assert(core.frames[4].minimized);
    wm_frame_restore(&core, &core.frames[4]);
    XSync(display, False);
    assert(!core.frames[4].minimized);
    assert(frame_is_viewable(&core, &core.frames[4]));

    wm_frame_minimize(&core, &core.frames[3]);
    assert(core.frames[4].minimized_by_parent);
    Window detached_client = core.frames[4].client;
    wm_frame_destroy(&core, &core.frames[3], 1);
    XSync(display, False);
    WmFrame *detached = wm_frame_find(&core, detached_client);
    assert(detached);
    assert(detached->transient_for == None);
    assert(!detached->minimized);
    assert(!detached->minimized_by_parent);
    assert(frame_is_viewable(&core, detached));
    assert(client_wm_state(&core, detached) == NormalState);

    XDestroyWindow(display, core.root);
    XCloseDisplay(display);
    return 0;
}
