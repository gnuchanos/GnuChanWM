/*
 * GnuChanWM.c — the entry point.
 *
 * This is the only file that decides which modules make up the WM. The core
 * knows nothing about window management, focus or keys; it knows how to run a
 * list of modules. So the whole WM, as a feature set, is this list — and
 * adding a feature is adding a line here and a file beside it.
 *
 *     GnuChanWM            start (as a session's window manager)
 *     GnuChanWM --version  print the version and exit
 *
 * Everything the WM prints goes to a log file as well as to stderr, because a
 * window manager started from a display manager has no terminal to print to:
 * when something goes wrong the log is the only record, and the log is what a
 * terminal is opened to show.
 */
#include "gnuchan_crash_notify.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "wm_core.h"
#include "wm_spawn.h"
#include "gnuchan_lang.h"

#define GNUCHANWM_VERSION "1.1"

/* Where the WM writes what it has to say.
 *
 * A log in a fixed /tmp path is a file another user on the same machine can
 * pre-create as a symlink, so the manager's own messages could be made to land
 * in a file the attacker chose. The session's state directory is where a log
 * belongs anyway: it is per-user, it survives until the user removes it, and
 * the server and the user's own tools look there. The path is built at start-up
 * into this buffer; the /tmp fallback is per-uid and opened with O_NOFOLLOW, so
 * even a machine with no writable home still has a log that cannot be hijacked
 * by a symlink. */
static char log_path[4096] = "/tmp/gnuchanwm.log";

/* Set by the signal handler and read by the loop. Only a flag of this exact
   type may be touched from a handler. */
static volatile sig_atomic_t stop_requested = 0;

static void handle_signal(int signum) {
    (void)signum;
    stop_requested = 1;
}

/* The modules, in the order they start. Order matters where one module reads
   state another sets up; key grabs come last so a key that cannot be bound
   cannot stop the window manager itself from running. */
static void register_modules(WmCore *core) {
    /* Order matters where a module reads state another sets up: the theme is
       published before anything is drawn or started, so every window that
       opens afterwards is drawn by a toolkit that already knows the answer;
       the desktop paints the background next; windows are managed on top of
       it; focus names the current one; and keys come last so a key that
       cannot be bound cannot stop the window manager itself from running. */
    wm_register(core, &wm_config_module);
    wm_register(core, &wm_workspace_module);
    wm_register(core, &wm_theme_module);
    wm_register(core, &wm_desktop_module);
    /* The compositor, before the frame and before manage, and the order is not
       arbitrary: it is what is told a scaled window changed size. That notice
       throws away the pixmap the window used to be, and it has to happen
       BEFORE anything draws — manage's ConfigureNotify calls wm_frame_sync,
       which draws. Registered after either of them, the first draw after a
       resize would be from a pixmap the server has already thrown away, and
       the window would show a torn or missing picture for a frame. */
    /* RandR updates the screen geometry before frame/manage and resizes any
       fullscreen client to the newly selected mode. */
    wm_register(core, &wm_randr_module);
    wm_register(core, &wm_manage_module);
    wm_register(core, &wm_frame_module);
    wm_register(core, &wm_focus_module);
    /* The switcher: it reads the frame table and the focus order the two
       modules above fill, so it comes after them. It is registered before the
       keys module because both grab on the root, and the switcher's key is a
       gesture rather than a binding — see wm_switcher.c — so it takes its grab
       first and the table below cannot take the same combination away from
       it. */
    wm_register(core, &wm_switcher_module);
    wm_register(core, &wm_keys_module);
    /* The menu takes the desktop's own button, so it comes after the desktop
       has claimed the root and before the first terminal is opened: the menu
       is part of the desktop a user lands on, and a session whose first
       terminal is still starting should still answer a right click. */
    wm_register(core, &wm_menu_module);
    /* The pointer: what the wheel does over the desktop, and the touchpad
       settings pushed into the running X server. After the menu, because both
       answer the same button and the menu has to see its press first. */
    wm_register(core, &wm_input_module);
    /* The tray, before the first program starts: claiming the tray selection
       is what tells a program where to put its icon, and a program that looked
       before the claim found no tray and does not look again — it is found by
       the MANAGER announcement the claim sends. Registering it here, ahead of
       autostart, is what makes the session's own first program able to dock
       rather than having to be told to look a second time. */
    wm_register(core, &wm_tray_module);
    /* Last: it opens the first terminal, and by then the keys are already
       grabbed and the desktop is already painted, so the window it opens is
       managed by a session that is completely up rather than one still
       arranging itself. */
    wm_register(core, &wm_autostart_module);
    /* The idle desk: turn off automatic blanking and DPMS timeouts, and run
       the session's screen saver (and lock) when the keyboard and pointer have
       been still for the configured time. Registered last because it is the
       one module that acts on a quiet desk rather than on an event: its init
       disables automatic power-down so the session's own screen saver controls
       what appears on an idle display. */
    wm_register(core, &wm_idle_module);
}

