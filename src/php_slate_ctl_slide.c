/*
   +----------------------------------------------------------------------+
   | php-baremetal: ext-slate                                             |
   +----------------------------------------------------------------------+
   | Copyright (c) 2026 Gianfrancesco Aurecchia                           |
   +----------------------------------------------------------------------+
   | This source file is subject to the MIT license, that is bundled with |
   | this package in the file LICENSE.                                    |
   +----------------------------------------------------------------------+
   | Authors: Gianfrancesco Aurecchia <gianfri@php-baremetal.com>         |
   +----------------------------------------------------------------------+
*/

/*
 * SlideButton (a Control, php_slate_control.c): slide the knob to the end to confirm. w x SLATE_CTL_SLIDE_H, the knob
 * SLATE_CTL_SLIDE_KNOB with a margin of SLATE_CTL_SLIDE_MARGIN; its left edge knob_x runs from the margin to
 * slate_ctl_slide_max(w). Its parts, bottom to top:
 *   - track: a ROUNDRECT w x 64, radius 32, accent at 8 % laid over bg (slate_ctl_over), a border of 1 in accent at
 *     40 %;
 *   - fill: a ROUNDRECT from 0 to knob_x + knob + margin, the same height and radius, accent at 25 %;
 *   - lab: a GROUP at x margin + knob, clipped to the space right of the knob (w - 60 x 64), flat (scene.h: its
 *     elements are drawn with its opacity, not composed apart), its OPACITY 1 - progress while dragged. It holds:
 *       - band (with the gradients built only): a ROUNDRECT 60 x 64, a horizontal gradient accent 0 % -> 25 % -> 0 %,
 *         under the label (the prototype's CSS shimmer);
 *       - text: the TEXT $label in the theme's font and accent;
 *       - arrows: a GROUP holding the two chevrons ">>" of an 18 px icon (2 LINEs each, width 1.8, round caps, accent);
 *         the label, a gap of 6 and the 18 px box are centred together in the track right of LAB_PAD (40);
 *   - knob: a GROUP at x knob_x holding the CIRCLE (28, 32) r 28 in accent, with a glow accent at 45 % (shadow 0, 0,
 *     blur 18 px, with the shadows built only), and a chevron in bg at its centre (2 LINEs).
 * $hint: two internal tweens repeat -1: the arrows X +8 and OPACITY .5 -> 1 in SLATE_CTL_SLIDE_ARROW_MS / 2 (InOutQuad,
 * yoyo: CSS nudge, every 1.4 s); the band X from BAND_FROM to BAND_TO (track x -72 -> 192: it rises from under the
 * knob and fades out about halfway, CSS shimmer; on a short track it stops R px before the rounded end) in SLATE_CTL_SLIDE_SHINE_MS (InOutQuad). They pause while the control is
 * hidden (the engine's rule for every tween) and are stopped while the knob runs to the end and while $done (nothing
 * moves on a still screen); $hint false: arrows and band hidden, tweens stopped.
 * The touch: a Press anywhere never moves the knob (a safety control: no jump): grab = lx - knob_x, so the knob follows
 * the finger relatively and confirming takes the finger across the knob's whole run; Move: knob_x =
 * slate_ctl_slide_knob_x(lx - grab, w), the fill and the label's opacity follow (SETs, no tween); Release (the knob
 * where the last Move left it; the Release's point moves nothing) done (slate_ctl_slide_done): knob and fill to the
 * end in SLATE_CTL_SLIDE_END_MS (OutCubic), the label to 0, an internal tween whose end is waited for (sl_ctl_wait);
 * at its end $done = true, onConfirm(), then the callback of confirmed() (cb2). Otherwise, and on Cancel (a hand-off to
 * a Scroll past 8 px, $enabled false, a show()...): back to the margin in SLATE_CTL_SLIDE_BACK_MS (OutBack), the label
 * to 1, no notification. While it runs to the end and while $done it takes no touch; reset(): back in
 * SLATE_CTL_SLIDE_BACK_MS (OutCubic), $done = false, no notification, the hint again.
 */
#include <math.h>
#include <string.h>

#include "php.h"
#include "zend_closures.h"
#include "zend_exceptions.h"

#include "controls.h"
#include "php_slate.h"
#include "raster.h"

