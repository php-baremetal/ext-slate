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
 * TextField (a Control, php_slate_control.c) and the focus: one line of printable Latin-1 (textedit.h), w x 54, and
 * the one field at a time that has the focus (a reference held in s_focus, $focused true).
 * Its parts, bottom to top:
 *   - ring: a ROUNDRECT (-4, -4, w + 8, 62), radius the theme's + 4, accent at 12 %, OPACITY 1 with the focus (eased
 *     in FOCUS_MS);
 *   - bg: a ROUNDRECT w x 54, the theme's radius, well, a border of 1.5 in border, accent with the focus (BORDER_COLOR
 *     eased in FOCUS_MS);
 *   - view: a GROUP with CLIP at (12, 0), (w - 24 - the eye's 44 when $password && $reveal) x 54, holding the text (a
 *     TEXT in the theme's fontKey, text, at x -scroll, centred in the height), the placeholder (a TEXT in textMuted,
 *     only while the text is empty), the dots (a GROUP of CIRCLEs, r 4, text: the password shown as dots, one every
 *     14 px, centre at k * 14 + 7 - scroll; view / 14 + 2 circles reused as the text scrolls, those past the text
 *     hidden) and the cursor (a ROUNDRECT 2 x the font's line, accent, at xs[cursor] - scroll - 1, OPACITY 0 without
 *     the focus);
 *   - eye: a GROUP 44 x 54 at the right (only with $password && $reveal): an upper and a lower ARC and a CIRCLE pupil
 *     in textMuted, and a diagonal LINE while the dots show.
 * The text's boundaries (slate_te_xs) are measured again at each change of the text, of the dots and of the font; the
 * scroll (slate_te_scroll, margin 12) keeps the cursor in view.
 *
 * The focus: focus() (an \Error unless the field is in the scene shown, visible with its ancestors, enabled and, with a
 * Dialog open, inside the top one), a Tap on a field without it (on the eye too). The field that had it loses it (its
 * change held back goes out first; the keyboard stays: sl_kb_show() of the new one). With the focus: ring and border in
 * accent, the cursor shows and blinks: the controls' timer (SL_TIMER_BLINK, 500 ms) turns its OPACITY 1 / 0 and is
 * armed again while the field has the focus; any edit or cursor move shows it and arms it again. No tween runs: a
 * focused field costs two wake-ups a second, only the cursor's rectangle redrawn (the one declared exception to "a
 * still screen costs nothing"). The focus goes at blur(), at sl_text_recheck() (remove(), $visible, $enabled, a Dialog
 * opened over it: the field not in the scene shown, hidden with an ancestor, not enabled or under the dialog), and at
 * sl_text_leave() (show() of another scene, the Slate's stop: no notification); then ring and border at rest, the
 * cursor hidden, the timers off, the password hidden again, and the keyboard closes (sl_kb_hide) when no field has the
 * focus.
 *
 * Edits come from the keyboard (sl_text_insert, sl_text_backspace, sl_text_submit): text, cursor, scroll, dots, then
 * the notification: onChange($text) at once when a frame of the compositor went by since the last one, else held
 * back (SL_TIMER_FLUSH, 20 ms; at the next edit after a frame; before onSubmit() and at the loss of the focus; at
 * once when another control takes that shared slot), then sl_kb_field_changed(). A Tap with the focus places the
 * cursor at the nearest boundary; a Tap on the eye shows or hides the password (taking the focus first: the password
 * shows only while the field has the focus). The code's
 * writes ($text: the cursor to the end; $cursor; $maxLength; $password; $reveal; $placeholder) redraw and notify
 * nothing.
 */
#include <string.h>

#include "php.h"
#include "zend_closures.h"
#include "zend_exceptions.h"

#include "controls.h"
#include "php_slate.h"
#include "raster.h"
#include "textedit.h"

#if SLATE_HAS_CONTROLS

static zend_class_entry *sl_text_field_ce;
static uint32_t s_off_text, s_off_ph, s_off_max, s_off_cursor, s_off_pw, s_off_reveal, s_off_focused;
static zend_string *s_x_name, *s_y_name;
static zend_object *s_focus;   /* the field with the focus (a reference); NULL: none */

#define FOCUS_MS 150
#define FLUSH_MS 20            /* a change held back: out after a frame */
#define RING_PCT 12
#define FIXED_PARTS 12         /* every part but the dots */
#define PARTS_MAX 127          /* sl_part_add() */
#define CY (SLATE_TE_H / 2)

typedef struct {
    bool built;
    int ring, bg, view, text, ph, dots, cursor, eye, arc_up, arc_dn, pupil, slash;
    int dot0, ndots;       /* the circles: parts dot0 .. dot0 + ndots - 1, in dots */
    int *xs, xs_cap;       /* the boundaries, count + 1 (emalloc) */
    int count;             /* the text's characters */
    int scroll;            /* px of the text left of the view */
    int lh;                /* the font's line */
    bool revealed;         /* the eye shows the password (back to hidden at the loss of the focus) */
    bool blink_on;         /* the cursor is on (with the focus) */
    bool blinking;         /* SL_TIMER_BLINK is set for this field */
    bool flushing;         /* SL_TIMER_FLUSH is set for this field */
    bool pending;          /* a change held back */
    bool framed;           /* frame holds the frame of the last notification */
    uint32_t frame;
} tf_t;

static tf_t *tf_of(const sl_obj_t *o)
{
    return o && o->ctl && o->base == SL_TEXT_FIELD ? (tf_t *)o->ctl->st : NULL;
}

static bool slot_true(sl_obj_t *o, uint32_t off)
{
    return Z_TYPE_P(OBJ_PROP(&o->std, off)) == IS_TRUE;
}

static zend_long slot_long(sl_obj_t *o, uint32_t off)
{
    zval *z = OBJ_PROP(&o->std, off);
    return Z_TYPE_P(z) == IS_LONG ? Z_LVAL_P(z) : 0;
}

static void slot_set_long(sl_obj_t *o, uint32_t off, zend_long v)
{
    zval *z = OBJ_PROP(&o->std, off);
    zval_ptr_dtor(z);
    ZVAL_LONG(z, v);
}

static void text_of(sl_obj_t *o, const char **s, size_t *n)
{
    zval *z = OBJ_PROP(&o->std, s_off_text);
    if (Z_TYPE_P(z) == IS_STRING) {
        *s = Z_STRVAL_P(z);
        *n = Z_STRLEN_P(z);
    } else {
        *s = "";
        *n = 0;
    }
}

static const struct display_font_entry *font_of(sl_obj_t *o)
{
    sl_theme_t *th = sl_ctl_theme(o);
    return th ? th->font_key : NULL;
}

static bool dots_of(sl_obj_t *o, const tf_t *tf)
{
    return slot_true(o, s_off_pw) && !tf->revealed;
}

static bool eye_on(sl_obj_t *o)
{
    return slot_true(o, s_off_pw) && slot_true(o, s_off_reveal);
}

static int view_w(sl_obj_t *o)
{
    return o->ctl->w - 2 * SLATE_TE_PAD - (eye_on(o) ? SLATE_TE_EYE : 0);
}

static uint32_t frames_now(void)
{
    slate_engine_stats_t st;
    st.frames = 0;
    if (sl_g.engine) {
        slate_engine_stats(sl_g.engine, &st);
    }
    return (uint32_t)st.frames;
}

/* ---- measure and draw ---- */

/* The boundaries of the text (count + 1), then the scroll that keeps the cursor in view. */
static void measure(sl_obj_t *o, tf_t *tf)
{
    const char *s;
    size_t n;
    text_of(o, &s, &n);
    int count = slate_te_count(s, n);
    tf->count = count < 0 ? 0 : count;
    if (tf->count + 1 > tf->xs_cap) {
        tf->xs_cap = tf->count + 1;
        tf->xs = erealloc(tf->xs, (size_t)tf->xs_cap * sizeof *tf->xs);
    }
    if (count < 0) {
        tf->xs[0] = 0;
    } else {
        slate_te_xs(font_of(o), s, n, dots_of(o, tf), tf->xs);
    }
    zend_long cur = slot_long(o, s_off_cursor);
    cur = cur < 0 ? 0 : cur > tf->count ? tf->count : cur;
    tf->scroll = slate_te_scroll(tf->scroll, tf->xs[cur], tf->xs[tf->count], view_w(o), SLATE_TE_PAD);
}

static bool set_line(sl_obj_t *o, int part, float x, float y, float x1, float y1, uint32_t color)
{
    return sl_part_set(o, part, SLATE_PROP_X, slate_v_num(x)) && sl_part_set(o, part, SLATE_PROP_Y, slate_v_num(y))
           && sl_part_set(o, part, SLATE_PROP_X1, slate_v_num(x1))
           && sl_part_set(o, part, SLATE_PROP_Y1, slate_v_num(y1))
           && sl_part_set(o, part, SLATE_PROP_WIDTH, slate_v_num(2))
           && sl_part_set(o, part, SLATE_PROP_CAPS, slate_v_enum(SLATE_CAPS_ROUND))
           && sl_part_set(o, part, SLATE_PROP_COLOR, slate_v_color(color));
}

static bool set_arc(sl_obj_t *o, int part, float cy, float from, float to, uint32_t color)
{
    return sl_part_set(o, part, SLATE_PROP_X, slate_v_num(SLATE_TE_EYE / 2))
           && sl_part_set(o, part, SLATE_PROP_Y, slate_v_num(cy)) && sl_part_set(o, part, SLATE_PROP_R, slate_v_num(14))
           && sl_part_set(o, part, SLATE_PROP_FROM, slate_v_num(from))
           && sl_part_set(o, part, SLATE_PROP_TO, slate_v_num(to))
           && sl_part_set(o, part, SLATE_PROP_WIDTH, slate_v_num(2))
           && sl_part_set(o, part, SLATE_PROP_CAPS, slate_v_enum(SLATE_CAPS_ROUND))
           && sl_part_set(o, part, SLATE_PROP_COLOR, slate_v_color(color));
}

/* What depends only on the size and the theme (the realization). */
static bool draw_static(sl_obj_t *o, tf_t *tf, const sl_theme_t *th)
{
    const uint32_t *c = th->c;
    float w = o->ctl->w, ty = (float)((SLATE_TE_H - tf->lh) / 2);
    uint32_t muted = sl_rgb(c[SL_T_TEXT_MUTED]);
    if (!sl_part_set(o, tf->ring, SLATE_PROP_X, slate_v_num(-SLATE_TE_RING))
        || !sl_part_set(o, tf->ring, SLATE_PROP_Y, slate_v_num(-SLATE_TE_RING))
        || !sl_part_set(o, tf->ring, SLATE_PROP_W, slate_v_num(w + 2 * SLATE_TE_RING))
        || !sl_part_set(o, tf->ring, SLATE_PROP_H, slate_v_num(SLATE_TE_H + 2 * SLATE_TE_RING))
        || !sl_part_set(o, tf->ring, SLATE_PROP_RADIUS, slate_v_num((float)(th->radius + 4)))
        || !sl_part_set(o, tf->ring, SLATE_PROP_FILL, slate_v_color(slate_ctl_alpha(c[SL_T_ACCENT], RING_PCT)))
        || !sl_part_set(o, tf->bg, SLATE_PROP_W, slate_v_num(w))
        || !sl_part_set(o, tf->bg, SLATE_PROP_H, slate_v_num(SLATE_TE_H))
        || !sl_part_set(o, tf->bg, SLATE_PROP_RADIUS, slate_v_num((float)th->radius))
        || !sl_part_set(o, tf->bg, SLATE_PROP_FILL, slate_v_color(sl_rgb(c[SL_T_WELL])))
        || !sl_part_set(o, tf->bg, SLATE_PROP_BORDER, slate_v_num(1.5f))
        || !sl_part_set(o, tf->view, SLATE_PROP_X, slate_v_num(SLATE_TE_PAD))
        || !sl_part_set(o, tf->view, SLATE_PROP_H, slate_v_num(SLATE_TE_H))
        || !sl_part_set(o, tf->view, SLATE_PROP_CLIP, slate_v_bool(true))
        || !sl_part_set(o, tf->text, SLATE_PROP_FONT, slate_v_font(th->font_key))
        || !sl_part_set(o, tf->text, SLATE_PROP_COLOR, slate_v_color(sl_rgb(c[SL_T_TEXT])))
        || !sl_part_set(o, tf->text, SLATE_PROP_Y, slate_v_num(ty))
        || !sl_part_set(o, tf->ph, SLATE_PROP_FONT, slate_v_font(th->font_key))
        || !sl_part_set(o, tf->ph, SLATE_PROP_COLOR, slate_v_color(muted))
        || !sl_part_set(o, tf->ph, SLATE_PROP_Y, slate_v_num(ty))
        || !sl_part_set(o, tf->cursor, SLATE_PROP_W, slate_v_num(SLATE_TE_CURSOR_W))
        || !sl_part_set(o, tf->cursor, SLATE_PROP_H, slate_v_num((float)tf->lh))
        || !sl_part_set(o, tf->cursor, SLATE_PROP_Y, slate_v_num(ty))
        || !sl_part_set(o, tf->cursor, SLATE_PROP_RADIUS, slate_v_num(1))
        || !sl_part_set(o, tf->cursor, SLATE_PROP_FILL, slate_v_color(sl_rgb(c[SL_T_ACCENT])))
        || !sl_part_set(o, tf->eye, SLATE_PROP_X, slate_v_num(w - SLATE_TE_EYE))
        || !sl_part_set(o, tf->eye, SLATE_PROP_W, slate_v_num(SLATE_TE_EYE))
        || !sl_part_set(o, tf->eye, SLATE_PROP_H, slate_v_num(SLATE_TE_H))
        /* an almond: the upper arc of a circle centred below, the lower of one centred above (ends at y CY) */
        || !set_arc(o, tf->arc_up, CY + 7, 210, 330, muted) || !set_arc(o, tf->arc_dn, CY - 7, 30, 150, muted)
        || !sl_part_set(o, tf->pupil, SLATE_PROP_X, slate_v_num(SLATE_TE_EYE / 2))
        || !sl_part_set(o, tf->pupil, SLATE_PROP_Y, slate_v_num(CY))
        || !sl_part_set(o, tf->pupil, SLATE_PROP_R, slate_v_num(4))
        || !sl_part_set(o, tf->pupil, SLATE_PROP_FILL, slate_v_color(muted))
        || !set_line(o, tf->slash, 12, CY - 12, 32, CY + 12, muted)) {
        return false;
    }
    for (int j = 0; j < tf->ndots; j++) {
        int p = tf->dot0 + j;
        if (!sl_part_set(o, p, SLATE_PROP_Y, slate_v_num(CY))
            || !sl_part_set(o, p, SLATE_PROP_R, slate_v_num(SLATE_TE_DOT_R))
            || !sl_part_set(o, p, SLATE_PROP_FILL, slate_v_color(sl_rgb(c[SL_T_TEXT])))) {
            return false;
        }
    }
    return true;
}

/* The view's width and the eye (they follow $password and $reveal), the text, the placeholder, the dots, the cursor's
   x and the eye's slash. */
static bool draw_content(sl_obj_t *o, tf_t *tf)
{
    if (!sl_realized(o)) {
        return true;
    }
    const char *s;
    size_t n;
    text_of(o, &s, &n);
    bool dots = dots_of(o, tf), eye = eye_on(o);
    zend_long cur = slot_long(o, s_off_cursor);
    cur = cur < 0 ? 0 : cur > tf->count ? tf->count : cur;
    if (!sl_part_set(o, tf->view, SLATE_PROP_W, slate_v_num((float)view_w(o)))
        || !sl_part_set(o, tf->eye, SLATE_PROP_VISIBLE, slate_v_bool(eye))
        || !sl_part_set(o, tf->slash, SLATE_PROP_VISIBLE, slate_v_bool(!tf->revealed))
        || !sl_part_set(o, tf->text, SLATE_PROP_TEXT, slate_v_text(s))
        || !sl_part_set(o, tf->text, SLATE_PROP_X, slate_v_num((float)-tf->scroll))
        || !sl_part_set(o, tf->text, SLATE_PROP_VISIBLE, slate_v_bool(!dots))
        || !sl_part_set(o, tf->ph, SLATE_PROP_TEXT, slate_v_text(Z_STRVAL_P(OBJ_PROP(&o->std, s_off_ph))))
        || !sl_part_set(o, tf->ph, SLATE_PROP_VISIBLE, slate_v_bool(tf->count == 0))
        || !sl_part_set(o, tf->dots, SLATE_PROP_VISIBLE, slate_v_bool(dots))
        || !sl_part_set(o, tf->cursor, SLATE_PROP_X,
                        slate_v_num((float)(tf->xs[cur] - tf->scroll - SLATE_TE_CURSOR_W / 2)))) {
        return false;
    }
    if (dots) {
        int first = tf->scroll / SLATE_TE_DOT_PITCH;
        for (int j = 0; j < tf->ndots; j++) {
            int k = first + j, p = tf->dot0 + j;
            if (!sl_part_set(o, p, SLATE_PROP_VISIBLE, slate_v_bool(k < tf->count))
                || !sl_part_set(o, p, SLATE_PROP_X,
                                slate_v_num((float)(k * SLATE_TE_DOT_PITCH + SLATE_TE_DOT_PITCH / 2 - tf->scroll)))) {
                return false;
            }
        }
    }
    return true;
}

/* Ring, border and cursor after the focus (and the blink). */
static bool draw_focus(sl_obj_t *o, tf_t *tf)
{
    sl_theme_t *th = sl_ctl_theme(o);
    if (!th || !sl_realized(o)) {
        return true;
    }
    bool on = s_focus == &o->std;
    return sl_part_set(o, tf->ring, SLATE_PROP_OPACITY, slate_v_num(on ? 1.0f : 0.0f))
           && sl_part_set(o, tf->bg, SLATE_PROP_BORDER_COLOR,
                          slate_v_color(sl_rgb(th->c[on ? SL_T_ACCENT : SL_T_BORDER])))
           && sl_part_set(o, tf->cursor, SLATE_PROP_OPACITY, slate_v_num(on && tf->blink_on ? 1.0f : 0.0f));
}

/* Measured and drawn again after a change of the text, the cursor or the dots. */
static bool refresh(sl_obj_t *o, tf_t *tf)
{
    measure(o, tf);
    return draw_content(o, tf);
}

/* ---- the timers (shared slots: only this field's own work is cleared) ---- */

static void blink_stop(sl_obj_t *o, tf_t *tf)
{
    if (tf->blinking) {
        tf->blinking = false;
        sl_ctl_timer_clear_for(SL_TIMER_BLINK, &o->std);
    }
}

static void flush_stop(sl_obj_t *o, tf_t *tf)
{
    if (tf->flushing) {
        tf->flushing = false;
        sl_ctl_timer_clear_for(SL_TIMER_FLUSH, &o->std);
    }
}

static void blink_due(zend_object *obj);

static bool blink_arm(sl_obj_t *o, tf_t *tf)
{
    tf->blinking = true;
    if (!sl_ctl_timer_set(SL_TIMER_BLINK, SLATE_TE_BLINK_MS, blink_due, &o->std)) {
        tf->blinking = false;
        return false;
    }
    return true;
}

/* An edit or a move of the cursor of the focused field: the cursor on, the blink from now. */
static bool blink_reset(sl_obj_t *o, tf_t *tf)
{
    if (s_focus != &o->std) {
        return true;
    }
    tf->blink_on = true;
    sl_kb_cursor(o, true);   /* the Round keyboard's copy */
    return !EG(exception) && sl_part_set(o, tf->cursor, SLATE_PROP_OPACITY, slate_v_num(1)) && blink_arm(o, tf);
}

static void blink_due(zend_object *obj)
{
    sl_obj_t *o = sl_obj(obj);
    tf_t *tf = tf_of(o);
    if (!tf || !tf->blinking) {
        return;
    }
    tf->blinking = false;   /* the slot ran: it is off */
    if (s_focus != obj) {
        return;
    }
    sl_anim_flush();
    tf->blink_on = !tf->blink_on;
    /* under the Round keyboard only its copy's cursor is drawn (the same wake-up) */
    sl_kb_cursor(o, tf->blink_on);
    if (!EG(exception)
        && (sl_kb_covers()
            || sl_part_set(o, tf->cursor, SLATE_PROP_OPACITY, slate_v_num(tf->blink_on ? 1.0f : 0.0f)))) {
        blink_arm(o, tf);
    }
}

/* ---- notifications ---- */

/* onChange($text) now (what is held back with it). false with an exception. */
static bool notify_now(sl_obj_t *o, tf_t *tf)
{
    tf->pending = false;
    tf->framed = true;
    tf->frame = frames_now();
    flush_stop(o, tf);
    if (EG(exception)) {
        return false;
    }
    zval v;
    ZVAL_COPY(&v, OBJ_PROP(&o->std, s_off_text));
    bool ok = sl_ctl_notify(o, &v);
    zval_ptr_dtor(&v);
    return ok;
}

/* The change held back goes out (nothing when none). */
static bool flush_held(sl_obj_t *o, tf_t *tf)
{
    if (!tf->pending) {
        flush_stop(o, tf);
        return !EG(exception);
    }
    return notify_now(o, tf);
}

static void flush_due(zend_object *obj)
{
    sl_obj_t *o = sl_obj(obj);
    tf_t *tf = tf_of(o);
    if (!tf || !tf->flushing) {
        return;
    }
    tf->flushing = false;   /* the slot ran (or another control takes it): it is off */
    if (!tf->pending) {
        return;
    }
    sl_anim_flush();
    notify_now(o, tf);   /* an exception stops the timer's pass there, as a handler's */
}

/* After an edit: the cursor shown, the notification (now, or held back within a frame), the keyboard's copy. */
static bool edited(sl_obj_t *o, tf_t *tf)
{
    bool ok = blink_reset(o, tf);
    if (ok) {
        if (!tf->framed || frames_now() != tf->frame) {
            ok = notify_now(o, tf);
        } else {
            tf->pending = true;
            if (!tf->flushing) {
                tf->flushing = true;
                if (!sl_ctl_timer_set(SL_TIMER_FLUSH, FLUSH_MS, flush_due, &o->std)) {
                    /* an exception: no timer, or the displaced owner's (the slot is set: the change stays armed) */
                    tf->flushing = sl_ctl_timer_holds(SL_TIMER_FLUSH, &o->std);
                    ok = false;
                }
            }
        }
    }
    sl_kb_field_changed(o);
    return ok;
}

/* ---- the focus ---- */

/* In the scene shown, visible with its ancestors, enabled, not in a closing Dialog and, while the scene has an open
   Dialog that is not closing, inside the top such one (can_take of php_slate_touch.c, without $touchable; a dialog
   whose close() runs no longer holds the focus away: close() then focus() of a field under it works). */
static bool reachable(sl_obj_t *o)
{
    zend_object *scene = sl_shown_scene();
    sl_obj_t *top = scene ? sl_dialog_top_settled(scene) : NULL, *a = o;
    bool in_top = top == NULL;
    for (; a && a->base != SL_SCENE; a = a->parent) {
        if (!sl_slot_true(a, "visible") || (SL_CTL(a) && !sl_ctl_enabled(a))
            || (a != o && a->base == SL_DIALOG && sl_dialog_closing(a))) {
            return false;
        }
        in_top |= a == top;
    }
    return sl_g.engine && in_top && a && scene && &a->std == scene;
}

/* The field's state without the focus (s_focus no longer it): the timers off, nothing held back, the password hidden
   again, ring, border and cursor at rest. */
static void drop_focus_state(sl_obj_t *o, tf_t *tf)
{
    ZVAL_FALSE(OBJ_PROP(&o->std, s_off_focused));
    if (!tf) {
        return;
    }
    tf->pending = false;
    flush_stop(o, tf);
    blink_stop(o, tf);
    tf->blink_on = false;
    bool was = tf->revealed;
    tf->revealed = false;
    /* drawn also after an exception (from onChange()): it stays the one reported */
    bool saved = EG(exception) != NULL;
    if (saved) {
        zend_exception_save();
    }
    if (draw_focus(o, tf) && was) {
        refresh(o, tf);
    }
    if (saved) {
        zend_exception_restore();
    }
}

/* The focus goes (notify: the change held back first; now: the keyboard at once). false with an exception. */
static bool lose(bool notify, bool now)
{
    zend_object *obj = s_focus;
    if (!obj) {
        return !EG(exception);
    }
    sl_obj_t *o = sl_obj(obj);
    tf_t *tf = tf_of(o);
    bool ok = true;
    if (notify && tf) {
        ok = flush_held(o, tf);
    } else if (tf) {
        tf->pending = false;
    }
    if (s_focus != obj) {
        return ok && !EG(exception);   /* the notification moved the focus itself */
    }
    s_focus = NULL;
    drop_focus_state(o, tf);
    if (!s_focus) {
        sl_kb_hide(now);
    }
    OBJ_RELEASE(obj);
    return ok && !EG(exception);
}

static void focus_error(sl_obj_t *o)
{
    zend_throw_error(NULL, "%s::focus() needs the field in the scene shown", ZSTR_VAL(o->std.ce->name));
}

/* The focus to o: the field that had it loses it (its change held back first, the keyboard stays). false with an
   exception. */
static bool focus_to(sl_obj_t *o)
{
    tf_t *tf = tf_of(o);
    if (!tf || !tf->built || !reachable(o)) {
        focus_error(o);
        return false;
    }
    if (s_focus == &o->std) {
        return true;
    }
    if (s_focus) {
        sl_obj_t *p = sl_obj(s_focus);
        tf_t *ptf = tf_of(p);
        if (ptf && !flush_held(p, ptf)) {
            return false;
        }
        if (s_focus == &o->std) {
            return true;   /* its onChange() gave the focus to o */
        }
        if (!reachable(o)) {
            focus_error(o);   /* its onChange() took o away */
            return false;
        }
    }
    zend_object *prev = s_focus;
    GC_ADDREF(&o->std);
    s_focus = &o->std;
    if (prev) {
        drop_focus_state(sl_obj(prev), tf_of(sl_obj(prev)));
    }
    ZVAL_TRUE(OBJ_PROP(&o->std, s_off_focused));
    tf->blink_on = true;
    bool ok = !EG(exception) && draw_focus(o, tf) && blink_arm(o, tf) && sl_kb_show(o);
    if (prev) {
        OBJ_RELEASE(prev);
    }
    return ok && !EG(exception);
}

/* ---- the interface of the keyboard (php_slate.h) ---- */

sl_obj_t *sl_text_focused(void)
{
    return s_focus ? sl_obj(s_focus) : NULL;
}

void sl_text_state(sl_obj_t *f, const char **s, size_t *n, int *cursor, bool *dots,
                   const struct display_font_entry **font)
{
    tf_t *tf = tf_of(f);
    text_of(f, s, n);
    *cursor = (int)slot_long(f, s_off_cursor);
    *dots = tf && dots_of(f, tf);
    *font = font_of(f);
}

/* The text slot holds buf[0..n); the cursor slot cur. */
static void store_text(sl_obj_t *o, const char *buf, size_t n, int cur)
{
    zval *z = OBJ_PROP(&o->std, s_off_text);
    zval_ptr_dtor(z);
    ZVAL_STRINGL(z, buf, n);
    slot_set_long(o, s_off_cursor, cur);
}

static bool text_insert(sl_obj_t *f, uint32_t cp)
{
    tf_t *tf = tf_of(f);
    if (!tf || !tf->built || !slate_te_ok(cp)) {
        return false;
    }
    int max = (int)slot_long(f, s_off_max), cur = (int)slot_long(f, s_off_cursor);
    if (tf->count >= max || cur < 0 || cur > tf->count) {
        return false;
    }
    const char *s;
    size_t n;
    text_of(f, &s, &n);
    char *buf = emalloc(SLATE_TE_BYTES(max) > n + 3 ? SLATE_TE_BYTES(max) : n + 3);
    memcpy(buf, s, n + 1);
    size_t nn = n;
    if (!slate_te_insert(buf, &nn, max, cur, cp)) {
        efree(buf);
        return false;
    }
    store_text(f, buf, nn, cur + 1);
    efree(buf);
    sl_anim_flush();
    if (refresh(f, tf)) {
        edited(f, tf);   /* an exception from onChange() is the caller's (EG(exception)) */
    }
    return true;
}

static bool text_backspace(sl_obj_t *f)
{
    tf_t *tf = tf_of(f);
    int cur = tf ? (int)slot_long(f, s_off_cursor) : 0;
    if (!tf || !tf->built || cur <= 0 || cur > tf->count) {
        return false;
    }
    const char *s;
    size_t n;
    text_of(f, &s, &n);
    char *buf = emalloc(n + 1);
    memcpy(buf, s, n + 1);
    size_t nn = n;
    if (!slate_te_backspace(buf, &nn, cur)) {
        efree(buf);
        return false;
    }
    store_text(f, buf, nn, cur - 1);
    efree(buf);
    sl_anim_flush();
    if (refresh(f, tf)) {
        edited(f, tf);
    }
    return true;
}

static bool text_blur(sl_obj_t *f)
{
    if (!f || s_focus != &f->std) {
        return !EG(exception);
    }
    return lose(true, false);
}

static bool text_submit(sl_obj_t *f)
{
    tf_t *tf = tf_of(f);
    if (!tf) {
        return true;
    }
    sl_anim_flush();
    if (!flush_held(f, tf)) {
        return false;
    }
    zval v;
    ZVAL_COPY(&v, OBJ_PROP(&f->std, s_off_text));
    zend_function *fn = zend_hash_str_find_ptr(&f->std.ce->function_table, "onsubmit", sizeof("onsubmit") - 1);
    if (fn && !(fn->type == ZEND_INTERNAL_FUNCTION && fn->common.scope == sl_text_field_ce)) {
        zend_call_known_instance_method_with_1_params(fn, &f->std, NULL, &v);
    }
    if (!EG(exception) && f->ctl && Z_TYPE(f->ctl->cb2) == IS_OBJECT) {
        zval cb, rv;
        ZVAL_COPY(&cb, &f->ctl->cb2);   /* kept alive through the call (submitted(null) inside it) */
        ZVAL_UNDEF(&rv);
        call_user_function(NULL, NULL, &cb, &rv, 1, &v);
        zval_ptr_dtor(&rv);
        zval_ptr_dtor(&cb);
    }
    zval_ptr_dtor(&v);
    if (EG(exception)) {
        return false;
    }
    return text_blur(f);
}

/* The keyboard's entry points (php_slate.h). Each holds the field while it runs: a notification of the field
   (onChange(), onSubmit(), their callbacks) may drop every other reference on it (show() of another scene, remove(),
   stop()). */
bool sl_text_insert(sl_obj_t *f, uint32_t cp)
{
    GC_ADDREF(&f->std);
    bool r = text_insert(f, cp);
    OBJ_RELEASE(&f->std);
    return r;
}

bool sl_text_backspace(sl_obj_t *f)
{
    GC_ADDREF(&f->std);
    bool r = text_backspace(f);
    OBJ_RELEASE(&f->std);
    return r;
}

bool sl_text_blur(sl_obj_t *f)
{
    if (!f) {
        return !EG(exception);
    }
    GC_ADDREF(&f->std);
    bool r = text_blur(f);
    OBJ_RELEASE(&f->std);
    return r;
}

bool sl_text_submit(sl_obj_t *f)
{
    GC_ADDREF(&f->std);
    bool r = text_submit(f);
    OBJ_RELEASE(&f->std);
    return r;
}

void sl_text_recheck(void)
{
    if (s_focus && !reachable(sl_obj(s_focus))) {
        lose(true, false);   /* an exception from onChange() is the caller's */
    }
}

void sl_text_leave(bool now)
{
    lose(false, now);
    if (now && !s_focus) {
        sl_kb_hide(true);   /* a keyboard still closing (no field has the focus) goes at once too */
    }
}

/* ---- ops ---- */

static bool text_realize(sl_obj_t *o)
{
    tf_t *tf = tf_of(o);
    sl_theme_t *th = sl_ctl_theme(o);
    if (!tf || !tf->built || !th) {
        return true;
    }
    /* the timers of a previous engine went with it */
    tf->blinking = tf->flushing = tf->pending = false;
    tf->framed = false;
    measure(o, tf);
    /* the eases after the first values: nothing slides when the field appears */
    return draw_static(o, tf, th) && draw_content(o, tf) && draw_focus(o, tf)
           && sl_part_ease(o, tf->ring, 1u << SLATE_PROP_OPACITY, FOCUS_MS, SLATE_EASE_OUT_CUBIC)
           && sl_part_ease(o, tf->bg, 1u << SLATE_PROP_BORDER_COLOR, FOCUS_MS, SLATE_EASE_OUT_CUBIC);
}

static bool text_touch(sl_obj_t *o, int kind, const sl_touch_t *p, int lx, int ly)
{
    (void)p;
    (void)ly;
    tf_t *tf = tf_of(o);
    if (kind != SL_TOUCH_TAP || !tf || !tf->built) {
        return true;
    }
    sl_anim_flush();
    if (eye_on(o) && lx >= o->ctl->w - SLATE_TE_EYE) {
        /* the eye: the password shown or hidden; a field without the focus takes it first (the password is shown
           only while the field has the focus) */
        if (s_focus != &o->std && (!focus_to(o) || s_focus != &o->std)) {
            return !EG(exception);
        }
        tf->revealed = !tf->revealed;
        bool ok = refresh(o, tf);
        sl_kb_field_changed(o);
        return ok;
    }
    if (s_focus != &o->std) {
        return focus_to(o);
    }
    int at = slate_te_nearest(tf->xs, tf->count, lx - SLATE_TE_PAD + tf->scroll);
    slot_set_long(o, s_off_cursor, at);
    bool ok = refresh(o, tf) && blink_reset(o, tf);
    sl_kb_field_changed(o);
    return ok;
}

static bool text_write(sl_obj_t *o, const char *name, zval *slot, zval *old)
{
    (void)old;
    tf_t *tf = tf_of(o);
    if (!tf || !tf->built) {
        return true;
    }
    const char *cls = ZSTR_VAL(o->std.ce->name);
    if (strcmp(name, "focused") == 0) {
        return true;
    }
    if (strcmp(name, "text") == 0) {
        int count = slate_te_count(Z_STRVAL_P(slot), Z_STRLEN_P(slot));
        zend_long max = slot_long(o, s_off_max);
        if (count < 0) {
            zend_value_error("%s::$text must hold only printable Latin-1 characters (U+0020-U+007E, U+00A0-U+00FF)",
                             cls);
            return false;
        }
        if (count > max) {
            zend_value_error("%s::$text must be at most " ZEND_LONG_FMT " characters", cls, max);
            return false;
        }
        slot_set_long(o, s_off_cursor, count);
        tf->pending = false;   /* the code's text: nothing held back goes out */
        flush_stop(o, tf);
        bool ok = refresh(o, tf) && blink_reset(o, tf);
        sl_kb_field_changed(o);
        return ok;
    }
    if (strcmp(name, "cursor") == 0) {
        zend_long c = Z_LVAL_P(slot);
        if (c < 0 || c > tf->count) {
            zend_value_error("%s::$cursor must be between 0 and %d", cls, tf->count);
            return false;
        }
        bool ok = refresh(o, tf) && blink_reset(o, tf);
        sl_kb_field_changed(o);
        return ok;
    }
    if (strcmp(name, "maxLength") == 0) {
        zend_long m = Z_LVAL_P(slot);
        if (m < 1 || m > SLATE_TE_MAX_LEN) {
            zend_value_error("%s::$maxLength must be between 1 and %d", cls, SLATE_TE_MAX_LEN);
            return false;
        }
        if (m < tf->count) {
            zend_value_error("%s::$maxLength must be at least the text's length (%d)", cls, tf->count);
            return false;
        }
        return true;
    }
    if (strcmp(name, "reveal") == 0 || strcmp(name, "password") == 0) {
        if (!eye_on(o)) {
            tf->revealed = false;
        }
        bool ok = refresh(o, tf);
        sl_kb_field_changed(o);
        return ok;
    }
    /* $placeholder */
    return draw_content(o, tf);
}

static void text_free(sl_obj_t *o)
{
    tf_t *tf = tf_of(o);
    if (tf->xs) {
        efree(tf->xs);
    }
    efree(tf);
}

static const sl_ctl_ops_t text_ops = {
    .realize = text_realize,
    .touch = text_touch,
    .write = text_write,
    .free = text_free,
};

/* ---- the class ---- */

PHP_METHOD(SlateTextField, __construct)
{
    zval *x, *y;
    zend_long w, max = 64;
    zend_string *text = NULL, *ph = NULL;
    bool password = false, reveal = false;
    ZEND_PARSE_PARAMETERS_START(3, 8)
        Z_PARAM_NUMBER(x)
        Z_PARAM_NUMBER(y)
        Z_PARAM_LONG(w)
        Z_PARAM_OPTIONAL
        Z_PARAM_STR(text)
        Z_PARAM_STR(ph)
        Z_PARAM_LONG(max)
        Z_PARAM_BOOL(password)
        Z_PARAM_BOOL(reveal)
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
    if (w < SLATE_TE_MIN_W || w > 32767) {
        zend_value_error("%s::$w must be between %d and 32767", cls, SLATE_TE_MIN_W);
        RETURN_THROWS();
    }
    if (max < 1 || max > SLATE_TE_MAX_LEN) {
        zend_value_error("%s::$maxLength must be between 1 and %d", cls, SLATE_TE_MAX_LEN);
        RETURN_THROWS();
    }
    int count = text ? slate_te_count(ZSTR_VAL(text), ZSTR_LEN(text)) : 0;
    if (count < 0) {
        zend_value_error("%s::$text must hold only printable Latin-1 characters (U+0020-U+007E, U+00A0-U+00FF)", cls);
        RETURN_THROWS();
    }
    if (count > max) {
        zend_value_error("%s::$text must be at most " ZEND_LONG_FMT " characters", cls, max);
        RETURN_THROWS();
    }
    zval *z = OBJ_PROP(obj, s_off_text);
    zval_ptr_dtor(z);
    if (text) {
        ZVAL_STR_COPY(z, text);
    } else {
        ZVAL_EMPTY_STRING(z);
    }
    z = OBJ_PROP(obj, s_off_ph);
    zval_ptr_dtor(z);
    if (ph) {
        ZVAL_STR_COPY(z, ph);
    } else {
        ZVAL_EMPTY_STRING(z);
    }
    slot_set_long(o, s_off_max, max);
    slot_set_long(o, s_off_cursor, count);
    ZVAL_BOOL(OBJ_PROP(obj, s_off_pw), password);
    ZVAL_BOOL(OBJ_PROP(obj, s_off_reveal), reveal);
    ZVAL_FALSE(OBJ_PROP(obj, s_off_focused));
    obj->handlers->write_property(obj, s_x_name, x, NULL);
    if (!EG(exception)) {
        obj->handlers->write_property(obj, s_y_name, y, NULL);
    }
    if (EG(exception)) {
        RETURN_THROWS();
    }
    o->ctl->w = (int16_t)w;
    o->ctl->h = SLATE_TE_H;
    zval *zw = sl_slot(o, "w"), *zh = sl_slot(o, "h");
    if (zw && zh) {
        zval_ptr_dtor(zw);
        ZVAL_LONG(zw, w);
        zval_ptr_dtor(zh);
        ZVAL_LONG(zh, SLATE_TE_H);
    }
    tf_t *tf = ecalloc(1, sizeof *tf);
    o->ctl->st = tf;
    tf->ring = sl_part_add(o, SLATE_EL_ROUNDRECT, -1);
    tf->bg = sl_part_add(o, SLATE_EL_ROUNDRECT, -1);
    tf->view = sl_part_add(o, SLATE_EL_GROUP, -1);
    tf->text = sl_part_add(o, SLATE_EL_TEXT, tf->view);
    tf->ph = sl_part_add(o, SLATE_EL_TEXT, tf->view);
    tf->dots = sl_part_add(o, SLATE_EL_GROUP, tf->view);
    /* the circles of the dots, reused as the text scrolls (a field wider than the parts allow shows fewer) */
    int nd = (int)((w - 2 * SLATE_TE_PAD) / SLATE_TE_DOT_PITCH) + 2;
    tf->ndots = nd > PARTS_MAX - FIXED_PARTS ? PARTS_MAX - FIXED_PARTS : nd;
    tf->dot0 = o->ctl->nparts;
    for (int j = 0; j < tf->ndots && !EG(exception); j++) {
        sl_part_add(o, SLATE_EL_CIRCLE, tf->dots);
    }
    tf->cursor = sl_part_add(o, SLATE_EL_ROUNDRECT, tf->view);
    tf->eye = sl_part_add(o, SLATE_EL_GROUP, -1);
    tf->arc_up = sl_part_add(o, SLATE_EL_ARC, tf->eye);
    tf->arc_dn = sl_part_add(o, SLATE_EL_ARC, tf->eye);
    tf->pupil = sl_part_add(o, SLATE_EL_CIRCLE, tf->eye);
    tf->slash = sl_part_add(o, SLATE_EL_LINE, tf->eye);
    if (EG(exception)) {
        RETURN_THROWS();
    }
    const struct display_font_entry *f = font_of(o);
    tf->lh = f ? slate_text_bbox(0, 0, " ", f, SLATE_ALIGN_LEFT, 0).y1 : 0;
    tf->built = true;
    measure(o, tf);   /* not realized: nothing is sent */
}

PHP_METHOD(SlateTextField, focus)
{
    ZEND_PARSE_PARAMETERS_NONE();
    sl_obj_t *o = sl_obj(Z_OBJ_P(ZEND_THIS));
    sl_anim_flush();
    if (!focus_to(o)) {
        RETURN_THROWS();
    }
    RETURN_OBJ_COPY(&o->std);
}

PHP_METHOD(SlateTextField, blur)
{
    ZEND_PARSE_PARAMETERS_NONE();
    sl_obj_t *o = sl_obj(Z_OBJ_P(ZEND_THIS));
    sl_anim_flush();
    if (!sl_text_blur(o)) {
        RETURN_THROWS();
    }
    RETURN_OBJ_COPY(&o->std);
}

PHP_METHOD(SlateTextField, onSubmit)
{
    zend_string *t;
    ZEND_PARSE_PARAMETERS_START(1, 1)
        Z_PARAM_STR(t)
    ZEND_PARSE_PARAMETERS_END();
    (void)t;
}

PHP_METHOD(SlateTextField, submitted)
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

ZEND_BEGIN_ARG_INFO_EX(arginfo_text_ctor, 0, 0, 3)
    ZEND_ARG_TYPE_MASK(0, x, T_NUM, NULL)
    ZEND_ARG_TYPE_MASK(0, y, T_NUM, NULL)
    ZEND_ARG_TYPE_INFO(0, w, IS_LONG, 0)
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, text, IS_STRING, 0, "''")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, placeholder, IS_STRING, 0, "''")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, maxLength, IS_LONG, 0, "64")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, password, _IS_BOOL, 0, "false")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, reveal, _IS_BOOL, 0, "false")
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_text_static, 0, 0, IS_STATIC, 0)
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_text_on_submit, 0, 1, IS_VOID, 0)
    ZEND_ARG_TYPE_INFO(0, text, IS_STRING, 0)
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_text_submitted, 0, 1, IS_STATIC, 0)
    ZEND_ARG_OBJ_INFO(0, fn, Closure, 1)
