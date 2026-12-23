/*
 * wm_menu.c — the desktop's right-click menu.
 *
 * A window manager with no panel and no taskbar has exactly one place the user
 * can point at that is not a window: the desktop itself. This is what the
 * desktop's own button does — it opens a menu of the things that belong to the
 * session rather than to a window: the installed GnuChan applications, ending
 * the session, restarting and powering off.
 *
 * Application pages come from visible GnuChan .desktop entries, grouped by
 * their desktop category. The system actions remain a separate page.
 *
 * It is drawn into its own override-redirect window so this manager does not
 * frame it — a menu with a title bar is not a menu — and the pointer is
 * grabbed while it is open, so the click that dismisses it is delivered to the
 * menu rather than to whatever is under it.
 */
#include <errno.h>
#include <ctype.h>
#include <stdarg.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <X11/Xlib.h>
#include <X11/keysym.h>

#include "wm_core.h"
#include "wm_desktop.h"
#include "gnuchan_lang.h"
#include "wm_spawn.h"
#include "wm_tray.h"

/* The distances the drawing is built from, so nothing has to be restated in
   two places when one of them changes. */
#define MENU_PADDING 8
#define MENU_ROW_HEIGHT 26
#define MENU_TAB_HEIGHT 28
#define MENU_MIN_WIDTH 190
#define MENU_TAB_GAP 2
#define MENU_MAX_ENTRIES 32
#define MENU_STATUS_HEIGHT 22
#define MENU_APP_CATEGORY_COUNT 9
#define MENU_MAX_TABS (MENU_APP_CATEGORY_COUNT + 1)
#define MENU_NAME_LENGTH 128
#define MENU_COMMAND_LENGTH 512

static const char *APP_CATEGORY_NAMES[MENU_APP_CATEGORY_COUNT] = {
    "GnuChan", "Internet", "Multimedia", "Graphics", "Office",
    "Development", "Settings", "System", "Utilities",
};

typedef struct MenuEntry {
    char label[MENU_NAME_LENGTH];
    char command[MENU_COMMAND_LENGTH];
    void (*action)(WmCore *core, const char *command);
    int keep_open;
} MenuEntry;

typedef struct MenuTab {
    const char *name;
    const MenuEntry *entries;
    int count;
} MenuTab;

/* --- the menu's state ------------------------------------------------------ */

/* One menu exists, so its state lives here rather than on the core: a second
   open menu is not a thing that can exist, and a field on the core would
   suggest it could.
 *
 * It is declared before the entries because ending the session has to know
 * which window belongs to this process: the list it kills is everything on the
 * display, and this manager is on that list. */
static Window menu_window = None;
static Pixmap menu_pixmap = None;
static int menu_pix_w = 0;
static int menu_pix_h = 0;
static int menu_open = 0;
static int menu_tab = 0;
static int menu_width = 0;
static int menu_height = 0;
static int menu_selected = -1;
/* Owned storage: callers pass both literals and locally built messages. */
static char menu_status[512] = "";
/* The editor is a dialog, so the menu's status line is hidden while it is open.
   Editor actions write here and the footer paints it; otherwise Save, Duplicate
   and the limit warnings were reported to a window nobody could see. */
static char ed_status[256] = "";
static time_t ed_status_at = 0;   /* 0 = showing the normal tip, not a message */
static pid_t power_request_pid = -1;
static MenuTab menu_tabs[MENU_MAX_TABS];
static int menu_tab_count = 0;
static MenuEntry app_entries[MENU_APP_CATEGORY_COUNT][MENU_MAX_ENTRIES];
static int app_entry_counts[MENU_APP_CATEGORY_COUNT];

/* What the pointer is on: a tab index, MENU_HOVER_ENTRY + a row, or -1. */
#define MENU_HOVER_ENTRY 100
static int menu_hover = -1;

/* Where each tab and each row of the active page sits, filled by menu_layout
   from the same numbers the drawing uses. */
static struct { int x, y, width, height; } tab_box[MENU_MAX_TABS];
static struct { int x, y, width, height; } entry_box[MENU_MAX_ENTRIES];

static int inside(int x, int y, int bx, int by, int bw, int bh) {
    return x >= bx && x < bx + bw && y >= by && y < by + bh;
}

static void menu_layout(WmCore *core);
static void menu_draw(WmCore *core);
static void menu_close(WmCore *core);
static int menu_load_apps(void);

static void menu_draw_bevel(Display *display, Drawable drawable, GC gc,
                            int x, int y, int width, int height, int pressed,
                            const WmStyle *style) {
    if (width < 2 || height < 2) return;
    unsigned long upper = pressed ? style->panel_edge : style->text;
    unsigned long lower = pressed ? style->text : style->panel_edge;
    XSetForeground(display, gc, upper);
    XDrawLine(display, drawable, gc, x, y, x + width - 1, y);
    XDrawLine(display, drawable, gc, x, y, x, y + height - 1);
    XSetForeground(display, gc, lower);
    XDrawLine(display, drawable, gc, x, y + height - 1,
              x + width - 1, y + height - 1);
    XDrawLine(display, drawable, gc, x + width - 1, y,
              x + width - 1, y + height - 1);
}

/* --- running a program and judging it -------------------------------------- */

/* Run a program and wait for it, returning 0 only when it both ran and
   succeeded.
 *
 * The wait and the exit status are the point. A power request is a list of
 * ways to ask, tried in turn, and each has to be judged before the next is
 * made. A chain that only moved on when a program was missing would stop at
 * the first one that exists and refuses — and on a machine where systemctl
 * exists but has no session to let it through, every later way would be
 * skipped for the first one's sake.
 *
 * The worker uses this helper for each non-interactive logind/polkit request;
 * it never runs sudo or waits for input from a terminal. */
static int run_program(char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        if (setsid() < 0) {
            _exit(127);
        }
        execvp(argv[0], argv);
        _exit(127);   /* not installed, or cannot be run */
    }

    int status = 0;
    pid_t done;
    do {
        done = waitpid(pid, &status, 0);
    } while (done < 0 && errno == EINTR);

    if (done < 0) {
        return -1;
    }
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}

/* --- what the entries do --------------------------------------------------- */

/* Log out: end the session.
 *
 * There is no session manager to ask, so the session is ended the only other
 * way there is: every client on the display is killed, and then this manager
 * stops. Killing is abrupt, but the window manager is what the display manager
 * waits on — the moment this process exits, the greeter comes back. A polite
 * close request to a client that ignores it would leave the user on a dead
 * desktop with no way back to the login screen.
 *
 * The menu is this process's own window and is taken down first: the list is
 * of clients to kill, and the server would otherwise close this connection
 * partway through the loop, leaving the rest of the session running. */
/* Whether a window on the root belongs to this manager rather than to a
 * program.
 *
 * This test is what makes the walk below able to finish. XKillClient on a
 * window this client owns does not merely close that window: it closes this
 * client's connection to the server, which is what the protocol says killing a
 * resource's owner means. The root's children include the manager's frames,
 * its bar, its check window and its config-message window — so without this
 * test the very first child killed is the manager's own, the connection goes
 * down mid-loop, and every kill still queued behind it is discarded with it.
 * The session then does not end at all: the programs stay up and the menu is
 * gone, with nothing on the screen to say why.
 *
 * A frame is recognised by the table rather than by asking the server, because
 * the table is the manager's own record of what it made. The rest are the
 * single windows the manager keeps: the bar, the advertisement window and the
 * message window. */
static int window_belongs_to_manager(WmCore *core, Window window) {
    if (window == core->check_window ||
        wm_desktop_is_bar_window(window) ||
        wm_tray_is_window(window) ||
        window == wm_config_error_window()) {
        return 1;
    }
    for (int i = 0; i < core->frame_count; i++) {
        if (core->frames[i].frame == window) {
            return 1;
        }
    }
    return 0;
}

static void action_logout(WmCore *core, const char *command) {
    (void)command;
    Window root_return = None;
    Window parent_return = None;
    Window *children = NULL;
    unsigned int count = 0;

    if (menu_window != None) {
        if (menu_open) {
            XUngrabPointer(core->display, CurrentTime);
            XUngrabKeyboard(core->display, CurrentTime);
            menu_open = 0;
        }
        XDestroyWindow(core->display, menu_window);
        menu_window = None;
    }

    if (XQueryTree(core->display, core->root, &root_return, &parent_return,
                   &children, &count)) {
        /* Every kill is queued before anything is flushed, and the manager's
           own windows are skipped: see window_belongs_to_manager(). */
        for (unsigned int i = 0; i < count; i++) {
            if (window_belongs_to_manager(core, children[i])) {
                continue;
            }
            XKillClient(core->display, children[i]);
        }
        if (children) {
            XFree(children);
        }
    }
    XSync(core->display, False);
    core->running = 0;
}

/* Ask logind first, then use graphical polkit authorization if this session
   does not have permission. This runs in a worker so a slow authorization
   check cannot stop the window manager from handling input. */
static int try_power(const char *verb, const char *direct_program) {
    char *via_service[] = {
        "systemctl", "--no-block", (char *)verb, NULL
    };
    if (run_program(via_service) == 0) return 0;

    char *via_login[] = { "loginctl", (char *)verb, NULL };
    if (run_program(via_login) == 0) return 0;

    if (geteuid() == 0) {
        char *direct[] = { (char *)direct_program, NULL };
        if (run_program(direct) == 0) return 0;
    }

    char *authorized[] = {
        "pkexec", "systemctl", "--no-block", (char *)verb, NULL
    };
    if (run_program(authorized) == 0) return 0;

    return -1;
}

static void menu_set_status(WmCore *core, const char *status) {
    snprintf(menu_status,sizeof(menu_status),"%s",status?status:"");
    if (menu_open) {
        menu_layout(core);
        XResizeWindow(core->display, menu_window,
                      (unsigned int)menu_width, (unsigned int)menu_height);
        menu_draw(core);
    }
}

static void request_power(WmCore *core, const char *verb,
                          const char *direct_program) {
    if (power_request_pid > 0) {
        menu_set_status(core, gnuchan_lang_t("wm_power_already_running"));
        return;
    }

    pid_t pid = fork();
    if (pid < 0) {
        perror("gnuchanwm: start power request");
        menu_set_status(core, gnuchan_lang_t("wm_power_start_failed"));
        return;
    }
    if (pid == 0) {
        if (setsid() < 0) {
            _exit(127);
        }
        _exit(try_power(verb, direct_program) == 0 ? 0 : 1);
    }

    power_request_pid = pid;
    menu_set_status(core, gnuchan_lang_t("wm_power_sending"));
}

static void action_lock_screen(WmCore *core, const char *command) {
    (void)command;
    if (wm_spawn_command_once("GnuChanSL") != 0) {
        menu_set_status(core, "Could not start lock screen");
    } else {
        menu_close(core);
    }
}

static void action_suspend(WmCore *core, const char *command) {
    (void)command;
    request_power(core, "suspend", "/usr/bin/systemctl");
}

static void action_reboot(WmCore *core, const char *command) {
    (void)command;
    request_power(core, "reboot", "/sbin/reboot");
}

static void action_shutdown(WmCore *core, const char *command) {
    (void)command;
    request_power(core, "poweroff", "/sbin/poweroff");
}

static void action_launch_program(WmCore *core, const char *command) {
    (void)core;
    if (command && command[0] && wm_spawn_command(command) != 0) {
        fprintf(stderr, "gnuchanwm: could not start menu program: %s\n",
                command);
    }
}

static int bar_edit_mode = 0;
int wm_menu_edit_mode(void) { return bar_edit_mode; }
static void editor_open(WmCore *core);
static void editor_close(WmCore *core);

static void action_toggle_edit_mode(WmCore *core, const char *command) {
    (void)command;
    bar_edit_mode = !bar_edit_mode;
    if (bar_edit_mode) { menu_set_status(core, gnuchan_lang_t("wm_edit_mode_on")); editor_open(core); }
    else { menu_set_status(core, gnuchan_lang_t("wm_edit_mode_off")); editor_close(core); }
}

/* --- the table ------------------------------------------------------------- */

static const MenuEntry SYSTEM_ENTRIES[] = {
    { "lock screen", "", action_lock_screen,    0 },
    { "logout",      "", action_logout,         0 },
    { "suspend",     "", action_suspend,        1 },
    { "reboot",      "", action_reboot,         1 },
    { "shutdown",    "", action_shutdown,       1 },
    { "edit mode",   "", action_toggle_edit_mode, 0 },
};

/* Labels on the system tab follow ApplicationLanguage too, but a translated
   string cannot sit in a static initializer: MenuEntry.label is a fixed char
   array, so the value has to be COPYed in at runtime. menu_load_apps() does
   that each time the menu opens, which also picks up a language changed while
   the WM has been running. Actions and commands stay untouched. */
static MenuEntry system_entries[sizeof(SYSTEM_ENTRIES) / sizeof(SYSTEM_ENTRIES[0])];

static void menu_localize_system_entries(void) {
    /* Refresh the cached language first: GnuChanSettings can change
       ApplicationLanguage while the WM is running, and every translated label
       — here and in the editor — reads that same cached flag. */
    gnuchan_lang_init();
    static const char *const keys[] = {
        "wm_system_lock", "wm_system_logout", "wm_system_suspend",
        "wm_system_reboot", "wm_system_shutdown", "wm_system_edit_mode"
    };
    size_t count = sizeof(system_entries) / sizeof(system_entries[0]);
    size_t key_count = sizeof(keys) / sizeof(keys[0]);
    if (key_count < count) {
        count = key_count;       /* never index past either array */
    }
    for (size_t i = 0; i < count; i++) {
        system_entries[i] = SYSTEM_ENTRIES[i];
        snprintf(system_entries[i].label, sizeof(system_entries[i].label),
                 "%s", gnuchan_lang_t(keys[i]));
    }
}

static int contains_case_insensitive(const char *text, const char *needle) {
    size_t needle_length = strlen(needle);
    for (const char *at = text; at && *at; at++) {
        if (strncasecmp(at, needle, needle_length) == 0) {
            return 1;
        }
    }
    return 0;
}

/* Remove the field codes from a desktop entry's Exec line.
 *
 * The line is a command LINE, not a list of words: `Exec=prog --title "two
 * words" %U` names three arguments, and the quotes are what keep the middle
 * one whole. The output is handed to wm_spawn_command(), which splits it again
 * with the same rule, so this function must remove the field codes without
 * destroying the quoting that carries the grouping.
 *
 * A field code used to take the whole token with it. That was right only when
 * the token was nothing but the code: `--file=%f` lost `--file=` as well, and
 * a program whose name contained one lost its command. Only the code itself is
 * removed now, and a token that was nothing but a code disappears because it
 * becomes empty. `%%` is a literal percent sign and is kept. */
static void desktop_exec_clean(const char *source, char *destination,
                               size_t capacity) {
    size_t output = 0;
    const char *at = source;

    while (*at && output + 1 < capacity) {
        while (isspace((unsigned char)*at)) {
            at++;
        }
        if (!*at) {
            break;
        }

        char token[MENU_COMMAND_LENGTH];
        size_t token_length = 0;
        char quote = '\0';
        int escaped = 0;
        while (*at) {
            char ch = *at;
            if (!quote && isspace((unsigned char)ch)) {
                break;
            }
            at++;

            if (escaped) {
                escaped = 0;
                if (token_length + 2 < sizeof(token)) {
                    token[token_length++] = '\\';
                    token[token_length++] = ch;
                }
                continue;
            }
            if (ch == '\\' && quote != '\'') {
                escaped = 1;
                continue;
            }
            if (ch == '%' && *at) {
                char code = *at++;
                if (code == '%' && token_length + 1 < sizeof(token)) {
                    token[token_length++] = '%';
                }
                continue;
            }
            if ((ch == '\'' || ch == '"') && (!quote || quote == ch)) {
                quote = quote ? '\0' : ch;
            }
            if (token_length + 1 < sizeof(token)) {
                token[token_length++] = ch;
            }
        }

        if (token_length == 0) {
            continue;
        }
        if (output && output + 1 < capacity) {
            destination[output++] = ' ';
        }
        size_t copy = token_length;
        if (copy > capacity - output - 1) {
            copy = capacity - output - 1;
        }
        memcpy(destination + output, token, copy);
        output += copy;
    }
    destination[output] = '\0';
}