#if SLATE_HAS_CONTROLS

static zend_class_entry *sl_slide_ce;
static uint32_t s_off_label, s_off_hint, s_off_done;
static zend_string *s_x_name, *s_y_name;

#define LAB_X (SLATE_CTL_SLIDE_MARGIN + SLATE_CTL_SLIDE_KNOB)   /* the label's space starts right of the knob */
#define LAB_PAD 40     /* the label and its arrows are centred in the track right of this (CSS padding-left) */
#define ARROW_GAP 6    /* between the label and the arrows' box */
#define ARROW_BOX 18   /* the arrows' box (an 18 px icon), the chevrons from 4.5 to 14.25 in it */
#define BAND_W 60
#define R ((float)SLATE_CTL_SLIDE_H / 2)
/* the band's path in the label's space: from 1.2 band widths left of the track's start to 3.2 to its right (CSS
   shimmer: translateX -120 % -> 320 % of the band), so it rises from under the knob and fades out about halfway */
#define BAND_FROM (-1.2f * BAND_W - LAB_X)
#define BAND_TO_SHIMMER (3.2f * BAND_W - LAB_X)
/* on a short track the band stops with its right edge R px before the end: the label's clip is a rectangle, and
   past that the band would paint over the track's rounded end */
#define BAND_TO(w) fminf(BAND_TO_SHIMMER, (float)((w) - LAB_X - SLATE_CTL_SLIDE_H / 2 - BAND_W))

typedef struct {
    int w;
    int track, fill, lab, text, band, arrows, knob, circle;   /* part indexes (band -1: no gradients) */
    double kx;          /* the knob's left edge (where its tweens end) */
    float grab;         /* the finger's x on the knob */
    bool active;        /* a Press seen, not ended */
    bool ending;        /* the knob runs to the end (its tween waited for) */
    uint32_t tw[3];     /* the knob's, the fill's, the label's running tweens (0: none) */
    uint32_t twait;     /* the knob's tween to the end, waited for */
    uint32_t hint[2];   /* the arrows', the band's (0: none) */
    struct {
        float kx, fw, op, tx, ty, ax;
    } s;                /* what was sent */
} slide_t;

static slide_t *st_of(sl_obj_t *o)
{
    return o->ctl ? (slide_t *)o->ctl->st : NULL;
}

static bool done_of(sl_obj_t *o)
{
    return Z_TYPE_P(OBJ_PROP(&o->std, s_off_done)) == IS_TRUE;
}

static void set_done(sl_obj_t *o, bool on)
{
    ZVAL_BOOL(OBJ_PROP(&o->std, s_off_done), on);
}

static bool set_num(sl_obj_t *o, int part, slate_prop_t prop, float *sent, float v, bool all)
{
    if (!all && *sent == v) {
        return true;
    }
    *sent = v;
    return sl_part_set(o, part, prop, slate_v_num(v));
}

/* The knob, the fill and the label's opacity at s->kx, at once (SETs). all: everything. */
static bool place_knob(sl_obj_t *o, bool all)
{
    slide_t *s = st_of(o);
    float kx = (float)s->kx;
    float op = (float)(1.0 - slate_ctl_slide_progress(s->kx, s->w));
    return set_num(o, s->knob, SLATE_PROP_X, &s->s.kx, kx, all)
           && set_num(o, s->fill, SLATE_PROP_W, &s->s.fw, kx + LAB_X, all)
           && set_num(o, s->lab, SLATE_PROP_OPACITY, &s->s.op, op, all);
}

