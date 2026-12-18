#include "tr_setup_controller.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define RULES_PATH "/etc/udev/rules.d/60-tailremote-controller.rules"
#define MODULES_PATH "/etc/modules-load.d/tailremote-controller.conf"
#define VHCI_DIR "/sys/devices/platform/vhci_hcd.0"

bool tr_setup_user_ok(const char *user) {
    if (!user || !user[0] || user[0] == '-' || strlen(user) > 64) return false;
    for (const char *p = user; *p; p++) {
        if (!(isalnum((unsigned char)*p) || *p == '.' || *p == '_' || *p == '-')) return false;
    }
    return strcmp(user, "root") != 0;
}

size_t tr_setup_udev_rules(const char *user, char *out, size_t cap) {
    if (!tr_setup_user_ok(user)) return 0;
    int n = snprintf(out, cap,
        "# TailRemote controller passthrough (written by `tailremote setup-controller`).\n"
        "# /dev/uhid for the logged-in user (the fallback virtual controller).\n"
        "KERNEL==\"uhid\", SUBSYSTEM==\"misc\", TAG+=\"uaccess\", OPTIONS+=\"static_node=uhid\"\n"
        "# The virtual USB host controller's attach and detach files, for %s: the\n"
        "# virtual Steam Deck is a real USB device that TailRemote attaches itself.\n"
        "ACTION==\"add\", SUBSYSTEM==\"platform\", KERNEL==\"vhci_hcd.0\", "
        "RUN+=\"/bin/sh -c 'chown %s /sys%%p/attach /sys%%p/detach'\"\n",
        user, user);
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
}

static int run(const char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static bool write_text(const char *path, const char *text) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    size_t n = strlen(text);
    bool ok = write(fd, text, n) == (ssize_t)n;
    close(fd);
    return ok;
}

int tr_setup_controller_cli(int argc, char **argv) {
    const char *user = NULL;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--user") == 0 && i + 1 < argc) user = argv[++i];
        else {
            fprintf(stderr, "Usage: sudo tailremote setup-controller [--user NAME]\n");
            return 2;
        }
    }
    if (!user) user = getenv("SUDO_USER");
    if (geteuid() != 0) {
        fprintf(stderr, "Run it with sudo: sudo tailremote setup-controller\n");
        return 1;
    }
    if (!tr_setup_user_ok(user)) {
        fprintf(stderr, "Who is this for? Run it with sudo from your own account (or pass --user NAME).\n");
        return 1;
    }
    struct passwd *pw = getpwnam(user);
    if (!pw) {
        fprintf(stderr, "No such user: %s\n", user);
        return 1;
    }

    char rules[1024];
    if (!tr_setup_udev_rules(user, rules, sizeof(rules)) || !write_text(RULES_PATH, rules)) {
        fprintf(stderr, "Could not write %s: %s\n", RULES_PATH, strerror(errno));
        return 1;
    }
    if (!write_text(MODULES_PATH, "uhid\nvhci-hcd\n")) {
        fprintf(stderr, "Could not write %s: %s\n", MODULES_PATH, strerror(errno));
        return 1;
    }
    printf("Wrote %s and %s.\n", RULES_PATH, MODULES_PATH);

    (void)run((const char *const[]){ "modprobe", "uhid", NULL });
    int vhci = run((const char *const[]){ "modprobe", "vhci-hcd", NULL });
    (void)run((const char *const[]){ "udevadm", "control", "--reload-rules", NULL });
    (void)run((const char *const[]){ "udevadm", "trigger", "--action=add", "--subsystem-match=platform",
                                     "--sysname-match=vhci_hcd.0", NULL });
    (void)run((const char *const[]){ "udevadm", "trigger", "--action=add", "--subsystem-match=misc",
                                     "--sysname-match=uhid", NULL });
    (void)run((const char *const[]){ "udevadm", "settle", "--timeout=5", NULL });
    /* The rule may not have run yet for a module that was already loaded. */
    char p[128];
    snprintf(p, sizeof(p), "%s/attach", VHCI_DIR);
    if (chown(p, pw->pw_uid, (gid_t)-1) != 0) { /* the udev rule does it too */ }
    snprintf(p, sizeof(p), "%s/detach", VHCI_DIR);
    if (chown(p, pw->pw_uid, (gid_t)-1) != 0) { /* ditto */ }

    if (vhci != 0 || access(VHCI_DIR "/attach", F_OK) != 0) {
        printf("The kernel has no vhci-hcd module (on Ubuntu it is in linux-modules-extra-%s).\n"
               "Controller passthrough will fall back to /dev/uhid, which Steam may not accept as a Deck.\n",
               "$(uname -r)");
        return 1;
    }
    printf("Virtual USB controllers are ready for %s. No log-out needed; restart the host:\n"
           "  systemctl --user restart tailremote-host.service\n", user);
    return 0;
}
