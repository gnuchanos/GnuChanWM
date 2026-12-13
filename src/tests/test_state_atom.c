#include "../wm_core.h"

#include <assert.h>
#include <stdio.h>

#define TEST_STATE_COUNT 1100

static void assert_states(WmCore *core, Window window, const Atom *expected,
                          unsigned long expected_count) {
    Atom actual_type = None;
    int actual_format = 0;
    unsigned long count = 0;
    unsigned long bytes_after = 0;
    unsigned char *data = NULL;

    assert(XGetWindowProperty(core->display, window, core->net_wm_state,
                              0, TEST_STATE_COUNT + 3, False, XA_ATOM, &actual_type,
                              &actual_format, &count, &bytes_after,
                              &data) == Success);
    assert(actual_type == XA_ATOM);
    assert(actual_format == 32);
    assert(count == expected_count);
    assert(bytes_after == 0);

    Atom *actual = (Atom *)data;
    for (unsigned long i = 0; i < expected_count; i++) {
        assert(actual[i] == expected[i]);
    }
    if (data) {
        XFree(data);
    }
}

int main(void) {
    Display *display = XOpenDisplay(NULL);
    assert(display != NULL);

    WmCore core = {0};
    core.display = display;
    core.screen = DefaultScreen(display);
    core.root = RootWindow(display, core.screen);
    core.net_wm_state = XInternAtom(display, "_NET_WM_STATE", False);
    core.net_wm_state_focused =
        XInternAtom(display, "_NET_WM_STATE_FOCUSED", False);
    core.net_wm_state_fullscreen =
        XInternAtom(display, "_NET_WM_STATE_FULLSCREEN", False);
    Atom modal = XInternAtom(display, "_NET_WM_STATE_MODAL", False);
    core.net_wm_state_modal = modal;

    Window window = XCreateSimpleWindow(display, core.root, 0, 0, 1, 1,
                                        0, 0, 0);
    assert(window != None);

    Atom original[TEST_STATE_COUNT];
    char names[TEST_STATE_COUNT][64];
    char *name_pointers[TEST_STATE_COUNT];
    for (int i = 0; i < TEST_STATE_COUNT; i++) {
        snprintf(names[i], sizeof(names[i]),
                 "_GNUCHANWM_TEST_STATE_%04d", i);
        name_pointers[i] = names[i];
    }
    assert(XInternAtoms(display, name_pointers, TEST_STATE_COUNT, False,
                        original));
    XChangeProperty(display, window, core.net_wm_state, XA_ATOM, 32,
                    PropModeReplace, (unsigned char *)original,
                    TEST_STATE_COUNT);

    Atom expected[TEST_STATE_COUNT + 3];
    for (int i = 0; i < TEST_STATE_COUNT; i++) {
        expected[i] = original[i];
    }

    int present = 0;
    assert(wm_state_has_atom(&core, window, original[TEST_STATE_COUNT - 1],
                             &present) == 0);
    assert(present);
    assert(wm_state_has_atom(&core, window, core.net_wm_state_modal,
                             &present) == 0);
    assert(!present);

    assert(wm_state_set_atom(&core, window, core.net_wm_state_focused, 1) == 0);
    expected[TEST_STATE_COUNT] = core.net_wm_state_focused;
    assert_states(&core, window, expected, TEST_STATE_COUNT + 1);
    assert(wm_state_set_atom(&core, window, core.net_wm_state_focused, 1) == 0);
    assert_states(&core, window, expected, TEST_STATE_COUNT + 1);

    assert(wm_state_set_atom(&core, window, core.net_wm_state_fullscreen, 1) == 0);
    expected[TEST_STATE_COUNT + 1] = core.net_wm_state_fullscreen;
    assert_states(&core, window, expected, TEST_STATE_COUNT + 2);

    assert(wm_state_set_atom(&core, window, modal, 1) == 0);
    expected[TEST_STATE_COUNT + 2] = modal;
    assert_states(&core, window, expected, TEST_STATE_COUNT + 3);

    assert(wm_state_set_atom(&core, window, core.net_wm_state_focused, 0) == 0);
    expected[TEST_STATE_COUNT] = core.net_wm_state_fullscreen;
    expected[TEST_STATE_COUNT + 1] = modal;
    assert_states(&core, window, expected, TEST_STATE_COUNT + 2);

    assert(wm_state_set_atom(&core, window, core.net_wm_state_fullscreen, 0) == 0);
    expected[TEST_STATE_COUNT] = modal;
    assert_states(&core, window, expected, TEST_STATE_COUNT + 1);

    assert(wm_state_set_atom(&core, window, modal, 0) == 0);
    assert_states(&core, window, original, TEST_STATE_COUNT);

    XDeleteProperty(display, window, core.net_wm_state);
    XDestroyWindow(display, window);
    XCloseDisplay(display);
    return 0;
}
