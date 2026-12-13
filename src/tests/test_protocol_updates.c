#include "../wm_core.h"

#include <assert.h>

int main(void) {
    Display *display = XOpenDisplay(NULL);
    assert(display != NULL);

    WmCore core = {0};
    core.display = display;
    Window window = XCreateSimpleWindow(
        display, RootWindow(display, DefaultScreen(display)),
        0, 0, 1, 1, 0, 0, 0);
    Atom wm_protocols = XInternAtom(display, "WM_PROTOCOLS", False);
    Atom take_focus = XInternAtom(display, "WM_TAKE_FOCUS", False);
    Atom delete_window = XInternAtom(display, "WM_DELETE_WINDOW", False);
    Atom ping = XInternAtom(display, "_GNUCHANWM_TEST_PING", False);
    Atom initial[] = { take_focus, ping };

    assert(XSetWMProtocols(display, window, initial, 2));
    XSync(display, False);
    assert(wm_client_supports_protocol(&core, window, take_focus));
    assert(!wm_client_supports_protocol(&core, window, delete_window));

    Atom updated[] = { delete_window };
    assert(XSetWMProtocols(display, window, updated, 1));
    XSync(display, False);
    assert(!wm_client_supports_protocol(&core, window, take_focus));
    assert(wm_client_supports_protocol(&core, window, delete_window));

    XDeleteProperty(display, window, wm_protocols);
    XSync(display, False);
    assert(!wm_client_supports_protocol(&core, window, delete_window));

    XDestroyWindow(display, window);
    XCloseDisplay(display);
    return 0;
}