static int desktop_is_gnuchan(const char *name, const char *command) {
    if (contains_case_insensitive(name, "gnuchan")) {
        return 1;
    }

    const char *executable = command;
    while (isspace((unsigned char)*executable)) {
        executable++;
    }
    if (*executable == '"' || *executable == '\'') {
        executable++;
    }
    const char *end = executable;
    while (*end && !isspace((unsigned char)*end) &&
           *end != '"' && *end != '\'') {
        end++;
    }
    const char *basename = executable;
    for (const char *at = executable; at < end; at++) {
        if (*at == '/') {
            basename = at + 1;
        }
    }
    char name_buffer[MENU_NAME_LENGTH];
    size_t length = (size_t)(end - basename);
    if (length >= sizeof(name_buffer)) {
        length = sizeof(name_buffer) - 1;
    }
    memcpy(name_buffer, basename, length);
    name_buffer[length] = '\0';
    return contains_case_insensitive(name_buffer, "gnuchan");
}

static int desktop_category(const char *categories, const char *name,
                            const char *command) {
    char identity[MENU_NAME_LENGTH + MENU_COMMAND_LENGTH];
    snprintf(identity, sizeof(identity), "%s %s", name, command);
    if (contains_case_insensitive(identity, "bluetooth")) return 6;
    if (contains_case_insensitive(identity, "wifi") ||
        contains_case_insensitive(identity, "network") ||
        contains_case_insensitive(identity, "browser")) return 1;
    if (contains_case_insensitive(identity, "sound") ||
        contains_case_insensitive(identity, "audio")) return 2;
    if (contains_case_insensitive(identity, "image") ||
        contains_case_insensitive(identity, "screenshot") ||
        contains_case_insensitive(identity, "screenshoot")) return 3;
    if (contains_case_insensitive(identity, "runner") ||
        contains_case_insensitive(identity, "terminal") ||
        contains_case_insensitive(identity, "fetch")) return 8;
    if (contains_case_insensitive(identity, "welcome")) return 0;
    if (contains_case_insensitive(identity, "settings") ||
        contains_case_insensitive(identity, "desktop")) return 6;
    if (contains_case_insensitive(identity, "filemanager") ||
        contains_case_insensitive(identity, "softwarecenter") ||
        contains_case_insensitive(identity, "top")) return 7;

    if (categories[0]) {
        const char *at = categories;
        while (*at) {
            const char *end = strchr(at, ';');
            size_t length = end ? (size_t)(end - at) : strlen(at);
            char category[64];
            if (length >= sizeof(category)) {
                length = sizeof(category) - 1;
            }
            memcpy(category, at, length);
            category[length] = '\0';
            if (!strcasecmp(category, "Network")) return 1;
            if (!strcasecmp(category, "AudioVideo") ||
                !strcasecmp(category, "Audio") ||
                !strcasecmp(category, "Video")) return 2;
            if (!strcasecmp(category, "Graphics")) return 3;
            if (!strcasecmp(category, "Office")) return 4;
            if (!strcasecmp(category, "Development") ||
                !strcasecmp(category, "IDE")) return 5;
            if (!strcasecmp(category, "Settings") ||
                !strcasecmp(category, "DesktopSettings") ||
                !strcasecmp(category, "HardwareSettings")) return 6;
            if (!strcasecmp(category, "System")) return 7;
            if (!strcasecmp(category, "Utility") ||
                !strcasecmp(category, "FileTools") ||
                !strcasecmp(category, "FileManager")) return 8;
            if (!end) {
                break;
            }
            at = end + 1;
        }
    }
    return 0;
}

static int compare_menu_entries(const void *left, const void *right) {
    const MenuEntry *a = left;
    const MenuEntry *b = right;
    return strcasecmp(a->label, b->label);
}

static void format_app_label(char *destination, size_t capacity,
                             const char *name) {
    const size_t prefix_length = sizeof("GnuChan") - 1;
    if (strncasecmp(name, "GnuChan", prefix_length) != 0) {
        snprintf(destination, capacity, "%s", name);
        return;
    }

    size_t output = 0;
    const char *at = name + prefix_length;
    while (isspace((unsigned char)*at)) at++;
    const char *prefix = "GnuChan";
    for (size_t i = 0; prefix[i] && output + 1 < capacity; i++) {
        destination[output++] = prefix[i];
    }
    if (!*at || output + 1 >= capacity) {
        destination[output] = '\0';
        return;
    }
    destination[output++] = ' ';

    int previous = 0;
    while (*at && output + 1 < capacity) {
        unsigned char current = (unsigned char)*at;
        if (isspace(current)) {
            if (output && destination[output - 1] != ' ') {
                destination[output++] = ' ';
            }
            previous = ' ';
            at++;
            continue;
        }

        unsigned char next = (unsigned char)at[1];
        int camel_boundary = isupper(current) &&
            ((islower((unsigned char)previous)) ||
             (isupper((unsigned char)previous) && islower(next)));
        if (camel_boundary && output > 0 &&
            destination[output - 1] != ' ' && output + 1 < capacity) {
            destination[output++] = ' ';
        }
        if ((previous == ' ' || previous == 0) && islower(current)) {
            current = (unsigned char)toupper(current);
        }
        destination[output++] = (char)current;
        previous = current;
        at++;
    }
    while (output && destination[output - 1] == ' ') output--;
    destination[output] = '\0';
}

static void menu_add_app(const char *name, const char *command,
                         const char *categories) {
    if (!name[0] || !command[0] || !desktop_is_gnuchan(name, command) ||
        contains_case_insensitive(name, "installer") ||
        contains_case_insensitive(command, "gnuchanos-installer") ||
        contains_case_insensitive(command, "GnuChanInstall")) {
        return;
    }

    char formatted[MENU_NAME_LENGTH];
    format_app_label(formatted, sizeof(formatted), name);
    for (int category = 0; category < MENU_APP_CATEGORY_COUNT; category++) {
        for (int i = 0; i < app_entry_counts[category]; i++) {
            const MenuEntry *existing = &app_entries[category][i];
            if (!strcasecmp(existing->label, name) ||
                !strcasecmp(existing->label, formatted) ||
                !strcasecmp(existing->command, command)) {
                return;
            }
        }
    }

    int category = desktop_category(categories, name, command);
    if (app_entry_counts[category] >= MENU_MAX_ENTRIES) {
        fprintf(stderr, "gnuchanwm: too many applications in %s menu\n",
                APP_CATEGORY_NAMES[category]);
        return;
    }

    MenuEntry *entry = &app_entries[category][app_entry_counts[category]++];
    format_app_label(entry->label, sizeof(entry->label), name);
    snprintf(entry->command, sizeof(entry->command), "%s", command);
    entry->action = action_launch_program;
    entry->keep_open = 0;
}

static void menu_read_desktop_file(const char *path) {
    FILE *file = fopen(path, "r");
    if (!file) {
        return;
    }

    char name[MENU_NAME_LENGTH] = "";
    char exec[MENU_COMMAND_LENGTH] = "";
    char command[MENU_COMMAND_LENGTH] = "";
    char categories[512] = "";
    char type[32] = "";
    int visible = 1;
    int run_in_terminal = 0;
    int in_entry = 0;
    char line[2048];

    while (fgets(line, sizeof(line), file)) {
        if (line[0] == '[') {
            in_entry = strcmp(line, "[Desktop Entry]\n") == 0 ||
                       strcmp(line, "[Desktop Entry]\r\n") == 0 ||
                       strcmp(line, "[Desktop Entry]") == 0;
            continue;
        }
        if (!in_entry || line[0] == '#' || line[0] == '\n') {
            continue;
        }
        char *equals = strchr(line, '=');
        if (!equals) {
            continue;
        }
        *equals++ = '\0';
        char *end = equals + strlen(equals);
        while (end > equals && isspace((unsigned char)end[-1])) {
            *--end = '\0';
        }
        while (isspace((unsigned char)*equals)) {
            equals++;
        }

        if (!strcmp(line, "Name")) {
            snprintf(name, sizeof(name), "%s", equals);
        } else if (!strcmp(line, "Exec")) {
            snprintf(exec, sizeof(exec), "%s", equals);
        } else if (!strcmp(line, "Categories")) {
            snprintf(categories, sizeof(categories), "%s", equals);
        } else if (!strcmp(line, "Type")) {
            snprintf(type, sizeof(type), "%s", equals);
        } else if (!strcmp(line, "Terminal")) {
            if (!strcasecmp(equals, "true")) {
                run_in_terminal = 1;
            }
        } else if (!strcmp(line, "NoDisplay") ||
                   !strcmp(line, "Hidden")) {
            if (!strcasecmp(equals, "true")) {
                visible = 0;
            }
        }
    }
    fclose(file);

    if (visible && (!type[0] || !strcmp(type, "Application")) &&
        desktop_is_gnuchan(name, exec)) {
        desktop_exec_clean(exec, command, sizeof(command));
        if (run_in_terminal && command[0]) {
            const char *term = wm_terminal_program();
            if (term && term[0]) {
                char wrapped[MENU_COMMAND_LENGTH * 2 + 4];
                snprintf(wrapped, sizeof(wrapped), "%s -e %s", term, command);
                size_t wrapped_length = strlen(wrapped);
                if (wrapped_length >= sizeof(command)) {
                    wrapped_length = sizeof(command) - 1;
                }
                memcpy(command, wrapped, wrapped_length);
                command[wrapped_length] = '\0';
            }
        }
        menu_add_app(name, command, categories);
    }
}

static void menu_scan_applications(const char *data_directory) {
    char directory[4096];
    int written = snprintf(directory, sizeof(directory), "%s/applications",
                           data_directory);
    if (written < 0 || (size_t)written >= sizeof(directory)) {
        return;
    }
    DIR *applications = opendir(directory);
    if (!applications) {
        return;
    }

    struct dirent *entry;
    while ((entry = readdir(applications))) {
        size_t length = strlen(entry->d_name);
        if (length <= 8 || strcmp(entry->d_name + length - 8, ".desktop")) {
            continue;
        }
        char path[4096];
        written = snprintf(path, sizeof(path), "%s/%s", directory,
                           entry->d_name);
        if (written >= 0 && (size_t)written < sizeof(path)) {
            menu_read_desktop_file(path);
        }
    }
    closedir(applications);
}

static int menu_load_apps(void) {
    memset(app_entry_counts, 0, sizeof(app_entry_counts));
    menu_tab_count = 0;
    menu_localize_system_entries();
    menu_tabs[menu_tab_count++] = (MenuTab) {
        "system", system_entries,
        (int)(sizeof(system_entries) / sizeof(system_entries[0]))
    };

    char user_data[4096];
    const char *data_home = getenv("XDG_DATA_HOME");
    if (!data_home || !data_home[0]) {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            snprintf(user_data, sizeof(user_data), "%s/.local/share", home);
            data_home = user_data;
        }
    }
    if (data_home && data_home[0]) {
        menu_scan_applications(data_home);
    }

    const char *data_dirs = getenv("XDG_DATA_DIRS");
    if (!data_dirs || !data_dirs[0]) {
        data_dirs = "/usr/local/share:/usr/share";
    }
    const char *directory = data_dirs;
    while (*directory) {
        const char *end = strchr(directory, ':');
        size_t length = end ? (size_t)(end - directory) : strlen(directory);
        char path[4096];
        if (length && length < sizeof(path)) {
            memcpy(path, directory, length);
            path[length] = '\0';
            menu_scan_applications(path);
        }
        if (!end) {
            break;
        }
        directory = end + 1;
    }

    for (int category = 0; category < MENU_APP_CATEGORY_COUNT; category++) {
        int count = app_entry_counts[category];
        if (!count) {
            continue;
        }
        qsort(app_entries[category], (size_t)count, sizeof(MenuEntry),
              compare_menu_entries);
        menu_tabs[menu_tab_count++] = (MenuTab) {
            APP_CATEGORY_NAMES[category], app_entries[category], count
        };
    }
    return menu_tab_count;
}

/* The height of the row of page names.
 *
 * A row of one name is a label for a choice that cannot be made, so with a
 * single page the row is not drawn: the menu opens straight onto its entries
 * and the space the row would take goes to the body. Every part that has to
 * know — the layout, the drawing and the hit test — asks here, so the three
 * cannot disagree about whether the row is there. */
static int menu_tab_bar_height(void) {
    return menu_tab_count > 1 ? MENU_TAB_HEIGHT : 0;
}

/* Lay the menu out for the active tab: where each tab name sits and where the
   body's rows sit. Both the drawing and the hit test answer from these, so a
   click always lands on what was drawn. */
static void menu_layout(WmCore *core) {
    XftFont *font = core->style.font;
    int inset = MENU_PADDING / 2;
    int tab_bar_height = menu_tab_bar_height();

    int x = MENU_PADDING;
    for (int i = 0; i < menu_tab_count; i++) {
        if (tab_bar_height == 0) {
            /* No row is drawn, so no box is laid out: a box of zero size is
               what the hit test reads as "not a tab". */
            tab_box[i].x = 0;
            tab_box[i].y = 0;
            tab_box[i].width = 0;
            tab_box[i].height = 0;
            continue;
        }
        int width = wm_style_text_width(core->display, font, menu_tabs[i].name)
                  + 2 * MENU_PADDING;
        tab_box[i].x = x;
        tab_box[i].y = inset;
        tab_box[i].width = width;
        tab_box[i].height = MENU_TAB_HEIGHT;
        x += width + MENU_TAB_GAP;
    }
    int tab_bar_width = x;

    const MenuTab *tab = &menu_tabs[menu_tab];
    int body_width;
    int body_height;
    if (tab->count > 0) {
        body_width = 0;
        for (int i = 0; i < tab->count; i++) {
            int width = wm_style_text_width(core->display, font,
                                            tab->entries[i].label)
                      + 3 * MENU_PADDING;
            if (width > body_width) {
                body_width = width;
            }
        }
        body_height = tab->count * MENU_ROW_HEIGHT;
    } else {
        body_width = wm_style_text_width(core->display, font,
                                         "(nothing here yet)")
                   + 3 * MENU_PADDING;
        body_height = MENU_ROW_HEIGHT;
    }
    if (menu_status[0]) {
        int status_width =
            wm_style_text_width(core->display, font, menu_status)
            + 2 * MENU_PADDING;
        if (status_width > body_width) {
            body_width = status_width;
        }
    }

    menu_width = body_width;
    if (tab_bar_width + MENU_PADDING > menu_width) {
        menu_width = tab_bar_width + MENU_PADDING;
    }
    if (menu_width < MENU_MIN_WIDTH) {
        menu_width = MENU_MIN_WIDTH;
    }
    /* The body starts below the row of names, and the row is only there when
       there is more than one page: tab_bar_height is 0 for a single page, so
       the entries sit against the top edge and the menu is that much shorter. */
    menu_height = tab_bar_height + MENU_PADDING + body_height + MENU_PADDING
                + (menu_status[0] ? MENU_STATUS_HEIGHT : 0);

    int rows = tab->count > 0 ? tab->count : 1;
    for (int i = 0; i < rows; i++) {
        entry_box[i].x = inset;
        entry_box[i].y = tab_bar_height + inset + i * MENU_ROW_HEIGHT;
        entry_box[i].width = menu_width - MENU_PADDING;
        entry_box[i].height = MENU_ROW_HEIGHT;
    }
}

