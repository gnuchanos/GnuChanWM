/*
 * wm_autostart.c — the terminal that is open when the session starts.
 *
 * A window manager draws nothing by itself: it paints the desktop and then
 * waits for a program to open a window. A session that started no program is
 * therefore a themed, empty screen with no way to do anything on it, which
 * from the user's side is the same as a session that failed to start. The
 * first terminal is what makes the difference — it is the way to reach every
 * other program, and on a machine whose whole desktop is a window manager it
 * is also the only starting point there is.
 *
 * This is deliberately its own module rather than a line in the entry point:
 * what starts with a session is a policy, and a policy is the kind of thing
 * that changes. A machine that wants an editor, a browser or a panel opens one
 * by adding a file beside this one and a line to the module list, and touching
 * nothing else.
 *
 * It runs at init, before the event loop reads anything. That is safe because
 * spawning only forks: the child connects to the X server on its own, and the
 * window it opens reaches this manager later, as a MapRequest, through the
 * loop that is by then running.
 */
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "wm_config.h"
#include "wm_core.h"
#include "wm_spawn.h"

/* Start every program the settings script named through gcl_autostart.all.
   Each entry is a command line, so it goes through the same tokeniser a
   RunProgram action does — a name with arguments in it is read the way it was
   written. A command that cannot be found fails in its own child and is logged
   there; it does not stop the ones after it, because a missing dock must not
   cost a session its notification server. */
static void start_autostart(const WmCore *core) {
    if (!core) {
        return;
    }
    for (int i = 0; i < core->config.autostart_count; i++) {
        const char *command = core->config.autostart[i];
        if (!command[0]) {
            continue;
        }
        if (wm_spawn_command_once(command) != 0) {
            fprintf(stderr,
                    "gnuchanwm: autostart: could not start '%s'\n", command);
        } else {
            fprintf(stderr, "gnuchanwm: autostart: started/kept '%s'\n", command);
        }
    }
}

static char *trim_ws(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) e--;
    *e = '\0';
    return s;
}

static void start_xdg_autostart(void) {
    const char *home = getenv("HOME");
    if (!home || !*home) return;
    char dirpath[1024];
    snprintf(dirpath, sizeof(dirpath), "%s/.config/autostart", home);
    DIR *dir = opendir(dirpath);
    if (!dir) return;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        size_t nlen = strlen(ent->d_name);
        if (nlen < 9 || strcmp(ent->d_name + nlen - 8, ".desktop") != 0) continue;
        char path[sizeof(dirpath) + sizeof(ent->d_name) + 2];
        snprintf(path, sizeof(path), "%s/%s", dirpath, ent->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        char line[1024];
        char exec[1024] = {0};
        int hidden = 0;
        int enabled = 1;
        int in_desktop = 0;
        while (fgets(line, sizeof(line), f)) {
            char *s = trim_ws(line);
            if (s[0] == '#' || s[0] == '\0') continue;
            if (s[0] == '[') {
                in_desktop = (strcmp(s, "[Desktop Entry]") == 0);
                continue;
            }
            if (!in_desktop) continue;
            if (strncmp(s, "Exec=", 5) == 0) {
                snprintf(exec, sizeof(exec), "%s", trim_ws(s + 5));
            } else if (strncmp(s, "Hidden=", 7) == 0) {
                char *v = trim_ws(s + 7);
                hidden = (strcmp(v, "true") == 0 || strcmp(v, "1") == 0);
            } else if (strncmp(s, "X-GNOME-Autostart-enabled=", 27) == 0) {
                char *v = trim_ws(s + 27);
                enabled = !(strcmp(v, "false") == 0 || strcmp(v, "0") == 0);
            }
        }
        fclose(f);
        if (hidden || !enabled || !exec[0]) continue;
        if (wm_spawn_command_once(exec) != 0) {
            fprintf(stderr, "gnuchanwm: xdg autostart: could not start '%s' (%s)\n", exec, ent->d_name);
        } else {
            fprintf(stderr, "gnuchanwm: xdg autostart: started/kept '%s' (%s)\n", exec, ent->d_name);
        }
    }
    closedir(dir);
}

static int autostart_init(WmCore *core) {
    if (wm_spawn_terminal() != 0) {
        /* Not fatal. A machine with no terminal installed, or one whose
           $TERMINAL points at something missing, still has a working window
           manager and still has Alt+Enter — which will report the same thing
           when it is pressed. Failing start-up over it would take the display
           away from a user who could have fixed it from a terminal. */
        fprintf(stderr,
                "gnuchanwm: no terminal to open at start-up; "
                "install one or set $TERMINAL\n");
        /* Shown as well as logged: an empty desktop with nothing on it is
           exactly what a missing terminal looks like, and the log is not
           somewhere a running session can be read. */
        wm_config_show_message(core,
                               "GnuChanWM: no terminal was found",
                               "install one (xterm, alacritty) or set $TERMINAL",
                               "");
    }

    /* Then whatever the script named: the session's daemons, the notification
       server above all, so it is running before the first program that might
       notify does. */
    start_autostart(core);
    start_xdg_autostart();
    return 0;
}

const WmModule wm_autostart_module = {
    .name = "autostart",
    .init = autostart_init,
    .event = NULL,
    .cleanup = NULL,
};