/* The label's text placed (centred in the space right of the knob) and, all or text, sent. */
static bool place_text(sl_obj_t *o, bool all, bool text)
{
    slide_t *s = st_of(o);
    sl_theme_t *th = sl_ctl_theme(o);
    zval *lz = OBJ_PROP(&o->std, s_off_label);
    const char *str = Z_TYPE_P(lz) == IS_STRING ? Z_STRVAL_P(lz) : "";
    int tw = 0, lh = 0;
    if (th && th->font) {
        slate_rect_t r = slate_text_bbox(0, 0, str, th->font, SLATE_ALIGN_LEFT, 0);
        tw = r.x1 - r.x0;
        lh = slate_text_bbox(0, 0, " ", th->font, SLATE_ALIGN_LEFT, 0).y1;
    }
    if ((all || text) && !sl_part_set(o, s->text, SLATE_PROP_TEXT, slate_v_text(str))) {
        return false;
    }
    /* the label, a gap and the arrows' box, centred together in the track right of LAB_PAD (label space) */
    float ux = (float)(LAB_PAD + (s->w - LAB_PAD - (tw + ARROW_GAP + ARROW_BOX)) / 2 - LAB_X);
    return set_num(o, s->text, SLATE_PROP_X, &s->s.tx, ux, all)
           && set_num(o, s->text, SLATE_PROP_Y, &s->s.ty, (float)((SLATE_CTL_SLIDE_H - lh) / 2), all)
           && set_num(o, s->arrows, SLATE_PROP_X, &s->s.ax, ux + (float)(tw + ARROW_GAP), all);
}

/* ---- the hint ---- */

static bool hint_stop(slide_t *s)
{
    bool ok = true;
    for (int i = 0; i < 2; i++) {
        if (s->hint[i]) {
            ok = sl_part_tween_stop(s->hint[i], false) && ok;
            s->hint[i] = 0;
        }
    }
    return ok;
}

/* The arrows and the band shown and moving when $hint (and the knob is at rest, not done), else hidden and still. */
static bool hint_apply(sl_obj_t *o)
{
    slide_t *s = st_of(o);
    bool on = Z_TYPE_P(OBJ_PROP(&o->std, s_off_hint)) == IS_TRUE;
    if (!hint_stop(s) || !sl_part_set(o, s->arrows, SLATE_PROP_VISIBLE, slate_v_bool(on))
        || (s->band >= 0 && !sl_part_set(o, s->band, SLATE_PROP_VISIBLE, slate_v_bool(on)))) {
        return false;
    }
    if (!on || s->ending || done_of(o)) {
        return true;
    }
    /* from the start of their paths: a stopped tween left them where it was. The arrows (CSS nudge): 8 px right and
       from .5 to full opacity, and back, ease in-out, every 1.4 s */
    slate_tween_prop_t ap[2] = {
        { .prop = SLATE_PROP_X, .type = SLATE_VAL_NUM, .to.num = s->s.ax + SLATE_CTL_SLIDE_ARROW_PX },
        { .prop = SLATE_PROP_OPACITY, .type = SLATE_VAL_NUM, .to.num = 1.0f },
    };
    if (!sl_part_set(o, s->arrows, SLATE_PROP_X, slate_v_num(s->s.ax))
        || !sl_part_set(o, s->arrows, SLATE_PROP_OPACITY, slate_v_num(0.5f))
        || !sl_part_tween_yoyo(o, s->arrows, ap, 2, SLATE_CTL_SLIDE_ARROW_MS / 2, SLATE_EASE_IN_OUT_QUAD, -1,
                               &s->hint[0])) {
        return false;
    }
    if (s->band >= 0) {   /* the shine (CSS shimmer): ease in-out, every 2.6 s, under the label */
        slate_tween_prop_t bp = { .prop = SLATE_PROP_X, .type = SLATE_VAL_NUM, .to.num = BAND_TO(s->w) };
        if (!sl_part_set(o, s->band, SLATE_PROP_X, slate_v_num(BAND_FROM))
            || !sl_part_tween(o, s->band, &bp, 1, SLATE_CTL_SLIDE_SHINE_MS, 0, SLATE_EASE_IN_OUT_QUAD, -1, 0, false,
                              &s->hint[1])) {
            return false;
        }
    }
    return true;
}

/* ---- the knob's runs ---- */

static bool runs_stop(slide_t *s, bool to_end)
{
    bool ok = true;
    for (int i = 0; i < 3; i++) {
        if (s->tw[i]) {
            ok = sl_part_tween_stop(s->tw[i], to_end) && ok;
            s->tw[i] = 0;
        }
    }
    if (s->twait) {
        sl_ctl_unwait(s->twait);
        s->twait = 0;
    }
    return ok;
}

/* The knob, the fill and the label's opacity to s->kx in ms (cb: the knob's end is wanted). The values sent are those
   it ends with. */
