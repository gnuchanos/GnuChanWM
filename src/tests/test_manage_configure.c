#include "../wm_core.h"
#include "../wm_frame_geometry.h"
#include "../wm_frame_internal.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <X11/Xutil.h>

static int bad_window_errors;
static int other_x_errors;

static int count_x_error(Display *display, XErrorEvent *error) {
    (void)display;
    if (error->error_code == BadWindow) {
        bad_window_errors++;
    } else {
        other_x_errors++;
    }
    return 0;
}

static int child_index(Display *display, Window parent, Window target) {
    Window root_return = None;
    Window parent_return = None;
    Window *children = NULL;
    unsigned int count = 0;
    assert(XQueryTree(display, parent, &root_return, &parent_return,
                      &children, &count));

    int index = -1;
    for (unsigned int i = 0; i < count; i++) {
        if (children[i] == target) {
            index = (int)i;
            break;
        }
    }
    if (children) {
        XFree(children);
    }
    return index;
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
    assert(actual_type == core->wm_state && actual_format == 32 && count == 2);
    long state = ((long *)data)[0];
    XFree(data);
    return state;
}

static void assert_stacking_clients(WmCore *core, const Window *expected,
                                    unsigned long expected_count) {
    Atom actual_type = None;
    int actual_format = 0;
    unsigned long count = 0;
    unsigned long bytes_after = 0;
    unsigned char *data = NULL;
    assert(XGetWindowProperty(core->display, core->root,
                              core->net_client_list_stacking, 0,
                              WM_MAX_FRAMES, False, XA_WINDOW, &actual_type,
                              &actual_format, &count, &bytes_after,
                              &data) == Success);
    assert(actual_type == XA_WINDOW && actual_format == 32);
    assert(count == expected_count && bytes_after == 0);
    Window *actual = (Window *)data;
    for (unsigned long i = 0; i < count; i++) {
        assert(actual[i] == expected[i]);
    }
    if (data) {
        XFree(data);
    }
}