static void menu_ensure_pixmap(WmCore *core) {
    if (menu_window == None || menu_width <= 0 || menu_height <= 0) return;
    if (menu_pixmap != None && menu_pix_w == menu_width && menu_pix_h == menu_height) return;
    if (menu_pixmap != None) {
        XFreePixmap(core->display, menu_pixmap);
        menu_pixmap = None;
    }
    menu_pix_w = menu_width;
    menu_pix_h = menu_height;
    menu_pixmap = XCreatePixmap(core->display, core->root,
                                (unsigned int)menu_pix_w, (unsigned int)menu_pix_h,
                                (unsigned int)DefaultDepth(core->display, core->screen));
}

static void menu_draw(WmCore *core) {
    if (!menu_open || menu_window == None) {
        return;
    }
    menu_ensure_pixmap(core);
    Display *display = core->display;
    GC gc = core->gc;
    XftFont *font = core->style.font;
    int ascent = font ? font->ascent : 8;
    int descent = font ? font->descent : 2;
    Drawable d = menu_pixmap != None ? menu_pixmap : menu_window;

    XSetForeground(display, gc, core->style.panel);
    XFillRectangle(display, d, gc, 0, 0,
                   (unsigned int)menu_width, (unsigned int)menu_height);

    /* The tabs, when there is more than one page to name. The active one
       carries the accent and the hovered one the raised colour, so which page
       is showing and which page a click would open are two different pictures.
       With a single page there is no row of names: tab_box is zero-sized for
       that case, and the loop would draw the one name against the top-left
       corner, over the entries it is supposed to sit above. */
    if (menu_tab_bar_height() > 0) {
        for (int i = 0; i < menu_tab_count; i++) {
            int active = (i == menu_tab);
            int hovered = (menu_hover == i);
            if (active || hovered) {
                XSetForeground(display, gc,
                               active ? core->style.accent : core->style.field);
                XFillRectangle(display, d, gc,
                               tab_box[i].x, tab_box[i].y,
                               (unsigned int)tab_box[i].width,
                               (unsigned int)tab_box[i].height);
                menu_draw_bevel(display, d, gc, tab_box[i].x, tab_box[i].y,
                                tab_box[i].width, tab_box[i].height, active,
                                &core->style);
            }
            int baseline = tab_box[i].y
                         + (tab_box[i].height + ascent - descent) / 2;
            wm_style_text(display, core->screen, d, font,
                          tab_box[i].x + MENU_PADDING, baseline,
                          menu_tabs[i].name,
                          active ? core->style.text : core->style.text_muted);
        }
    }

    const MenuTab *tab = &menu_tabs[menu_tab];
    if (tab->count == 0) {
        int baseline = entry_box[0].y
                     + (entry_box[0].height + ascent - descent) / 2;
        wm_style_text(display, core->screen, d, font,
                      entry_box[0].x + MENU_PADDING, baseline,
                      "(nothing here yet)", core->style.text_muted);
    } else {
        for (int i = 0; i < tab->count; i++) {
            int hovered = (menu_hover == MENU_HOVER_ENTRY + i) ||
                          (menu_selected == i);
            if (hovered) {
                XSetForeground(display, gc, core->style.field);
                XFillRectangle(display, d, gc,
                               entry_box[i].x, entry_box[i].y,
                               (unsigned int)entry_box[i].width,
                               (unsigned int)entry_box[i].height);
                menu_draw_bevel(display, d, gc, entry_box[i].x,
                                entry_box[i].y, entry_box[i].width,
                                entry_box[i].height, 1, &core->style);
            }
            int baseline = entry_box[i].y
                         + (entry_box[i].height + ascent - descent) / 2;
            wm_style_text(display, core->screen, d, font,
                          entry_box[i].x + MENU_PADDING, baseline,
                          tab->entries[i].label,
                          hovered ? core->style.text : core->style.text_muted);

            /* A hairline under every row but the last, so the rows read as
               separate choices rather than one block of text. */
            if (i + 1 < tab->count) {
                int line_y = entry_box[i].y + entry_box[i].height;
                XSetForeground(display, gc, core->style.panel_edge);
                XDrawLine(display, d, gc,
                          entry_box[i].x + MENU_PADDING, line_y,
                          entry_box[i].x + entry_box[i].width - MENU_PADDING,
                          line_y);
            }
        }
    }

    if (menu_status[0]) {
        int status_y = menu_height - MENU_STATUS_HEIGHT;
        XSetForeground(display, gc, core->style.panel_edge);
        XDrawLine(display, d, gc, MENU_PADDING, status_y,
                  menu_width - MENU_PADDING, status_y);
        wm_style_text(display, core->screen, d, font,
                      MENU_PADDING, status_y + (MENU_STATUS_HEIGHT + ascent
                                                - descent) / 2,
                      menu_status, core->style.text_muted);
    }

    /* The menu edge and its raised outer rim sit over the fills. */
    XSetForeground(display, gc, core->style.accent);
    XDrawRectangle(display, d, gc, 0, 0,
                   (unsigned int)(menu_width - 1),
                   (unsigned int)(menu_height - 1));
    menu_draw_bevel(display, d, gc, 1, 1, menu_width - 2, menu_height - 2,
                    0, &core->style);

    if (menu_pixmap != None) {
        XCopyArea(display, menu_pixmap, menu_window, gc, 0, 0,
                  (unsigned int)menu_width, (unsigned int)menu_height, 0, 0);
    }
    XFlush(display);
}

static void menu_close(WmCore *core) {
    if (!menu_open) {
        return;
    }
    XUngrabPointer(core->display, CurrentTime);
    XUngrabKeyboard(core->display, CurrentTime);
    XUnmapWindow(core->display, menu_window);
    if (menu_pixmap != None) {
        XFreePixmap(core->display, menu_pixmap);
        menu_pixmap = None;
        menu_pix_w = menu_pix_h = 0;
    }
    XFlush(core->display);
    menu_open = 0;
    menu_hover = -1;
    menu_selected = -1;
}

/* Which part of the menu a point is on: a tab index, MENU_HOVER_ENTRY + a row,
   or -1 for nothing. */
static int menu_hit(int x, int y) {
    for (int i = 0; i < menu_tab_count; i++) {
        if (inside(x, y, tab_box[i].x, tab_box[i].y,
                   tab_box[i].width, tab_box[i].height)) {
            return i;
        }
    }
    const MenuTab *tab = &menu_tabs[menu_tab];
    for (int i = 0; i < tab->count; i++) {
        if (inside(x, y, entry_box[i].x, entry_box[i].y,
                   entry_box[i].width, entry_box[i].height)) {
            return MENU_HOVER_ENTRY + i;
        }
    }
    return -1;
}

static void menu_open_at(WmCore *core, int root_x, int root_y) {
    menu_load_apps();
    if (menu_tab >= menu_tab_count) menu_tab = menu_tab_count > 1 ? 1 : 0;
    menu_layout(core);

    /* Keep it on the screen: a menu opened near the bottom-right corner would
       otherwise put its last rows where they cannot be reached. */
    if (root_x + menu_width > core->width) {
        root_x = core->width - menu_width;
    }
    if (root_y + menu_height > core->height) {
        root_y = core->height - menu_height;
    }
    if (root_x < 0) root_x = 0;
    if (root_y < 0) root_y = 0;

    XMoveResizeWindow(core->display, menu_window, root_x, root_y,
                      (unsigned int)menu_width, (unsigned int)menu_height);
    XMapRaised(core->display, menu_window);

    /* The grab is what makes the next click the menu's: without it, clicking
       off a menu would also press whatever was underneath it. */
    int status = XGrabPointer(core->display, menu_window, False,
                              ButtonPressMask | PointerMotionMask,
                              GrabModeAsync, GrabModeAsync,
                              None, None, CurrentTime);
    /* The keyboard as well, so Escape can close it. A menu that can only be
       dismissed by clicking somewhere feels stuck — and the click that
       dismisses it may be the one the user did not mean to make. Escape is
       what a hand reaches for, so the keyboard is held for as long as the
       menu is up. A grab that fails is not fatal: the menu still works, and
       Escape is then simply nobody's key rather than the menu's. */
    XGrabKeyboard(core->display, menu_window, False,
                  GrabModeAsync, GrabModeAsync, CurrentTime);
    menu_open = 1;
    menu_hover = -1;
    menu_selected = -1;
    menu_draw(core);
    if (status != GrabSuccess) {
        /* Up but unable to take the click: taking it down is better than
           leaving a menu that does nothing. */
        menu_close(core);
    }
}

static void menu_press(WmCore *core, XButtonEvent *event) {
    /* Every press arrives with coordinates inside the menu, because the menu
       holds the grab. A point outside it is therefore how "clicked away"
       looks. */
    if (event->x < 0 || event->y < 0 ||
        event->x >= menu_width || event->y >= menu_height) {
        menu_close(core);
        return;
    }

    int hit = menu_hit(event->x, event->y);
    if (hit < 0) {
        return;   /* inside the frame but on no row: nothing to do */
    }
    if (hit < MENU_HOVER_ENTRY) {
        /* A tab: switch to it and resize the window to the new body. The
           position is kept, so the menu does not jump as it is used. */
        menu_tab = (int)hit;
        menu_hover = -1;
        menu_layout(core);
        XResizeWindow(core->display, menu_window,
                      (unsigned int)menu_width, (unsigned int)menu_height);
        menu_draw(core);
        return;
    }

    const MenuEntry *entry = &menu_tabs[menu_tab]
                                  .entries[hit - MENU_HOVER_ENTRY];
    void (*action)(WmCore *, const char *) = entry->action;
    if (!entry->keep_open) {
        menu_close(core);
    }
    if (action) {
        action(core, entry->command);
    }
}

static void menu_key(WmCore *core, XKeyEvent *event) {
    KeySym key = XLookupKeysym(event, 0);
    const MenuTab *tab = &menu_tabs[menu_tab];
    if (key == XK_Escape) {
        menu_close(core);
        return;
    }
    if (tab->count <= 0) {
        return;
    }
    if (key == XK_Up || key == XK_Down) {
        if (menu_selected < 0) {
            menu_selected = key == XK_Up ? tab->count - 1 : 0;
        } else if (key == XK_Up) {
            menu_selected = (menu_selected + tab->count - 1) % tab->count;
        } else {
            menu_selected = (menu_selected + 1) % tab->count;
        }
        menu_hover = -1;
        menu_draw(core);
        return;
    }
    if ((key == XK_Return || key == XK_KP_Enter || key == XK_space) &&
        menu_selected >= 0 && menu_selected < tab->count) {
        const MenuEntry *entry = &tab->entries[menu_selected];
        void (*action)(WmCore *, const char *) = entry->action;
        if (!entry->keep_open) {
            menu_close(core);
        }
        if (action) {
            action(core, entry->command);
        }
    }
}

static void menu_tick(WmCore *core) {
    if (power_request_pid <= 0) {
        return;
    }
    int status = 0;
    pid_t done = waitpid(power_request_pid, &status, WNOHANG);
    if (done == 0) {
        return;
    }
    if (done < 0) {
        if (errno == EINTR) {
            return;
        }
        perror("gnuchanwm: wait for power request");
        power_request_pid = -1;
        menu_set_status(core, gnuchan_lang_t("wm_power_failed_permissions"));
        return;
    }
    power_request_pid = -1;
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        menu_set_status(core, gnuchan_lang_t("wm_power_sent"));
    } else {
        fprintf(stderr,
                "gnuchanwm: power request denied or unavailable; "
                "check logind and polkit\n");
        menu_set_status(core, gnuchan_lang_t("wm_power_failed_polkit"));
    }
}

static int menu_init(WmCore *core) {
    XSetWindowAttributes attributes;
    memset(&attributes, 0, sizeof(attributes));
    attributes.override_redirect = True;
    attributes.background_pixel = core->style.panel;
    attributes.event_mask = ExposureMask | ButtonPressMask | KeyPressMask |
                            PointerMotionMask | LeaveWindowMask;

    menu_window = XCreateWindow(core->display, core->root,
                                0, 0, MENU_MIN_WIDTH, 100, 0,
                                CopyFromParent, InputOutput, CopyFromParent,
                                CWOverrideRedirect | CWBackPixel | CWEventMask,
                                &attributes);
    if (menu_window == None) {
        return -1;
    }
    menu_open = 0;
    menu_load_apps();
    menu_tab = menu_tab_count > 1 ? 1 : 0;
    menu_hover = -1;
    return 0;
}

/* Open the menu at a point on the screen. Public because two things ask for it
   and they are not the same thing: the desktop's own button, and the right
   button anywhere, which is where a person expects a menu. A menu that is
   already open is left alone rather than moved. */
void wm_menu_open(WmCore *core, int root_x, int root_y) {
    if (core && !menu_open) {
        menu_open_at(core, root_x, root_y);
    }
}

int wm_menu_is_open(void) {
    return menu_open;
}


/* --- bar editor (desktop GUI) --------------------------------------------- */
static Window editor_window = None;
static Pixmap editor_pixmap = None;
static int ed_pix_w=0, ed_pix_h=0;
static int bar_editor_open = 0;
static int editor_sel_bar = 0;
static int editor_sel_widget = 0;
/* One fixed grid. Every panel, row and button below is derived from these
   numbers, so the dialog cannot drift into the scattered look the old
   hand-placed coordinates had. */
#define ED_W 1100
#define ED_H 680
#define ED_MARGIN 20
#define ED_GAP 16
#define ED_HEADER 72
#define ED_FOOTER 84
#define ED_ROW_H 34
static int ed_win_x=-1, ed_win_y=-1, ed_win_w=ED_W, ed_win_h=ED_H;
static int ed_dragging=0;
static int ed_widget_scroll=0;
/* Properties can describe either the selected widget or the bar itself. The
   bar has real settings (pose, edge, size, X/Y) that were not editable at all
   before; this flag is what switches the right-hand panel between the two. */
static int ed_bar_settings=0;
static int ed_bar_insets=0;

typedef struct { int x,y,w,h; const char *label; const char *sub; int id; } EdBtn;
/* Sep is not a widget: it is an EmptySpace whose Expanding is off and whose
   Symbol is the mark to draw. There is no ED_ADD_SEP any more. */
enum { ED_ADD_BAR=1, ED_REM_BAR, ED_BAR_SETTINGS, ED_INSETS, ED_MOVE_UP, ED_MOVE_DOWN, ED_NEW_MONITOR_BAR, ED_ADD_TEXT, ED_ADD_CLOCK, ED_ADD_SPACE, ED_ADD_LAYOUT, ED_ADD_TRAY, ED_ADD_SYSMON, ED_DEL_WIDGET, ED_DUPLICATE, ED_SAVE, ED_CLOSE };
static EdBtn ed_btns[24]; static int ed_btn_count=0; static int ed_hover_btn=-1;
static int ed_bar_row_y[WM_CONFIG_MAX_BARS];
static int ed_wg_row_y[10], ed_wg_row_index[10], ed_wg_rows_visible=10;
static int ed_bar_list_x, ed_bar_list_y, ed_bar_list_w, ed_bar_list_h;
static int ed_wg_list_x, ed_wg_list_y, ed_wg_list_w, ed_wg_list_h;
static int ed_prop_x, ed_prop_y, ed_prop_w, ed_prop_h;

/* A field is text, a number, or a boolean toggle. The number keeps its own
   buffer so it can be edited as text and written back to the int it names;
   the boolean toggles on a click instead of opening an editor. */
typedef struct {
    int x,y,w,h;
    char label[32];
    char *buf; int buflen;
    int *num; int num_min, num_max;
    int *flag;
    char numbuf[32];
    int id;
} EdField;
static EdField ed_fields[10]; static int ed_field_count=0; static int ed_active_field=-1;

