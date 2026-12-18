#pragma once
/*
 * Monitor layout snapshot for Mutter's DisplayConfig (GetCurrentState /
 * ApplyMonitorsConfig). Pure data + text (de)serialization; no D-Bus here,
 * so it can be unit-tested.
 *
 * Used to turn the real monitors off while a TailRemote virtual display is
 * the only output, and to put the exact previous layout back afterwards
 * (positions, scale, rotation, mode including refresh rate, primary).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TR_LAYOUT_MAX_LM   8
#define TR_LAYOUT_MAX_MON  4

typedef struct {
    char connector[64];
    char mode_id[64];
} tr_layout_mon_t;

typedef struct {
    int32_t  x, y;
    double   scale;
    uint32_t transform;
    bool     primary;
    int      n_mon;
    tr_layout_mon_t mon[TR_LAYOUT_MAX_MON];
} tr_layout_lm_t;

typedef struct {
    int            n_lm;
    tr_layout_lm_t lm[TR_LAYOUT_MAX_LM];
    bool           has_layout_mode;
    uint32_t       layout_mode;
} tr_layout_t;

/* Text form, one item per line:
 *   tailremote-layout 1
 *   layout-mode <u>                       (optional)
 *   lm <x> <y> <scale> <transform> <primary 0|1>
 *   mon <connector> <mode_id>             (belongs to the preceding lm)
 * Connector and mode ids must be non-empty and free of whitespace. */
bool tr_layout_to_text(const tr_layout_t *l, char *out, size_t cap);
bool tr_layout_from_text(const char *text, tr_layout_t *out);

/* True if any logical monitor of l contains connector. */
bool tr_layout_has_connector(const tr_layout_t *l, const char *connector);

/* Scale for a lone virtual display: want if it is supported, otherwise the
 * supported scale closest to want (1.0 if the list is empty). */
double tr_layout_pick_scale(double want, const double *supported, int n_supported);

#ifdef __cplusplus
}
#endif