int main(void) {
    Display *client_display = XOpenDisplay(NULL);
    assert(client_display != NULL);
    Display *wm_display = XOpenDisplay(NULL);
    assert(wm_display != NULL);

    int screen = DefaultScreen(client_display);
    Window root = RootWindow(client_display, screen);
    XSetWindowAttributes root_attributes = {0};
    root_attributes.override_redirect = True;
    Window test_root = XCreateWindow(client_display, root, -32000, -32000,
                                     800, 600, 0, CopyFromParent, InputOutput,
                                     CopyFromParent, CWOverrideRedirect,
                                     &root_attributes);
    Window frame_a = XCreateSimpleWindow(client_display, test_root, 20, 30,
                                         104, 84, 0, 0, 0);
    Window client_a = XCreateSimpleWindow(client_display, frame_a, 2,
                                          WM_TITLE_HEIGHT, 100, 60,
                                          0, 0, 0);
    Window frame_b = XCreateSimpleWindow(client_display, test_root, 40, 50,
                                         104, 84, 0, 0, 0);
    Window client_b = XCreateSimpleWindow(client_display, frame_b, 2,
                                          WM_TITLE_HEIGHT, 100, 60,
                                          0, 0, 0);
    Window frame_c = XCreateSimpleWindow(client_display, test_root, 60, 70,
                                         104, 84, 0, 0, 0);
    Window client_c = XCreateSimpleWindow(client_display, frame_c, 2,
                                          WM_TITLE_HEIGHT, 100, 60,
                                          0, 0, 0);
    Window external = XCreateSimpleWindow(client_display, test_root, 10, 20,
                                          120, 90, 0, 0, 0);
    XSelectInput(client_display, client_a, StructureNotifyMask);
    XSync(client_display, False);

    WmCore core = {0};
    core.display = wm_display;
    core.screen = screen;
    core.root = test_root;
    core.gc = XCreateGC(wm_display, test_root, 0, NULL);
    assert(core.gc != NULL);
    core.net_wm_desktop = wm_atom(&core, "_NET_WM_DESKTOP");
    core.net_wm_window_type = wm_atom(&core, "_NET_WM_WINDOW_TYPE");
    core.wm_state = wm_atom(&core, "WM_STATE");
    core.net_wm_state = wm_atom(&core, "_NET_WM_STATE");
    core.net_wm_state_fullscreen =
        wm_atom(&core, "_NET_WM_STATE_FULLSCREEN");
    core.net_wm_state_modal = wm_atom(&core, "_NET_WM_STATE_MODAL");
    core.net_wm_state_demands_attention =
        wm_atom(&core, "_NET_WM_STATE_DEMANDS_ATTENTION");
    core.net_active_window = wm_atom(&core, "_NET_ACTIVE_WINDOW");
    core.net_client_list_stacking =
        wm_atom(&core, "_NET_CLIENT_LIST_STACKING");
    core.net_wm_name = wm_atom(&core, "_NET_WM_NAME");
    core.net_frame_extents = wm_atom(&core, "_NET_FRAME_EXTENTS");
    core.net_request_frame_extents =
        wm_atom(&core, "_NET_REQUEST_FRAME_EXTENTS");
    core.frame_count = 3;
    const char *config_path = getenv("GNUCHANWM_TEST_CONFIG");
    assert(config_path != NULL && config_path[0] != '\0');
    assert(wm_config_load(&core.config, config_path) == 0);
    assert(core.config.focus_follows_mouse == 1);
    core.frames[0].frame = frame_a;
    core.frames[0].client = client_a;
    core.frames[0].x = 20;
    core.frames[0].y = 30;
    core.frames[0].border = 2;
    core.frames[0].client_width = 100;
    core.frames[0].client_height = 60;
    core.frames[1].frame = frame_b;
    core.frames[1].client = client_b;
    core.frames[1].x = 40;
    core.frames[1].y = 50;
    core.frames[1].border = 2;
    core.frames[1].client_width = 100;
    core.frames[1].client_height = 60;
    core.frames[1].transient_for = client_a;
    core.frames[2].frame = frame_c;
    core.frames[2].client = client_c;
    core.frames[2].x = 60;
    core.frames[2].y = 70;
    core.frames[2].border = 2;
    core.frames[2].client_width = 100;
    core.frames[2].client_height = 60;


    XSizeHints requested_hints = {0};
    requested_hints.flags =
        PBaseSize | PMinSize | PMaxSize | PResizeInc | PAspect | PWinGravity |
        PPosition;
    requested_hints.x = 50;
    requested_hints.y = 40;
    requested_hints.base_width = 10;
    requested_hints.base_height = 12;
    requested_hints.min_width = 40;
    requested_hints.min_height = 30;
    requested_hints.max_width = 105;
    requested_hints.max_height = 82;
    requested_hints.width_inc = 10;
    requested_hints.height_inc = 8;
    requested_hints.min_aspect.x = 4;
    requested_hints.min_aspect.y = 3;
    requested_hints.max_aspect.x = 16;
    requested_hints.max_aspect.y = 9;
    requested_hints.win_gravity = SouthEastGravity;
    XSetWMNormalHints(client_display, client_a, &requested_hints);
    XSync(client_display, False);

    WmSizeHints size_hints;
    frame_read_size_hints(&core, &core.frames[0], &size_hints);
    assert(size_hints.base_width == 10 && size_hints.base_height == 12);
    assert(size_hints.min_width == 40 && size_hints.min_height == 30);
    assert(size_hints.max_width == 105 && size_hints.max_height == 82);
    assert(size_hints.width_inc == 10 && size_hints.height_inc == 8);
    assert(size_hints.min_aspect_x == 4 && size_hints.min_aspect_y == 3);
    assert(size_hints.max_aspect_x == 16 && size_hints.max_aspect_y == 9);
    assert(size_hints.win_gravity == SouthEastGravity);

    WmFrame gravity_frame = {0};
    gravity_frame.x = 100;
    gravity_frame.y = 200;
    gravity_frame.border = 2;
    gravity_frame.client_width = 120;
    gravity_frame.client_height = 100;
    frame_preserve_gravity(&gravity_frame, SouthEastGravity, 100, 200, 2,
                           WM_TITLE_HEIGHT, 100, 80);
    assert(gravity_frame.x == 80 && gravity_frame.y == 180);

    gravity_frame.x = 100;
    gravity_frame.y = 200;
    gravity_frame.border = 2;
    frame_preserve_gravity(&gravity_frame, CenterGravity, 100, 200, 2,
                           WM_TITLE_HEIGHT, 100, 80);
    assert(gravity_frame.x == 90 && gravity_frame.y == 190);

    gravity_frame.x = 100;
    gravity_frame.y = 200;
    gravity_frame.border = 3;
    gravity_frame.client_width = 100;
    gravity_frame.client_height = 80;
    frame_preserve_gravity(&gravity_frame, StaticGravity, 100, 200, 2,
                           WM_TITLE_HEIGHT, 100, 80);
    assert(gravity_frame.x == 99 && gravity_frame.y == 200);

    WmFrame placement_frame = {0};
    placement_frame.border = 3;
    placement_frame.client_width = 80;
    placement_frame.client_height = 50;
    XSizeHints position_hints;
    long position_flags = 0;
    assert(XGetWMNormalHints(wm_display, client_a, &position_hints,
                             &position_flags));
    assert(position_flags & PPosition);
    frame_initial_position(&placement_frame, position_flags,
                           position_hints.x, position_hints.y, NULL, 300, 200);
    assert(placement_frame.x == 47 && placement_frame.y == 18);
    frame_initial_position(&placement_frame, USPosition, 70, 90, NULL,
                           300, 200);
    assert(placement_frame.x == 67 && placement_frame.y == 68);

    WmFrame transient_parent = {0};
    transient_parent.x = 100;
    transient_parent.y = 100;
    transient_parent.border = 2;
    transient_parent.client_width = 200;
    transient_parent.client_height = 100;
    frame_initial_position(&placement_frame, 0, 0, 0, &transient_parent,
                           300, 200);
    assert(placement_frame.x == 159 && placement_frame.y == 124);
    frame_initial_position(&placement_frame, 0, 0, 0, NULL, 300, 200);
    assert(placement_frame.x == 300 && placement_frame.y == 200);

    placement_frame.x = 900;
    placement_frame.y = 700;
    frame_clamp_position_to_area(&placement_frame, 0, 0, 800, 600);
    assert(placement_frame.x == 714 && placement_frame.y == 525);
    placement_frame.x = -20;
    placement_frame.y = -10;
    frame_clamp_position_to_area(&placement_frame, 0, 0, 800, 600);
    assert(placement_frame.x == 0 && placement_frame.y == 0);
    placement_frame.client_width = 1000;
    placement_frame.client_height = 800;
    placement_frame.x = 20;
    placement_frame.y = 30;
    frame_clamp_position_to_area(&placement_frame, 0, 0, 800, 600);
    assert(placement_frame.x == 20 && placement_frame.y == 30);

    WmSizeHints grid_hints = {0};
    grid_hints.base_width = 10;
    grid_hints.base_height = 12;
    grid_hints.width_inc = 10;
    grid_hints.height_inc = 8;
    grid_hints.min_width = 40;
    grid_hints.min_height = 30;
    grid_hints.max_width = 105;
    grid_hints.max_height = 82;
    int constrained_width = 118;
    int constrained_height = 91;
    frame_hint_geometry(&constrained_width, &constrained_height,
                        &grid_hints, 0, 0, 110, 90, 0);
    assert(constrained_width == 100 && constrained_height == 76);
    constrained_width = 96;
    constrained_height = 74;
    frame_hint_geometry(&constrained_width, &constrained_height,
                        &grid_hints, 0, 0, 110, 90, 1);
    assert(constrained_width == 90 && constrained_height == 68);

    WmSizeHints aspect_hints = {0};
    aspect_hints.width_inc = 1;
    aspect_hints.height_inc = 1;
    aspect_hints.min_aspect_x = 4;
    aspect_hints.min_aspect_y = 3;
    aspect_hints.max_aspect_x = 16;
    aspect_hints.max_aspect_y = 9;
    constrained_width = 100;
    constrained_height = 100;
    frame_hint_geometry(&constrained_width, &constrained_height,
                        &aspect_hints, 1, 1, 1000, 1000, 0);
    assert(constrained_width == 100 && constrained_height == 75);

    constrained_width = 200;
    constrained_height = 100;
    frame_hint_geometry(&constrained_width, &constrained_height,
                        &aspect_hints, 1, 1, 1000, 1000, 0);
    assert(constrained_width == 177 && constrained_height == 100);

    aspect_hints.min_aspect_x = 2;
    aspect_hints.min_aspect_y = 1;
    aspect_hints.max_aspect_x = 1;
    aspect_hints.max_aspect_y = 1;
    constrained_width = 100;
    constrained_height = 100;
    frame_hint_geometry(&constrained_width, &constrained_height,
                        &aspect_hints, 1, 1, 1000, 1000, 0);
    assert(constrained_width == 100 && constrained_height == 100);

    aspect_hints.max_aspect_x = 2;
    aspect_hints.max_aspect_y = 1;
    constrained_width = 100;
    constrained_height = 80;
    frame_hint_geometry(&constrained_width, &constrained_height,
                        &aspect_hints, 1, 80, 100, 100, 0);
    assert(constrained_width == 100 && constrained_height == 80);

    aspect_hints.min_aspect_x = 2;
    aspect_hints.min_aspect_y = 1;
    aspect_hints.max_aspect_x = 2;
    aspect_hints.max_aspect_y = 1;
    constrained_width = 60;
    constrained_height = 100;
    frame_hint_geometry(&constrained_width, &constrained_height,
                        &aspect_hints, 1, 50, 100, 100, 0);
    assert(constrained_width == 100 && constrained_height == 50);

    requested_hints.min_aspect.x = 2;
    requested_hints.min_aspect.y = 1;
    requested_hints.max_aspect.x = 1;
    requested_hints.max_aspect.y = 1;
    XSetWMNormalHints(client_display, client_a, &requested_hints);
    XSync(client_display, False);
    frame_read_size_hints(&core, &core.frames[0], &size_hints);
    assert(size_hints.min_aspect_x == 0 &&
           size_hints.max_aspect_x == 0);

    XConfigureRequestEvent request = {0};
    request.type = ConfigureRequest;
    request.display = wm_display;
    request.parent = test_root;
    request.window = client_a;
    request.x = 300;
    request.y = 400;
    request.border_width = 7;
    request.value_mask = CWX | CWY | CWBorderWidth;
    XSelectInput(wm_display, client_a, StructureNotifyMask);
    XSync(wm_display, False);
    wm_manage_module.event(&core, (XEvent *)&request);
    XSync(wm_display, False);
    XSync(client_display, False);

    XWindowAttributes frame_attributes;
    XWindowAttributes client_attributes;
    assert(XGetWindowAttributes(wm_display, frame_a, &frame_attributes));
    assert(XGetWindowAttributes(wm_display, client_a, &client_attributes));
    assert(frame_attributes.x == 20 && frame_attributes.y == 30);
    assert(client_attributes.x == 2 &&
           client_attributes.y == WM_TITLE_HEIGHT);
    assert(client_attributes.border_width == 0);

    assert(XPending(client_display) == 1);
    XEvent event;
    XNextEvent(client_display, &event);
    assert(event.type == ConfigureNotify);
    assert(event.xconfigure.send_event);
    assert(event.xconfigure.x == 22);
    assert(event.xconfigure.y == 30 + WM_TITLE_HEIGHT);
    assert(event.xconfigure.width == 100);
    assert(event.xconfigure.height == 60);
    assert(event.xconfigure.border_width == 0);
    assert(event.xconfigure.above == None);
    assert(!event.xconfigure.override_redirect);

    assert(XPending(wm_display) == 1);
    XNextEvent(wm_display, &event);
    assert(event.type == ConfigureNotify);
    assert(event.xconfigure.send_event);
    assert(event.xconfigure.x == 22);
    assert(event.xconfigure.y == 30 + WM_TITLE_HEIGHT);
    assert(event.xconfigure.above == None);
    wm_manage_module.event(&core, &event);
    XSync(wm_display, False);
    assert(XPending(wm_display) == 0);

    Window premap_client = XCreateSimpleWindow(client_display, test_root,
                                                0, 0, 50, 40, 0, 0, 0);
    XSync(client_display, False);
    XClientMessageEvent extents_request = {0};
    extents_request.type = ClientMessage;
    extents_request.display = wm_display;
    extents_request.window = premap_client;
    extents_request.message_type = core.net_request_frame_extents;
    extents_request.format = 32;
    wm_manage_module.event(&core, (XEvent *)&extents_request);
    XSync(wm_display, False);
    XSync(client_display, False);

    Atom extents_type = None;
    int extents_format = 0;
    unsigned long extents_count = 0;
    unsigned long extents_after = 0;
    unsigned char *extents_data = NULL;
    assert(XGetWindowProperty(client_display, premap_client,
                              core.net_frame_extents, 0, 4, False,
                              XA_CARDINAL, &extents_type, &extents_format,
                              &extents_count, &extents_after,
                              &extents_data) == Success);
    assert(extents_type == XA_CARDINAL && extents_format == 32);
    assert(extents_count == 4 && extents_after == 0);
    unsigned long *extents = (unsigned long *)extents_data;
    assert(extents[0] == (unsigned long)style_border_width(&core));
    assert(extents[1] == (unsigned long)style_border_width(&core));
    assert(extents[2] == WM_TITLE_HEIGHT);
    assert(extents[3] == (unsigned long)style_border_width(&core));
    XFree(extents_data);

    XClientMessageEvent state_request = {0};
    state_request.type = ClientMessage;
    state_request.display = wm_display;
    state_request.window = client_a;
    state_request.message_type = core.net_wm_state;
    state_request.format = 32;
    state_request.data.l[0] = 1;
    state_request.data.l[1] = (long)core.net_wm_state_modal;
    wm_manage_module.event(&core, (XEvent *)&state_request);
    assert(core.frames[0].modal);
    int modal_present = 0;
    assert(wm_state_has_atom(&core, client_a, core.net_wm_state_modal,
                             &modal_present) == 0);
    assert(modal_present);

    Atom modal_state = core.net_wm_state_modal;
    XChangeProperty(client_display, client_a, core.net_wm_state, XA_ATOM, 32,
                    PropModeReplace, (unsigned char *)&modal_state, 1);
    XSync(client_display, False);
    XPropertyEvent state_property = {0};
    state_property.type = PropertyNotify;
    state_property.display = wm_display;
    state_property.window = client_a;
    state_property.atom = core.net_wm_state;
    state_property.state = PropertyNewValue;
    wm_manage_module.event(&core, (XEvent *)&state_property);
    assert(core.frames[0].modal);

    XDeleteProperty(client_display, client_a, core.net_wm_state);
    XSync(client_display, False);
    state_property.state = PropertyDelete;
    wm_manage_module.event(&core, (XEvent *)&state_property);
    assert(!core.frames[0].modal);
    state_request.data.l[0] = 3;
    wm_manage_module.event(&core, (XEvent *)&state_request);
    assert(!core.frames[0].modal);

    state_request.data.l[0] = 1;
    state_request.data.l[1] = (long)core.net_wm_state_fullscreen;
    wm_manage_module.event(&core, (XEvent *)&state_request);
    assert(wm_frame_is_fullscreen(&core.frames[0]));
    XChangeProperty(client_display, client_a, core.net_wm_state, XA_ATOM, 32,
                    PropModeReplace,
                    (unsigned char *)&core.net_wm_state_fullscreen, 1);
    XSync(client_display, False);
    state_property.state = PropertyNewValue;
    wm_manage_module.event(&core, (XEvent *)&state_property);
    assert(wm_frame_is_fullscreen(&core.frames[0]));
    XDeleteProperty(client_display, client_a, core.net_wm_state);
    XSync(client_display, False);
    state_property.state = PropertyDelete;
    wm_manage_module.event(&core, (XEvent *)&state_property);
    assert(!wm_frame_is_fullscreen(&core.frames[0]));

    Atom unmanaged_types[] = {
        wm_atom(&core, "_NET_WM_WINDOW_TYPE_DESKTOP"),
        wm_atom(&core, "_NET_WM_WINDOW_TYPE_DOCK"),
        wm_atom(&core, "_NET_WM_WINDOW_TYPE_SPLASH"),
        wm_atom(&core, "_NET_WM_WINDOW_TYPE_NOTIFICATION"),
        wm_atom(&core, "_NET_WM_WINDOW_TYPE_TOOLTIP"),
        wm_atom(&core, "_NET_WM_WINDOW_TYPE_POPUP_MENU"),
        wm_atom(&core, "_NET_WM_WINDOW_TYPE_DROPDOWN_MENU"),
        wm_atom(&core, "_NET_WM_WINDOW_TYPE_COMBO"),
        wm_atom(&core, "_NET_WM_WINDOW_TYPE_DND"),
        wm_atom(&core, "_NET_WM_WINDOW_TYPE_MENU"),
    };
    Window unmanaged_clients[sizeof(unmanaged_types) / sizeof(unmanaged_types[0])];
    for (size_t i = 0;
         i < sizeof(unmanaged_types) / sizeof(unmanaged_types[0]); i++) {
        unmanaged_clients[i] = XCreateSimpleWindow(
            client_display, test_root, 5 + (int)i * 4, 5, 80, 60, 0, 0, 0);
        XChangeProperty(client_display, unmanaged_clients[i],
                        core.net_wm_window_type, XA_ATOM, 32,
                        PropModeReplace,
                        (unsigned char *)&unmanaged_types[i], 1);
        XMapRequestEvent type_map = {0};
        type_map.type = MapRequest;
        type_map.display = wm_display;
        type_map.parent = test_root;
        type_map.window = unmanaged_clients[i];
        wm_manage_module.event(&core, (XEvent *)&type_map);
        assert(wm_frame_find(&core, unmanaged_clients[i]) == NULL);
    }
    XSync(client_display, False);

    XMapWindow(client_display, test_root);
    XMapWindow(client_display, frame_a);
    XMapWindow(client_display, client_a);
    XMapWindow(client_display, frame_b);
    XMapWindow(client_display, client_b);
    XMapWindow(client_display, frame_c);
    XMapWindow(client_display, client_c);
    XMapWindow(client_display, external);
    XSync(client_display, False);
    for (size_t i = 0;
         i < sizeof(unmanaged_types) / sizeof(unmanaged_types[0]); i++) {
        XWindowAttributes type_attributes;
        assert(XGetWindowAttributes(wm_display, unmanaged_clients[i],
                                    &type_attributes));
        assert(type_attributes.map_state == IsViewable);
    }

    while (XPending(wm_display)) {
        XEvent map_event;
        XNextEvent(wm_display, &map_event);
        wm_manage_module.event(&core, &map_event);
    }

    XClientMessageEvent active_request = {0};
    active_request.type = ClientMessage;
    active_request.display = wm_display;
    active_request.window = client_a;
    active_request.message_type = core.net_active_window;
    active_request.format = 32;
    core.last_user_time = 100;
    active_request.data.l[0] = 1;
    active_request.data.l[1] = 99;
    wm_manage_module.event(&core, (XEvent *)&active_request);
    assert(core.focused == None);
    active_request.data.l[1] = 0;
    wm_manage_module.event(&core, (XEvent *)&active_request);
    assert(core.focused == None);
    active_request.data.l[0] = 2;
    wm_manage_module.event(&core, (XEvent *)&active_request);
    assert(core.focused == client_a);

    XClientMessageEvent change_state = {0};
    change_state.type = ClientMessage;
    change_state.display = wm_display;
    change_state.window = client_a;
    change_state.message_type = core.wm_change_state;
    change_state.format = 32;
    change_state.data.l[0] = IconicState;
    wm_manage_module.event(&core, (XEvent *)&change_state);
    assert(core.frames[0].minimized);
    assert(client_wm_state(&core, &core.frames[0]) == IconicState);
    change_state.data.l[0] = NormalState;
    wm_manage_module.event(&core, (XEvent *)&change_state);
    assert(!core.frames[0].minimized);
    assert(client_wm_state(&core, &core.frames[0]) == NormalState);

    Atom delete_window = wm_atom(&core, "WM_DELETE_WINDOW");
    assert(XSetWMProtocols(client_display, client_a, &delete_window, 1));
    XSync(client_display, False);
    XClientMessageEvent close_request = {0};
    close_request.type = ClientMessage;
    close_request.display = wm_display;
    close_request.window = client_a;
    close_request.message_type = core.net_close_window;
    close_request.format = 32;
    close_request.data.l[0] = 123;
    wm_manage_module.event(&core, (XEvent *)&close_request);
    XSync(wm_display, False);
    XSync(client_display, False);
    XEvent delete_event;
    assert(XCheckTypedWindowEvent(client_display, client_a, ClientMessage,
                                  &delete_event));
    assert(delete_event.xclient.message_type == wm_atom(&core, "WM_PROTOCOLS"));
    assert((Atom)delete_event.xclient.data.l[0] == delete_window);
    assert(delete_event.xclient.data.l[1] == 123);

    XResizeWindow(client_display, client_a, 90, 52);
    XSync(client_display, False);
    XSync(wm_display, False);
    assert(XPending(wm_display) == 1);
    XEvent real_configure;
    XNextEvent(wm_display, &real_configure);
    assert(real_configure.type == ConfigureNotify);
    assert(!real_configure.xconfigure.send_event);
    assert(real_configure.xconfigure.event == client_a);
    assert(real_configure.xconfigure.window == client_a);
    assert(real_configure.xconfigure.x == 2);
    assert(real_configure.xconfigure.y == WM_TITLE_HEIGHT);
    assert(real_configure.xconfigure.width == 90);
    assert(real_configure.xconfigure.height == 52);
    assert(real_configure.xconfigure.above == None);
    assert(!real_configure.xconfigure.override_redirect);
    wm_manage_module.event(&core, &real_configure);
    XSync(wm_display, False);
    assert(core.frames[0].client_width == 90);
    assert(core.frames[0].client_height == 52);

    int resize_followup_configurations = 0;
    while (XPending(wm_display)) {
        XEvent resize_event;
        XNextEvent(wm_display, &resize_event);
        if (resize_event.type == ConfigureNotify) {
            resize_followup_configurations++;
        }
        wm_manage_module.event(&core, &resize_event);
    }
    XSync(wm_display, False);
    assert(resize_followup_configurations == 0);
    assert(XPending(wm_display) == 0);

    XWindowAttributes client_a_attributes;
    assert(XGetWindowAttributes(wm_display, client_a, &client_a_attributes));
    assert(client_a_attributes.map_state == IsViewable);
    XSelectInput(wm_display, frame_a, SubstructureNotifyMask);
    XSelectInput(wm_display, client_a, StructureNotifyMask);
    /* Install both selections before the other display reparents the client. */
    XSync(wm_display, False);
    assert(XGetWindowAttributes(wm_display, client_a, &client_a_attributes));
    core.frames[0].ignore_unmaps = 2;
    core.frames[1].ignore_unmaps = 2;
    XReparentWindow(client_display, client_a, test_root, 150, 150);
    XSync(client_display, False);
    XSync(wm_display, False);

    int reparent_unmaps = 0;
    while (XPending(wm_display)) {
        XEvent reparent_event;
        XNextEvent(wm_display, &reparent_event);
        if (reparent_event.type == UnmapNotify) {
            assert(reparent_event.xunmap.window == client_a);
            reparent_unmaps++;
        }
        wm_manage_module.event(&core, &reparent_event);
    }
    assert(reparent_unmaps == 2);
    assert(core.frames[0].ignore_unmaps == 0);
    assert(core.frames[1].ignore_unmaps == 2);
    XSelectInput(wm_display, frame_a, NoEventMask);
    XSelectInput(wm_display, client_a, NoEventMask);

    memset(&request, 0, sizeof(request));
    request.type = ConfigureRequest;
    request.display = wm_display;
    request.parent = test_root;
    request.window = client_a;
    request.above = client_c;
    request.detail = Above;
    request.value_mask = CWSibling | CWStackMode;
    wm_manage_module.event(&core, (XEvent *)&request);
    XSync(wm_display, False);
    int a_position = child_index(wm_display, test_root, frame_a);
    int b_position = child_index(wm_display, test_root, frame_b);
    int c_position = child_index(wm_display, test_root, frame_c);
    assert(c_position < a_position && a_position < b_position);
    Window expected_stack[] = {client_c, client_a, client_b};
    assert_stacking_clients(&core, expected_stack, 3);

    request.value_mask = CWSibling | CWStackMode;
    request.above = client_c;
    request.detail = Below;
    wm_manage_module.event(&core, (XEvent *)&request);
    XSync(wm_display, False);
    a_position = child_index(wm_display, test_root, frame_a);
    b_position = child_index(wm_display, test_root, frame_b);
    c_position = child_index(wm_display, test_root, frame_c);
    assert(a_position < b_position && b_position < c_position);
    Window expected_reverse[] = {client_a, client_b, client_c};
    assert_stacking_clients(&core, expected_reverse, 3);

    request.detail = TopIf;
    wm_manage_module.event(&core, (XEvent *)&request);
    XSync(wm_display, False);
    a_position = child_index(wm_display, test_root, frame_a);
    b_position = child_index(wm_display, test_root, frame_b);
    c_position = child_index(wm_display, test_root, frame_c);
    assert(c_position < a_position && a_position < b_position);

    request.detail = BottomIf;
    wm_manage_module.event(&core, (XEvent *)&request);
    XSync(wm_display, False);
    a_position = child_index(wm_display, test_root, frame_a);
    b_position = child_index(wm_display, test_root, frame_b);
    c_position = child_index(wm_display, test_root, frame_c);
    assert(a_position < b_position && b_position < c_position);

    request.detail = Opposite;
    wm_manage_module.event(&core, (XEvent *)&request);
    XSync(wm_display, False);
    a_position = child_index(wm_display, test_root, frame_a);
    b_position = child_index(wm_display, test_root, frame_b);
    c_position = child_index(wm_display, test_root, frame_c);
    assert(c_position < a_position && a_position < b_position);

    request.detail = Opposite;
    wm_manage_module.event(&core, (XEvent *)&request);
    XSync(wm_display, False);
    a_position = child_index(wm_display, test_root, frame_a);
    b_position = child_index(wm_display, test_root, frame_b);
    c_position = child_index(wm_display, test_root, frame_c);
    assert(a_position < b_position && b_position < c_position);

    request.value_mask = CWStackMode;
    request.detail = TopIf;
    wm_manage_module.event(&core, (XEvent *)&request);
    XSync(wm_display, False);
    int external_position = child_index(wm_display, test_root, external);
    a_position = child_index(wm_display, test_root, frame_a);
    b_position = child_index(wm_display, test_root, frame_b);
    assert(external_position < a_position && a_position < b_position);

    request.detail = BottomIf;
    wm_manage_module.event(&core, (XEvent *)&request);
    XSync(wm_display, False);
    external_position = child_index(wm_display, test_root, external);
    a_position = child_index(wm_display, test_root, frame_a);
    b_position = child_index(wm_display, test_root, frame_b);
    assert(a_position < b_position && b_position < external_position);

    XSelectInput(wm_display, test_root, SubstructureNotifyMask);
    XSync(wm_display, False);
    Window lifecycle_client = XCreateSimpleWindow(client_display, test_root,
                                                   130, 140, 80, 60, 0, 0, 0);
    XWMHints lifecycle_hints = {0};
    lifecycle_hints.flags = XUrgencyHint | WindowGroupHint;
    lifecycle_hints.window_group = lifecycle_client;
    XSetWMHints(client_display, lifecycle_client, &lifecycle_hints);
    Atom leader_atom = wm_atom(&core, "WM_CLIENT_LEADER");
    Window leader = lifecycle_client;
    XChangeProperty(client_display, lifecycle_client, leader_atom, XA_WINDOW,
                    32, PropModeReplace, (unsigned char *)&leader, 1);
    XMapWindow(client_display, lifecycle_client);
    XSync(client_display, False);

    WmFrame *lifecycle_frame = wm_frame_create(&core, lifecycle_client);
    assert(lifecycle_frame != NULL);
    assert(lifecycle_frame->urgent);
    assert(lifecycle_frame->window_group == lifecycle_client);
    assert(lifecycle_frame->client_leader == lifecycle_client);

    XWMHints no_urgency_hints = {0};
    no_urgency_hints.flags = WindowGroupHint;
    no_urgency_hints.window_group = lifecycle_client;
    XSetWMHints(client_display, lifecycle_client, &no_urgency_hints);
    XSync(client_display, False);
    wm_frame_update_hints(&core, lifecycle_frame);
    assert(!lifecycle_frame->urgent);
    assert(core.frame_count == 4);
    assert(lifecycle_frame->ignore_unmaps == 2);
    XSync(wm_display, False);
    XSync(client_display, False);

    Atom desktop_type = None;
    int desktop_format = 0;
    unsigned long desktop_count = 0;
    unsigned long desktop_after = 0;
    unsigned char *desktop_data = NULL;
    assert(XGetWindowProperty(client_display, lifecycle_client,
                              core.net_wm_desktop, 0, 1, False, XA_CARDINAL,
                              &desktop_type, &desktop_format, &desktop_count,
                              &desktop_after, &desktop_data) == Success);
    assert(desktop_type == XA_CARDINAL && desktop_format == 32);
    assert(desktop_count == 1);
    XFree(desktop_data);

    int lifecycle_reparent_unmaps = 0;
    while (XPending(wm_display)) {
        XEvent lifecycle_event;
        XNextEvent(wm_display, &lifecycle_event);
        if (lifecycle_event.type == UnmapNotify &&
            lifecycle_event.xunmap.window == lifecycle_client) {
            lifecycle_reparent_unmaps++;
        }
        wm_manage_module.event(&core, &lifecycle_event);
    }
    assert(lifecycle_reparent_unmaps == 2);
    assert(lifecycle_frame->ignore_unmaps == 0);
    assert(core.frame_count == 4);

    int lifecycle_x_before_unmap = 0;
    int lifecycle_y_before_unmap = 0;
    Window lifecycle_child = None;
    assert(XTranslateCoordinates(client_display, lifecycle_client, test_root,
                                 0, 0, &lifecycle_x_before_unmap,
                                 &lifecycle_y_before_unmap,
                                 &lifecycle_child));

    XUnmapWindow(client_display, lifecycle_client);
    XSync(client_display, False);
    XSync(wm_display, False);
    int client_unmaps = 0;
    while (XPending(wm_display)) {
        XEvent lifecycle_event;
        XNextEvent(wm_display, &lifecycle_event);
        if (lifecycle_event.type == UnmapNotify &&
            lifecycle_event.xunmap.window == lifecycle_client) {
            client_unmaps++;
        }
        wm_manage_module.event(&core, &lifecycle_event);
    }
    XSync(wm_display, False);
    assert(client_unmaps == 1);
    assert(core.frame_count == 3);
    assert(wm_frame_find(&core, lifecycle_client) == NULL);

    Window lifecycle_root = None;
    Window lifecycle_parent = None;
    Window *lifecycle_children = NULL;
    unsigned int lifecycle_child_count = 0;
    assert(XQueryTree(wm_display, lifecycle_client, &lifecycle_root,
                      &lifecycle_parent, &lifecycle_children,
                      &lifecycle_child_count));
    assert(lifecycle_parent == test_root);
    int lifecycle_x_after_unmap = 0;
    int lifecycle_y_after_unmap = 0;
    assert(XTranslateCoordinates(client_display, lifecycle_client, test_root,
                                 0, 0, &lifecycle_x_after_unmap,
                                 &lifecycle_y_after_unmap,
                                 &lifecycle_child));
    assert(lifecycle_x_after_unmap == lifecycle_x_before_unmap);
    assert(lifecycle_y_after_unmap == lifecycle_y_before_unmap);
    if (lifecycle_children) {
        XFree(lifecycle_children);
    }

    Atom wm_state_type = None;
    int wm_state_format = 0;
    unsigned long wm_state_count = 0;
    unsigned long wm_state_after = 0;
    unsigned char *wm_state_data = NULL;
    assert(XGetWindowProperty(client_display, lifecycle_client, core.wm_state,
                              0, 2, False, core.wm_state, &wm_state_type,
                              &wm_state_format, &wm_state_count,
                              &wm_state_after, &wm_state_data) == Success);
    assert(wm_state_type == core.wm_state && wm_state_format == 32);
    assert(wm_state_count >= 1);
    assert(((long *)wm_state_data)[0] == WithdrawnState);
    XFree(wm_state_data);

    Atom stale_extents_type = None;
    int stale_extents_format = 0;
    unsigned long stale_extents_count = 0;
    unsigned long stale_extents_after = 0;
    unsigned char *stale_extents_data = NULL;
    assert(XGetWindowProperty(client_display, lifecycle_client,
                              core.net_frame_extents, 0, 4, False,
                              XA_CARDINAL, &stale_extents_type,
                              &stale_extents_format, &stale_extents_count,
                              &stale_extents_after,
                              &stale_extents_data) == Success);
    assert(stale_extents_type == None && stale_extents_count == 0);
    if (stale_extents_data) {
        XFree(stale_extents_data);
    }

    desktop_type = None;
    desktop_format = 0;
    desktop_count = 0;
    desktop_after = 0;
    desktop_data = NULL;
    assert(XGetWindowProperty(client_display, lifecycle_client,
                              core.net_wm_desktop, 0, 1, False, XA_CARDINAL,
                              &desktop_type, &desktop_format, &desktop_count,
                              &desktop_after, &desktop_data) == Success);
    assert(desktop_type == None && desktop_count == 0);
    if (desktop_data) {
        XFree(desktop_data);
    }

    bad_window_errors = 0;
    other_x_errors = 0;
    int (*previous_grab_error_handler)(Display *, XErrorEvent *) =
        XSetErrorHandler(count_x_error);
    XGrabButton(client_display, Button1, Mod1Mask, lifecycle_client, False,
                ButtonPressMask, GrabModeAsync, GrabModeAsync, None, None);
    XSync(client_display, False);
    XSetErrorHandler(previous_grab_error_handler);
    assert(bad_window_errors == 0);
    assert(other_x_errors == 0);
    XUngrabButton(client_display, Button1, Mod1Mask, lifecycle_client);
    XSync(client_display, False);

    Window destroyed_client = XCreateSimpleWindow(client_display, test_root,
                                                   170, 180, 80, 60, 0, 0, 0);
    XMapWindow(client_display, destroyed_client);
    XSync(client_display, False);
    WmFrame *destroyed_frame = wm_frame_create(&core, destroyed_client);
    assert(destroyed_frame != NULL);
    assert(core.frame_count == 4);
    XSync(wm_display, False);
    XSync(client_display, False);

    while (XPending(wm_display)) {
        XEvent lifecycle_event;
        XNextEvent(wm_display, &lifecycle_event);
        wm_manage_module.event(&core, &lifecycle_event);
    }
    assert(destroyed_frame->ignore_unmaps == 0);

    bad_window_errors = 0;
    other_x_errors = 0;
    int (*previous_error_handler)(Display *, XErrorEvent *) =
        XSetErrorHandler(count_x_error);
    XDestroyWindow(client_display, destroyed_client);
    XSync(client_display, False);
    XSync(wm_display, False);
    int destroy_notifications = 0;
    while (XPending(wm_display)) {
        XEvent destroy_event;
        XNextEvent(wm_display, &destroy_event);
        if (destroy_event.type == DestroyNotify &&
            destroy_event.xdestroywindow.window == destroyed_client) {
            destroy_notifications++;
        }
        wm_manage_module.event(&core, &destroy_event);
    }
    XSync(wm_display, False);
    XSetErrorHandler(previous_error_handler);
    assert(destroy_notifications == 1);
    assert(bad_window_errors <= 1);
    assert(other_x_errors == 0);
    assert(core.frame_count == 3);
    assert(wm_frame_find(&core, destroyed_client) == NULL);

    XSetWindowAttributes restart_attributes_hint = {0};
    restart_attributes_hint.override_redirect = True;
    Window restart_client = XCreateWindow(
        client_display, root, -31000, -31000, 80, 60, 0, CopyFromParent,
        InputOutput, CopyFromParent, CWOverrideRedirect,
        &restart_attributes_hint);
    XSelectInput(client_display, restart_client, StructureNotifyMask);
    XMapWindow(client_display, restart_client);
    XSync(client_display, False);
    restart_attributes_hint.override_redirect = False;
    XChangeWindowAttributes(client_display, restart_client, CWOverrideRedirect,
                            &restart_attributes_hint);
    XSync(client_display, False);
    XSync(wm_display, False);

    XWindowAttributes restart_attributes;
    assert(XGetWindowAttributes(client_display, restart_client,
                                &restart_attributes));
    assert(restart_attributes.map_state == IsViewable);
    WmFrame *restart_frame = wm_frame_create(&core, restart_client);
    assert(restart_frame != NULL);
    XSync(wm_display, False);
    XSync(client_display, False);

    Window restart_root_return = None;
    Window restart_parent = None;
    Window *restart_children = NULL;
    unsigned int restart_child_count = 0;
    assert(XQueryTree(client_display, restart_client, &restart_root_return,
                      &restart_parent, &restart_children,
                      &restart_child_count));
    assert(restart_parent == restart_frame->frame);
    if (restart_children) {
        XFree(restart_children);
    }

    int managed_root_x = 0;
    int managed_root_y = 0;
    Window translated_child = None;
    assert(XTranslateCoordinates(client_display, restart_client, root, 0, 0,
                                 &managed_root_x, &managed_root_y,
                                 &translated_child));

    /* Closing the old manager connection exercises save-set recovery under
       the surviving test root. Keep it override-redirect until the next test
       manager takes it over, so the desktop WM ignores this off-screen window. */
    restart_attributes_hint.override_redirect = True;
    XChangeWindowAttributes(client_display, restart_client, CWOverrideRedirect,
                            &restart_attributes_hint);
    XMapWindow(client_display, test_root);
    XSync(client_display, False);
    XSync(wm_display, False);
    XCloseDisplay(wm_display);
    wm_display = NULL;
    XSync(client_display, False);

    assert(XQueryTree(client_display, restart_client, &restart_root_return,
                      &restart_parent, &restart_children,
                      &restart_child_count));
    assert(restart_root_return == root);
    assert(restart_parent == test_root);
    if (restart_children) {
        XFree(restart_children);
    }
    assert(XGetWindowAttributes(client_display, restart_client,
                                &restart_attributes));
    assert(restart_attributes.map_state == IsViewable);

    int restored_root_x = 0;
    int restored_root_y = 0;
    assert(XTranslateCoordinates(client_display, restart_client, root, 0, 0,
                                 &restored_root_x, &restored_root_y,
                                 &translated_child));
    assert(restored_root_x == managed_root_x);
    assert(restored_root_y == managed_root_y);

    restart_attributes_hint.override_redirect = False;
    XChangeWindowAttributes(client_display, restart_client, CWOverrideRedirect,
                            &restart_attributes_hint);
    XSync(client_display, False);

    Display *restarted_wm_display = XOpenDisplay(NULL);
    assert(restarted_wm_display != NULL);
    core.display = restarted_wm_display;
    core.root = test_root;
    core.gc = XCreateGC(restarted_wm_display, test_root, 0, NULL);
    assert(core.gc != NULL);
    core.frame_count = 0;
    core.focused = None;
    core.focus_history_count = 0;

    WmFrame *restarted_frame = wm_frame_create(&core, restart_client);
    assert(restarted_frame != NULL);
    XSync(restarted_wm_display, False);
    XSync(client_display, False);
    assert(XQueryTree(client_display, restart_client, &restart_root_return,
                      &restart_parent, &restart_children,
                      &restart_child_count));
    assert(restart_parent == restarted_frame->frame);
    if (restart_children) {
        XFree(restart_children);
    }

    wm_frame_destroy(&core, restarted_frame, 0);
    XSync(restarted_wm_display, False);
    XSync(client_display, False);
    assert(XQueryTree(client_display, restart_client, &restart_root_return,
                      &restart_parent, &restart_children,
                      &restart_child_count));
    assert(restart_parent == test_root);
    if (restart_children) {
        XFree(restart_children);
    }

    XSetWindowAttributes startup_root_attributes = {0};
    startup_root_attributes.override_redirect = True;
    Window startup_root = XCreateWindow(
        client_display, root, -32000, -32000, 640, 480, 0, CopyFromParent,
        InputOutput, CopyFromParent, CWOverrideRedirect,
        &startup_root_attributes);
    XMapWindow(client_display, startup_root);

    Window startup_client = XCreateSimpleWindow(client_display, startup_root,
                                                 20, 30, 100, 70, 0, 0, 0);
    XWMHints startup_client_hints = {0};
    startup_client_hints.flags = InputHint;
    startup_client_hints.input = False;
    XSetWMHints(client_display, startup_client, &startup_client_hints);
    XMapWindow(client_display, startup_client);

    XSetWindowAttributes override_attributes = {0};
    override_attributes.override_redirect = True;
    Window override_client = XCreateWindow(
        client_display, startup_root, 140, 30, 80, 60, 0, CopyFromParent,
        InputOutput, CopyFromParent, CWOverrideRedirect, &override_attributes);
    XMapWindow(client_display, override_client);

    Window input_only_client = XCreateWindow(
        client_display, startup_root, 250, 30, 40, 30, 0, 0, InputOnly,
        CopyFromParent, 0, NULL);
    XMapWindow(client_display, input_only_client);

    Window unmapped_client = XCreateSimpleWindow(client_display, startup_root,
                                                  320, 30, 80, 60, 0, 0, 0);
    XSync(client_display, False);
    core.root = startup_root;
    core.frame_count = 0;

    Window focus_before = None;
    int revert_before = 0;
    XGetInputFocus(client_display, &focus_before, &revert_before);
    bad_window_errors = 0;
    other_x_errors = 0;
    int (*startup_error_handler)(Display *, XErrorEvent *) =
        XSetErrorHandler(count_x_error);
    assert(wm_manage_module.init(&core) == 0);
    XSync(restarted_wm_display, False);
    XSync(client_display, False);
    XSetErrorHandler(startup_error_handler);
    assert(bad_window_errors == 0);
    assert(other_x_errors == 0);
    assert(core.frame_count == 1);
    assert(wm_frame_find(&core, startup_client) != NULL);
    assert(wm_frame_find(&core, override_client) == NULL);
    assert(wm_frame_find(&core, input_only_client) == NULL);
    assert(wm_frame_find(&core, unmapped_client) == NULL);

    Window startup_parent = None;
    assert(XQueryTree(client_display, startup_client, &restart_root_return,
                      &startup_parent, &restart_children,
                      &restart_child_count));
    assert(startup_parent == wm_frame_find(&core, startup_client)->frame);
    if (restart_children) {
        XFree(restart_children);
    }
    assert(XQueryTree(client_display, override_client, &restart_root_return,
                      &startup_parent, &restart_children,
                      &restart_child_count));
    assert(startup_parent == startup_root);
    if (restart_children) {
        XFree(restart_children);
    }
    assert(XQueryTree(client_display, input_only_client, &restart_root_return,
                      &startup_parent, &restart_children,
                      &restart_child_count));
    assert(startup_parent == startup_root);
    if (restart_children) {
        XFree(restart_children);
    }

    Window focus_after = None;
    int revert_after = 0;
    XGetInputFocus(client_display, &focus_after, &revert_after);
    assert(focus_after == focus_before);
    assert(revert_after == revert_before);

    WmFrame *startup_frame = wm_frame_find(&core, startup_client);
    assert(startup_frame != NULL);
    startup_client_hints.input = True;
    XSetWMHints(client_display, startup_client, &startup_client_hints);
    XSync(client_display, False);
    core.focused = None;
    core.config.focus_follows_mouse = 0;

    XEvent enter_event;
    memset(&enter_event, 0, sizeof(enter_event));
    enter_event.type = EnterNotify;
    enter_event.xcrossing.window = startup_frame->frame;
    enter_event.xcrossing.mode = NotifyNormal;
    enter_event.xcrossing.detail = NotifyAncestor;
    wm_focus_module.event(&core, &enter_event);
    assert(core.focused == None);

    XEvent click_event;
    memset(&click_event, 0, sizeof(click_event));
    click_event.type = ButtonPress;
    click_event.xbutton.window = startup_frame->frame;
    click_event.xbutton.button = Button1;
    assert(wm_config_mouse_action(&core.config, Button1) == WM_MOUSE_SELECT);
    XWindowAttributes startup_client_attributes;
    assert(XGetWindowAttributes(restarted_wm_display, startup_client,
                                &startup_client_attributes));
    assert(startup_client_attributes.map_state == IsViewable);
    wm_focus_click(&core, startup_client);
    assert(core.focused == startup_client);

    core.focused = None;
    core.config.focus_follows_mouse = 1;
    wm_focus_set(&core, startup_client);
    assert(core.focused == startup_client);

    core.focused = None;
    enter_event.xcrossing.window = override_client;
    wm_focus_module.event(&core, &enter_event);
    assert(core.focused == None);

    wm_frame_destroy(&core, wm_frame_find(&core, startup_client), 0);
    XSync(restarted_wm_display, False);
    assert(core.frame_count == 0);
    XDestroyWindow(client_display, startup_root);

    Atom managed_types[] = {
        wm_atom(&core, "_NET_WM_WINDOW_TYPE_DIALOG"),
        wm_atom(&core, "_NET_WM_WINDOW_TYPE_UTILITY"),
    };
    for (size_t i = 0; i < sizeof(managed_types) / sizeof(managed_types[0]); i++) {
        Window typed_client = XCreateSimpleWindow(
            client_display, test_root, 80 + (int)i * 140, 100,
            100, 80, 0, 0, 0);
        XChangeProperty(client_display, typed_client,
                        core.net_wm_window_type, XA_ATOM, 32,
                        PropModeReplace, (unsigned char *)&managed_types[i], 1);
        XSync(client_display, False);
        XMapRequestEvent type_map = {0};
        type_map.type = MapRequest;
        type_map.display = restarted_wm_display;
        type_map.parent = test_root;
        type_map.window = typed_client;
        wm_manage_module.event(&core, (XEvent *)&type_map);
        WmFrame *typed_frame = wm_frame_find(&core, typed_client);
        assert(typed_frame != NULL);
        wm_frame_destroy(&core, typed_frame, 0);
        XSync(restarted_wm_display, False);
    }

    while (XPending(client_display)) {
        XEvent pending_event;
        XNextEvent(client_display, &pending_event);
    }
    Window wm_owned_parent = XCreateSimpleWindow(
        restarted_wm_display, test_root, 500, 500, 100, 80, 0, 0, 0);
    XReparentWindow(restarted_wm_display, restart_client, wm_owned_parent, 0, 0);
    XSync(restarted_wm_display, False);
    XSync(client_display, False);

    XFreeGC(restarted_wm_display, core.gc);
    XCloseDisplay(restarted_wm_display);
    XSync(client_display, False);
    int post_unmanage_destroys = 0;
    while (XPending(client_display)) {
        XEvent shutdown_event;
        XNextEvent(client_display, &shutdown_event);
        if (shutdown_event.type == DestroyNotify &&
            shutdown_event.xdestroywindow.window == restart_client) {
            post_unmanage_destroys++;
        }
    }
    assert(post_unmanage_destroys == 1);
    XDestroyWindow(client_display, test_root);
    XCloseDisplay(client_display);
    return 0;
}
