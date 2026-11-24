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
 * Stepper (a Control, php_slate_control.c): a number changed one step at a time, in two orientations.
 *   - Horizontal: the key "-" at the left, the key "+" at the right (SLATE_CTL_STEP_KEY square), the value's text
 *     centred between them; 48 high. w 0: two keys + the wider of the formatted $min and $max + 2 paddings
 *     (slate_ctl_stepper_w), measured again when $min, $max, $step or $format change (not when the value does).
 *   - Vertical: the key "up" (w x SLATE_CTL_STEPV_KEY_H), 8 px below it the value box (w x SLATE_CTL_STEPV_BOX_H: well,
 *     a border of 1.5 in accent, the theme's radius) with the text centred, 8 px below that the key "down". w 0: 124.
 * Its parts, per key: a GROUP (FLAT, OPACITY 1, or SLATE_CTL_DISABLED when a step that way changes nothing: the key
 * takes no Press then) holding bg (a ROUNDRECT, the theme's radius, raised, a border of 1 in borderStrong, its FILL
 * eased in SLATE_CTL_PRESS_MS: the pressed look of 5b2, slate_ctl_pressed) and its glyph (LINEs of 2 px in text: "-"
 * one 16 long, "+" two, the chevrons two of round caps); then the box (Vertical) and the text (TEXT in the theme's
 * fontDisplay, else fontMono, else font; text).
 * The value's text: $format a string: slate_ctl_format in C (64 bytes); a Closure: called with the value as a float
 * (on the PHP task) when the value changes (a gesture, a repeat, the code) and, for w 0 Horizontal, with $min and
 * $max at the construction and when $min, $max, $step or $format change; its result must be a string (TypeError
 * "<C>::$format must return a string, <type> returned"); an exception from it propagates as a handler's does.
 * The touch: a Press on a key that can step: the pressed look on that key, one step at once and onChange() (at most
 * once per frame of the compositor, as the Slider: a value held back goes out at a later step after a frame, or at
 * the end), then the repeat on the controls' timer (SL_TIMER_REPEAT, slate_ctl_repeat_delay: 400 ms, then 120, then
 * 50 after 2 s), one step at each run; at a limit (without $wrap) it stops, and a value held back goes out after a
 * frame (SL_TIMER_FLUSH, 20 ms; at once when another control takes that shared slot). The text is formatted before
 * the value is stored: a format that throws changes nothing. Release, Cancel, a Move more than 8 px
 * out of the key: the repeat stops; at the Release and at a Cancel, when the value changed since the Press: a value
 * held back goes out, then onCommit() and the callback of committed() (cb2). Vertical, a Press on the box: a drag,
 * value = slate_ctl_step(v0, slate_ctl_drag_steps(y - y0, $theme->stepDragPx)) (up increases); the drag is the
 * Stepper's in a Scroll (ops->keeps: a vertical move past 8 px is not handed over; a horizontal one is). An exception
 * in a notification (or in the format) ends the gesture: no more steps, no commit. A value from the code ($value,
 * or the range moving it): the text changes at once, no notification. $value is an int when $min, $max and $step are
 * all int, a float otherwise. A $value written during a drag of the box: the drag goes on from it, at the finger's
 * last y (as the Slider's).
 */
#include <math.h>
#include <string.h>

#include "php.h"
#include "zend_closures.h"
#include "zend_enum.h"
#include "zend_exceptions.h"

#include "bm_events_hal.h"

#include "controls.h"
#include "php_slate.h"
#include "raster.h"

#if SLATE_HAS_CONTROLS

static zend_class_entry *sl_stepper_ce;
static uint32_t s_off_value, s_off_min, s_off_max, s_off_step, s_off_format, s_off_wrap, s_off_orient;
static zend_string *s_x_name, *s_y_name;

#define GAP 8                                                 /* Vertical: between a key and the box */
#define BOX_Y (SLATE_CTL_STEPV_KEY_H + GAP)
#define VERT_H (2 * SLATE_CTL_STEPV_KEY_H + SLATE_CTL_STEPV_BOX_H + 2 * GAP)
#define OUT_SLOP 8                                            /* a Move this far out of the key stops the repeat */
#define TEXT_MAX 64
#define FLUSH_MS 20                                           /* a value held back at a limit: out after a frame */

enum { K_DEC, K_INC };
#define AT_BOX (-2)

typedef struct {
    int grp, bg, l1, l2;   /* part indexes (l2 -1: none) */
} key_parts_t;

typedef struct {
    bool vertical;
    int w0;                /* the w given (0: from the content, or 124) */
    int w, h;
    key_parts_t k[2];      /* K_DEC, K_INC */
    int box, text;         /* box -1: Horizontal */
    zend_string *str;      /* the value's text */
    int tw, lh;            /* its width, the line height */
    /* the touch */
    bool active;           /* a Press seen, not ended (an exception in a notification ends it too) */
    bool drag;             /* the Press is on the box: a drag */
    bool repeating;        /* SL_TIMER_REPEAT is set for this control */
    bool flushing;         /* SL_TIMER_FLUSH is set for this control (a value held back at a limit) */
    bool lit;              /* pressed(true) */
    int8_t key;            /* the key held (K_DEC / K_INC), -1: none */
    int n;                 /* the steps of this hold */
    int64_t t0_us;         /* the Press (bm_hal_now_us) */
    int py;                /* the drag's origin y (screen): the Press's, or the last y when the code wrote $value */
    int ly;                /* the last y of the drag (screen) */
    double v0;             /* the drag's origin value: the value at the Press, or the one the code wrote since */
    double vp;             /* the value at the Press (the commit when the value differs at the end) */
    double said;           /* the value last notified */
    bool pending, framed;
    uint32_t frame;        /* stats().frames at the last notification */
    struct {
        bool valid;
        float op[2], tx;
        uint32_t fill[2];
    } s;                   /* what was sent */
} stepper_t;

static stepper_t *st_of(sl_obj_t *o)
{
    return o->ctl ? (stepper_t *)o->ctl->st : NULL;
}

/* ---- the value ---- */

/* $min, $max, $step as doubles; whether all three are int (then $value is an int). */
static bool range_of(sl_obj_t *o, double *min, double *max, double *step)
{
    zval *zmin = OBJ_PROP(&o->std, s_off_min), *zmax = OBJ_PROP(&o->std, s_off_max),
         *zstep = OBJ_PROP(&o->std, s_off_step);
    *min = zval_get_double(zmin);
    *max = zval_get_double(zmax);
    *step = zval_get_double(zstep);
    return Z_TYPE_P(zmin) == IS_LONG && Z_TYPE_P(zmax) == IS_LONG && Z_TYPE_P(zstep) == IS_LONG;
}

static double value_of(sl_obj_t *o)
{
    return zval_get_double(OBJ_PROP(&o->std, s_off_value));
}

static bool wrap_of(sl_obj_t *o)
{
    return Z_TYPE_P(OBJ_PROP(&o->std, s_off_wrap)) == IS_TRUE;
}

/* v as $value holds it: int when the range is all int. */
static void value_zval(sl_obj_t *o, double v, zval *out)
{
    double min, max, step;
    if (range_of(o, &min, &max, &step)) {
        ZVAL_LONG(out, v >= (double)ZEND_LONG_MAX ? ZEND_LONG_MAX
                       : v <= (double)ZEND_LONG_MIN ? ZEND_LONG_MIN
                                                    : (zend_long)llround(v));
    } else {
        ZVAL_DOUBLE(out, v);
    }
}

static void value_store(sl_obj_t *o, double v)
{
    zval *slot = OBJ_PROP(&o->std, s_off_value);
    zval_ptr_dtor(slot);
    value_zval(o, v, slot);
}

/* A step toward the key k changes the value (wrap: always). */
static bool key_can(sl_obj_t *o, int k)
{
    double min, max, step;
    range_of(o, &min, &max, &step);
    return slate_ctl_step_can(value_of(o), k == K_INC ? 1 : -1, min, max, step, wrap_of(o));
}

/* ---- the text ---- */

static const struct display_font_entry *font_of(sl_obj_t *o)
{
    sl_theme_t *th = sl_ctl_theme(o);
    if (!th) {
        return NULL;
    }
    return th->font_display ? th->font_display : th->font_mono ? th->font_mono : th->font;
}

static int text_w(sl_obj_t *o, zend_string *str)
{
    const struct display_font_entry *f = font_of(o);
    if (!f) {
        return 0;
    }
    slate_rect_t r = slate_text_bbox(0, 0, ZSTR_VAL(str), f, SLATE_ALIGN_LEFT, 0);
    return r.x1 - r.x0;
}

/* The text of v by $format (a new string), NULL with an exception (the callable threw, or gave no string). */
static zend_string *format_text(sl_obj_t *o, double v)
{
    zval *f = OBJ_PROP(&o->std, s_off_format);
    if (Z_TYPE_P(f) == IS_STRING) {
        char buf[TEXT_MAX];
        if (slate_ctl_format(buf, sizeof buf, Z_STRVAL_P(f), v) < 0) {
            buf[0] = '\0';
        }
        return zend_string_init(buf, strlen(buf), 0);
    }
    if (Z_TYPE_P(f) != IS_OBJECT) {
        return ZSTR_EMPTY_ALLOC();
    }
    zval fn, arg, rv;
    ZVAL_COPY(&fn, f);   /* kept alive through the call (a write of $format inside it) */
    ZVAL_DOUBLE(&arg, v);
    ZVAL_UNDEF(&rv);
    zend_string *cls = zend_string_copy(o->std.ce->name);   /* the callable may drop o: its name for the message */
    call_user_function(NULL, NULL, &fn, &rv, 1, &arg);
    zval_ptr_dtor(&fn);
    if (EG(exception)) {
        zval_ptr_dtor(&rv);
        zend_string_release(cls);
        return NULL;
    }
    if (Z_TYPE(rv) != IS_STRING) {
        zend_type_error("%s::$format must return a string, %s returned", ZSTR_VAL(cls), zend_zval_type_name(&rv));
        zval_ptr_dtor(&rv);
        zend_string_release(cls);
        return NULL;
    }
    zend_string_release(cls);
    return Z_STR(rv);   /* the reference of the return value */
}

/* ---- drawing ---- */

/* The size: ctl->w / h and the $w / $h slots (and, realized and not all, the group's W and H). */
static bool set_size(sl_obj_t *o, int w, int h, bool all)
{
    o->ctl->w = (int16_t)w;
    o->ctl->h = (int16_t)h;
    zval *zw = sl_slot(o, "w"), *zh = sl_slot(o, "h");
    if (!zw || !zh || (Z_TYPE_P(zw) == IS_LONG && Z_LVAL_P(zw) == w && Z_TYPE_P(zh) == IS_LONG && Z_LVAL_P(zh) == h)) {
        return true;
    }
    zval_ptr_dtor(zw);
    ZVAL_LONG(zw, w);
    zval_ptr_dtor(zh);
    ZVAL_LONG(zh, h);
    if (!all && sl_realized(o)) {
        slate_cmd_t cw = { .kind = SLATE_CMD_SET, .id = o->id, .prop = SLATE_PROP_W, .v = slate_v_num((float)w) };
        slate_cmd_t ch = { .kind = SLATE_CMD_SET, .id = o->id, .prop = SLATE_PROP_H, .v = slate_v_num((float)h) };
        return sl_push(&cw) && sl_push(&ch);
    }
    return true;
}

/* The key k's box in the control. */
static void key_box(const stepper_t *s, int k, int *x, int *y, int *w, int *h)
{
    if (s->vertical) {
        *x = 0;
        *y = k == K_INC ? 0 : s->h - SLATE_CTL_STEPV_KEY_H;
        *w = s->w;
        *h = SLATE_CTL_STEPV_KEY_H;
    } else {
        *x = k == K_INC ? s->w - SLATE_CTL_STEP_KEY : 0;
        *y = 0;
        *w = *h = SLATE_CTL_STEP_KEY;
    }
}

static bool set_line(sl_obj_t *o, int part, float x, float y, float x1, float y1, uint32_t color, bool round)
{
    return sl_part_set(o, part, SLATE_PROP_X, slate_v_num(x)) && sl_part_set(o, part, SLATE_PROP_Y, slate_v_num(y))
           && sl_part_set(o, part, SLATE_PROP_X1, slate_v_num(x1))
           && sl_part_set(o, part, SLATE_PROP_Y1, slate_v_num(y1))
           && sl_part_set(o, part, SLATE_PROP_WIDTH, slate_v_num(2))
           && (!round || sl_part_set(o, part, SLATE_PROP_CAPS, slate_v_enum(SLATE_CAPS_ROUND)))
           && sl_part_set(o, part, SLATE_PROP_COLOR, slate_v_color(color));
}

/* Everything that depends on the layout and the theme (the realization, and a new w). */
static bool draw_static(sl_obj_t *o)
{
    stepper_t *s = st_of(o);
    sl_theme_t *th = sl_ctl_theme(o);
    if (!s || !th) {
        return true;
    }
    const uint32_t *c = th->c;
    uint32_t text = sl_rgb(c[SL_T_TEXT]);
    float r = (float)th->radius;
    for (int k = 0; k < 2; k++) {
        int x, y, w, h;
        key_box(s, k, &x, &y, &w, &h);
        const key_parts_t *kp = &s->k[k];
        if (!sl_part_set(o, kp->grp, SLATE_PROP_X, slate_v_num((float)x))
            || !sl_part_set(o, kp->grp, SLATE_PROP_Y, slate_v_num((float)y))
            || !sl_part_set(o, kp->grp, SLATE_PROP_W, slate_v_num((float)w))
            || !sl_part_set(o, kp->grp, SLATE_PROP_H, slate_v_num((float)h))
            || !sl_part_set(o, kp->grp, SLATE_PROP_FLAT, slate_v_bool(true))
            || !sl_part_set(o, kp->bg, SLATE_PROP_W, slate_v_num((float)w))
            || !sl_part_set(o, kp->bg, SLATE_PROP_H, slate_v_num((float)h))
            || !sl_part_set(o, kp->bg, SLATE_PROP_RADIUS, slate_v_num(r))
            || !sl_part_set(o, kp->bg, SLATE_PROP_BORDER, slate_v_num(1))
            || !sl_part_set(o, kp->bg, SLATE_PROP_BORDER_COLOR, slate_v_color(sl_rgb(c[SL_T_BORDER_STRONG])))) {
            return false;
        }
        float cx = (float)w / 2, cy = (float)h / 2;
        bool ok;
        if (!s->vertical) {
            /* "-" and "+": 16 long */
            ok = set_line(o, kp->l1, cx - 8, cy, cx + 8, cy, text, false)
                 && (kp->l2 < 0 || set_line(o, kp->l2, cx, cy - 8, cx, cy + 8, text, false));
        } else {
            /* the chevrons: up for K_INC, down for K_DEC */
            float tip = k == K_INC ? cy - 4 : cy + 4, foot = k == K_INC ? cy + 4 : cy - 4;
            ok = set_line(o, kp->l1, cx - 8, foot, cx, tip, text, true)
                 && set_line(o, kp->l2, cx, tip, cx + 8, foot, text, true);
        }
        if (!ok) {
            return false;
        }
    }
    if (s->box >= 0
        && (!sl_part_set(o, s->box, SLATE_PROP_Y, slate_v_num(BOX_Y))
            || !sl_part_set(o, s->box, SLATE_PROP_W, slate_v_num((float)s->w))
            || !sl_part_set(o, s->box, SLATE_PROP_H, slate_v_num(SLATE_CTL_STEPV_BOX_H))
            || !sl_part_set(o, s->box, SLATE_PROP_RADIUS, slate_v_num(r))
            || !sl_part_set(o, s->box, SLATE_PROP_FILL, slate_v_color(sl_rgb(c[SL_T_WELL])))
            || !sl_part_set(o, s->box, SLATE_PROP_BORDER, slate_v_num(1.5f))
            || !sl_part_set(o, s->box, SLATE_PROP_BORDER_COLOR, slate_v_color(sl_rgb(c[SL_T_ACCENT]))))) {
        return false;
    }
    float ty = s->vertical ? (float)(BOX_Y + (SLATE_CTL_STEPV_BOX_H - s->lh) / 2)
                           : (float)((SLATE_CTL_STEP_KEY - s->lh) / 2);
    return sl_part_set(o, s->text, SLATE_PROP_FONT, slate_v_font(font_of(o)))
           && sl_part_set(o, s->text, SLATE_PROP_COLOR, slate_v_color(text))
           && sl_part_set(o, s->text, SLATE_PROP_Y, slate_v_num(ty));
}

/* The text and its x (centred between the keys, or in the box); text: the string too. */
static bool draw_text(sl_obj_t *o, bool text, bool all)
{
    stepper_t *s = st_of(o);
    float tx = s->vertical ? (float)((s->w - s->tw) / 2)
                           : (float)(SLATE_CTL_STEP_KEY + (s->w - 2 * SLATE_CTL_STEP_KEY - s->tw) / 2);
    if ((text || all) && !sl_part_set(o, s->text, SLATE_PROP_TEXT, slate_v_text(ZSTR_VAL(s->str)))) {
        return false;
    }
    if (!all && s->s.valid && s->s.tx == tx) {
        return true;
    }
    s->s.tx = tx;
    return sl_part_set(o, s->text, SLATE_PROP_X, slate_v_num(tx));
}

/* Each key: OPACITY (it can step, or SLATE_CTL_DISABLED) and its fill (pressed while held and lit). */
static bool draw_keys(sl_obj_t *o, bool all)
{
    stepper_t *s = st_of(o);
    sl_theme_t *th = sl_ctl_theme(o);
    if (!s || !th) {
        return true;
    }
    uint32_t rest = sl_rgb(th->c[SL_T_RAISED]);
    for (int k = 0; k < 2; k++) {
        float op = key_can(o, k) ? 1.0f : SLATE_CTL_DISABLED;
        uint32_t fill = s->lit && s->key == k ? slate_ctl_pressed(rest, th->c[SL_T_TEXT]) : rest;
        if (all || !s->s.valid || s->s.op[k] != op) {
            s->s.op[k] = op;
            if (!sl_part_set(o, s->k[k].grp, SLATE_PROP_OPACITY, slate_v_num(op))) {
                return false;
            }
        }
        if (all || !s->s.valid || s->s.fill[k] != fill) {
            s->s.fill[k] = fill;
            if (!sl_part_set(o, s->k[k].bg, SLATE_PROP_FILL, slate_v_color(fill))) {
                return false;
            }
        }
    }
    return true;
}

/* Laid out again for the value v (the slot is written by the caller after: an exception leaves everything as it was):
   width (Horizontal with w 0: from the formatted $min and $max), text (text: the value's text again). */
static bool relayout(sl_obj_t *o, double v, bool width, bool text)
{
    stepper_t *s = st_of(o);
    int w = s->w;
    if (width) {
        if (s->vertical) {
            w = s->w0 ? s->w0 : SLATE_CTL_STEPV_W;
        } else if (s->w0) {
            w = s->w0;
        } else {
            double min, max, step;
            range_of(o, &min, &max, &step);
            zend_string *a = format_text(o, min);
            if (!a) {
                return false;
            }
            zend_string *b = format_text(o, max);
            if (!b) {
                zend_string_release(a);
                return false;
            }
            int wa = text_w(o, a), wb = text_w(o, b);
            zend_string_release(a);
            zend_string_release(b);
            w = slate_ctl_stepper_w(wa > wb ? wa : wb);
            w = w > 32767 ? 32767 : w;
        }
    }
    zend_string *t = NULL;
    if (text && !(t = format_text(o, v))) {
        return false;
    }
    if (t) {
        if (s->str) {
            zend_string_release(s->str);
        }
        s->str = t;
        s->tw = text_w(o, t);
    }
    int h = s->vertical ? VERT_H : SLATE_CTL_STEP_KEY;
    bool wnew = w != s->w || h != s->h;
    s->w = w;
    s->h = h;
    if (!set_size(o, w, h, false)) {
        return false;
    }
    if (wnew && sl_realized(o) && !draw_static(o)) {
        return false;
    }
    return !sl_realized(o) || draw_text(o, t != NULL, false);
}

/* ---- notifications ---- */

/* onChange() of the value when it changed since the last one and (force: the end) a frame went by since. */
static bool say(sl_obj_t *o, bool force)
{
    stepper_t *s = st_of(o);
    double v = value_of(o);
    if (v == s->said) {
        s->pending = false;
        return true;
    }
    slate_engine_stats_t st;
    st.frames = 0;
    if (sl_g.engine) {
        slate_engine_stats(sl_g.engine, &st);
    }
    if (!force && s->framed && st.frames == s->frame) {
        s->pending = true;
        return true;
    }
    s->said = v;
    s->framed = true;
    s->frame = st.frames;
    s->pending = false;
    zval zv;
    value_zval(o, v, &zv);
    return sl_ctl_notify(o, &zv);
}

static bool commit(sl_obj_t *o)
{
    zval zv;
    value_zval(o, value_of(o), &zv);
    GC_ADDREF(&o->std);   /* held through both calls: onCommit() may drop every other reference on o */
    zend_function *fn = zend_hash_str_find_ptr(&o->std.ce->function_table, "oncommit", sizeof("oncommit") - 1);
    if (fn && !(fn->type == ZEND_INTERNAL_FUNCTION && fn->common.scope == sl_stepper_ce)) {
        zend_call_known_instance_method_with_1_params(fn, &o->std, NULL, &zv);
    }
    if (!EG(exception) && o->ctl && Z_TYPE(o->ctl->cb2) == IS_OBJECT) {
        zval cb, rv;
        ZVAL_COPY(&cb, &o->ctl->cb2);   /* kept alive through the call (committed(null) inside it) */
        ZVAL_UNDEF(&rv);
        call_user_function(NULL, NULL, &cb, &rv, 1, &zv);
        zval_ptr_dtor(&rv);
        zval_ptr_dtor(&cb);
    }
    bool ok = !EG(exception);
    OBJ_RELEASE(&o->std);
    return ok;
}

/* ---- the gesture ---- */

/* The slots are shared (php_slate.h): only this Stepper's own work is cleared. */
static void repeat_stop(sl_obj_t *o, stepper_t *s)
{
    if (s->repeating) {
        s->repeating = false;
        sl_ctl_timer_clear_for(SL_TIMER_REPEAT, &o->std);
    }
}

static void flush_stop(sl_obj_t *o, stepper_t *s)
{
    if (s->flushing) {
        s->flushing = false;
        sl_ctl_timer_clear_for(SL_TIMER_FLUSH, &o->std);
    }
}

/* The gesture ends without a commit (an exception in it). */
static void gesture_drop(sl_obj_t *o)
{
    stepper_t *s = st_of(o);
    if (s) {
        repeat_stop(o, s);
        flush_stop(o, s);
        s->active = s->drag = false;
        s->pending = false;
        s->key = -1;
    }
}

/* The value v from the gesture: stored, drawn, notified. false with an exception (the gesture dropped). */
static bool gesture_value(sl_obj_t *o, double v)
{
    if (v == value_of(o)) {
        return true;
    }
    /* the text first: a format that throws leaves the value and the screen as they were */
    zend_string *t = format_text(o, v);
    if (!t) {
        gesture_drop(o);
        return false;
    }
    stepper_t *s = st_of(o);
    value_store(o, v);
    zend_string_release(s->str);
    s->str = t;
    s->tw = text_w(o, t);
    if (!draw_text(o, true, false) || !draw_keys(o, false) || !say(o, false)) {
        gesture_drop(o);
        return false;
    }
    return true;
}

static void repeat_due(zend_object *obj);

static void flush_due(zend_object *obj);

/* A value held back while no more step comes (a limit): it goes out after a frame (SL_TIMER_FLUSH, 20 ms). */
static bool flush_arm(sl_obj_t *o)
{
    stepper_t *s = st_of(o);
    if (!s->pending) {
        return true;
    }
    s->flushing = true;
    if (!sl_ctl_timer_set(SL_TIMER_FLUSH, FLUSH_MS, flush_due, &o->std)) {
        /* the displaced owner's exception: the slot is set, the gesture goes on (no timer: dropped) */
        if (!sl_ctl_timer_holds(SL_TIMER_FLUSH, &o->std)) {
            gesture_drop(o);
        }
        return false;
    }
    return true;
}

static void flush_due(zend_object *obj)
{
    sl_obj_t *o = sl_obj(obj);
    stepper_t *s = st_of(o);
    if (!s || !s->flushing) {
        return;
    }
    s->flushing = false;   /* the slot ran: it is off */
    if (!s->active || !s->pending) {
        return;
    }
    sl_anim_flush();
    /* displaced (another control takes the slot): out now, even within the frame */
    if (!say(o, sl_ctl_timer_displaced())) {
        gesture_drop(o);
        return;
    }
    s = st_of(o);
    if (s && s->active) {
        flush_arm(o);   /* still no frame: again */
    }
}

/* One step toward the held key, then the next run of the repeat when it can go on. */
static bool step_key(sl_obj_t *o)
{
    stepper_t *s = st_of(o);
    double min, max, step;
    range_of(o, &min, &max, &step);
    int k = s->key;
    double v = slate_ctl_step(value_of(o), k == K_INC ? 1 : -1, min, max, step, wrap_of(o));
    if (!gesture_value(o, v)) {
        return false;
    }
    s = st_of(o);
    if (!s || !s->active || s->key != k) {
        return true;   /* the notification ended the gesture (a Cancel) */
    }
    s->n++;
    if (!key_can(o, k)) {
        return flush_arm(o);   /* a limit: no more steps; a value held back goes out after a frame */
    }
    int held = (int)((bm_hal_now_us() - s->t0_us) / 1000);
    s->repeating = true;
    if (!sl_ctl_timer_set(SL_TIMER_REPEAT, slate_ctl_repeat_delay(s->n, held), repeat_due, &o->std)) {
        gesture_drop(o);
        return false;
    }
    return true;
}

/* The repeat's slot ran (the PHP task, the watch of HoldDue): an exception stops there (the gesture dropped). */
static void repeat_due(zend_object *obj)
{
    sl_obj_t *o = sl_obj(obj);
    stepper_t *s = st_of(o);
    if (!s || !s->repeating) {
        return;
    }
    s->repeating = false;   /* the slot ran: it is off */
    if (!s->active || s->key < 0) {
        return;
    }
    sl_anim_flush();
    step_key(o);
}

/* What is under (lx, ly): a key, AT_BOX, -1 (nothing). */
static int hit_of(const stepper_t *s, int lx, int ly)
{
    if (s->vertical) {
        if (ly < SLATE_CTL_STEPV_KEY_H) {
            return K_INC;
        }
        if (ly >= s->h - SLATE_CTL_STEPV_KEY_H) {
            return K_DEC;
        }
        return ly >= BOX_Y && ly < BOX_Y + SLATE_CTL_STEPV_BOX_H ? AT_BOX : -1;
    }
    if (lx < SLATE_CTL_STEP_KEY) {
        return K_DEC;
    }
    return lx >= s->w - SLATE_CTL_STEP_KEY ? K_INC : -1;
}

/* The drag of the box: the value v0 plus the steps of the finger's y. */
static bool drag_to(sl_obj_t *o, int y)
{
    stepper_t *s = st_of(o);
    sl_theme_t *th = sl_ctl_theme(o);
    double min, max, step;
    range_of(o, &min, &max, &step);
    s->ly = y;
    int n = slate_ctl_drag_steps((double)y - s->py, th ? th->step_drag : 24);
    return gesture_value(o, slate_ctl_step(s->v0, n, min, max, step, wrap_of(o)));
}

/* The end of the gesture (Release, Cancel): the repeat stops; a changed value: what is held back, then the commit. */
static bool gesture_end(sl_obj_t *o)
{
    stepper_t *s = st_of(o);
    repeat_stop(o, s);
    flush_stop(o, s);
    s->active = s->drag = false;
    s->key = -1;
    if (!draw_keys(o, false)) {
        return false;
    }
    if (value_of(o) == s->vp) {
        s->pending = false;
        return true;
    }
    return say(o, true) && commit(o);
}

static bool stepper_touch(sl_obj_t *o, int kind, const sl_touch_t *p, int lx, int ly)
{
    stepper_t *s = st_of(o);
    if (!s) {
        return true;
    }
    switch (kind) {
    case SL_TOUCH_PRESS: {
        sl_anim_flush();
        repeat_stop(o, s);
        flush_stop(o, s);
        s->active = s->drag = false;
        s->key = -1;
        int at = hit_of(s, lx, ly);
        if (at == -1 || (at >= 0 && !key_can(o, at))) {
            return true;   /* a gap, or a key at its limit: nothing */
        }
        s->active = true;
        s->pending = s->framed = false;
        s->n = 0;
        s->t0_us = bm_hal_now_us();
        s->py = s->ly = p->y;
        s->v0 = s->vp = s->said = value_of(o);
        if (at == AT_BOX) {
            s->drag = true;
            return true;
        }
        s->key = (int8_t)at;
        return draw_keys(o, false) && step_key(o);
    }
    case SL_TOUCH_MOVE: {
        if (!s->active) {
            return true;
        }
        sl_anim_flush();
        if (s->drag) {
            return drag_to(o, p->y);
        }
        if (s->key < 0) {
            return true;
        }
        int x, y, w, h;
        key_box(s, s->key, &x, &y, &w, &h);
        int dx = lx < x ? x - lx : lx > x + w ? lx - (x + w) : 0;
        int dy = ly < y ? y - ly : ly > y + h ? ly - (y + h) : 0;
        if (dx > OUT_SLOP || dy > OUT_SLOP) {
            /* out of the key: the repeat stops (the value stays; the commit at the end) */
            repeat_stop(o, s);
            s->key = -1;
            return draw_keys(o, false);
        }
        return true;
    }
    case SL_TOUCH_RELEASE:
        if (!s->active) {
            return true;
        }
        sl_anim_flush();
        if (s->drag && !drag_to(o, p->y)) {
            return false;
        }
        return gesture_end(o);
    case SL_TOUCH_CANCEL:
        if (!s->active) {
            return true;
        }
        sl_anim_flush();
        return gesture_end(o);
    default:
        return true;
    }
}

static void stepper_pressed(sl_obj_t *o, bool down)
{
    stepper_t *s = st_of(o);
    if (s && s->lit != down) {
        s->lit = down;
        draw_keys(o, false);   /* an exception (no memory for the change) is the caller's */
    }
}

/* A vertical move past 8 px from a Press on the box stays the Stepper's (no hand-off to a Scroll). */
static bool stepper_keeps(sl_obj_t *o, int dx, int dy)
{
    stepper_t *s = st_of(o);
    return s && s->active && s->drag && !((dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy));
}

/* ---- ops ---- */

static bool stepper_realize(sl_obj_t *o)
{
    stepper_t *s = st_of(o);
    sl_theme_t *th = sl_ctl_theme(o);
    if (!s || !th) {
        return true;
    }
    /* a touch of a previous engine (stopped mid-gesture: no Cancel came) is over; its slot went with that Slate */
    s->active = s->drag = s->repeating = s->flushing = s->lit = false;
    s->key = -1;
    s->s.valid = false;
    if (!draw_static(o) || !draw_keys(o, true) || !draw_text(o, true, true)) {
        return false;
    }
    s->s.valid = true;
    for (int k = 0; k < 2; k++) {
        if (!sl_part_ease(o, s->k[k].bg, 1u << SLATE_PROP_FILL, SLATE_CTL_PRESS_MS, SLATE_EASE_OUT_CUBIC)) {
            return false;
        }
    }
    return true;
}

/* Checks a written number (finite), then $min < $max, $step > 0; false with a \ValueError. */
static bool range_check(sl_obj_t *o, const char *name, zval *v)
{
    const char *cls = ZSTR_VAL(o->std.ce->name);
    double min, max, step;
    range_of(o, &min, &max, &step);
    if (v && !isfinite(zval_get_double(v))) {
        zend_value_error("%s::$%s must be a finite number", cls, name);
        return false;
    }
    if (!(min < max)) {
        zend_value_error("%s::$min must be less than $max", cls);
        return false;
    }
    if (!(step > 0)) {
        zend_value_error("%s::$step must be greater than 0", cls);
        return false;
    }
    return true;
}

static bool format_check(sl_obj_t *o, zval *f)
{
    if (Z_TYPE_P(f) == IS_STRING && !slate_ctl_format_check(Z_STRVAL_P(f))) {
        zend_value_error("%s::$format must hold one numeric conversion, as '%%g' or '%%02d'",
                         ZSTR_VAL(o->std.ce->name));
        return false;
    }
    return true;
}

static bool stepper_write(sl_obj_t *o, const char *name, zval *slot, zval *old)
{
    stepper_t *s = st_of(o);
    if (!s) {
        return true;
    }
    if (strcmp(name, "wrap") == 0) {
        return draw_keys(o, false);
    }
    double v = value_of(o), min, max, step;
    if (strcmp(name, "format") == 0) {
        return format_check(o, slot) && relayout(o, v, true, true) && draw_keys(o, false);
    }
    /* $value, $min, $max, $step */
    if (!range_check(o, name, slot)) {
        return false;
    }
    range_of(o, &min, &max, &step);
    bool is_value = strcmp(name, "value") == 0;
    if (is_value && !(v >= min && v <= max)) {
        zend_value_error("%s::$value must be between $min and $max", ZSTR_VAL(o->std.ce->name));
        return false;
    }
    double was = is_value ? zval_get_double(old) : v;
    double nv = slate_ctl_snap(v, min, max, step);
    if (!relayout(o, nv, !is_value, nv != was)) {
        return false;
    }
    value_store(o, nv);   /* its type from the range */
    if (s->active) {
        s->said = nv;     /* from the code during a touch: not notified */
        s->pending = false;
        if (s->drag) {
            /* the drag goes on from the value written, at the finger's last y (as the Slider) */
            s->v0 = nv;
            s->py = s->ly;
        }
    }
    return draw_keys(o, false);
}

static void stepper_free(sl_obj_t *o)
{
    stepper_t *s = st_of(o);
    if (s->str) {
        zend_string_release(s->str);
    }
    efree(s);
}

static const sl_ctl_ops_t stepper_ops = {
    .realize = stepper_realize,
    .touch = stepper_touch,
    .pressed = stepper_pressed,
    .write = stepper_write,
    .free = stepper_free,
    .keeps = stepper_keeps,
};

/* ---- the class ---- */

PHP_METHOD(SlateStepper, __construct)
{
    zval *x, *y, *value = NULL, *min = NULL, *max = NULL, *step = NULL;
    zend_object *orient = NULL, *fobj = NULL;
    zend_string *fstr = NULL;
    bool wrap = false;
    zend_long w = 0;
    ZEND_PARSE_PARAMETERS_START(2, 10)
        Z_PARAM_NUMBER(x)
        Z_PARAM_NUMBER(y)
        Z_PARAM_OPTIONAL
        Z_PARAM_NUMBER(value)
        Z_PARAM_NUMBER(min)
        Z_PARAM_NUMBER(max)
        Z_PARAM_NUMBER(step)
        Z_PARAM_OBJ_OF_CLASS(orient, sl_orientation_ce)
        Z_PARAM_OBJ_OF_CLASS_OR_STR(fobj, zend_ce_closure, fstr)
        Z_PARAM_BOOL(wrap)
        Z_PARAM_LONG(w)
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
    if (w < 0 || w > 32767) {
        zend_value_error("%s::$w must be between 0 and 32767", cls);
        RETURN_THROWS();
    }
    static const char *const names[4] = { "value", "min", "max", "step" };
    zval *args[4] = { value, min, max, step };
    static const zend_long dflt[4] = { 0, 0, 100, 1 };
    const uint32_t offs[4] = { s_off_value, s_off_min, s_off_max, s_off_step };
    for (int i = 0; i < 4; i++) {
        if (args[i] && !isfinite(zval_get_double(args[i]))) {
            zend_value_error("%s::$%s must be a finite number", cls, names[i]);
            RETURN_THROWS();
        }
    }
    for (int i = 0; i < 4; i++) {
        zval *slot = OBJ_PROP(obj, offs[i]);
        zval_ptr_dtor(slot);
        if (args[i]) {
            ZVAL_COPY(slot, args[i]);
        } else {
            ZVAL_LONG(slot, dflt[i]);
        }
    }
    if (!range_check(o, "value", NULL)) {
        RETURN_THROWS();
    }
    double v = value_of(o), lo, hi, st;
    range_of(o, &lo, &hi, &st);
    if (!(v >= lo && v <= hi)) {
        zend_value_error("%s::$value must be between $min and $max", cls);
        RETURN_THROWS();
    }
    zval *fslot = OBJ_PROP(obj, s_off_format);
    zval_ptr_dtor(fslot);
    if (fobj) {
        ZVAL_OBJ_COPY(fslot, fobj);
    } else if (fstr) {
        ZVAL_STR_COPY(fslot, fstr);
    } else {
        ZVAL_STRINGL(fslot, "%g", 2);
    }
    if (!format_check(o, fslot)) {
        RETURN_THROWS();
    }
    ZVAL_BOOL(OBJ_PROP(obj, s_off_wrap), wrap);
    zend_object *ocase = orient ? orient : zend_enum_get_case_cstr(sl_orientation_ce, "Horizontal");
    zval *oslot = OBJ_PROP(obj, s_off_orient);
    zval_ptr_dtor(oslot);
    ZVAL_OBJ_COPY(oslot, ocase);
    obj->handlers->write_property(obj, s_x_name, x, NULL);
    if (!EG(exception)) {
        obj->handlers->write_property(obj, s_y_name, y, NULL);
    }
    if (EG(exception)) {
        RETURN_THROWS();
    }
    value_store(o, slate_ctl_snap(v, lo, hi, st));
    stepper_t *s = ecalloc(1, sizeof *s);
    s->vertical = ocase == zend_enum_get_case_cstr(sl_orientation_ce, "Vertical");
    s->w0 = (int)w;
    s->key = -1;
    s->box = -1;
    s->str = ZSTR_EMPTY_ALLOC();
    o->ctl->st = s;
    for (int k = 0; k < 2; k++) {
        s->k[k].grp = sl_part_add(o, SLATE_EL_GROUP, -1);
        s->k[k].bg = sl_part_add(o, SLATE_EL_ROUNDRECT, s->k[k].grp);
        s->k[k].l1 = sl_part_add(o, SLATE_EL_LINE, s->k[k].grp);
        s->k[k].l2 = s->vertical || k == K_INC ? sl_part_add(o, SLATE_EL_LINE, s->k[k].grp) : -1;
    }
    if (s->vertical) {
        s->box = sl_part_add(o, SLATE_EL_ROUNDRECT, -1);
    }
    s->text = sl_part_add(o, SLATE_EL_TEXT, -1);
    if (EG(exception)) {
        RETURN_THROWS();
    }
    const struct display_font_entry *f = font_of(o);
    s->lh = f ? slate_text_bbox(0, 0, " ", f, SLATE_ALIGN_LEFT, 0).y1 : 0;
    if (!relayout(o, value_of(o), true, true)) {   /* not realized: nothing is sent */
        RETURN_THROWS();
    }
}

PHP_METHOD(SlateStepper, onCommit)
{
    zval *v;
    ZEND_PARSE_PARAMETERS_START(1, 1)
        Z_PARAM_NUMBER(v)
    ZEND_PARSE_PARAMETERS_END();
    (void)v;
}

PHP_METHOD(SlateStepper, committed)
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

#define T_NUM (MAY_BE_LONG | MAY_BE_DOUBLE)

ZEND_BEGIN_ARG_INFO_EX(arginfo_stepper_ctor, 0, 0, 2)
    ZEND_ARG_TYPE_MASK(0, x, T_NUM, NULL)
    ZEND_ARG_TYPE_MASK(0, y, T_NUM, NULL)
    ZEND_ARG_TYPE_MASK(0, value, T_NUM, "0")
    ZEND_ARG_TYPE_MASK(0, min, T_NUM, "0")
    ZEND_ARG_TYPE_MASK(0, max, T_NUM, "100")
    ZEND_ARG_TYPE_MASK(0, step, T_NUM, "1")
    ZEND_ARG_OBJ_INFO_WITH_DEFAULT_VALUE(0, orientation, Baremetal\\Slate\\Orientation, 0,
                                         "\\Baremetal\\Slate\\Orientation::Horizontal")
    ZEND_ARG_OBJ_TYPE_MASK(0, format, Closure, MAY_BE_STRING, "'%g'")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, wrap, _IS_BOOL, 0, "false")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, w, IS_LONG, 0, "0")
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_stepper_on_commit, 0, 1, IS_VOID, 0)
    ZEND_ARG_TYPE_MASK(0, value, T_NUM, NULL)
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_stepper_committed, 0, 1, IS_STATIC, 0)
    ZEND_ARG_OBJ_INFO(0, fn, Closure, 1)
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_stepper_pressed, 0, 1, IS_VOID, 0)
    ZEND_ARG_TYPE_INFO(0, down, _IS_BOOL, 0)
