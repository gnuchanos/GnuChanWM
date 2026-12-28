#ifndef GNUCHAN_CRASH_NOTIFY_H
#define GNUCHAN_CRASH_NOTIFY_H
#if !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

/* Fatal-signal notifications must not call Xlib, GTK or D-Bus from the
   crashing process. Fork a tiny exec-only child instead, then re-raise the
   signal so the normal termination and core-dump behaviour is preserved. */
#include <signal.h>
#include <sys/types.h>
#include <unistd.h>

#if defined(__cplusplus)
extern "C" {
#endif
extern char **environ;
#if defined(__cplusplus)
}
#endif

static const char *gnuchan_crash_application = "GnuChan application";

static const char *gnuchan_crash_signal_text(int signal_number) {
    switch (signal_number) {
    case SIGABRT: return "The application aborted unexpectedly.";
    case SIGBUS:  return "The application hit a bus error.";
    case SIGFPE:  return "The application hit an arithmetic fault.";
    case SIGILL:  return "The application hit an illegal instruction.";
    case SIGSEGV: return "The application hit an invalid memory access.";
    default:      return "The application stopped after a fatal signal.";
    }
}

static void gnuchan_crash_signal_handler(int signal_number) {
    pid_t child = fork();
    if (child == 0) {
        char *const arguments[] = {
            (char *)"/usr/bin/notify-send",
            (char *)"--urgency=critical",
            (char *)"--app-name=GnuChan",
            (char *)gnuchan_crash_application,
            (char *)gnuchan_crash_signal_text(signal_number),
            NULL
        };
        execve(arguments[0], arguments, environ);
        execve("/bin/notify-send", arguments, environ);
        _exit(127);
    }

    /* SA_RESETHAND restores the default action on entry. Re-raising keeps
       the crash visible to the shell and allows the OS to write a core. */
    if (signal_number > 0) (void)raise(signal_number);
    _exit(128 + (signal_number & 127));
}

static int gnuchan_crash_notify_install(const char *application_name) {
    if (!application_name || !application_name[0]) return -1;
    gnuchan_crash_application = application_name;

    static const int fatal_signals[] = {
        SIGABRT, SIGBUS, SIGFPE, SIGILL, SIGSEGV
    };
    struct sigaction action;
    action.sa_handler = gnuchan_crash_signal_handler;
    sigemptyset(&action.sa_mask);
    /* SA_NODEFER lets the handler re-raise the fatal signal immediately;
       SA_RESETHAND has already restored its default core-dump action. */
    action.sa_flags = SA_RESETHAND | SA_NODEFER;

    int installed = 0;
    for (unsigned int i = 0;
         i < sizeof(fatal_signals) / sizeof(fatal_signals[0]); i++) {
        if (sigaction(fatal_signals[i], &action, NULL) != 0) return -1;
        installed++;
    }
    return installed;
}

#endif