/* Draw text no wider than max_w, shortening it with "..." when it would run
   past its panel. The lists hold user-written strings: without this a long
   config value simply painted over the next panel. */
static void ed_text(WmCore *core, Drawable d, int x, int baseline, int max_w,
                    const char *text, unsigned long colour) {
    Display *dpy=core->display; XftFont *font=core->style.font;
    char shown[512];
    snprintf(shown,sizeof(shown),"%s",text?text:"");
    if(max_w<=0){ shown[0]=0; }
    else if(wm_style_text_width(dpy,font,shown)>max_w){
        const char *dots="...";
        size_t len=strlen(shown);
        while(len>0 && wm_style_text_width(dpy,font,shown)+
                       wm_style_text_width(dpy,font,dots)>max_w){
            /* Step over a UTF-8 continuation byte so a clipped word never
               ends in the middle of a character. */
            while(len>0 && ((unsigned char)shown[len-1]&0xC0)==0x80) len--;
            if(len==0) break;
            shown[--len]=0;
        }
        if(len+4<=sizeof(shown)) strcat(shown,dots);
    }
    wm_style_text(dpy,core->screen,d,font,x,baseline,shown,colour);
}

static void editor_close(WmCore *core) {
    if (editor_pixmap != None) { XFreePixmap(core->display, editor_pixmap); editor_pixmap=None; ed_pix_w=ed_pix_h=0; }
    if (editor_window != None) { XDestroyWindow(core->display, editor_window); editor_window = None; }
    bar_editor_open = 0; ed_hover_btn = -1; ed_dragging=0; ed_active_field=-1;
    bar_edit_mode = 0;
    menu_set_status(core, gnuchan_lang_t("wm_edit_mode_off"));
}

/* A panel is a raised surface with one strong header band. Using the same
   shape for all three is what makes the dialog read as one application rather
   than three unrelated drawings placed side by side. */
static void ed_panel(WmCore *core, Drawable d, int x, int y, int w, int h,
                     const char *title) {
    Display *dpy=core->display; GC gc=core->gc;
    XSetForeground(dpy,gc,core->style.panel_edge);
    XFillRectangle(dpy,d,gc,x,y,w,h);
    XSetForeground(dpy,gc,core->style.panel);
    XFillRectangle(dpy,d,gc,x+1,y+1,w-2,h-2);
    XSetForeground(dpy,gc,core->style.field);
    XFillRectangle(dpy,d,gc,x+1,y+1,w-2,32);
    XSetForeground(dpy,gc,core->style.panel_edge);
    XDrawLine(dpy,d,gc,x+1,y+33,x+w-2,y+33);
    ed_text(core,d,x+12,y+22,w-24,title,core->style.accent);
}

static void ed_draw_btn(WmCore *core, Drawable d, EdBtn *b, int hover) {
    Display *dpy=core->display; GC gc=core->gc; XftFont *font=core->style.font;
    unsigned long bg = hover ? core->style.accent : core->style.field;
    unsigned long fg = hover ? core->style.panel : core->style.text;
    unsigned long muted = hover ? core->style.panel : core->style.text_muted;
    XSetForeground(dpy,gc,bg); XFillRectangle(dpy,d,gc,b->x,b->y,b->w,b->h);
    XSetForeground(dpy,gc,hover?fg:core->style.panel_edge);
    XDrawRectangle(dpy,d,gc,b->x,b->y,b->w-1,b->h-1);
    XDrawRectangle(dpy,d,gc,b->x+1,b->y+1,b->w-3,b->h-3);
    int asc=font?font->ascent:10, desc=font?font->descent:2;
    int line_h=asc+desc+3;
    if(b->sub && b->sub[0] && b->h>=line_h*2+6){
        /* Centre the two lines as a block. The old fixed baselines +21/+37
           were tuned for one 13px font: on a 40px action button the second
           line's descent fell outside the box, and a larger font made it worse. */
        int top=b->y+(b->h-line_h*2)/2;
        ed_text(core,d,b->x+6,top+asc,b->w-12,b->label,fg);
        ed_text(core,d,b->x+6,top+line_h+asc,b->w-12,b->sub,muted);
    } else {
        ed_text(core,d,b->x+6,b->y+(b->h+asc-desc)/2,b->w-12,b->label,fg);
    }
}

static int ed_hit_btn(int x,int y){ for(int i=0;i<ed_btn_count;i++){ EdBtn*b=&ed_btns[i]; if(x>=b->x&&x<b->x+b->w&&y>=b->y&&y<b->y+b->h) return i; } return -1; }

/* Everything lives on one grid: a header, three panels of equal height, and
   one footer. The old dialog sprinkled buttons at arbitrary y values and let
   text run past the panels; no coordinate here is written twice. */
static void editor_layout(WmCore *core) {
    (void)core;
    ed_btn_count=0;

    int top=ED_HEADER;
    int bottom=ED_H-ED_FOOTER;
    int panel_h=bottom-top;
    int left_w=260, mid_w=400;
    int right_w=ED_W-2*ED_MARGIN-2*ED_GAP-left_w-mid_w;

    ed_bar_list_x=ED_MARGIN;        ed_bar_list_y=top;
    ed_bar_list_w=left_w;           ed_bar_list_h=panel_h;
    ed_wg_list_x=ed_bar_list_x+left_w+ED_GAP; ed_wg_list_y=top;
    ed_wg_list_w=mid_w;             ed_wg_list_h=panel_h;
    ed_prop_x=ed_wg_list_x+mid_w+ED_GAP;      ed_prop_y=top;
    ed_prop_w=right_w;              ed_prop_h=panel_h;

    /* Bars: list first, the two bar actions directly beneath it. */
    int by=ed_bar_list_y+42+WM_CONFIG_MAX_BARS*ED_ROW_H+14;
    /* Five short rows fit where four tall ones used to. The monitor bar used
       to sit in the ADD WIDGET palette and created a new bar every time it was
       clicked; bar creation belongs here, next to + Bar and Remove. */
    int bh=34, bgap=6, step=bh+bgap;
    ed_btns[ed_btn_count++]=(EdBtn){ed_bar_list_x+8,by,118,bh,gnuchan_lang_t("wm_editor_add_bar"),gnuchan_lang_t("wm_editor_new_bar"),ED_ADD_BAR};
    ed_btns[ed_btn_count++]=(EdBtn){ed_bar_list_x+134,by,118,bh,gnuchan_lang_t("wm_editor_rem_bar"),gnuchan_lang_t("wm_editor_remove"),ED_REM_BAR};
    ed_btns[ed_btn_count++]=(EdBtn){ed_bar_list_x+8,by+step,244,bh,gnuchan_lang_t("wm_editor_bar_settings"),gnuchan_lang_t("wm_editor_bar_settings_sub"),ED_BAR_SETTINGS};
    ed_btns[ed_btn_count++]=(EdBtn){ed_bar_list_x+8,by+2*step,244,bh,gnuchan_lang_t("wm_editor_monitor_bar"),gnuchan_lang_t("wm_editor_one_click_bar"),ED_NEW_MONITOR_BAR};
    /* Widget order decides left-to-right placement, so it needs a visible
       control and not just a hidden keyboard shortcut. */
    ed_btns[ed_btn_count++]=(EdBtn){ed_bar_list_x+8,by+3*step,118,bh,gnuchan_lang_t("wm_editor_widget_up"),gnuchan_lang_t("wm_editor_reorder"),ED_MOVE_UP};
    ed_btns[ed_btn_count++]=(EdBtn){ed_bar_list_x+134,by+3*step,118,bh,gnuchan_lang_t("wm_editor_widget_down"),gnuchan_lang_t("wm_editor_reorder"),ED_MOVE_DOWN};
    ed_btns[ed_btn_count++]=(EdBtn){ed_bar_list_x+8,by+4*step,118,bh,gnuchan_lang_t("wm_editor_duplicate"),gnuchan_lang_t("wm_editor_selected_widget"),ED_DUPLICATE};
    ed_btns[ed_btn_count++]=(EdBtn){ed_bar_list_x+134,by+4*step,118,bh,gnuchan_lang_t("wm_editor_insets"),gnuchan_lang_t("wm_editor_insets_sub"),ED_INSETS};

    /* Widget palette: a real 4x2 grid of large tiles. Each tile says what it
       adds, so the user is not left guessing what gnuchan_lang_t("wm_editor_tray") or gnuchan_lang_t("wm_editor_sysmon") means. */
    int px=ed_wg_list_x+8;
    int pw=(ed_wg_list_w-16-3*8)/4;
    int py=ed_wg_list_y+42+10*ED_ROW_H+22;
    EdBtn palette[]={
        {0,0,0,0,gnuchan_lang_t("wm_editor_text"),gnuchan_lang_t("wm_editor_fixed_label"),ED_ADD_TEXT},
        {0,0,0,0,gnuchan_lang_t("wm_editor_clock"),gnuchan_lang_t("wm_editor_strftime"),ED_ADD_CLOCK},
        {0,0,0,0,gnuchan_lang_t("wm_editor_space"),gnuchan_lang_t("wm_editor_as_separator"),ED_ADD_SPACE},
        {0,0,0,0,gnuchan_lang_t("wm_editor_layout_short"),gnuchan_lang_t("wm_editor_workspaces"),ED_ADD_LAYOUT},
        {0,0,0,0,gnuchan_lang_t("wm_editor_tray"),gnuchan_lang_t("wm_editor_app_icons"),ED_ADD_TRAY},
        {0,0,0,0,gnuchan_lang_t("wm_editor_sysmon"),gnuchan_lang_t("wm_editor_cpu_gpu_temp"),ED_ADD_SYSMON},
        /* The bottom grid is strictly for widgets of the existing bar.
           Monitor bar used to be here and created a new bar on every click;
           that action now lives with the bar controls in the left panel. */
        {0,0,0,0,gnuchan_lang_t("wm_editor_duplicate"),gnuchan_lang_t("wm_editor_selected_widget"),ED_DUPLICATE},
        {0,0,0,0,gnuchan_lang_t("wm_editor_remove_button"),gnuchan_lang_t("wm_editor_selected"),ED_DEL_WIDGET},
    };
    for(int i=0;i<8;i++){
        EdBtn b=palette[i];
        b.x=px+(i%4)*(pw+8); b.y=py+(i/4)*54; b.w=pw; b.h=46;
        ed_btns[ed_btn_count++]=b;
    }

    /* Dialog actions live in their own footer strip, right aligned. */
    int fy=ED_H-ED_FOOTER+20;
    ed_btns[ed_btn_count++]=(EdBtn){ED_W-ED_MARGIN-2*106-12,fy,106,42,gnuchan_lang_t("wm_editor_save"),gnuchan_lang_t("wm_editor_write_config"),ED_SAVE};
    ed_btns[ed_btn_count++]=(EdBtn){ED_W-ED_MARGIN-106,fy,106,42,gnuchan_lang_t("wm_editor_close"),gnuchan_lang_t("wm_editor_discard_view"),ED_CLOSE};
}


static WmWidget *ed_sel_widget(WmCore *core){
    if(editor_sel_bar<0||editor_sel_bar>=core->config.bar_count) return NULL;
    WmBar *b=&core->config.bars[editor_sel_bar];
    if(editor_sel_widget<0||editor_sel_widget>=b->widget_count) return NULL;
    return &b->widgets[editor_sel_widget];
}

static void ed_add_field(int x,int y,int w,int h,const char*label,char*buf,int buflen,int id){
    if(ed_field_count>=10) return;
    EdField *f=&ed_fields[ed_field_count++]; memset(f,0,sizeof(*f));
    f->x=x; f->y=y; f->w=w; f->h=h;
    snprintf(f->label,sizeof(f->label),"%s",label);
    f->buf=buf; f->buflen=buflen; f->id=id;
}

static void ed_add_num_field(int x,int y,int w,int h,const char*label,
                             int *num,int lo,int hi,int id){
    if(ed_field_count>=10||!num) return;
    ed_add_field(x,y,w,h,label,NULL,0,id);
    EdField *f=&ed_fields[ed_field_count-1];
    f->num=num; f->num_min=lo; f->num_max=hi;
    snprintf(f->numbuf,sizeof(f->numbuf),"%d",*num);
    f->buf=f->numbuf; f->buflen=(int)sizeof(f->numbuf);
}

static void ed_add_flag_field(int x,int y,int w,int h,const char*label,
                              int *flag,int id){
    if(ed_field_count>=10||!flag) return;
    ed_add_field(x,y,w,h,label,NULL,0,id);
    ed_fields[ed_field_count-1].flag=flag;
}

/* While typing, update the live value without rewriting the buffer. A lone
   "-" parses as no digits; the committed form below would turn it into "0" and
   make a negative X/Y impossible to enter by hand. Clamping and canonicalising
   happen only when the field is committed. */
static void ed_sync_field_live(EdField *f){
    if(!f->num||!f->buf) return;
    char *end=NULL;
    long v=strtol(f->buf,&end,10);
    if(end==f->buf) return;
    *f->num=(int)v;
}

static void ed_sync_field(EdField *f){
    if(!f->num||!f->buf) return;
    char *end=NULL;
    long v=strtol(f->buf,&end,10);
    if(end==f->buf) return;
    if(v<f->num_min) v=f->num_min;
    if(v>f->num_max) v=f->num_max;
    *f->num=(int)v;
    snprintf(f->numbuf,sizeof(f->numbuf),"%d",*f->num);
}

/* Called only when a field is committed, never while typing: validating on
   every keystroke would make "vertical" impossible to enter one letter at a
   time. A typo still cannot reach the saved config. */
static void ed_validate_field(EdField *f){
    if(!f->buf || f->num) return;
    if(ed_bar_settings && f->id==1 &&
       strcmp(f->buf,"horizontal") && strcmp(f->buf,"vertical"))
        snprintf(f->buf,f->buflen,"horizontal");
    else if(ed_bar_settings && f->id==2 &&
            strcmp(f->buf,"top") && strcmp(f->buf,"bottom") &&
            strcmp(f->buf,"left") && strcmp(f->buf,"right"))
        snprintf(f->buf,f->buflen,"top");
}

/* Commit a field before the view changes or the config is written. Clicking
   Save while a number is half typed used to write the old value, because the
   digits were only copied into the config on Enter/Tab. */
static void ed_commit_active(WmCore *core){
    if(ed_active_field>=0 && ed_active_field<ed_field_count){
        ed_sync_field(&ed_fields[ed_active_field]);
        ed_validate_field(&ed_fields[ed_active_field]);
        wm_desktop_repaint(core);
        ed_active_field=-1;
    }
}