static bool run_to(sl_obj_t *o, int ms, slate_ease_t ease, bool cb)
{
    slide_t *s = st_of(o);
    float kx = (float)s->kx, op = (float)(1.0 - slate_ctl_slide_progress(s->kx, s->w));
    slate_tween_prop_t pk = { .prop = SLATE_PROP_X, .type = SLATE_VAL_NUM, .to.num = kx };
    slate_tween_prop_t pf = { .prop = SLATE_PROP_W, .type = SLATE_VAL_NUM, .to.num = kx + LAB_X };
    slate_tween_prop_t pl = { .prop = SLATE_PROP_OPACITY, .type = SLATE_VAL_NUM, .to.num = op };
    s->s.kx = kx;
    s->s.fw = kx + LAB_X;
    s->s.op = op;
    return sl_part_tween(o, s->knob, &pk, 1, ms, 0, ease, 0, 0, cb, &s->tw[0])
           && sl_part_tween(o, s->fill, &pf, 1, ms, 0, ease, 0, 0, false, &s->tw[1])
           && sl_part_tween(o, s->lab, &pl, 1, ms, 0, ease, 0, 0, false, &s->tw[2]);
}

/* Back to the margin (ease: OutBack, the spring; OutCubic, reset()), no notification. */
static bool run_back(sl_obj_t *o, slate_ease_t ease)
{
    slide_t *s = st_of(o);
    s->kx = SLATE_CTL_SLIDE_MARGIN;
    return runs_stop(s, false) && run_to(o, SLATE_CTL_SLIDE_BACK_MS, ease, false);
}

/* The end of the run to the end (sl_ctl_due_run), or the Slate stopped (stopped: no PHP call). */
static void end_done(zend_object *obj, uint32_t id, bool stopped)
{
    sl_obj_t *o = sl_obj(obj);
    slide_t *s = st_of(o);
    if (!s || s->twait != id) {
        return;
    }
    s->twait = 0;
    s->tw[0] = s->tw[1] = s->tw[2] = 0;
    s->ending = false;
    if (stopped) {
        s->kx = SLATE_CTL_SLIDE_MARGIN;   /* not confirmed: the next Slate shows it at rest */
        return;
    }
    set_done(o, true);
    GC_ADDREF(obj);
    zend_function *fn = zend_hash_str_find_ptr(&obj->ce->function_table, "onconfirm", sizeof("onconfirm") - 1);
    if (fn && !(fn->type == ZEND_INTERNAL_FUNCTION && fn->common.scope == sl_slide_ce)) {
        zend_call_known_instance_method_with_0_params(fn, obj, NULL);
    }
    if (!EG(exception) && o->ctl && Z_TYPE(o->ctl->cb2) == IS_OBJECT) {
        zval cb, rv;
        ZVAL_COPY(&cb, &o->ctl->cb2);   /* kept alive through the call (confirmed(null) inside it) */
        ZVAL_UNDEF(&rv);
        call_user_function(NULL, NULL, &cb, &rv, 0, NULL);
        zval_ptr_dtor(&rv);
        zval_ptr_dtor(&cb);
    }
    OBJ_RELEASE(obj);
}

/* Released past the threshold: to the end, its end waited for. false with an exception. */
static bool run_end(sl_obj_t *o)
{
    slide_t *s = st_of(o);
    if (!runs_stop(s, false) || !hint_stop(s)) {
        return false;
    }
    if (!sl_realized(o) || !sl_ctl_due_ready()) {
        /* its end cannot be waited for (not drawn, or no memory for the lock: that exception stays): not confirmed,
           back at rest */
        bool ok = run_back(o, SLATE_EASE_OUT_BACK) && hint_apply(o);
        return ok && !EG(exception);
    }
    s->kx = slate_ctl_slide_max(s->w);
    if (!run_to(o, SLATE_CTL_SLIDE_END_MS, SLATE_EASE_OUT_CUBIC, true)) {
        return false;
    }
    if (s->tw[0]) {
        s->ending = true;
        s->twait = s->tw[0];
        sl_ctl_wait(s->twait, &o->std, end_done, SLATE_CTL_SLIDE_END_MS);   /* cannot fail: sl_ctl_due_ready() above */
    }
    return true;
}

/* ---- ops ---- */