ZEND_END_ARG_INFO()

static const zend_function_entry text_methods[] = {
    PHP_ME(SlateTextField, __construct, arginfo_text_ctor, ZEND_ACC_PUBLIC)
    PHP_ME(SlateTextField, focus, arginfo_text_static, ZEND_ACC_PUBLIC)
    PHP_ME(SlateTextField, blur, arginfo_text_static, ZEND_ACC_PUBLIC)
    PHP_ME(SlateTextField, onSubmit, arginfo_text_on_submit, ZEND_ACC_PUBLIC)
    PHP_ME(SlateTextField, submitted, arginfo_text_submitted, ZEND_ACC_PUBLIC)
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

void sl_text_register(void)
{
    s_x_name = zend_string_init_interned("x", 1, 1);
    s_y_name = zend_string_init_interned("y", 1, 1);
    zend_class_entry ce;
    INIT_NS_CLASS_ENTRY(ce, "Baremetal\\Slate", "TextField", text_methods);
    sl_text_field_ce = zend_register_internal_class_ex(&ce, sl_control_ce);   /* not final: an app may extend it */
    sl_text_field_ce->ce_flags |= ZEND_ACC_NOT_SERIALIZABLE;
    zend_type str = (zend_type)ZEND_TYPE_INIT_CODE(IS_STRING, 0, 0);
    zend_type lng = (zend_type)ZEND_TYPE_INIT_CODE(IS_LONG, 0, 0);
    zend_type b = (zend_type)ZEND_TYPE_INIT_CODE(_IS_BOOL, 0, 0);
    s_off_text = declare(sl_text_field_ce, "text", str, 0);
    s_off_ph = declare(sl_text_field_ce, "placeholder", str, 0);
    s_off_max = declare(sl_text_field_ce, "maxLength", lng, 0);
    s_off_cursor = declare(sl_text_field_ce, "cursor", lng, 0);
    s_off_pw = declare(sl_text_field_ce, "password", b, 0);
    s_off_reveal = declare(sl_text_field_ce, "reveal", b, 0);
    s_off_focused = declare(sl_text_field_ce, "focused", b, ZEND_ACC_READONLY);
    sl_ctl_class(sl_text_field_ce, SL_TEXT_FIELD, &text_ops);
}

#endif