static void editor_build_fields(WmCore *core){
    ed_field_count=0;
    /* Labels sit ABOVE their fields, each on its own row. A left-hand label
       column squeezed into a 300px panel was the reason values looked glued
       to the panel edge and long names were unreadable. */
    /* First field starts below the kind line and the hint; the old y=+56 put
       the hint straight through the middle of the first input box. */
    int x=ed_prop_x+12, y=ed_prop_y+92, fw=ed_prop_w-24, fh=30, gap=48;

    WmBar *bar=(editor_sel_bar>=0&&editor_sel_bar<core->config.bar_count)
                 ? &core->config.bars[editor_sel_bar] : NULL;
    if(ed_bar_insets && bar){
        ed_add_num_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_left"),&bar->left_empty,0,core->width,1); y+=gap;
        ed_add_num_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_right"),&bar->right_empty,0,core->width,2); y+=gap;
        ed_add_num_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_up"),&bar->up_empty,0,core->height,3); y+=gap;
        ed_add_num_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_down"),&bar->down_empty,0,core->height,4);
        return;
    }
    if(ed_bar_settings && bar){
        ed_add_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_pose"),bar->pose,sizeof(bar->pose),1); y+=gap;
        ed_add_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_position"),bar->position,sizeof(bar->position),2); y+=gap;
        ed_add_num_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_size"),&bar->size,8,256,3); y+=gap;
        ed_add_num_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_x"),&bar->x,-core->width,core->width,4); y+=gap;
        ed_add_num_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_y"),&bar->y,-core->height,core->height,5); y+=gap;
        ed_add_flag_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_vsync"),&bar->vsync,6);
        return;
    }

    WmWidget *w=ed_sel_widget(core); if(!w) return;
    if(w->kind==WM_WIDGET_TEXT_BOX){
        ed_add_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_text"), w->text, sizeof(w->text), 1);
    } else if(w->kind==WM_WIDGET_CLOCK){
        ed_add_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_format"), w->format, sizeof(w->format), 2);
    } else if(w->kind==WM_WIDGET_CURRENT_LAYOUT){
        /* The symbol is the whole point: "●", "■", whatever the user wants
           each workspace cell to show. Empty means fall back to numbers. */
        ed_add_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_symbol"), w->symbol, sizeof(w->symbol), 4); y+=gap;
        ed_add_num_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_start"), &w->start_layout,
                         0, WM_WORKSPACE_MAX-1, 5); y+=gap;
        ed_add_num_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_end"), &w->end_layout,
                         0, WM_WORKSPACE_MAX-1, 6); y+=gap;
        ed_add_num_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_gap"), &w->gap, 0, 256, 7);
    } else if(w->kind==WM_WIDGET_EMPTY_SPACE){
        /* Sep is this widget with Expanding=False and a Symbol. Horizontal is
           the fixed width in pixels when it is acting as a separator. */
        ed_add_flag_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_expanding"), &w->expanding, 8); y+=gap;
        ed_add_num_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_horizontal"), &w->horizontal,
                         0, 4096, 9); y+=gap;
        ed_add_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_symbol_sep"), w->symbol, sizeof(w->symbol), 10);
    } else if(w->kind==WM_WIDGET_GROUP_BOX){
        ed_add_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_symbol"), w->symbol, sizeof(w->symbol), 11); y+=gap;
        ed_add_field(x,y,fw,fh,gnuchan_lang_t("wm_editor_separator"), w->separator, sizeof(w->separator), 12);
    } else if(w->kind==WM_WIDGET_SYSTEM_MONITOR){
        /* Live CPU/GPU/Temp readout: no manual fields, it reads them itself. */
    }
    /* Colors are global from GnuChanSettings ThemeColor - no standalone BG/FG editing. */
}

/* A short example of what the selected widget currently draws. Editing a
   symbol now gives immediate feedback in the same panel instead of making the
   user Save and look at the bar to find out whether it worked. */
static void ed_preview_text(const WmWidget *w, char *out, size_t size) {
    if(!w){ out[0]=0; return; }
    char mark[64];
    switch(w->kind){
    case WM_WIDGET_TEXT_BOX:
        snprintf(out,size,"%s",w->text[0]?w->text:gnuchan_lang_t("wm_editor_empty_text")); break;
    case WM_WIDGET_CLOCK:
        snprintf(out,size,"%s",w->format[0]?w->format:"%H:%M"); break;
    case WM_WIDGET_CURRENT_LAYOUT:
        snprintf(mark,sizeof(mark),"%.*s",(int)sizeof(mark)-1,
                 w->symbol[0]?w->symbol:"#");
        snprintf(out,size,"%s   %s   %s",mark,mark,mark); break;
    case WM_WIDGET_EMPTY_SPACE:
        if(w->expanding) snprintf(out,size,"%s",gnuchan_lang_t("wm_editor_flexible_space"));
        else {
            snprintf(mark,sizeof(mark),"%.*s",(int)sizeof(mark)-1,
                     w->symbol[0]?w->symbol:"|");
            snprintf(out,size,"A %s B %s C",mark,mark);
        }
        break;
    case WM_WIDGET_GROUP_BOX:
        snprintf(mark,sizeof(mark),"%.*s",(int)sizeof(mark)-1,
                 w->separator[0]?w->separator:"|");
        snprintf(out,size,"[app] %s [app]",mark); break;
    case WM_WIDGET_SYSTEM_MONITOR:
        wm_system_monitor_label(out,(unsigned int)size); break;
    default:
        out[0]=0; break;
    }
}

static void editor_draw(WmCore *core) {
    if (!bar_editor_open || editor_window == None) return;
    editor_layout(core);
    /* A field's typed digits live in its own buffer until the value is
       committed. Rebuilding the list on every hover/tick redraw would reset
       that buffer from the stored number and eat what the user just typed. */
    if(ed_active_field<0 || ed_active_field>=ed_field_count)
        editor_build_fields(core);

    Display *dpy=core->display; Window win=editor_window; GC gc=core->gc;
    int W=ed_win_w,H=ed_win_h;
    if (editor_pixmap==None || ed_pix_w!=W || ed_pix_h!=H) {
        if (editor_pixmap!=None) XFreePixmap(dpy,editor_pixmap);
        editor_pixmap=XCreatePixmap(dpy,core->root,(unsigned)W,(unsigned)H,
                                    (unsigned)DefaultDepth(dpy,core->screen));
        ed_pix_w=W; ed_pix_h=H;
    }
    Drawable d=editor_pixmap;

    XSetForeground(dpy,gc,core->style.background);
    XFillRectangle(dpy,d,gc,0,0,W,H);

    /* Header: one title and one line of orientation. Both are clipped so a
       long status message can never spill into the footer or a panel. */
    ed_text(core,d,ED_MARGIN,34,W-2*ED_MARGIN,gnuchan_lang_t("wm_editor_title"),core->style.accent);
    ed_text(core,d,ED_MARGIN,56,W-2*ED_MARGIN,
            gnuchan_lang_t("wm_editor_hint"),
            core->style.text_muted);
    XSetForeground(dpy,gc,core->style.panel_edge);
    XDrawLine(dpy,d,gc,ED_MARGIN,ED_HEADER-10,W-ED_MARGIN,ED_HEADER-10);

    ed_panel(core,d,ed_bar_list_x,ed_bar_list_y,ed_bar_list_w,ed_bar_list_h,gnuchan_lang_t("wm_editor_bars"));
    ed_panel(core,d,ed_wg_list_x,ed_wg_list_y,ed_wg_list_w,ed_wg_list_h,gnuchan_lang_t("wm_editor_widgets_panel"));
    ed_panel(core,d,ed_prop_x,ed_prop_y,ed_prop_w,ed_prop_h,gnuchan_lang_t("wm_editor_properties"));

    /* --- bar list ------------------------------------------------------- */
    int list_y=ed_bar_list_y+42;
    for(int i=0;i<WM_CONFIG_MAX_BARS;i++) ed_bar_row_y[i]=-1;
    for(int i=0;i<core->config.bar_count && i<WM_CONFIG_MAX_BARS;i++){
        int ry=list_y+i*ED_ROW_H; ed_bar_row_y[i]=ry;
        int sel=(i==editor_sel_bar);
        if(sel){
            XSetForeground(dpy,gc,core->style.field);
            XFillRectangle(dpy,d,gc,ed_bar_list_x+8,ry,ed_bar_list_w-16,ED_ROW_H-2);
            XSetForeground(dpy,gc,core->style.accent);
            XFillRectangle(dpy,d,gc,ed_bar_list_x+8,ry,3,ED_ROW_H-2);
        }
        WmBar *lb=&core->config.bars[i];
        char place[32]="";
        if(lb->x!=-1 || lb->y!=-1)
            snprintf(place,sizeof(place)," @%d,%d",lb->x,lb->y);
        const char *pose = strcmp(lb->pose,"vertical")==0
                           ? gnuchan_lang_t("wm_pose_vertical")
                           : gnuchan_lang_t("wm_pose_horizontal");
        const char *at = strcmp(lb->position,"bottom")==0
                         ? gnuchan_lang_t("wm_pos_bottom")
                         : strcmp(lb->position,"left")==0
                           ? gnuchan_lang_t("wm_pos_left")
                           : strcmp(lb->position,"right")==0
                             ? gnuchan_lang_t("wm_pos_right")
                             : gnuchan_lang_t("wm_pos_top");
        char line[160];
        snprintf(line,sizeof(line),"%d  %s · %s · %dpx · %d %s%s",
                 i+1,pose,at,lb->size,lb->widget_count,
                 gnuchan_lang_t("wm_editor_widgets_unit"),place);
        ed_text(core,d,ed_bar_list_x+18,ry+22,ed_bar_list_w-34,line,
                sel?core->style.accent:core->style.text);
        XSetForeground(dpy,gc,core->style.panel_edge);
        XDrawLine(dpy,d,gc,ed_bar_list_x+8,ry+ED_ROW_H-1,
                  ed_bar_list_x+ed_bar_list_w-8,ry+ED_ROW_H-1);
    }
    if(core->config.bar_count<=0){
        ed_text(core,d,ed_bar_list_x+12,list_y+24,ed_bar_list_w-24,
                gnuchan_lang_t("wm_editor_no_bars"),core->style.text_muted);
    }

    /* --- widget list, with a small scroll window ------------------------ */
    WmBar *bar=(editor_sel_bar>=0&&editor_sel_bar<core->config.bar_count)
                 ? &core->config.bars[editor_sel_bar] : NULL;
    int wg_y=ed_wg_list_y+42;
    for(int i=0;i<ed_wg_rows_visible;i++){
        ed_wg_row_y[i]=-1; ed_wg_row_index[i]=-1;
    }
    if(bar){
        int max_scroll=bar->widget_count-ed_wg_rows_visible;
        if(max_scroll<0) max_scroll=0;
        if(ed_widget_scroll>max_scroll) ed_widget_scroll=max_scroll;
        if(ed_widget_scroll<0) ed_widget_scroll=0;
        for(int row=0;row<ed_wg_rows_visible &&
                       ed_widget_scroll+row<bar->widget_count;row++){
            int idx=ed_widget_scroll+row;
            int ry=wg_y+row*ED_ROW_H;
            ed_wg_row_y[row]=ry; ed_wg_row_index[row]=idx;
            int sel=(idx==editor_sel_widget);
            if(sel){
                XSetForeground(dpy,gc,core->style.field);
                XFillRectangle(dpy,d,gc,ed_wg_list_x+8,ry,ed_wg_list_w-16,ED_ROW_H-2);
                XSetForeground(dpy,gc,core->style.accent);
                XFillRectangle(dpy,d,gc,ed_wg_list_x+8,ry,3,ED_ROW_H-2);
            }
            WmWidget *w=&bar->widgets[idx];
            const char *k=gnuchan_lang_t("wm_editor_widget"), *detail="";
            if(w->kind==WM_WIDGET_TEXT_BOX){ k=gnuchan_lang_t("wm_editor_text"); detail=w->text; }
            else if(w->kind==WM_WIDGET_CLOCK){ k=gnuchan_lang_t("wm_editor_clock"); detail=w->format; }
            else if(w->kind==WM_WIDGET_EMPTY_SPACE){
                if(!w->expanding && w->symbol[0]){ k=gnuchan_lang_t("wm_editor_separator"); detail=w->symbol; }
                else if(w->expanding) k=gnuchan_lang_t("wm_editor_space_expand");
                else k=gnuchan_lang_t("wm_editor_space_fixed");
            }
            else if(w->kind==WM_WIDGET_CURRENT_LAYOUT){
                k=w->symbol[0]?gnuchan_lang_t("wm_editor_layout_symbol"):gnuchan_lang_t("wm_editor_layout_numbers");
            }
            else if(w->kind==WM_WIDGET_GROUP_BOX) k=gnuchan_lang_t("wm_editor_tray");
            else if(w->kind==WM_WIDGET_SYSTEM_MONITOR) k=gnuchan_lang_t("wm_editor_sysmon");
            /* Draw the three columns at fixed x positions. A single
               "%2d  %-18s %s" string padded by printf counts BYTES, so a
               Turkish label like "İzleyici" pushed the detail column a couple
               of pixels right and every row's text started somewhere else. */
            unsigned long row_colour=sel?core->style.accent:core->style.text;
            char number[16];
            snprintf(number,sizeof(number),"%2d",idx+1);
            ed_text(core,d,ed_wg_list_x+18,ry+22,28,number,row_colour);
            ed_text(core,d,ed_wg_list_x+50,ry+22,140,k,row_colour);
            ed_text(core,d,ed_wg_list_x+194,ry+22,ed_wg_list_w-210,detail,row_colour);
            XSetForeground(dpy,gc,core->style.panel_edge);
            XDrawLine(dpy,d,gc,ed_wg_list_x+8,ry+ED_ROW_H-1,
                      ed_wg_list_x+ed_wg_list_w-8,ry+ED_ROW_H-1);
        }
        if(bar->widget_count>ed_wg_rows_visible){
            char scroll[64];
            snprintf(scroll,sizeof(scroll),gnuchan_lang_t("wm_editor_scroll_status"),
                     ed_widget_scroll+1,
                     ed_widget_scroll+ed_wg_rows_visible<bar->widget_count
                        ? ed_widget_scroll+ed_wg_rows_visible : bar->widget_count,
                     bar->widget_count);
            /* Put the counter in the panel's header band, not in the few
               pixels between the last row and the palette: at that y it sat on
               top of the "add widget" caption and made both unreadable. */
            int sw=wm_style_text_width(core->display,core->style.font,scroll);
            ed_text(core,d,ed_wg_list_x+ed_wg_list_w-12-sw,
                    ed_wg_list_y+22,sw+4,scroll,core->style.text_muted);
        }
    } else {
        ed_text(core,d,ed_wg_list_x+12,wg_y+24,ed_wg_list_w-24,
                gnuchan_lang_t("wm_editor_select_bar"),core->style.text_muted);
    }
    ed_text(core,d,ed_wg_list_x+8,wg_y+10*ED_ROW_H+8,ed_wg_list_w-16,
            gnuchan_lang_t("wm_editor_add_widget"),core->style.text_muted);

    /* --- properties ----------------------------------------------------- */
    WmBar *shown_bar=(editor_sel_bar>=0&&editor_sel_bar<core->config.bar_count)
                       ? &core->config.bars[editor_sel_bar] : NULL;
    int showing_bar=(ed_bar_settings || ed_bar_insets) && shown_bar != NULL;
    WmWidget *sw=ed_sel_widget(core);
    if(showing_bar || sw){
        const char *k=gnuchan_lang_t("wm_editor_widget"), *hint=gnuchan_lang_t("wm_editor_field_hint");
        if(showing_bar){
            k=ed_bar_insets ? gnuchan_lang_t("wm_editor_insets")
                            : gnuchan_lang_t("wm_editor_bar_settings");
            hint=ed_bar_insets ? gnuchan_lang_t("wm_editor_insets_hint")
                               : gnuchan_lang_t("wm_editor_bar_hint");
        }
        else if(sw->kind==WM_WIDGET_TEXT_BOX) k=gnuchan_lang_t("wm_editor_text");
        else if(sw->kind==WM_WIDGET_CLOCK) k=gnuchan_lang_t("wm_editor_clock");
        else if(sw->kind==WM_WIDGET_EMPTY_SPACE){
            k=gnuchan_lang_t("wm_editor_space");
            hint=gnuchan_lang_t("wm_editor_space_hint");
        }
        else if(sw->kind==WM_WIDGET_CURRENT_LAYOUT){
            k=gnuchan_lang_t("wm_editor_current_layout");
            hint=gnuchan_lang_t("wm_editor_layout_hint");
        }
        else if(sw->kind==WM_WIDGET_GROUP_BOX) k=gnuchan_lang_t("wm_editor_tray");
        else if(sw->kind==WM_WIDGET_SYSTEM_MONITOR){
            k=gnuchan_lang_t("wm_editor_sysmon");
            hint=gnuchan_lang_t("wm_editor_sysmon_hint");
        }
        ed_text(core,d,ed_prop_x+12,ed_prop_y+50,ed_prop_w-24,k,core->style.accent);
        ed_text(core,d,ed_prop_x+12,ed_prop_y+72,ed_prop_w-24,hint,core->style.text_muted);
        for(int i=0;i<ed_field_count;i++){
            EdField *f=&ed_fields[i];
            int active=(i==ed_active_field);
            ed_text(core,d,f->x,f->y-6,f->w,f->label,core->style.text_muted);
            XSetForeground(dpy,gc,active?core->style.field:core->style.background);
            XFillRectangle(dpy,d,gc,f->x,f->y,f->w,f->h);
            XSetForeground(dpy,gc,active?core->style.accent:core->style.panel_edge);
            XDrawRectangle(dpy,d,gc,f->x,f->y,f->w-1,f->h-1);
            char disp[300];
            if(f->flag) snprintf(disp,sizeof(disp),"%s",*f->flag?gnuchan_lang_t("wm_editor_true_hint"):gnuchan_lang_t("wm_editor_false_hint"));
            else {
                const char *val=(f->buf&&f->buf[0])?f->buf:"";
                snprintf(disp,sizeof(disp),"%s%s",val,active?"|":"");
            }
            ed_text(core,d,f->x+8,f->y+20,f->w-16,disp,
                    (f->flag||(f->buf&&f->buf[0])||active)?core->style.text:core->style.text_muted);
        }
        /* Live preview keeps symbol and bar edits understandable without
           having to Save and look at the desktop first. */
        int py=ed_prop_y+366, ph=150;
        XSetForeground(dpy,gc,core->style.panel_edge);
        XFillRectangle(dpy,d,gc,ed_prop_x+12,py,ed_prop_w-24,ph);
        XSetForeground(dpy,gc,core->style.background);
        XFillRectangle(dpy,d,gc,ed_prop_x+13,py+1,ed_prop_w-26,ph-2);
        ed_text(core,d,ed_prop_x+20,py+24,ed_prop_w-40,gnuchan_lang_t("wm_editor_preview"),core->style.text_muted);
        char preview[600];
        if(ed_bar_insets && shown_bar){
            snprintf(preview,sizeof(preview),"L=%d  R=%d  U=%d  D=%d",
                     shown_bar->left_empty,shown_bar->right_empty,
                     shown_bar->up_empty,shown_bar->down_empty);
        } else if(showing_bar){
            snprintf(preview,sizeof(preview),"%s / %s / %dpx  @ %d,%d  Vsync=%s",
                     shown_bar->pose,shown_bar->position,shown_bar->size,
                     shown_bar->x,shown_bar->y,shown_bar->vsync?gnuchan_lang_t("wm_editor_on"):gnuchan_lang_t("wm_editor_off"));
        } else {
            ed_preview_text(sw,preview,sizeof(preview));
        }
        XSetForeground(dpy,gc,core->style.field);
        XFillRectangle(dpy,d,gc,ed_prop_x+20,py+42,ed_prop_w-40,48);
        ed_text(core,d,ed_prop_x+30,py+72,ed_prop_w-60,preview,core->style.accent);
        ed_text(core,d,ed_prop_x+20,py+116,ed_prop_w-40,
                gnuchan_lang_t("wm_editor_colors_note"),core->style.text_muted);
    } else {
        ed_text(core,d,ed_prop_x+12,ed_prop_y+60,ed_prop_w-24,
                showing_bar ? gnuchan_lang_t("wm_editor_no_bar_selected")
                            : gnuchan_lang_t("wm_editor_select_widget_or_bar"),
                core->style.text_muted);
    }

    /* Every control is painted into the same buffer before the single copy,
       so a hover or click cannot be erased by a later repaint. */
    for(int i=0;i<ed_btn_count;i++){
        int active=(ed_btns[i].id==ED_BAR_SETTINGS && ed_bar_settings) ||
                   (ed_btns[i].id==ED_INSETS && ed_bar_insets);
        ed_draw_btn(core,d,&ed_btns[i],i==ed_hover_btn || active);
    }

    XSetForeground(dpy,gc,core->style.panel_edge);
    XDrawLine(dpy,d,gc,ED_MARGIN,ED_H-ED_FOOTER,W-ED_MARGIN,ED_H-ED_FOOTER);
    ed_text(core,d,ED_MARGIN,ED_H-38,W-ED_MARGIN-272,
            ed_status[0] ? ed_status : gnuchan_lang_t("wm_editor_tip"),
            core->style.text_muted);
    XSetForeground(dpy,gc,core->style.accent);
    XDrawRectangle(dpy,d,gc,0,0,W-1,H-1);

    if(editor_pixmap!=None)
        XCopyArea(dpy,editor_pixmap,win,gc,0,0,(unsigned)W,(unsigned)H,0,0);
    XFlush(dpy);
}