ZEND_END_ARG_INFO()

static const zend_function_entry stepper_methods[] = {
    PHP_ME(SlateStepper, __construct, arginfo_stepper_ctor, ZEND_ACC_PUBLIC)
    PHP_ME(SlateStepper, onCommit, arginfo_stepper_on_commit, ZEND_ACC_PUBLIC)
    PHP_ME(SlateStepper, committed, arginfo_stepper_committed, ZEND_ACC_PUBLIC)
    ZEND_MALIAS(SlateControl, pressed, builtinPressed, arginfo_stepper_pressed, ZEND_ACC_PROTECTED)
    PHP_FE_END
};

static uint32_t declare(zend_class_entry *ce, const char *name, zend_type t, int flags)
{
    zval undef;
    ZVAL_UNDEF(&undef);
    zend_property_info *pi = zend_declare_typed_property(ce, zend_string_init_interned(name, strlen(name), 1), &undef,
                                                         ZEND_ACC_PUBLIC | flags, NULL, t);
    return pi->offset;
}

void sl_stepper_register(void)
{
    s_x_name = zend_string_init_interned("x", 1, 1);
    s_y_name = zend_string_init_interned("y", 1, 1);
    zend_class_entry ce;
    INIT_NS_CLASS_ENTRY(ce, "Baremetal\\Slate", "Stepper", stepper_methods);
    sl_stepper_ce = zend_register_internal_class_ex(&ce, sl_control_ce);   /* not final: an app may extend it */
    sl_stepper_ce->ce_flags |= ZEND_ACC_NOT_SERIALIZABLE;
    zend_type num = (zend_type)ZEND_TYPE_INIT_MASK(MAY_BE_LONG | MAY_BE_DOUBLE);
    s_off_value = declare(sl_stepper_ce, "value", num, 0);
    s_off_min = declare(sl_stepper_ce, "min", num, 0);
    s_off_max = declare(sl_stepper_ce, "max", num, 0);
    s_off_step = declare(sl_stepper_ce, "step", num, 0);
    zend_string *closure = zend_string_init_interned("Closure", sizeof("Closure") - 1, 1);
    s_off_format = declare(sl_stepper_ce, "format", (zend_type)ZEND_TYPE_INIT_CLASS(closure, 0, MAY_BE_STRING), 0);
    s_off_wrap = declare(sl_stepper_ce, "wrap", (zend_type)ZEND_TYPE_INIT_CODE(_IS_BOOL, 0, 0), 0);
    static const char orient_cls[] = "Baremetal\\Slate\\Orientation";
    zend_string *orient = zend_string_init_interned(orient_cls, sizeof orient_cls - 1, 1);
    s_off_orient = declare(sl_stepper_ce, "orientation", (zend_type)ZEND_TYPE_INIT_CLASS(orient, 0, 0),
                           ZEND_ACC_READONLY);
    sl_ctl_class(sl_stepper_ce, SL_STEPPER, &stepper_ops);
}

#endif
