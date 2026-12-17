#include "host/tr_clipwatch.h"

#include <string.h>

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