/* Report an editor action where it can actually be read. These messages used
   to go to the menu's status line, but opening the editor closes the menu, so
   a failed Save looked exactly like a successful one. */
static void ed_set_status(WmCore *core, const char *status) {
    snprintf(ed_status, sizeof(ed_status), "%s", status ? status : "");
    ed_status_at = ed_status[0] ? time(NULL) : 0;
    editor_draw(core);
}

/* Called by the desktop tick: only the monitor preview needs refreshing, and
   the draw guard keeps an active text field from being rebuilt underneath the
   user while this happens. */
void wm_menu_editor_tick(WmCore *core) {
    if (!bar_editor_open || editor_window == None) return;
    int redraw = 0;
    /* Leave a result on screen long enough to read, then put the normal tip
       back. A message that stayed forever made a successful Save from ten
       minutes ago look like the answer to the click just made. */
    if (ed_status_at && time(NULL) - ed_status_at >= 4) {
        ed_status[0] = '\0';
        ed_status_at = 0;
        redraw = 1;
    }
    WmWidget *w = ed_sel_widget(core);
    if (w && w->kind == WM_WIDGET_SYSTEM_MONITOR) redraw = 1;
    if (redraw) editor_draw(core);
}

/* A bar drag writes X/Y straight into the shared config, without going through
   the editor. Numeric fields hold their own text buffer, so the panel and the
   bar list would otherwise keep showing the position from before the drag.
   Refresh just those two fields, leaving any other field being typed alone. */
void wm_menu_editor_bar_moved(WmCore *core) {
    if (!bar_editor_open || editor_window == None) return;
    if (editor_sel_bar < 0 || editor_sel_bar >= core->config.bar_count) return;
    WmBar *bar = &core->config.bars[editor_sel_bar];
    for (int i = 0; i < ed_field_count; i++) {
        EdField *f = &ed_fields[i];
        if (f->id == 4 && f->num == &bar->x)
            snprintf(f->numbuf, sizeof(f->numbuf), "%d", bar->x);
        else if (f->id == 5 && f->num == &bar->y)
            snprintf(f->numbuf, sizeof(f->numbuf), "%d", bar->y);
    }
    editor_draw(core);
}

static void editor_open(WmCore *core) {
    if (bar_editor_open) { editor_draw(core); return; }
    ed_status[0]='\0'; ed_status_at=0;   /* a new session starts with the normal footer tip */
    Display *dpy=core->display;
    int W=ed_win_w,H=ed_win_h;
    int max_x=DisplayWidth(dpy,core->screen)-W, max_y=DisplayHeight(dpy,core->screen)-H;
    if(ed_win_x<0) ed_win_x=max_x>0?max_x/2:0;
    if(ed_win_y<0) ed_win_y=max_y>0?max_y/2:0;
    if(max_x>0 && ed_win_x>max_x) ed_win_x=max_x;
    if(max_y>0 && ed_win_y>max_y) ed_win_y=max_y;
    XSetWindowAttributes attrs; attrs.background_pixel=core->style.panel;
    attrs.event_mask=ExposureMask|ButtonPressMask|ButtonReleaseMask|KeyPressMask|PointerMotionMask|LeaveWindowMask|StructureNotifyMask;
    editor_window=XCreateWindow(dpy,core->root,ed_win_x,ed_win_y,W,H,0,CopyFromParent,InputOutput,CopyFromParent,CWBackPixel|CWEventMask,&attrs);
    /* Set this before adoption maps the window: the first Expose or click can
       arrive during that call, and the event router only listens while the
       editor is marked open. */
    bar_editor_open=1;
    XStoreName(dpy, editor_window, gnuchan_lang_t("wm_editor_window_title"));
    XClassHint class_hint;
    class_hint.res_name = "gnuchan-bar-editor";
    class_hint.res_class = "GnuChanWM";
    XSetClassHint(dpy, editor_window, &class_hint);
    Atom wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, editor_window, &wm_delete, 1);
    Atom net_wm_type = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False);
    Atom dialog = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DIALOG", False);
    XChangeProperty(dpy, editor_window, net_wm_type, XA_ATOM, 32, PropModeReplace, (unsigned char*)&dialog, 1);
    /* Transient for root so WM frames it as a floating dialog. */
    Window root = XDefaultRootWindow(dpy);
    XSetTransientForHint(dpy, editor_window, root);
    /* The WM's own windows do not come back as MapRequest, so ask the manager
       to frame this one. That is what gives the editor its real title bar and
       lets the title bar move and close it like any other window. */
    wm_manage_adopt(core, editor_window);
    /* Framing a client adjusts its event mask for PropertyChange and friends.
       Because this window belongs to the WM itself, that adjustment used to
       wipe the mask we just set and every click went nowhere. Re-assert it
       after adoption so the editor's own event branch is guaranteed to run. */
    XSelectInput(dpy, editor_window,
                 ExposureMask | ButtonPressMask | ButtonReleaseMask |
                 KeyPressMask | PointerMotionMask | LeaveWindowMask |
                 StructureNotifyMask);
    /* Adoption frames and maps the window. Focus it explicitly as well: the
       editor is our own window, so no client is going to ask to be focused and
       a dialog that opens without the keyboard feels dead. */
    WmFrame *editor_frame = wm_frame_find(core, editor_window);
    if (editor_frame) {
        wm_focus_activate(core, editor_frame);
    }
    if(editor_sel_bar>=core->config.bar_count) editor_sel_bar=0;
    editor_sel_widget=0; ed_active_field=-1; ed_widget_scroll=0; ed_bar_settings=0; ed_bar_insets=0;
    editor_draw(core);
}

/* Save writes a stream of pieces: the untouched lines from the config and a
   freshly generated block for every bar. The old code reserved "file size +
   65536" bytes and advanced through it with snprintf; long text fields or a
   config with many widgets could exhaust that reserve and truncate the file
   on Save. This buffer grows on demand, so no amount of editing can silently
   cut the config short. */
typedef struct { char *data; size_t len, cap; } EdBuf;

static void edbuf_free(EdBuf *b){ free(b->data); b->data=NULL; b->len=b->cap=0; }

static void edbuf_init(EdBuf *b, size_t cap){
    if(cap<4096) cap=4096;
    b->data=malloc(cap);
    b->len=0; b->cap=b->data?cap:0;
    if(b->data) b->data[0]=0;
}

static int edbuf_reserve(EdBuf *b, size_t extra){
    if(!b->data) return 0;
    if(extra > (size_t)-1 - b->len - 1) return 0;
    if(b->len+extra+1<=b->cap) return 1;
    size_t cap=b->cap?b->cap:4096;
    while(cap<b->len+extra+1){
        if(cap>(size_t)-1/2) return 0;
        cap*=2;
    }
    char *p=realloc(b->data,cap); if(!p) return 0;
    b->data=p; b->cap=cap; return 1;
}

static int edbuf_append(EdBuf *b, const char *s, size_t n){
    if(!edbuf_reserve(b,n)) return 0;
    memcpy(b->data+b->len,s,n); b->len+=n; b->data[b->len]=0;
    return 1;
}

static int edbuf_appendf(EdBuf *b, const char *fmt, ...){
    va_list ap; va_start(ap,fmt);
    va_list copy; va_copy(copy,ap);
    int n=vsnprintf(NULL,0,fmt,copy); va_end(copy);
    if(n<0 || !edbuf_reserve(b,(size_t)n)){ va_end(ap); return 0; }
    vsnprintf(b->data+b->len,b->cap-b->len,fmt,ap); va_end(ap);
    b->len+=(size_t)n;
    return 1;
}

/* Text fields are user-written: a clock format or a label can contain a
   quote or a backslash. Written raw, the first quote would end the generated
   GCL string and the whole config would fail to parse. The parser already
   treats a backslash inside a quoted value as an escape, so escape on write.
   Rotating slots let one format call carry several escaped values. */
static const char *ed_esc(const char *s, int slot){
    static char slots[8][WM_CONFIG_TEXT_LENGTH*2+2];
    char *out=slots[slot&7];
    size_t o=0;
    for(const char *c=s?s:""; *c && o+2<sizeof(slots[0]); c++){
        if(*c=='"' || *c=='\\') out[o++]='\\';
        out[o++]=*c;
    }
    out[o]=0;
    return out;
}

/* Every generated line is checked; one failed append means we must not write
   a half config over the user's working one. */
#define ED_OUT(...) do { if(!edbuf_appendf(&out,__VA_ARGS__)) ok=0; } while(0)

/* A bar block is written in two shapes: the shipped script uses an assignment
   (`gcl_BAR.call = gcl_BAR.call(`) while the editor writes the bare call
   (`gcl_BAR.call(`). Save used to recognise only the second, so saving a config
   that came with the distro appended a SECOND bar over the first one — the
   widgets of the two bars drew on top of each other and every save added one
   more. Both spellings must be recognised, with optional spaces around the
   equals sign. */
static int ed_is_bar_start(const char *q) {
    if (strncmp(q, "gcl_BAR.call", 12) != 0) return 0;
    const char *p = q + 12;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '=') {
        p++;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "gcl_BAR.call", 12) != 0) return 0;
        p += 12;
        while (*p == ' ' || *p == '\t') p++;
    }
    return *p == '(';
}