static bool slide_realize(sl_obj_t *o)
{
    slide_t *s = st_of(o);
    sl_theme_t *th = sl_ctl_theme(o);
    if (!s || !th) {
        return true;
    }
    /* no tween of a previous engine runs here */
    s->tw[0] = s->tw[1] = s->tw[2] = s->twait = s->hint[0] = s->hint[1] = 0;
    s->ending = s->active = false;
    s->kx = done_of(o) ? slate_ctl_slide_max(s->w) : SLATE_CTL_SLIDE_MARGIN;
    const uint32_t *c = th->c;
    uint32_t accent = sl_rgb(c[SL_T_ACCENT]);
    float w = (float)s->w, h = SLATE_CTL_SLIDE_H;
    if (!sl_part_set(o, s->track, SLATE_PROP_W, slate_v_num(w)) || !sl_part_set(o, s->track, SLATE_PROP_H, slate_v_num(h))
        || !sl_part_set(o, s->track, SLATE_PROP_RADIUS, slate_v_num(R))
        || !sl_part_set(o, s->track, SLATE_PROP_FILL,
                        slate_v_color(slate_ctl_over(slate_ctl_alpha(c[SL_T_ACCENT], 8), sl_rgb(c[SL_T_BG]))))
        || !sl_part_set(o, s->track, SLATE_PROP_BORDER, slate_v_num(1))
        || !sl_part_set(o, s->track, SLATE_PROP_BORDER_COLOR, slate_v_color(slate_ctl_alpha(c[SL_T_ACCENT], 40)))
        || !sl_part_set(o, s->fill, SLATE_PROP_H, slate_v_num(h))
        || !sl_part_set(o, s->fill, SLATE_PROP_RADIUS, slate_v_num(R))
        || !sl_part_set(o, s->fill, SLATE_PROP_FILL, slate_v_color(slate_ctl_alpha(c[SL_T_ACCENT], 25)))
        || !sl_part_set(o, s->lab, SLATE_PROP_X, slate_v_num(LAB_X))
        || !sl_part_set(o, s->lab, SLATE_PROP_W, slate_v_num(w - LAB_X))
        || !sl_part_set(o, s->lab, SLATE_PROP_H, slate_v_num(h))
        || !sl_part_set(o, s->lab, SLATE_PROP_CLIP, slate_v_bool(true))
        || !sl_part_set(o, s->lab, SLATE_PROP_FLAT, slate_v_bool(true))
        || !sl_part_set(o, s->text, SLATE_PROP_FONT, slate_v_font(th->font))
        || !sl_part_set(o, s->text, SLATE_PROP_COLOR, slate_v_color(accent)) || !place_text(o, true, true)
        || !sl_part_set(o, s->arrows, SLATE_PROP_Y, slate_v_num(R))) {
        return false;
    }
    if (s->band >= 0) {
        static const float at[3] = { 0, 0.5f, 1 };
        static const int pct[3] = { 0, 25, 0 };
        slate_stop_t stops[3];
        for (int i = 0; i < 3; i++) {
            stops[i] = (slate_stop_t){ .argb = slate_ctl_alpha(c[SL_T_ACCENT], pct[i]), .at = at[i] };
        }
        slate_paint_grad_t grad = { .stops = stops, .ns = 3, .radial = false, .angle = 0 };
        slate_paint_t paint = { .argb = 0, .grad = &grad };
        if (!sl_part_set(o, s->band, SLATE_PROP_W, slate_v_num(BAND_W))
            || !sl_part_set(o, s->band, SLATE_PROP_H, slate_v_num(h))
            || !sl_part_set(o, s->band, SLATE_PROP_FILL, slate_v_paint(paint))
            || !sl_part_set(o, s->band, SLATE_PROP_X, slate_v_num(BAND_FROM))) {
            return false;
        }
    }
    /* the arrows ">>" (in their group, centred on y 0) and the knob's chevron (centred on the knob) */
    int a0 = s->arrows + 1, k0 = s->circle + 1;
    /* the icon's two chevrons (M6 6l6 6-6 6 M13 6l6 6-6 6 of a 24 box, drawn at 18): from x 4.5 of the box */
    static const float arrow[4][4] = { { 4.5f, -4.5f, 9, 0 }, { 9, 0, 4.5f, 4.5f },
                                       { 9.75f, -4.5f, 14.25f, 0 }, { 14.25f, 0, 9.75f, 4.5f } };
    static const float chev[2][4] = { { 26, 26, 31, 32 }, { 31, 32, 26, 38 } };
    for (int i = 0; i < 6; i++) {
        int part = i < 4 ? a0 + i : k0 + i - 4;
        const float *p = i < 4 ? arrow[i] : chev[i - 4];
        uint32_t col = i < 4 ? accent : sl_rgb(c[SL_T_BG]);
        if (!sl_part_set(o, part, SLATE_PROP_X, slate_v_num(p[0])) || !sl_part_set(o, part, SLATE_PROP_Y, slate_v_num(p[1]))
            || !sl_part_set(o, part, SLATE_PROP_X1, slate_v_num(p[2]))
            || !sl_part_set(o, part, SLATE_PROP_Y1, slate_v_num(p[3]))
            || !sl_part_set(o, part, SLATE_PROP_WIDTH, slate_v_num(i < 4 ? 1.8f : 2))
            || !sl_part_set(o, part, SLATE_PROP_CAPS, slate_v_enum(SLATE_CAPS_ROUND))
            || !sl_part_set(o, part, SLATE_PROP_COLOR, slate_v_color(col))) {
            return false;
        }
    }
    if (!sl_part_set(o, s->circle, SLATE_PROP_X, slate_v_num(SLATE_CTL_SLIDE_KNOB / 2))
        || !sl_part_set(o, s->circle, SLATE_PROP_Y, slate_v_num(R))
        || !sl_part_set(o, s->circle, SLATE_PROP_R, slate_v_num(SLATE_CTL_SLIDE_KNOB / 2))
        || !sl_part_set(o, s->circle, SLATE_PROP_FILL, slate_v_color(accent))) {
        return false;
    }
#if SLATE_HAS_SHADOWS
    if (!sl_part_set(o, s->circle, SLATE_PROP_SHADOW,
                     slate_v_shadow(0, 0, sl_blur_radius(18), slate_ctl_alpha(c[SL_T_ACCENT], 45)))) {
        return false;
    }
#endif
    return place_knob(o, true) && hint_apply(o);
}