/* Make a directory and every directory above it, without following a symlink
   on the way. A state directory that already exists as a file or a symlink is
   refused rather than written through: the log is this process's own file, and
   following somebody else's link is exactly how a log ends up somewhere it was
   not meant to go. */
static int ensure_directory(const char *path) {
    char partial[4096];
    size_t length = strlen(path);

    if (length == 0 || length >= sizeof(partial)) {
        return -1;
    }
    memcpy(partial, path, length + 1);

    for (char *at = partial + 1; *at; at++) {
        if (*at != '/') {
            continue;
        }
        *at = '\0';

        struct stat info;
        if (lstat(partial, &info) == 0) {
            if (!S_ISDIR(info.st_mode)) {
                return -1;
            }
        } else if (errno == ENOENT) {
            if (mkdir(partial, 0700) != 0 && errno != EEXIST) {
                return -1;
            }
        } else {
            return -1;
        }
        *at = '/';
    }

    struct stat info;
    if (lstat(partial, &info) == 0) {
        return S_ISDIR(info.st_mode) ? 0 : -1;
    }
    if (errno != ENOENT) {
        return -1;
    }
    if (mkdir(partial, 0700) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

/* Choose the log's path. $XDG_STATE_HOME is the session's own state directory
   when the environment names one; ~/.local/state is what XDG says it is when
   it does not. A home that cannot be written falls back to a per-uid file under
   /tmp rather than silently having no log at all. */
static void resolve_log_path(void) {
    const char *state = getenv("XDG_STATE_HOME");
    const char *home = getenv("HOME");
    char directory[4096] = "";

    if (state && state[0] == '/') {
        snprintf(directory, sizeof(directory), "%s/gnuchanwm", state);
    } else if (home && home[0] == '/') {
        snprintf(directory, sizeof(directory),
                 "%s/.local/state/gnuchanwm", home);
    }

    if (directory[0] &&
        ensure_directory(directory) == 0 &&
        strlen(directory) + strlen("/gnuchanwm.log") < sizeof(log_path)) {
        snprintf(log_path, sizeof(log_path), "%s/gnuchanwm.log", directory);
        return;
    }

    snprintf(log_path, sizeof(log_path), "/tmp/gnuchanwm-%ld.log",
             (long)getuid());
}

/* Send everything the WM prints to the log as well as to stderr. Called
   before anything can print, so no message is ever missing from the log.

   The file is opened append-only and with O_NOFOLLOW, and is verified after
   the fact to be a regular file owned by this user. A log that is truncated on
   every start is a log that has already lost the crash it was opened to
   explain; a log another user can point elsewhere is a log that is not worth
   reading. */
static void open_log(void) {
    resolve_log_path();

    int fd = open(log_path,
                  O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC,
                  0600);
    if (fd < 0 && strncmp(log_path, "/tmp/gnuchanwm-", 15) != 0) {
        snprintf(log_path, sizeof(log_path), "/tmp/gnuchanwm-%ld.log",
                 (long)getuid());
        fd = open(log_path,
                  O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC,
                  0600);
    }
    if (fd < 0) {
        return;
    }

    struct stat info;
    if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) ||
        info.st_uid != getuid()) {
        close(fd);
        return;
    }
    /* The mode is for a file this call creates; an older log may have wider
       permissions from an earlier version, so it is tightened here too. */
    fchmod(fd, 0600);

    dup2(fd, STDERR_FILENO);
    close(fd);
    setvbuf(stderr, NULL, _IOLBF, 0);
}

