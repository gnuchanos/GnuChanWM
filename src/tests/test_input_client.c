#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CLIENT_WIDTH 480
#define CLIENT_HEIGHT 320
#define CHILD_COUNT 3

static void report_pointer(const char *kind, Window window, int x, int y,
                           int root_x, int root_y, unsigned int state) {
    printf("%s window=0x%lx x=%d y=%d root_x=%d root_y=%d state=0x%x\n",
           kind, window, x, y, root_x, root_y, state);
    fflush(stdout);
}

static void report_configure(Display *display, Window root,
                             const XConfigureEvent *configure) {
    int root_x = configure->x;
    int root_y = configure->y;
    Window child = None;
    if (!XTranslateCoordinates(display, configure->window, root, 0, 0,
                               &root_x, &root_y, &child)) {
        fprintf(stderr, "cannot translate configured window 0x%lx\n",
                configure->window);
        return;
    }

    printf("CONFIGURE window=0x%lx source=%s x=%d y=%d width=%d height=%d "
           "root_x=%d root_y=%d\n",
           configure->window, configure->send_event ? "synthetic" : "server",
           configure->x, configure->y, configure->width, configure->height,
           root_x, root_y);
    fflush(stdout);
}

static void draw_child(Display *display, Window window, GC gc, int y) {
    char label[80];
    snprintf(label, sizeof(label), "Click region at client y=%d", y);
    XDrawString(display, window, gc, 12, 28, label, (int)strlen(label));
}

int main(void) {
    Display *display = XOpenDisplay(NULL);
    if (!display) {
        fprintf(stderr, "cannot open X display\n");
        return EXIT_FAILURE;
    }

    int screen = DefaultScreen(display);
    Window root = RootWindow(display, screen);
    Window client = XCreateSimpleWindow(
        display, root, 80, 80, CLIENT_WIDTH, CLIENT_HEIGHT, 1,
        BlackPixel(display, screen), WhitePixel(display, screen));
    if (client == None) {
        fprintf(stderr, "cannot create diagnostic window\n");
        XCloseDisplay(display);
        return EXIT_FAILURE;
    }

    XStoreName(display, client, "GnuChanWM input and configure test");
    XClassHint class_hint = {
        .res_name = "gnuchanwm-input-test",
        .res_class = "GnuChanWMInputTest",
    };
    XSetClassHint(display, client, &class_hint);

    Atom wm_protocols = XInternAtom(display, "WM_PROTOCOLS", False);
    Atom wm_delete_window = XInternAtom(display, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(display, client, &wm_delete_window, 1);
    XSelectInput(display, client,
                 ExposureMask | StructureNotifyMask | ButtonPressMask |
                     ButtonReleaseMask | PointerMotionMask | KeyPressMask);

    const int child_y[CHILD_COUNT] = { 24, 120, 216 };
    Window children[CHILD_COUNT];
    for (int i = 0; i < CHILD_COUNT; i++) {
        children[i] = XCreateSimpleWindow(
            display, client, 12, child_y[i], CLIENT_WIDTH - 24, 64, 1,
            BlackPixel(display, screen), WhitePixel(display, screen));
        if (children[i] == None) {
            fprintf(stderr, "cannot create click region %d\n", i);
            XDestroyWindow(display, client);
            XCloseDisplay(display);
            return EXIT_FAILURE;
        }
        XSelectInput(display, children[i],
                     ExposureMask | ButtonPressMask | ButtonReleaseMask |
                         PointerMotionMask);
    }

    GC gc = XCreateGC(display, client, 0, NULL);
    if (!gc) {
        fprintf(stderr, "cannot create drawing context\n");
        XDestroyWindow(display, client);
        XCloseDisplay(display);
        return EXIT_FAILURE;
    }
    XSetForeground(display, gc, BlackPixel(display, screen));

    XMapSubwindows(display, client);
    XMapWindow(display, client);
    XFlush(display);
    printf("READY window=0x%lx children=%d\n", client, CHILD_COUNT);
    fflush(stdout);

    int running = 1;
    while (running) {
        XEvent event;
        XNextEvent(display, &event);

        switch (event.type) {
        case Expose:
            if (event.xexpose.count == 0) {
                for (int i = 0; i < CHILD_COUNT; i++) {
                    if (event.xexpose.window == children[i]) {
                        draw_child(display, children[i], gc, child_y[i]);
                        break;
                    }
                }
            }
            break;
        case ConfigureNotify:
            if (event.xconfigure.window == client) {
                report_configure(display, root, &event.xconfigure);
            }
            break;
        case ButtonPress:
            report_pointer("BUTTON_PRESS",
                           event.xbutton.window, event.xbutton.x,
                           event.xbutton.y, event.xbutton.x_root,
                           event.xbutton.y_root, event.xbutton.state);
            break;
        case ButtonRelease:
            report_pointer("BUTTON_RELEASE",
                           event.xbutton.window, event.xbutton.x,
                           event.xbutton.y, event.xbutton.x_root,
                           event.xbutton.y_root, event.xbutton.state);
            break;
        case MotionNotify:
            report_pointer("MOTION",
                           event.xmotion.window, event.xmotion.x,
                           event.xmotion.y, event.xmotion.x_root,
                           event.xmotion.y_root, event.xmotion.state);
            break;
        case KeyPress: {
            KeySym key = XLookupKeysym(&event.xkey, 0);
            if (key == XK_Escape || key == XK_q) {
                running = 0;
            }
            break;
        }
        case ClientMessage:
            if (event.xclient.window == client &&
                event.xclient.message_type == wm_protocols &&
                (Atom)event.xclient.data.l[0] == wm_delete_window) {
                running = 0;
            }
            break;
        default:
            break;
        }
    }

    XFreeGC(display, gc);
    XDestroyWindow(display, client);
    XCloseDisplay(display);
    return EXIT_SUCCESS;
}