static bool slide_touch(sl_obj_t *o, int kind, const sl_touch_t *p, int lx, int ly)
{
    (void)p;
    (void)ly;
    slide_t *s = st_of(o);
    if (!s) {
        return true;
    }
    switch (kind) {
    case SL_TOUCH_PRESS:
        if (s->ending || done_of(o)) {
            return true;   /* no touch until reset() */
        }
        sl_anim_flush();
        /* a spring under way ends where it goes (the margin, s->kx) */
        if (!runs_stop(s, true)) {
            return false;
        }
        s->active = true;
        /* the knob never jumps: it follows the finger relatively, from wherever the press is (a safety control:
           confirming takes the finger across the knob's whole run) */
        s->grab = (float)(lx - s->kx);
        return true;
    case SL_TOUCH_MOVE:
        if (!s->active) {
            return true;
        }
        sl_anim_flush();
        s->kx = slate_ctl_slide_knob_x(lx - s->grab, s->w);
        return place_knob(o, false);
    case SL_TOUCH_RELEASE:
        if (!s->active) {
            return true;
        }
        /* the knob where the last Move left it (the Release's point moves nothing) */
        sl_anim_flush();
        s->active = false;
        return slate_ctl_slide_done(slate_ctl_slide_progress(s->kx, s->w)) ? run_end(o)
                                                                             : run_back(o, SLATE_EASE_OUT_BACK);
    case SL_TOUCH_CANCEL:
        if (!s->active) {
            return true;
        }
        sl_anim_flush();
        s->active = false;
        return run_back(o, SLATE_EASE_OUT_BACK);
    default:
        return true;
    }
}

static bool slide_write(sl_obj_t *o, const char *name, zval *slot, zval *old)
{
    if (zend_is_identical(old, slot) || !st_of(o)) {
        return true;
    }
    if (strcmp(name, "label") == 0) {
        slide_t *s = st_of(o);
        float ax = s->s.ax;
        if (!place_text(o, false, true)) {
            return false;
        }
        /* the arrows follow the label: their X SET stopped the nudge, started again from there */
        return s->s.ax == ax || hint_apply(o);
    }
    return hint_apply(o);   /* $hint */
}

