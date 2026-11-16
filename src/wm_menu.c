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
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <X11/Xlib.h>
#include <X11/keysym.h>

#include "wm_core.h"
#include "wm_desktop.h"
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
static int menu_open = 0;
static int menu_tab = 0;
static int menu_width = 0;
static int menu_height = 0;
static int menu_selected = -1;
static const char *menu_status = NULL;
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
static int menu_load_apps(void);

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
    menu_status = status;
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
        menu_set_status(core, "A power request is already running");
        return;
    }

    pid_t pid = fork();
    if (pid < 0) {
        perror("gnuchanwm: start power request");
        menu_set_status(core, "Could not start the power request");
        return;
    }
    if (pid == 0) {
        if (setsid() < 0) {
            _exit(127);
        }
        _exit(try_power(verb, direct_program) == 0 ? 0 : 1);
    }

    power_request_pid = pid;
    menu_set_status(core, "Sending power request...");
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

/* --- the table ------------------------------------------------------------- */

static const MenuEntry SYSTEM_ENTRIES[] = {
    { "logout",   "", action_logout,   0 },
    { "shutdown", "", action_shutdown, 1 },
    { "reboot",   "", action_reboot,   1 },
};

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

    for (int category = 0; category < MENU_APP_CATEGORY_COUNT; category++) {
        for (int i = 0; i < app_entry_counts[category]; i++) {
            const MenuEntry *existing = &app_entries[category][i];
            if (!strcasecmp(existing->label, name) ||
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
    menu_tabs[menu_tab_count++] = (MenuTab) {
        "system", SYSTEM_ENTRIES,
        (int)(sizeof(SYSTEM_ENTRIES) / sizeof(SYSTEM_ENTRIES[0]))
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
    if (menu_status) {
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
                + (menu_status ? MENU_STATUS_HEIGHT : 0);

    int rows = tab->count > 0 ? tab->count : 1;
    for (int i = 0; i < rows; i++) {
        entry_box[i].x = inset;
        entry_box[i].y = tab_bar_height + inset + i * MENU_ROW_HEIGHT;
        entry_box[i].width = menu_width - MENU_PADDING;
        entry_box[i].height = MENU_ROW_HEIGHT;
    }
}

static void menu_draw(WmCore *core) {
    if (!menu_open || menu_window == None) {
        return;
    }
    Display *display = core->display;
    GC gc = core->gc;
    XftFont *font = core->style.font;
    int ascent = font ? font->ascent : 8;
    int descent = font ? font->descent : 2;

    XSetForeground(display, gc, core->style.panel);
    XFillRectangle(display, menu_window, gc, 0, 0,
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
                XFillRectangle(display, menu_window, gc,
                               tab_box[i].x, tab_box[i].y,
                               (unsigned int)tab_box[i].width,
                               (unsigned int)tab_box[i].height);
            }
            int baseline = tab_box[i].y
                         + (tab_box[i].height + ascent - descent) / 2;
            wm_style_text(display, core->screen, menu_window, font,
                          tab_box[i].x + MENU_PADDING, baseline,
                          menu_tabs[i].name,
                          active ? core->style.text : core->style.text_muted);
        }
    }

    const MenuTab *tab = &menu_tabs[menu_tab];
    if (tab->count == 0) {
        int baseline = entry_box[0].y
                     + (entry_box[0].height + ascent - descent) / 2;
        wm_style_text(display, core->screen, menu_window, font,
                      entry_box[0].x + MENU_PADDING, baseline,
                      "(nothing here yet)", core->style.text_muted);
    } else {
        for (int i = 0; i < tab->count; i++) {
            int hovered = (menu_hover == MENU_HOVER_ENTRY + i) ||
                          (menu_selected == i);
            if (hovered) {
                XSetForeground(display, gc, core->style.field);
                XFillRectangle(display, menu_window, gc,
                               entry_box[i].x, entry_box[i].y,
                               (unsigned int)entry_box[i].width,
                               (unsigned int)entry_box[i].height);
            }
            int baseline = entry_box[i].y
                         + (entry_box[i].height + ascent - descent) / 2;
            wm_style_text(display, core->screen, menu_window, font,
                          entry_box[i].x + MENU_PADDING, baseline,
                          tab->entries[i].label,
                          hovered ? core->style.text : core->style.text_muted);

            /* A hairline under every row but the last, so the rows read as
               separate choices rather than one block of text. */
            if (i + 1 < tab->count) {
                int line_y = entry_box[i].y + entry_box[i].height;
                XSetForeground(display, gc, core->style.panel_edge);
                XDrawLine(display, menu_window, gc,
                          entry_box[i].x + MENU_PADDING, line_y,
                          entry_box[i].x + entry_box[i].width - MENU_PADDING,
                          line_y);
            }
        }
    }

    if (menu_status) {
        int status_y = menu_height - MENU_STATUS_HEIGHT;
        XSetForeground(display, gc, core->style.panel_edge);
        XDrawLine(display, menu_window, gc, MENU_PADDING, status_y,
                  menu_width - MENU_PADDING, status_y);
        wm_style_text(display, core->screen, menu_window, font,
                      MENU_PADDING, status_y + (MENU_STATUS_HEIGHT + ascent
                                                - descent) / 2,
                      menu_status, core->style.text_muted);
    }

    /* The edge, last so it sits over the fills. */
    XSetForeground(display, gc, core->style.accent);
    XDrawRectangle(display, menu_window, gc, 0, 0,
                   (unsigned int)(menu_width - 1),
                   (unsigned int)(menu_height - 1));

    XFlush(display);
}

static void menu_close(WmCore *core) {
    if (!menu_open) {
        return;
    }
    XUngrabPointer(core->display, CurrentTime);
    XUngrabKeyboard(core->display, CurrentTime);
    XUnmapWindow(core->display, menu_window);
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
        menu_set_status(core, "Power request failed; check system permissions");
        return;
    }
    power_request_pid = -1;
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        menu_set_status(core, "Power request sent");
    } else {
        fprintf(stderr,
                "gnuchanwm: power request denied or unavailable; "
                "check logind and polkit\n");
        menu_set_status(core, "Request failed; check logind and polkit");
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

static void menu_event(WmCore *core, XEvent *event) {
    switch (event->type) {
    case ButtonPress:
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
            menu_draw(core);
        }
        break;

    case LeaveNotify:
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
    if (menu_open) {
        XUngrabPointer(core->display, CurrentTime);
        XUngrabKeyboard(core->display, CurrentTime);
        menu_open = 0;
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
