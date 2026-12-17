#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "host/tr_clipwatch.h"


#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>

static bool valid_utf8(const uint8_t *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        uint8_t c = s[i];
        size_t k;
        uint32_t cp;
        if (c < 0x80) { i++; continue; }
        else if ((c & 0xE0) == 0xC0) { k = 1; cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { k = 2; cp = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { k = 3; cp = c & 0x07; }
        else return false;
        for (size_t j = 1; j <= k; j++) {
            if (i + j >= n || (s[i + j] & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (s[i + j] & 0x3F);
        }
        if ((k == 1 && cp < 0x80) || (k == 2 && cp < 0x800) || (k == 3 && cp < 0x10000) ||
            cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += k + 1;
    }
    return true;
}

static bool is_text_mime(const char *m) {
    if (!m || !m[0]) return true; /* backends report text reads as text/plain */
    if (strcmp(m, "text/html") == 0 || strncmp(m, "text/uri-list", 13) == 0) return false;
    return strncmp(m, "text/", 5) == 0 || strcmp(m, "UTF8_STRING") == 0 ||
           strcmp(m, "STRING") == 0 || strcmp(m, "TEXT") == 0;
}

tr_clipmsg_kind_t tr_clipwatch_classify(const char *mime, const uint8_t *data, size_t len) {
    if (!is_text_mime(mime)) return (data && len) ? TR_CLIPMSG_RICH : TR_CLIPMSG_NONE;
    if (!data || len == 0 || len > TR_CLIPWATCH_TEXT_MAX) return TR_CLIPMSG_NONE;
    if (memchr(data, 0, len) || !valid_utf8(data, len)) return TR_CLIPMSG_NONE;
    return len <= TR_CLIPWATCH_INLINE_MAX ? TR_CLIPMSG_TEXT_INLINE : TR_CLIPMSG_TEXT_FETCH;
}

uint64_t tr_clipwatch_hash(const char *mime, const uint8_t *data, size_t len) {
    uint64_t h = 1469598103934665603ULL;
    for (const char *p = mime ? mime : ""; *p; p++) { h ^= (uint8_t)*p; h *= 1099511628211ULL; }
    h ^= 0xff; h *= 1099511628211ULL;
    for (size_t i = 0; i < len; i++) { h ^= data[i]; h *= 1099511628211ULL; }
    return h;
}

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool tr_clipwatch_first_file(const uint8_t *data, size_t len, char *out, size_t cap) {
    if (!data || !out || cap < 2) return false;
    size_t i = 0;
    while (i < len) {
        size_t e = i;
        while (e < len && data[e] != '\n' && data[e] != '\r') e++;
        const char *line = (const char *)data + i;
        size_t n = e - i;
        i = e;
        while (i < len && (data[i] == '\n' || data[i] == '\r')) i++;
        if (n == 0 || line[0] == '#') continue;
        const char *rest = NULL;
        if (n > 7 && strncmp(line, "file://", 7) == 0) {
            if (line[7] == '/') rest = line + 7;
            else if (n > 16 && strncmp(line + 7, "localhost/", 10) == 0) rest = line + 16;
        }
        if (!rest) continue;
        size_t rn = n - (size_t)(rest - line), o = 0;
        bool ok = true;
        for (size_t k = 0; k < rn && ok; k++) {
            int c = (unsigned char)rest[k];
            if (c == '%') {
                int h = k + 2 < rn ? hexval(rest[k + 1]) : -1;
                int l = k + 2 < rn ? hexval(rest[k + 2]) : -1;
                if (h < 0 || l < 0) { ok = false; break; }
                c = h * 16 + l;
                k += 2;
            }
            if (c == 0 || o + 1 >= cap) { ok = false; break; }
            out[o++] = (char)c;
        }
        if (!ok || o == 0 || out[0] != '/') continue;
        out[o] = '\0';
        return true;
    }
    out[0] = '\0';
    return false;
}

#define TR_DL_SLOTS 8
typedef struct {
    char token[33];
    char path[4096];
    char name[256];
} dl_entry_t;
static pthread_mutex_t g_dl_mu = PTHREAD_MUTEX_INITIALIZER;
static dl_entry_t g_dl[TR_DL_SLOTS];
static unsigned g_dl_next;

static bool ct_eq(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    unsigned char d = (unsigned char)(la != lb);
    for (size_t i = 0; i < la && i < lb; i++) d |= (unsigned char)(a[i] ^ b[i]);
    return d == 0;
}

bool tr_clipwatch_register_download(const char *path, char *token_out, size_t cap) {
    uint8_t rnd[16];
    if (getrandom(rnd, sizeof(rnd), 0) != (ssize_t)sizeof(rnd) || cap < 33) return false;
    for (int i = 0; i < 16; i++) snprintf(token_out + i * 2, 3, "%02x", rnd[i]);
    const char *slash = strrchr(path, '/');
    pthread_mutex_lock(&g_dl_mu);
    dl_entry_t *e = &g_dl[g_dl_next++ % TR_DL_SLOTS];
    snprintf(e->token, sizeof(e->token), "%s", token_out);
    snprintf(e->path, sizeof(e->path), "%s", path);
    snprintf(e->name, sizeof(e->name), "%s", slash ? slash + 1 : path);
    pthread_mutex_unlock(&g_dl_mu);
    return true;
}

bool tr_clipwatch_lookup_download(const char *token, char *path, size_t path_cap,
                                  char *name, size_t name_cap) {
    if (!token || strlen(token) != 32) return false;
    bool found = false;
    pthread_mutex_lock(&g_dl_mu);
    for (int i = 0; i < TR_DL_SLOTS; i++) {
        if (g_dl[i].token[0] && ct_eq(g_dl[i].token, token)) {
            snprintf(path, path_cap, "%s", g_dl[i].path);
            snprintf(name, name_cap, "%s", g_dl[i].name);
            found = true;
        }
    }
    pthread_mutex_unlock(&g_dl_mu);
    struct stat st;
    return found && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}


#define TR_HOSTW_SLOTS 4
static pthread_mutex_t g_hw_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_hw[TR_HOSTW_SLOTS];
static bool g_hw_used[TR_HOSTW_SLOTS];
static unsigned g_hw_next;

void tr_clipwatch_note_host_write(const uint8_t *data, size_t len) {
    uint64_t h = tr_clipwatch_hash("", data, len);
    pthread_mutex_lock(&g_hw_mu);
    unsigned i = g_hw_next++ % TR_HOSTW_SLOTS;
    g_hw[i] = h;
    g_hw_used[i] = true;
    pthread_mutex_unlock(&g_hw_mu);
}

bool tr_clipwatch_is_host_write(const uint8_t *data, size_t len) {
    uint64_t h = tr_clipwatch_hash("", data, len);
    bool hit = false;
    pthread_mutex_lock(&g_hw_mu);
    for (int i = 0; i < TR_HOSTW_SLOTS; i++) hit |= g_hw_used[i] && g_hw[i] == h;
    pthread_mutex_unlock(&g_hw_mu);
    return hit;
}