static const sl_ctl_ops_t slide_ops = {
    .realize = slide_realize,
    .touch = slide_touch,
    .write = slide_write,
};

/* ---- the class ---- */

PHP_METHOD(SlateSlideButton, __construct)
{
    zval *x, *y;
    zend_long w;
    zend_string *label;
    bool hint = true;
    ZEND_PARSE_PARAMETERS_START(4, 5)
        Z_PARAM_NUMBER(x)
        Z_PARAM_NUMBER(y)
        Z_PARAM_LONG(w)
        Z_PARAM_STR(label)
        Z_PARAM_OPTIONAL
        Z_PARAM_BOOL(hint)
    ZEND_PARSE_PARAMETERS_END();
    zend_object *obj = Z_OBJ_P(ZEND_THIS);
    sl_obj_t *o = sl_obj(obj);
    const char *cls = ZSTR_VAL(obj->ce->name);
    if (!sl_ctl_need_slate(o)) {
        RETURN_THROWS();
    }
    if (!o->ctl || o->ctl->st) {
        zend_throw_error(NULL, "%s is already constructed", cls);
        RETURN_THROWS();
    }
    if (w < SLATE_CTL_SLIDE_MIN_W) {
        zend_value_error("%s::$w must be at least %d", cls, SLATE_CTL_SLIDE_MIN_W);
        RETURN_THROWS();
    }
    if (w > 32767) {
        zend_value_error("%s::$w must be at most 32767", cls);
        RETURN_THROWS();
    }
    obj->handlers->write_property(obj, s_x_name, x, NULL);
    if (!EG(exception)) {
        obj->handlers->write_property(obj, s_y_name, y, NULL);
    }
    if (EG(exception)) {
        RETURN_THROWS();
    }
    zval *slot = OBJ_PROP(obj, s_off_label);
    zval_ptr_dtor(slot);
    ZVAL_STR_COPY(slot, label);
    ZVAL_BOOL(OBJ_PROP(obj, s_off_hint), hint);
    set_done(o, false);
    slide_t *s = ecalloc(1, sizeof *s);
    s->w = (int)w;
    s->kx = SLATE_CTL_SLIDE_MARGIN;
    s->band = -1;
    o->ctl->st = s;
    s->track = sl_part_add(o, SLATE_EL_ROUNDRECT, -1);
    s->fill = sl_part_add(o, SLATE_EL_ROUNDRECT, -1);
    s->lab = sl_part_add(o, SLATE_EL_GROUP, -1);
#if SLATE_HAS_GRADIENTS
    s->band = sl_part_add(o, SLATE_EL_ROUNDRECT, s->lab);   /* under the label, as the CSS shimmer */
#endif
    s->text = sl_part_add(o, SLATE_EL_TEXT, s->lab);
    s->arrows = sl_part_add(o, SLATE_EL_GROUP, s->lab);
    for (int i = 0; i < 4; i++) {
        sl_part_add(o, SLATE_EL_LINE, s->arrows);   /* arrows + 1 .. + 4 */
    }
    s->knob = sl_part_add(o, SLATE_EL_GROUP, -1);
    s->circle = sl_part_add(o, SLATE_EL_CIRCLE, s->knob);
    for (int i = 0; i < 2; i++) {
        sl_part_add(o, SLATE_EL_LINE, s->knob);     /* circle + 1, + 2 */
    }
    if (EG(exception)) {
        RETURN_THROWS();
    }
    /* the size laid out: $w and $h (sl_realize sends them as the group's) */
    o->ctl->w = (int16_t)w;
    o->ctl->h = SLATE_CTL_SLIDE_H;
    zval *zw = sl_slot(o, "w"), *zh = sl_slot(o, "h");
    if (zw && zh) {
        zval_ptr_dtor(zw);
        ZVAL_LONG(zw, w);
        zval_ptr_dtor(zh);
        ZVAL_LONG(zh, SLATE_CTL_SLIDE_H);
    }
}