static int editor_save(WmCore *core) {
    const char *xdg=getenv("XDG_CONFIG_HOME"); const char *home=getenv("HOME");
    char path[1024]=""; if(xdg&&*xdg) snprintf(path,sizeof(path),"%s/GnuChanWM/GnuChanWM.conf",xdg);
    else if(home&&*home) snprintf(path,sizeof(path),"%s/.config/GnuChanWM/GnuChanWM.conf",home);
    if(!path[0]) return 0;
    /* On a fresh install the built-in desktop is in use and the config file
       does not exist yet. Save must still work there: generate the bar blocks
       over an empty file instead of refusing. A file that exists but cannot be
       opened is a real error and is left alone. */
    size_t sz=0;
    char *buf=NULL;
    FILE *f=fopen(path,"r");
    if(f){
        fseek(f,0,SEEK_END); long end=ftell(f); fseek(f,0,SEEK_SET);
        sz=end>0?(size_t)end:0;
        buf=malloc(sz+1);
        if(!buf){fclose(f);return 0;}
        size_t got=fread(buf,1,sz,f); buf[got]=0; fclose(f);
    } else if(access(path,F_OK)==0){
        return 0;  /* exists but unreadable */
    } else {
        buf=malloc(1);
        if(!buf) return 0;
        buf[0]=0;
    }

    EdBuf out; edbuf_init(&out,sz+4096);
    if(!out.data){ free(buf); return 0; }
    int ok=1, inbar=0, depth=0;

    /* Copy every line except the old bar blocks; those are regenerated below
       from the live editor state. */
    for(char *p=buf; *p && ok; ){
        char *e=strchr(p,'\n'); size_t ln=e?(size_t)(e-p+1):strlen(p);
        char tmp[1024]; size_t cpy=ln<sizeof(tmp)-1?ln:sizeof(tmp)-1; memcpy(tmp,p,cpy); tmp[cpy]=0;
        char *q=tmp; while(*q==' '||*q=='\t') q++;
        if(!inbar && ed_is_bar_start(q)){ inbar=1; depth=0; }
        if(inbar){
            /* Count parentheses only OUTSIDE quoted strings. A label like
               "CPU (load" used to close the bar block early, leaving stale
               widget lines behind when Save regenerated it. */
            char quote=0; int saw_close=0;
            for(size_t i=0;i<cpy;i++){
                char ch=tmp[i];
                if(quote){
                    if(ch=='\\' && i+1<cpy){ i++; continue; }
                    if(ch==quote) quote=0;
                    continue;
                }
                if(ch=='"' || ch=='\''){ quote=ch; continue; }
                if(ch=='(') depth++;
                else if(ch==')'){ depth--; if(depth<=0) saw_close=1; }
            }
            if(!quote && depth<=0 && saw_close) inbar=0;
            p+=ln; continue;
        }
        if(!edbuf_append(&out,p,ln)) ok=0;
        p+=ln;
    }

    /* A config whose last line had no trailing newline got the first generated
       bar glued onto it, producing lines like
       gcl_Window.set_...(...)gcl_BAR.call(...). Separate the two parts. */
    if(ok && out.len && out.data[out.len-1]!='\n')
        if(!edbuf_append(&out,"\n",1)) ok=0;

    for(int b=0; ok && b<core->config.bar_count; b++){
        WmBar *bar=&core->config.bars[b];
        ED_OUT("gcl_BAR.call(\n    Pose=\"%s\",\n    Position=\"%s\",\n    Size=%d,\n    BackgroundColor=\"%s\",\n",
               ed_esc(bar->pose,0), ed_esc(bar->position,1), bar->size,
               ed_esc(bar->background,2));
        /* A bar that was dragged has its own corner. Writing it back is what
           makes the drag survive Save; dropping it put every bar back on its
           original edge. */
        /* Write each axis only when it was actually placed. Writing the unset
           axis as 0 used to turn a bottom bar with a dragged X into a top bar. */
        if(bar->x!=-1) ED_OUT("    X=%d,\n",bar->x);
        if(bar->y!=-1) ED_OUT("    Y=%d,\n",bar->y);
        /* Keep the insets the script wrote. Dropping them on Save used to
           silently move a bar that had been pulled in from the screen edges,
           even though the editor never offered to change them. */
        if(bar->left_empty>0)   ED_OUT("    Left_EmptySpace=%d,\n",bar->left_empty);
        if(bar->right_empty>0)  ED_OUT("    Right_EmptySpace=%d,\n",bar->right_empty);
        if(bar->up_empty>0)     ED_OUT("    Up_EmptySpace=%d,\n",bar->up_empty);
        if(bar->down_empty>0)   ED_OUT("    Down_EmptySpace=%d,\n",bar->down_empty);
        /* No Transparent argument: nothing in the WM or the settings panel
           reads one, and writing it made the saved config claim to set a
           property the bar has never had. */
        ED_OUT("    Vsync=%s,\n    Widgets=[\n",
               bar->vsync?"True":"False");
        for(int w=0; ok && w<bar->widget_count; w++){
            WmWidget *wg=&bar->widgets[w];
            if(wg->kind==WM_WIDGET_TEXT_BOX)
                ED_OUT("        gcl_Widgets.TextBox(text=\"%s\", BackgroundColor=\"%s\", ForegroundColor=\"%s\", FontSize=%d, FontFamily=\"%s\"),\n", ed_esc(wg->text,0), ed_esc(wg->background,1), ed_esc(wg->foreground,2),
                     wg->font_size, ed_esc(wg->font_family,3));
            else if(wg->kind==WM_WIDGET_CLOCK)
                ED_OUT("        gcl_Widgets.Clock(format=\"%s\", BackgroundColor=\"%s\", ForegroundColor=\"%s\", FontSize=%d, FontFamily=\"%s\"),\n", ed_esc(wg->format,0), ed_esc(wg->background,1), ed_esc(wg->foreground,2),
                     wg->font_size, ed_esc(wg->font_family,3));
            else if(wg->kind==WM_WIDGET_SYSTEM_MONITOR)
                /* The editor has no font fields for the monitor, but a script
                   can name one and bar_font_for() uses it. Writing an empty
                   call silently reset a hand-written FontFamily/FontSize. */
                ED_OUT("        gcl_Widgets.SystemMonitor(BackgroundColor=\"%s\", ForegroundColor=\"%s\", FontSize=%d, FontFamily=\"%s\"),\n", ed_esc(wg->background,0), ed_esc(wg->foreground,1), wg->font_size,
                     ed_esc(wg->font_family,2));
            /* Sep is written as an EmptySpace property, never as a widget of
               its own: Symbol is the mark and Horizontal its pixel width. */
            else if(wg->kind==WM_WIDGET_EMPTY_SPACE)
                /* A fixed Space with a Symbol is the separator. Its foreground
                   and font are read by the parser and used to draw that mark,
                   so leaving them out here erased hand-written styling. */
                ED_OUT("        gcl_Widgets.EmptySpace(BackgroundColor=\"%s\", ForegroundColor=\"%s\", FontSize=%d, FontFamily=\"%s\", Expanding=%s, Horizontal=%d, Symbol=\"%s\"),\n", ed_esc(wg->background,0), ed_esc(wg->foreground,1), wg->font_size,
                     ed_esc(wg->font_family,2), wg->expanding?"True":"False", wg->horizontal,
                     ed_esc(wg->symbol,3));
            else if(wg->kind==WM_WIDGET_CURRENT_LAYOUT)
                ED_OUT("        gcl_Widgets.CurrentLayout(BackgroundColor=\"%s\", ForegroundColor=\"%s\", FontSize=%d, FontFamily=\"%s\", symbol=\"%s\", start_layout=%d, end_layout=%d, Gap=%d),\n", ed_esc(wg->background,0), ed_esc(wg->foreground,1), wg->font_size,
                     ed_esc(wg->font_family,2), ed_esc(wg->symbol,3),
                     wg->start_layout, wg->end_layout, wg->gap);
            else if(wg->kind==WM_WIDGET_GROUP_BOX)
                /* The separator colour is read from the script but has no
                   editor field. Leaving it out here used to erase a hand-written
                   SeperatorColor the first time the bar was saved. */
                ED_OUT("        gcl_Widgets.GroupBox(BackgroundColor=\"%s\", ForegroundColor=\"%s\", FontSize=%d, FontFamily=\"%s\", Symbol=\"%s\", Seperator=\"%s\", SeperatorColor=\"%s\"),\n", ed_esc(wg->background,0), ed_esc(wg->foreground,1), wg->font_size,
                     ed_esc(wg->font_family,2), ed_esc(wg->symbol,3),
                     ed_esc(wg->separator,4), ed_esc(wg->separator_color,5));
        }
        ED_OUT("    ]\n)\n\n");
    }

    /* Never truncate the live config in place. A full disk or a crash during
       the write must leave the previous config intact, so write a sibling
       temporary file and only rename it over the original once it is whole. */
    if(ok){
        /* A fresh install has no GnuChanWM config directory yet; create it
           before writing, otherwise the first Save fails for no visible reason
           even though the bar editor is open and working. */
        char dir[1024]; snprintf(dir,sizeof(dir),"%s",path);
        char *slash=strrchr(dir,'/');
        if(slash && slash!=dir){
            *slash=0;
            for(char *p=dir+1; *p; p++){
                if(*p=='/'){ char save=*p; *p=0; mkdir(dir,0700); *p=save; }
            }
            mkdir(dir,0700);
        }
        char tmppath[1100];
        int temp_length = snprintf(tmppath, sizeof(tmppath),
                                   "%s.tmp.XXXXXX", path);
        int temp_fd = temp_length >= 0 &&
                      (size_t)temp_length < sizeof(tmppath)
                          ? mkstemp(tmppath) : -1;
        f = temp_fd >= 0 ? fdopen(temp_fd, "w") : NULL;
        if (f) {
            size_t written = fwrite(out.data, 1, out.len, f);
            int closed = fclose(f);
            if (written == out.len && closed == 0 &&
                rename(tmppath, path) == 0) {
                ok = 1;
            } else {
                ok = 0;
                unlink(tmppath);
            }
        } else {
            if (temp_fd >= 0) {
                close(temp_fd);
                unlink(tmppath);
            }
            ok = 0;
        }
    }
    edbuf_free(&out); free(buf);
    return ok;
}
#undef ED_OUT

/* Make room at `at` in one bar. Reused for the widget and for the small space
   that keeps it from touching its neighbour — both are widgets of the SAME bar,
   never a new bar. */
static void ed_open_slot(WmBar *bar, int at) {
    if(at<0 || at>bar->widget_count || bar->widget_count>=WM_CONFIG_MAX_WIDGETS) return;
    for(int j=bar->widget_count;j>at;j--) bar->widgets[j]=bar->widgets[j-1];
    memset(&bar->widgets[at],0,sizeof(WmWidget));
    bar->widget_count++;
}

/* A plain fixed Space: eight pixels of quiet between two labels. It is the
   same Space widget the editor already offers; no new widget kind is needed. */
static void ed_gap_widget(WmWidget *w) {
    memset(w,0,sizeof(*w));
    w->kind=WM_WIDGET_EMPTY_SPACE; w->expanding=0; w->horizontal=8;
    w->font_size=12;
}

static void editor_add_widget(WmCore *core, int kind) {
    if(editor_sel_bar<0||editor_sel_bar>=core->config.bar_count) return;
    WmBar *bar=&core->config.bars[editor_sel_bar];

    /* Build the widget off to the side first: an unknown kind must leave the
       bar exactly as it was, not append a zeroed cell to it. */
    WmWidget w; memset(&w,0,sizeof(w));
    w.font_size=12; snprintf(w.font_family,sizeof(w.font_family),"monospace");
    /* Colours stay empty on purpose: bar_colour() falls back to the current
       GnuChanSettings theme, so a new widget is never hardcoded purple. */
    if(kind==ED_ADD_TEXT){ w.kind=WM_WIDGET_TEXT_BOX; snprintf(w.text,sizeof(w.text),gnuchan_lang_t("wm_editor_text")); }
    else if(kind==ED_ADD_CLOCK){ w.kind=WM_WIDGET_CLOCK; snprintf(w.format,sizeof(w.format),"%%Y-%%m-%%d %%H:%%M:%%S"); }
    else if(kind==ED_ADD_SPACE){
        /* One Space widget. Expanding on = flexible room; turn it off and set
           Symbol/Horizontal in Properties and the same widget is a separator. */
        w.kind=WM_WIDGET_EMPTY_SPACE; w.expanding=1; w.horizontal=8;
    }
    else if(kind==ED_ADD_LAYOUT){
        w.kind=WM_WIDGET_CURRENT_LAYOUT; w.start_layout=0; w.end_layout=0; w.gap=6;
    }
    else if(kind==ED_ADD_TRAY){ w.kind=WM_WIDGET_GROUP_BOX; snprintf(w.text,sizeof(w.text),gnuchan_lang_t("wm_editor_tray")); }
    else if(kind==ED_ADD_SYSMON){ w.kind=WM_WIDGET_SYSTEM_MONITOR; }
    else return;

    /* The clock is the far-right fixture of a bar. Appending after it put the
       monitor right against the date — the two read as one label — and pushed
       the clock into the middle. Insert before it instead. */
    int at=bar->widget_count;
    while(at>0 && bar->widgets[at-1].kind==WM_WIDGET_CLOCK) at--;

    /* A new label next to another label needs a gap; a Space already provides
       one. Keep those gaps as ordinary Space widgets of this same bar. */
    WmWidget prev = at>0 ? bar->widgets[at-1] : bar->widgets[0];
    int gap_before = at>0 &&
        (prev.kind==WM_WIDGET_TEXT_BOX || prev.kind==WM_WIDGET_CLOCK ||
         prev.kind==WM_WIDGET_SYSTEM_MONITOR ||
         prev.kind==WM_WIDGET_CURRENT_LAYOUT || prev.kind==WM_WIDGET_GROUP_BOX);
    int gap_after = at<bar->widget_count &&
        bar->widgets[at].kind==WM_WIDGET_CLOCK;
    int extra=(gap_before?1:0)+(gap_after?1:0);
    if(bar->widget_count+1+extra>WM_CONFIG_MAX_WIDGETS){
        ed_set_status(core,gnuchan_lang_t("wm_editor_max_widgets")); return;
    }

    if(gap_before){ ed_open_slot(bar,at); ed_gap_widget(&bar->widgets[at]); at++; }
    ed_open_slot(bar,at); bar->widgets[at]=w;
    if(gap_after){ ed_open_slot(bar,at+1); ed_gap_widget(&bar->widgets[at+1]); }

    editor_sel_widget=at;
    ed_bar_settings=0; ed_bar_insets=0; ed_widget_scroll=0; wm_desktop_repaint(core);
}