/* When start-up fails after the display is open — a module could not run —
   the log is opened in a terminal so the failure is seen instead of leaving
   a bare screen. If no terminal can be opened, the messages have already
   gone to stderr and the log file, which is what a display manager keeps. */
static void show_failure(void) {
    fprintf(stderr, "%s\n",
            gnuchan_lang_t("wm_startup_failed"));
    fflush(stderr);
    if (wm_spawn_terminal_displaying(log_path) != 0) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 gnuchan_lang_t("wm_see_log"), log_path);
        fprintf(stderr, "%s\n", msg);
    }
}

int main(int argc, char **argv) {
    (void)gnuchan_crash_notify_install("GnuChanWM");
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--version") == 0) {
            printf("GnuChanWM %s\n", GNUCHANWM_VERSION);
            return 0;
        }
        if (strcmp(argv[i], "--help") == 0) {
            printf("usage: GnuChanWM [--version] [--help]\n"
                   "\n"
                   "Starts the GnuchanOS window manager. Alt+Enter opens the\n"
                   "default terminal, and Alt+F4 closes the focused one.\n"
                   "\n"
                   "Hold Alt and press ` to switch windows: every open window\n"
                   "appears as a picture with its name under it, the arrow\n"
                   "keys walk the grid while the key is held, and letting the\n"
                   "key go brings the chosen window forward. A left click on a\n"
                   "picture chooses it as well, and Escape leaves the choice\n"
                   "unmade.\n"
                   "\n"
                   "Super+1..N goes to a workspace and Super+Shift+1..N sends\n"
                   "the focused window to one and follows it there. How many\n"
                   "there are is what the settings config's layout widget asks\n"
                   "for.\n"
                   "\n"
                   "The title bar's buttons minimise, maximise and close, and\n"
                   "the desktop's own button opens the session menu. It is\n"
                   "meant to be started by a display manager session, not from\n"
                   "inside another session.\n");
            return 0;
        }
    }

    gnuchan_lang_init();
    open_log();

    /* The first line, before anything can fail: it is what tells a log that
       the binary was started at all from a log that shows how far it got. */
    fprintf(stderr,
            gnuchan_lang_t("wm_started"),
            (long)getpid(),
            getenv("DISPLAY") ? getenv("DISPLAY") : "(unset)");

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = handle_signal;
    /* SA_RESTART is deliberately left off: the signal has to interrupt the
       blocking XNextEvent so the loop can see the flag. */
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);

    WmCore core;

    /* Claim the display first: a module's init needs the connection and the
       atom table that this opens, so it cannot be registered onto a core that
       does not have them yet. */
    if (wm_core_init(&core) != 0) {
        /* No display: a terminal cannot be opened either, because there is no
           X server to open it on. The message has gone to the log. */
        fprintf(stderr, "%s\n", gnuchan_lang_t("wm_no_display"));
        return 1;
    }

    register_modules(&core);

    if (wm_core_start(&core) != 0) {
        show_failure();
        wm_core_shutdown(&core);
        return 1;
    }

    /* The loop stops on a signal by clearing the flag it checks, so the core
       is given one last chance to close the display cleanly. */
    while (core.running && !stop_requested) {
        wm_core_step(&core);
    }
    core.running = 0;

    wm_core_shutdown(&core);
    return 0;
}
