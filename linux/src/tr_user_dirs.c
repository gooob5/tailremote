#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_user_dirs.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

bool tr_user_dirs_parse(const char *content, const char *key, const char *home, char *out, size_t cap) {
    if (!content || !key || !key[0] || !out || cap == 0) return false;
    size_t klen = strlen(key);
    const char *line = content;
    while (line && *line) {
        const char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) : strlen(line);
        const char *p = line;
        while (p < line + len && (*p == ' ' || *p == '\t')) p++;
        if (p < line + len && *p != '#' && (size_t)(line + len - p) > klen + 2 &&
            strncmp(p, key, klen) == 0 && p[klen] == '=' && p[klen + 1] == '"') {
            const char *v = p + klen + 2;
            const char *ve = line + len;
            while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t' || ve[-1] == '\r')) ve--;
            if (ve <= v || ve[-1] != '"') return false;
            ve--; /* closing quote */
            char val[1024];
            size_t n = 0;
            for (const char *q = v; q < ve; q++) {
                if (*q == '\\' && q + 1 < ve) q++; /* shell-style escape */
                if (n + 1 >= sizeof(val)) return false;
                val[n++] = *q;
            }
            val[n] = '\0';
            int w;
            if (strncmp(val, "$HOME", 5) == 0 && (val[5] == '/' || val[5] == '\0')) {
                if (!home || home[0] != '/') return false;
                const char *rest = val + 5;
                while (*rest == '/') rest++;
                if (!rest[0]) return false; /* "$HOME" = directory disabled */
                w = snprintf(out, cap, "%s/%s", home, rest);
            } else if (val[0] == '/') {
                w = snprintf(out, cap, "%s", val);
            } else {
                return false;
            }
            if (w <= 0 || (size_t)w >= cap) return false;
            /* Reject traversal components: the result is used as a write root. */
            for (const char *s = out; (s = strstr(s, "/..")) != NULL; s += 3) {
                if (s[3] == '/' || s[3] == '\0') return false;
            }
            return true;
        }
        line = end ? end + 1 : NULL;
    }
    return false;
}

bool tr_user_dirs_lookup(const char *key, char *out, size_t cap) {
    const char *home = getenv("HOME");
    const char *cfg = getenv("XDG_CONFIG_HOME");
    char path[1024];
    int w;
    if (cfg && cfg[0] == '/') w = snprintf(path, sizeof(path), "%s/user-dirs.dirs", cfg);
    else if (home && home[0] == '/') w = snprintf(path, sizeof(path), "%s/.config/user-dirs.dirs", home);
    else return false;
    if (w <= 0 || (size_t)w >= sizeof(path)) return false;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[8192];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    return tr_user_dirs_parse(buf, key, home, out, cap);
}