static void editor_action(WmCore *core, int id) {
    if(id==ED_CLOSE){ ed_commit_active(core); editor_close(core); return; }
    if(id==ED_SAVE){
        ed_commit_active(core);
        int saved=editor_save(core);
        ed_set_status(core,saved?gnuchan_lang_t("wm_editor_saved"):gnuchan_lang_t("wm_editor_save_failed"));
        editor_draw(core); return;
    }
    if(id==ED_BAR_SETTINGS){
        /* The bar itself has settings that were invisible before: pose, edge,
           thickness and an explicit X/Y after a drag. */
        if(editor_sel_bar>=0 && editor_sel_bar<core->config.bar_count){
            ed_bar_settings=1; ed_bar_insets=0; ed_active_field=-1;
        }
        editor_draw(core); return;
    }
    if(id==ED_INSETS){
        if(editor_sel_bar>=0 && editor_sel_bar<core->config.bar_count){
            ed_bar_insets=1; ed_bar_settings=0; ed_active_field=-1;
        }
        editor_draw(core); return;
    }
    if((id==ED_ADD_BAR || id==ED_NEW_MONITOR_BAR) &&
       core->config.bar_count>=WM_CONFIG_MAX_BARS){
        char msg[64]; snprintf(msg,sizeof(msg),gnuchan_lang_t("wm_editor_max_bars"),WM_CONFIG_MAX_BARS);
        ed_set_status(core,msg); return;
    }
    if(id==ED_ADD_BAR && core->config.bar_count<WM_CONFIG_MAX_BARS){
        WmBar *b=&core->config.bars[core->config.bar_count++]; memset(b,0,sizeof(*b));
        snprintf(b->pose,sizeof(b->pose),"horizontal"); snprintf(b->position,sizeof(b->position),"top"); b->size=22; b->present=1; b->vsync=1;
        /* -1 means "let Position decide". A zeroed struct would say X=0,Y=0
           and silently pin every new bar to the top-left corner. */
        b->x=-1; b->y=-1;
        editor_sel_bar=core->config.bar_count-1; editor_sel_widget=0;
        ed_widget_scroll=0; wm_desktop_repaint(core); editor_draw(core); return;
    }
    if(id==ED_NEW_MONITOR_BAR && core->config.bar_count<WM_CONFIG_MAX_BARS){
        /* One click for the bar people actually ask for: a live CPU/GPU/temp
           readout on the left, flexible room in the middle, a clock on the
           right. It is the same bar the editor could build by hand, assembled
           here so it can be created and then dragged into place. */
        WmBar *b=&core->config.bars[core->config.bar_count++]; memset(b,0,sizeof(*b));
        snprintf(b->pose,sizeof(b->pose),"horizontal"); snprintf(b->position,sizeof(b->position),"bottom");
        b->size=26; b->present=1; b->vsync=1; b->x=-1; b->y=-1;

        WmWidget *mon=&b->widgets[b->widget_count++]; memset(mon,0,sizeof(*mon));
        mon->kind=WM_WIDGET_SYSTEM_MONITOR; mon->font_size=12;
        snprintf(mon->font_family,sizeof(mon->font_family),"monospace");

        WmWidget *space=&b->widgets[b->widget_count++]; memset(space,0,sizeof(*space));
        space->kind=WM_WIDGET_EMPTY_SPACE; space->expanding=1;

        WmWidget *clock=&b->widgets[b->widget_count++]; memset(clock,0,sizeof(*clock));
        clock->kind=WM_WIDGET_CLOCK; clock->font_size=12;
        snprintf(clock->format,sizeof(clock->format),"%%H:%%M");
        snprintf(clock->font_family,sizeof(clock->font_family),"monospace");

        editor_sel_bar=core->config.bar_count-1; editor_sel_widget=0;
        ed_widget_scroll=0; wm_desktop_repaint(core); editor_draw(core); return;
    }
    if(id==ED_REM_BAR && core->config.bar_count<=0){
        ed_set_status(core,gnuchan_lang_t("wm_editor_no_bar_remove")); return;
    }
    if(id==ED_REM_BAR && core->config.bar_count>0){
        /* No selection is possible before the first click on a bar. Without
           this the loop would start at -1 and shift from bars[-1]. */
        if(editor_sel_bar<0 || editor_sel_bar>=core->config.bar_count)
            editor_sel_bar=core->config.bar_count-1;
        for(int i=editor_sel_bar;i<core->config.bar_count-1;i++) core->config.bars[i]=core->config.bars[i+1];
        core->config.bar_count--; if(editor_sel_bar>=core->config.bar_count) editor_sel_bar=core->config.bar_count-1;
        editor_sel_widget=0; ed_widget_scroll=0; ed_bar_settings=0; ed_bar_insets=0;
        ed_active_field=-1; wm_desktop_repaint(core); editor_draw(core); return;
    }
    if(id==ED_MOVE_UP || id==ED_MOVE_DOWN){
        if(editor_sel_bar>=0 && editor_sel_bar<core->config.bar_count){
            WmBar *bar=&core->config.bars[editor_sel_bar];
            int i=editor_sel_widget;
            int j=i+(id==ED_MOVE_UP?-1:1);
            if(i>=0 && i<bar->widget_count && j>=0 && j<bar->widget_count){
                WmWidget tmp=bar->widgets[i];
                bar->widgets[i]=bar->widgets[j]; bar->widgets[j]=tmp;
                editor_sel_widget=j; ed_bar_settings=0; ed_bar_insets=0; ed_active_field=-1;
                if(editor_sel_widget<ed_widget_scroll) ed_widget_scroll=editor_sel_widget;
                if(editor_sel_widget>=ed_widget_scroll+ed_wg_rows_visible)
                    ed_widget_scroll=editor_sel_widget-ed_wg_rows_visible+1;
                wm_desktop_repaint(core);
            }
        }
        editor_draw(core); return;
    }
    if(id==ED_DUPLICATE){
        if(editor_sel_bar>=0 && editor_sel_bar<core->config.bar_count){
            WmBar *bar=&core->config.bars[editor_sel_bar];
            int i=editor_sel_widget;
            if(i>=0 && i<bar->widget_count && bar->widget_count<WM_CONFIG_MAX_WIDGETS){
                for(int j=bar->widget_count;j>i+1;j--) bar->widgets[j]=bar->widgets[j-1];
                bar->widgets[i+1]=bar->widgets[i];
                bar->widget_count++;
                editor_sel_widget=i+1; ed_bar_settings=0; ed_bar_insets=0; ed_active_field=-1;
                if(editor_sel_widget>=ed_widget_scroll+ed_wg_rows_visible)
                    ed_widget_scroll=editor_sel_widget-ed_wg_rows_visible+1;
                wm_desktop_repaint(core);
            } else ed_set_status(core,gnuchan_lang_t("wm_editor_max_widgets"));
        }
        editor_draw(core); return;
    }
    if(id==ED_DEL_WIDGET){ if(editor_sel_bar>=0&&editor_sel_bar<core->config.bar_count){ WmBar *bar=&core->config.bars[editor_sel_bar];
        if(bar->widget_count>0 && editor_sel_widget<bar->widget_count){ for(int i=editor_sel_widget;i<bar->widget_count-1;i++) bar->widgets[i]=bar->widgets[i+1]; bar->widget_count--; if(editor_sel_widget>=bar->widget_count) editor_sel_widget=bar->widget_count-1; ed_bar_settings=0; ed_bar_insets=0; ed_active_field=-1; wm_desktop_repaint(core);} } editor_draw(core); return; }
    editor_add_widget(core,id); editor_draw(core);
}

static void editor_handle_key(WmCore *core, XKeyEvent *ev) {
    KeySym sym=XLookupKeysym(ev,0);
    char text[8]; KeySym ignored;
    int n=XLookupString(ev,text,sizeof(text)-1,&ignored,NULL);
    text[n>0?n:0]=0;

    /* Global shortcuts come first: while a text field is active XLookupString
       turns Ctrl+S/Ctrl+D into control characters that the field's own typing
       branch rejects, so without this they were silently swallowed. */
    if((ev->state & ControlMask) && (sym==XK_s || sym==XK_S)){
        editor_action(core,ED_SAVE); return;
    }
    if((ev->state & ControlMask) && (sym==XK_d || sym==XK_D)){
        ed_commit_active(core); editor_action(core,ED_DUPLICATE); return;
    }

    if(ed_active_field>=0 && ed_active_field<ed_field_count){
        EdField *f=&ed_fields[ed_active_field];
        if(sym==XK_Tab && ed_field_count>1){
            int step=(ev->state & ShiftMask) ? -1 : 1;
            ed_sync_field(f); ed_validate_field(f); wm_desktop_repaint(core);
            ed_active_field=(ed_active_field+step+ed_field_count)%ed_field_count;
            editor_draw(core); return;
        }
        if(sym==XK_Escape || sym==XK_Return || sym==XK_KP_Enter){
            ed_sync_field(f); ed_validate_field(f); wm_desktop_repaint(core);
            ed_active_field=-1; editor_draw(core); return;
        }
        if(f->buf){
            if(sym==XK_BackSpace){
                size_t l=strlen(f->buf);
                if(l>0) f->buf[l-1]=0;
                /* The fields edit the live config, so the bar behind the
                   dialog has to be redrawn as the value changes. */
                ed_sync_field_live(f); wm_desktop_repaint(core);
                editor_draw(core); return;
            }
            /* Numeric fields accept only a number, so a stray letter cannot
               turn a Gap into zero and silently change the bar's layout. */
            int allowed=!f->num || (text[0]=='-' || isdigit((unsigned char)text[0]));
            if(n>0 && text[0]>=32 && text[0]<127 && allowed){
                size_t l=strlen(f->buf);
                if((int)l < f->buflen-1){ f->buf[l]=text[0]; f->buf[l+1]=0; }
                ed_sync_field_live(f); wm_desktop_repaint(core);
                editor_draw(core); return;
            }
        }
        return;
    }

    if(sym==XK_Escape){ ed_commit_active(core); editor_close(core); return; }
    if(sym==XK_s){ editor_action(core,ED_SAVE); return; }
    if(sym==XK_Delete){ editor_action(core,ED_DEL_WIDGET); return; }
    if(sym==XK_Tab && ed_field_count>0){
        ed_active_field=(ev->state & ShiftMask) ? ed_field_count-1 : 0;
        editor_draw(core); return;
    }
    if((ev->state & Mod1Mask) && (sym==XK_Up || sym==XK_Down)){
        editor_action(core,sym==XK_Up?ED_MOVE_UP:ED_MOVE_DOWN); return;
    }
    if(sym==XK_Up || sym==XK_Down){
        ed_commit_active(core);
        WmBar *bar=(editor_sel_bar>=0&&editor_sel_bar<core->config.bar_count)
                     ? &core->config.bars[editor_sel_bar] : NULL;
        if(bar && bar->widget_count>0){
            if(sym==XK_Up){
                if(editor_sel_widget>0) editor_sel_widget--;
            } else if(editor_sel_widget<bar->widget_count-1){
                editor_sel_widget++;
            }
            if(editor_sel_widget<ed_widget_scroll)
                ed_widget_scroll=editor_sel_widget;
            if(editor_sel_widget>=ed_widget_scroll+ed_wg_rows_visible)
                ed_widget_scroll=editor_sel_widget-ed_wg_rows_visible+1;
        }
        ed_active_field=-1; editor_draw(core); return;
    }
    editor_draw(core);
}

static void editor_handle_button(WmCore *core, XButtonEvent *ev) {
    int x=ev->x, y=ev->y;
    ed_commit_active(core);

    /* The wheel belongs to the widget list. Handling it here, before any
       other hit test, means a scroll never accidentally activates a control. */
    if((ev->button==Button4 || ev->button==Button5) &&
       x>=ed_wg_list_x && x<ed_wg_list_x+ed_wg_list_w &&
       y>=ed_wg_list_y && y<ed_wg_list_y+ed_wg_list_h){
        WmBar *bar=(editor_sel_bar>=0&&editor_sel_bar<core->config.bar_count)
                     ? &core->config.bars[editor_sel_bar] : NULL;
        if(bar){
            int max_scroll=bar->widget_count-ed_wg_rows_visible;
            if(max_scroll<0) max_scroll=0;
            int step=(ev->button==Button4)?-1:1;
            int next=ed_widget_scroll+step;
            if(next<0) next=0;
            if(next>max_scroll) next=max_scroll;
            if(next!=ed_widget_scroll){
                ed_widget_scroll=next; ed_active_field=-1;
            }
        }
        editor_draw(core); return;
    }

    int bi=ed_hit_btn(x,y);
    if(bi>=0){ editor_action(core, ed_btns[bi].id); return; }

    for(int i=0;i<core->config.bar_count && i<WM_CONFIG_MAX_BARS;i++){
        int ry=ed_bar_row_y[i]; if(ry<0) continue;
        if(x>=ed_bar_list_x+8 && x<ed_bar_list_x+ed_bar_list_w-8 &&
           y>=ry && y<ry+ED_ROW_H){
            editor_sel_bar=i; editor_sel_widget=0; ed_widget_scroll=0;
            ed_bar_settings=0; ed_bar_insets=0; ed_active_field=-1; editor_draw(core); return;
        }
    }

    for(int i=0;i<ed_wg_rows_visible;i++){
        int ry=ed_wg_row_y[i], idx=ed_wg_row_index[i];
        if(ry<0 || idx<0) continue;
        if(x>=ed_wg_list_x+8 && x<ed_wg_list_x+ed_wg_list_w-8 &&
           y>=ry && y<ry+ED_ROW_H){
            editor_sel_widget=idx; ed_bar_settings=0; ed_bar_insets=0; ed_active_field=-1;
            editor_draw(core); return;
        }
    }

    for(int i=0;i<ed_field_count;i++){
        EdField *f=&ed_fields[i];
        if(x>=f->x&&x<f->x+f->w&&y>=f->y&&y<f->y+f->h){
            /* A boolean field is a switch: one click flips Expanding. It is
               not a text entry, so it must not swallow the keyboard focus. */
            if(f->flag){ *f->flag=!*f->flag; ed_active_field=-1;
                         wm_desktop_repaint(core); }
            else ed_active_field=i;
            editor_draw(core); return;
        }
    }
    ed_active_field=-1; editor_draw(core);
}

static void menu_event(WmCore *core, XEvent *event) {
    if (bar_editor_open && event->type == KeyPress && event->xkey.window == editor_window) { editor_handle_key(core, &event->xkey); return; }
    if (bar_editor_open && event->type == ButtonPress && event->xbutton.window == editor_window) { editor_handle_button(core, &event->xbutton); return; }
    if (bar_editor_open && event->type == Expose && event->xexpose.window == editor_window) { if (event->xexpose.count==0) editor_draw(core); return; }
    switch (event->type) {
    case ButtonRelease:
        break;
    case ButtonPress:
        if (bar_editor_open && event->xbutton.window == editor_window) { editor_handle_button(core, &event->xbutton); break; }
        if (menu_open) {
            menu_press(core, &event->xbutton);
            break;
        }
        /* Whichever button the script said opens the menu — by default the
           right one — and only on the desktop itself.
         *
         * The window test is not decoration. A press on a frame or on a
           program's own pixels is reported here as well, because the root is
           what a redirected press belongs to; without the test a right click
           anywhere opened the desktop's menu, which is a menu that belongs to
           the desktop appearing over a window that has one of its own. On a
           window the button is left alone, which is what lets the program
           under the pointer answer it. */
        if (event->xbutton.window == core->root &&
            wm_config_mouse_action(&core->config,
                                   event->xbutton.button) == WM_MOUSE_MENU) {
            menu_open_at(core, event->xbutton.x_root, event->xbutton.y_root);
        }
        break;

    case KeyPress:
        if (menu_open) {
            menu_key(core, &event->xkey);
        }
        break;

    case MotionNotify:
        if (bar_editor_open && event->xmotion.window == editor_window) {
            int bi = ed_hit_btn(event->xmotion.x, event->xmotion.y);
            if (bi != ed_hover_btn) { ed_hover_btn = bi; editor_draw(core); }
            break;
        }
        if (menu_open) {
            int hit = menu_hit(event->xmotion.x, event->xmotion.y);
            if (hit != menu_hover) {
                menu_hover = hit;
                menu_selected = -1;
                menu_draw(core);
            }
        }
        break;

    case Expose:
        if (menu_open && event->xexpose.window == menu_window) {
            if (event->xexpose.count == 0) menu_draw(core);
        }
        break;

    case ClientMessage: {
        Atom wm_delete = XInternAtom(core->display, "WM_DELETE_WINDOW", False);
        Atom protocols = XInternAtom(core->display, "WM_PROTOCOLS", False);
        if (bar_editor_open && event->xclient.message_type == protocols &&
            (Atom)event->xclient.data.l[0] == wm_delete &&
            event->xclient.window == editor_window) {
            ed_commit_active(core);
            editor_close(core);
        }
        break;
    }

    case DestroyNotify:
        if (bar_editor_open && event->xdestroywindow.window == editor_window) {
            editor_window = None; editor_pixmap = None; bar_editor_open = 0; bar_edit_mode = 0; ed_dragging = 0; ed_active_field = -1;
            menu_set_status(core, gnuchan_lang_t("wm_edit_mode_off"));
        }
        break;

    case LeaveNotify:
        if (bar_editor_open && event->xcrossing.window == editor_window && ed_hover_btn != -1) {
            ed_hover_btn = -1; editor_draw(core);
        }
        if (menu_open && menu_hover != -1) {
            menu_hover = -1;
            menu_draw(core);
        }
        break;

    default:
        break;
    }
}

static void menu_cleanup(WmCore *core) {
    editor_close(core);
    if (menu_open) {
        XUngrabPointer(core->display, CurrentTime);
        XUngrabKeyboard(core->display, CurrentTime);
        menu_open = 0;
    }
    if (menu_pixmap != None) {
        XFreePixmap(core->display, menu_pixmap);
        menu_pixmap = None;
        menu_pix_w = menu_pix_h = 0;
    }
    if (menu_window != None) {
        XDestroyWindow(core->display, menu_window);
        menu_window = None;
    }
}

const WmModule wm_menu_module = {
    .name = "menu",
    .init = menu_init,
    .event = menu_event,
    .tick = menu_tick,
    .interval_ms = 1000,
    .cleanup = menu_cleanup,
};
