# GnuChanWM

GnuChanWM is the window manager — the session itself. It owns the windows, the
frame, the bar, the workspaces and the keyboard bindings; application windows
keep their native X11 rendering and input path. It also starts the desktop's
other programs from its own autostart list. It is written in C against Xlib, Xft,
freetype, Xcursor, Imlib2 and the compositor's Xcomposite, Xdamage and Xrender,
plus Xrandr and Xss. It is Debian-only, on purpose.

Managed windows share a compact classic frame with raised title-bar controls.
The existing theme palette and each application's client-area rendering remain
unchanged.

## Building

    git clone <repository-url> GnuChanWM
    cd GnuChanWM/src
    python3 makefile.py

The makefile installs the build dependencies with apt-get, builds a terminal if
the machine has none, compiles the sources, and re-runs itself through sudo. The
binary goes to `/usr/local/bin/GnuChanWM` with a session entry at
`/usr/share/xsessions/gnuchanwm.desktop`, so the display manager offers
"GnuChanWM". The settings script goes under `~/.config/GnuChanWM/`.

The makefile takes an action as its first argument: `install` (the default),
`build`, `run` and `uninstall`.

## Desktop menu

Right-clicking the desktop opens the menu. Installed GnuChan applications are
read from visible XDG `.desktop` entries and grouped under category tabs.
Actions can also be selected with Up/Down and Enter; Escape closes the menu.
Restart and shutdown are requested through logind, with a graphical polkit
authorization fallback when needed. These requests run separately from the
window manager, so a delayed or denied request does not block the menu or
desktop.

## Window-manager requests

Taskbars and pagers can activate or close managed windows through the EWMH
requests supported by the manager. ICCCM `WM_CHANGE_STATE` requests can
minimize or restore a window; its `WM_STATE` property is kept in sync with
normal, iconic and withdrawn transitions. Transient dialogs follow their
managed parent's workspace and are raised as a nested family. A modal
transient keeps keyboard focus when its parent is requested and temporarily
shields pointer input on its parent family. Minimizing a
parent minimizes its transient family; restoring it restores only descendants
minimized with that parent. If the parent is unmanaged while a child is alive,
the child is detached and restored when it was hidden with the parent and is
on the active workspace. `WM_TAKE_FOCUS` and `WM_DELETE_WINDOW` support is
read from the client's current `WM_PROTOCOLS` list whenever focus or close is
requested.

## Input diagnostics

Build the Xlib client used to inspect client-relative and root-relative pointer
coordinates, `ConfigureNotify` coordinates, and clicks in nested child widgets:

    cd src
    gcc -std=c99 -Wall -Wextra $(pkg-config --cflags x11) \
        tests/test_input_client.c $(pkg-config --libs x11) \
        -o /tmp/gnuchanwm-input-test
    /tmp/gnuchanwm-input-test

The client logs each event to stdout. Press `q` or Escape to exit.

The CI regression subset can be run locally on Debian with `xvfb` and `xauth`
installed:

    src/tests/run_ci.sh

It checks the screenshot bindings without an X server, then builds and runs
the `_NET_WM_STATE`, `WM_PROTOCOLS`, manage/configure geometry, EWMH client
stacking, frame redraw, transient-family and real-pointer modal-shield X11 regressions in isolated
Xvfb servers. It also checks the build script's Python syntax and runs
`git diff --check`. The interactive Wine acceptance matrix remains a separate
session test.

Collect a privacy-conscious diagnostic summary after a run:

    bash src/tests/collect_debug_report.sh "PASS/FAIL details" [wm-log] [binary]

The report prints platform/build metadata and counts selected WM log messages;
it does not print the log contents or its path.

## Dependencies

The makefile probes for these headers and installs the matching package when one
is missing:

- `build-essential` (gcc)
- `pkg-config`
- `libx11-dev` — `X11/Xlib.h`
- `libxft-dev` — `X11/Xft/Xft.h`
- `libfreetype-dev` — `ft2build.h`
- `libxcursor-dev` — `X11/Xcursor/Xcursor.h`
- `libimlib2-dev` — `Imlib2.h`
- `libxcomposite-dev` — `X11/extensions/Xcomposite.h`
- `libxdamage-dev` — `X11/extensions/Xdamage.h`
- `libxrender-dev` — `X11/extensions/Xrender.h`
- `libxrandr-dev` — `X11/extensions/Xrandr.h`
- `libxss-dev` — `X11/extensions/scrnsaver.h`

The linking is driven by pkg-config for the modules `x11`, `xft`, `xcursor`,
`imlib2`, `xcomposite`, `xdamage`, `xrender`, `xrandr`, `xscrnsaver` and `xext`.

## X11 only

This program is built directly against X11 (Xlib and the rest of the X stack).
It is designed for an X11 session and does not support Wayland: a window manager
and a display manager own the X server itself, which has no Wayland equivalent,
and no work has been done to port them. Run this on an X11 session.

## License

GPL3.