PHP_METHOD(SlateSlideButton, reset)
{
    ZEND_PARSE_PARAMETERS_NONE();
    sl_obj_t *o = sl_obj(Z_OBJ_P(ZEND_THIS));
    slide_t *s = st_of(o);
    if (!s) {
        return;
    }
    sl_anim_flush();
    s->active = false;   /* a drag under way ends here: its later Moves and Release do nothing */
    s->ending = false;
    set_done(o, false);
    if (!run_back(o, SLATE_EASE_OUT_CUBIC) || !hint_apply(o)) {
        RETURN_THROWS();
    }
}

PHP_METHOD(SlateSlideButton, onConfirm)
{
    ZEND_PARSE_PARAMETERS_NONE();
}

PHP_METHOD(SlateSlideButton, confirmed)
{
    zval *fn = NULL;
    ZEND_PARSE_PARAMETERS_START(1, 1)
        Z_PARAM_OBJECT_OF_CLASS_OR_NULL(fn, zend_ce_closure)
    ZEND_PARSE_PARAMETERS_END();
    sl_obj_t *o = sl_obj(Z_OBJ_P(ZEND_THIS));
    if (o->ctl) {
        zval old;
        ZVAL_COPY_VALUE(&old, &o->ctl->cb2);
        if (fn) {
            ZVAL_COPY(&o->ctl->cb2, fn);
        } else {
            ZVAL_UNDEF(&o->ctl->cb2);
        }
        zval_ptr_dtor(&old);   /* after: it may be running */
    }
    RETURN_OBJ_COPY(&o->std);
}

ZEND_BEGIN_ARG_INFO_EX(arginfo_slide_ctor, 0, 0, 4)
    ZEND_ARG_TYPE_MASK(0, x, MAY_BE_LONG | MAY_BE_DOUBLE, NULL)
    ZEND_ARG_TYPE_MASK(0, y, MAY_BE_LONG | MAY_BE_DOUBLE, NULL)
    ZEND_ARG_TYPE_INFO(0, w, IS_LONG, 0)
    ZEND_ARG_TYPE_INFO(0, label, IS_STRING, 0)
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, hint, _IS_BOOL, 0, "true")
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_slide_void, 0, 0, IS_VOID, 0)
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_slide_confirmed, 0, 1, IS_STATIC, 0)
    ZEND_ARG_OBJ_INFO(0, fn, Closure, 1)
ZEND_END_ARG_INFO()

static const zend_function_entry slide_methods[] = {
    PHP_ME(SlateSlideButton, __construct, arginfo_slide_ctor, ZEND_ACC_PUBLIC)
    PHP_ME(SlateSlideButton, reset, arginfo_slide_void, ZEND_ACC_PUBLIC)
    PHP_ME(SlateSlideButton, onConfirm, arginfo_slide_void, ZEND_ACC_PUBLIC)
    PHP_ME(SlateSlideButton, confirmed, arginfo_slide_confirmed, ZEND_ACC_PUBLIC)
    PHP_FE_END
};

static uint32_t declare(zend_class_entry *ce, const char *name, uint32_t code, int flags)
{
    zval undef;
    ZVAL_UNDEF(&undef);
    zend_property_info *pi = zend_declare_typed_property(ce, zend_string_init_interned(name, strlen(name), 1), &undef,
                                                         ZEND_ACC_PUBLIC | flags, NULL,
                                                         (zend_type)ZEND_TYPE_INIT_CODE(code, 0, 0));
    return pi->offset;
}

void sl_slide_register(void)
{
    s_x_name = zend_string_init_interned("x", 1, 1);
    s_y_name = zend_string_init_interned("y", 1, 1);
    zend_class_entry ce;
    INIT_NS_CLASS_ENTRY(ce, "Baremetal\\Slate", "SlideButton", slide_methods);
    sl_slide_ce = zend_register_internal_class_ex(&ce, sl_control_ce);   /* not final: an app may extend it */
    sl_slide_ce->ce_flags |= ZEND_ACC_NOT_SERIALIZABLE;
    s_off_label = declare(sl_slide_ce, "label", IS_STRING, 0);
    s_off_hint = declare(sl_slide_ce, "hint", _IS_BOOL, 0);
    s_off_done = declare(sl_slide_ce, "done", _IS_BOOL, ZEND_ACC_READONLY);
    sl_ctl_class(sl_slide_ce, SL_SLIDE_BUTTON, &slide_ops);
}

#endif
