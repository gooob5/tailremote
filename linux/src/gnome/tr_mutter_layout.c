#include "tr_mutter_layout.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool token_ok(const char *s) {
    if (!s || !s[0]) return false;
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c <= 0x20 || c >= 0x7f) return false;
    }
    return true;
}

bool tr_layout_to_text(const tr_layout_t *l, char *out, size_t cap) {
    if (!l || !out || cap == 0) return false;
    size_t off = 0;
#define EMIT(...)                                                          \
    do {                                                                   \
        int n_ = snprintf(out + off, cap - off, __VA_ARGS__);              \
        if (n_ < 0 || (size_t)n_ >= cap - off) return false;               \
        off += (size_t)n_;                                                 \
    } while (0)
    EMIT("tailremote-layout 1\n");
    if (l->has_layout_mode) EMIT("layout-mode %u\n", l->layout_mode);
    if (l->n_lm <= 0 || l->n_lm > TR_LAYOUT_MAX_LM) return false;
    for (int i = 0; i < l->n_lm; i++) {
        const tr_layout_lm_t *lm = &l->lm[i];
        if (lm->n_mon <= 0 || lm->n_mon > TR_LAYOUT_MAX_MON) return false;
        if (!(lm->scale > 0) || lm->transform > 7) return false;
        EMIT("lm %d %d %.17g %u %d\n", (int)lm->x, (int)lm->y, lm->scale, lm->transform,
             lm->primary ? 1 : 0);
        for (int j = 0; j < lm->n_mon; j++) {
            if (!token_ok(lm->mon[j].connector) || !token_ok(lm->mon[j].mode_id)) return false;
            EMIT("mon %s %s\n", lm->mon[j].connector, lm->mon[j].mode_id);
        }
    }
#undef EMIT
    return true;
}

bool tr_layout_from_text(const char *text, tr_layout_t *out) {
    if (!text || !out) return false;
    memset(out, 0, sizeof(*out));
    const char *p = text;
    bool header = false;
    char line[256];
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len >= sizeof(line)) return false;
        memcpy(line, p, len);
        line[len] = '\0';
        p = nl ? nl + 1 : p + len;
        if (!line[0]) continue;

        if (!header) {
            if (strcmp(line, "tailremote-layout 1") != 0) return false;
            header = true;
            continue;
        }
        if (strncmp(line, "layout-mode ", 12) == 0) {
            unsigned u = 0;
            char extra;
            if (sscanf(line + 12, "%u %c", &u, &extra) != 1) return false;
            out->has_layout_mode = true;
            out->layout_mode = u;
        } else if (strncmp(line, "lm ", 3) == 0) {
            if (out->n_lm >= TR_LAYOUT_MAX_LM) return false;
            tr_layout_lm_t *lm = &out->lm[out->n_lm];
            int x, y, prim;
            double scale;
            unsigned tf;
            char extra;
            if (sscanf(line + 3, "%d %d %lf %u %d %c", &x, &y, &scale, &tf, &prim, &extra) != 5) return false;
            if (!(scale > 0) || !isfinite(scale) || tf > 7 || (prim != 0 && prim != 1)) return false;
            memset(lm, 0, sizeof(*lm));
            lm->x = x;
            lm->y = y;
            lm->scale = scale;
            lm->transform = tf;
            lm->primary = prim == 1;
            out->n_lm++;
        } else if (strncmp(line, "mon ", 4) == 0) {
            if (out->n_lm == 0) return false;
            tr_layout_lm_t *lm = &out->lm[out->n_lm - 1];
            if (lm->n_mon >= TR_LAYOUT_MAX_MON) return false;
            char conn[64], mode[64], extra;
            if (sscanf(line + 4, "%63s %63s %c", conn, mode, &extra) != 2) return false;
            snprintf(lm->mon[lm->n_mon].connector, sizeof(lm->mon[0].connector), "%s", conn);
            snprintf(lm->mon[lm->n_mon].mode_id, sizeof(lm->mon[0].mode_id), "%s", mode);
            lm->n_mon++;
        } else {
            return false;
        }
    }
    if (!header || out->n_lm == 0) return false;
    for (int i = 0; i < out->n_lm; i++) {
        if (out->lm[i].n_mon == 0) return false;
    }
    return true;
}

bool tr_layout_has_connector(const tr_layout_t *l, const char *connector) {
    if (!l || !connector) return false;
    for (int i = 0; i < l->n_lm; i++) {
        for (int j = 0; j < l->lm[i].n_mon; j++) {
            if (strcmp(l->lm[i].mon[j].connector, connector) == 0) return true;
        }
    }
    return false;
}

double tr_layout_pick_scale(double want, const double *supported, int n_supported) {
    if (!supported || n_supported <= 0) return 1.0;
    double best = supported[0];
    for (int i = 0; i < n_supported; i++) {
        if (fabs(supported[i] - want) < 1e-6) return supported[i];
        if (fabs(supported[i] - want) < fabs(best - want)) best = supported[i];
    }
    return best > 0 ? best : 1.0;
}
