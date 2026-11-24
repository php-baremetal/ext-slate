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
 * The on-screen keyboard of the focused TextField (php_slate_ctl_text.c): no PHP object, engine elements of its own
 * in the Slate's top layer (engine.h, Top layer; php_slate.c makes it: sl_top_layer()), its rules and layouts
 * keyboard.c's. It opens when a field takes the focus (sl_kb_show) and closes when no field has it (sl_kb_hide).
 *
 * Built at the first opening in an engine generation (until the Slate stops), from the Slate's theme: a GROUP in the
 * top layer holding, bottom to top,
 *   - Rect: the panel (a ROUNDRECT (0, 0, sw, H) in bg, H = 4 keyH + 5 keyGap) and a LINE in border along its top;
 *     the group at y = sh (off the screen) while closed, at sh - H open;
 *   - Round: a ROUNDRECT of the whole screen in bg, the copy of the field (well, a 1.5 px border in accent, a view
 *     GROUP with CLIP holding the text, the placeholder, the dots and the cursor, as the field draws them; the
 *     cursor blinks with the field's, sl_kb_cursor(), whose own cursor is then not drawn) and the x key (a
 *     ROUNDRECT 44 x 44 in key and two LINEs) inside the copy at its right; the group at OPACITY 0 while closed;
 *   - 33 key places (a ROUNDRECT in key, accent for Enter, radius 8, its FILL eased in 80 ms for the pressed look, and
 *     a TEXT in fontKey, centred), filled from the page shown; the places that hold a drawn key on some page (shift,
 *     backspace, Enter: 5 of them) also have the LINEs of its glyph (an arrow up, an arrow left, an elbow arrow) and
 *     the shift the bar of its lock;
 *   - the accents' popup (a ROUNDRECT in raised with a border in borderStrong, 7 cells and their TEXTs), hidden.
 * The group is hidden (VISIBLE false) while the keyboard is closed: a closed keyboard costs nothing per frame.
 *
 * Opening: Rect: the group rises in 250 ms (OutCubic), and the root of the scene shown (with its open dialogs) rises
 * by lift = max(0, the field's bottom + 4 + 8 - (sh - H)) in the same time, at most the field's top (it never goes
 * above the screen). The field's place in its scene: from one frame of the hit table, its origin less the origin of
 * its highest ancestor with an entry (the root's drawn y cancels out, mid-tween too) plus that ancestor's $y chain;
 * without an entry, the $y chain (Scrolls' positions and a Dialog's panel and content offsets included). focus() of
 * another field computes the lift again. Round: the group fades in in 200 ms. Closing: the reverse (the scene back to
 * 0), the group hidden at the end; at once (show() of another scene, the Slate's stop): the tweens stopped, the final
 * values set.
 *
 * Touch (php_slate_touch.c: sl_touch_route() asks sl_kb_route() at a Pressed before the hit table; the owner
 * SL_OWN_KEYS). While the keyboard is open, a Pressed is the keyboard's on Round (anywhere: nothing reaches the scene),
 * and on Rect inside the panel. On Rect a Pressed elsewhere is the scene's when it hits the focused field (the cursor
 * moves); else the field loses the focus and the rest of that touch reaches nobody (on another field too: a second tap
 * focuses it). The key under the finger is pressed (it follows the finger); the key under the finger at the Released
 * acts: a character (uppercase with the shift; the shift once goes off after it), space, Enter (sl_text_submit:
 * onSubmit(), submitted(), the focus goes), the page keys (the shift goes off), the shift (off -> once; a second tap
 * within 300 ms of the first -> locked; once or locked -> off), x on Round (blur). Backspace acts at the Pressed and
 * repeats after 400 ms every 80 ms while the finger stays on it (SL_TIMER_REPEAT, shared with the Stepper); a finger
 * that slides onto it does nothing. A press of 400 ms on a e i o u y c n s (either case; SL_TIMER_LONG) opens the
 * popup of its accents: no cell is pressed until the finger goes onto one (the popup's box, grown by key_h on the side
 * away from the key; lifted in place: nothing is typed), the one under it at the Released is typed, nothing
 * outside them. Keys write to the focused field directly (sl_text_insert, sl_text_backspace, sl_text_submit,
 * sl_text_blur), never through the scene's touch.
 *
 * The timers' slots hold no object (NULL): the keyboard clears only its own work (sl_ctl_timer_clear_for(slot,
 * NULL)), as the rule of the shared slots says (php_slate.h).
 *
 * Its state is one persistent block (K), allocated at the first opening and freed when the Slate stops (sl_kb_stop):
 * a Slate that never opens the keyboard spends no memory on it.
 */
#include <math.h>
#include <string.h>

#include "php.h"

#include "controls.h"
#include "keyboard.h"
#include "php_slate.h"
#include "raster.h"
#include "textedit.h"

#if SLATE_HAS_CONTROLS

#define KEY_RADIUS 8
#define LINES_MAX 4            /* the glyph of a drawn key (Enter 4, the shift 3 and its bar, backspace 3) */
#define DOTS_MAX 40            /* the dots of the copy of the field (Round) */
#define POP_PAD 4              /* the popup's frame around its cells */
#define CLOSE_KEY (-2)         /* K->pressed: the x key (Round) */

enum { SHIFT_OFF, SHIFT_ONCE, SHIFT_LOCK };

typedef struct {
    uint32_t gen;              /* the engine generation it is built in */
    bool round;
    int sw, sh, H, oy;         /* the screen; Rect: the panel's height; the group's y when open (Rect: sh - H) */
    int key_h, gap, lh;        /* lh: the font's line */
    uint32_t c[15];
    const struct display_font_entry *font;
    /* the elements (0: none) */
    uint32_t group, panel, line;
    uint32_t fbg, fview, ftext, fph, fdots, fdot[DOTS_MAX], fcur, xbg, xl[2];
    int ndots, fview_w;
    uint32_t kbg[SLATE_KB_KEYS_MAX], ktx[SLATE_KB_KEYS_MAX], kln[SLATE_KB_KEYS_MAX][LINES_MAX];
    uint8_t nln[SLATE_KB_KEYS_MAX];
    uint32_t pop, pcell[SLATE_KB_ACCENTS_MAX], ptx[SLATE_KB_ACCENTS_MAX];
    /* the page */
    slate_kb_layout_t lay;
    const slate_key_t *keys;
    int page, shift;
    int64_t shift_us;          /* the time of the tap that made the shift once */
    /* open / closed */
    bool open;
    uint32_t t_rise, t_hide, t_lift;   /* internal tweens (0: none) */
    uint32_t lift_id;          /* the scene root lifted (Rect; 0: none) */
    int lift;
    int fscroll;               /* the copy's scroll (Round) */
    /* the touch */
    int pressed;               /* the key place pressed, CLOSE_KEY; -1: none */
    bool back;                 /* backspace acted at the Pressed and repeats while pressed */
    int long_key;              /* the key whose long press is armed (-1: none) */
    int lx, ly;                /* the last point of the touch */
    bool popup;
    int pkey, nacc, psel;   /* the popup's key, its cells, the cell pressed (-1: none) */
    uint32_t acc[SLATE_KB_ACCENTS_MAX];
    slate_ctl_box_t pbox;
} kb_t;

static kb_t *K;   /* NULL: never opened since the Slate started */

static bool live(void)
{
    return K && sl_g.engine && K->gen == sl_g.gen && K->group;
}

/* ---- commands ---- */

static bool c_new(uint32_t id, slate_el_kind_t kind)
{
    slate_cmd_t c = { .kind = SLATE_CMD_NEW, .id = id, .el = kind };
    return sl_push(&c);
}

static bool c_set(uint32_t id, slate_prop_t prop, slate_value_t v)
{
    slate_cmd_t c = { .kind = SLATE_CMD_SET, .id = id, .prop = prop, .v = v };
    return sl_push(&c);
}

static bool c_num(uint32_t id, slate_prop_t prop, double v)
{
    return c_set(id, prop, slate_v_num((float)v));
}

static bool c_color(uint32_t id, slate_prop_t prop, uint32_t argb)
{
    return c_set(id, prop, slate_v_color(argb));
}

static bool c_vis(uint32_t id, bool on)
{
    return c_set(id, SLATE_PROP_VISIBLE, slate_v_bool(on));
}

static bool c_add(uint32_t id, uint32_t parent)
{
    slate_cmd_t c = { .kind = SLATE_CMD_ADD, .id = id, .parent = parent };
    return sl_push(&c);
}

static bool c_ease(uint32_t id, uint32_t mask, int ms)
{
    slate_ease_spec_t es = { .mask = mask, .ms = ms, .ease = (uint8_t)SLATE_EASE_OUT_CUBIC };
    slate_cmd_t c = { .kind = SLATE_CMD_EASE, .id = id, .data = &es };
    return sl_push(&c);
}

static bool c_box(uint32_t id, double x, double y, double w, double h)
{
    return c_num(id, SLATE_PROP_X, x) && c_num(id, SLATE_PROP_Y, y) && c_num(id, SLATE_PROP_W, w)
           && c_num(id, SLATE_PROP_H, h);
}

static bool c_line(uint32_t id, double x, double y, double x1, double y1, uint32_t color)
{
    return c_num(id, SLATE_PROP_X, x) && c_num(id, SLATE_PROP_Y, y) && c_num(id, SLATE_PROP_X1, x1)
           && c_num(id, SLATE_PROP_Y1, y1) && c_color(id, SLATE_PROP_COLOR, color) && c_vis(id, true);
}

/* a new element under parent: its id (0 with an exception) */
static uint32_t make(slate_el_kind_t kind, uint32_t parent)
{
    uint32_t id = sl_id_new();
    return c_new(id, kind) && c_add(id, parent) ? id : 0;
}

static bool tween1(uint32_t id, slate_prop_t prop, double to, int ms, bool cb, uint32_t *tid)
{
    slate_tween_prop_t p = { .prop = prop, .type = SLATE_VAL_NUM, .to.num = (float)to };
    return sl_id_tween(id, &p, 1, ms, 0, SLATE_EASE_OUT_CUBIC, 0, 0, cb, tid);
}

static void stop_tween(uint32_t *tid)
{
    if (*tid) {
        sl_part_tween_stop(*tid, false);   /* an exception (no memory) is the caller's */
        *tid = 0;
    }
}

/* ---- the page ---- */

static double local_y(int y)
{
    return y - K->oy;
}

static uint32_t rgb(int token)
{
    return sl_rgb(K->c[token]);
}

static uint32_t key_fill(int i)
{
    return K->keys[i].kind == SLATE_KEY_ENTER ? rgb(SL_T_ACCENT) : rgb(SL_T_KEY);
}

/* the codepoint key i types now (the shift on the letters page) */
static uint32_t key_cp(int i)
{
    uint32_t cp = K->keys[i].cp;
    return K->page == SLATE_KB_LETTERS && K->shift != SHIFT_OFF ? slate_kb_upper(cp) : cp;
}

static void utf8(uint32_t cp, char out[3])
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        out[1] = 0;
    } else {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        out[2] = 0;
    }
}

static bool draw_label(int i)
{
    const slate_key_t *k = &K->keys[i];
    char buf[3] = { 0 };
    const char *s = "";
    if (k->kind == SLATE_KEY_CHAR) {
        utf8(key_cp(i), buf);
        s = buf;
    } else if (k->kind == SLATE_KEY_PAGE && k->label) {
        s = k->label;
    }
    return c_set(K->ktx[i], SLATE_PROP_TEXT, slate_v_text(s));
}

/* the glyph of a drawn key (the lines hidden for any other key) */
static bool draw_glyph(int i)
{
    int n = K->nln[i];
    if (!n) {
        return true;
    }
    int kind = i < K->lay.n ? K->keys[i].kind : -1;
    const slate_ctl_box_t *b = &K->lay.key[i];
    double cx = b->x + b->w / 2.0, cy = local_y(b->y) + b->h / 2.0;
    double s = fmin(b->w, b->h) / 5.0;
    s = s < 5 ? 5 : s > 10 ? 10 : s;
    const uint32_t *ln = K->kln[i];
    int used = 0;
    bool ok = true;
    if (kind == SLATE_KEY_SHIFT) {
        uint32_t col = rgb(K->shift == SHIFT_OFF ? SL_T_TEXT : SL_T_ACCENT);
        ok = c_line(ln[0], cx, cy - s, cx, cy + s * 0.8, col)
             && c_line(ln[1], cx - s * 0.75, cy - s * 0.25, cx, cy - s, col)
             && c_line(ln[2], cx + s * 0.75, cy - s * 0.25, cx, cy - s, col);
        used = 3;
        if (ok && K->shift == SHIFT_LOCK && n > 3) {
            ok = c_line(ln[3], cx - s * 0.75, cy + s * 0.8 + 4, cx + s * 0.75, cy + s * 0.8 + 4, col);
            used = 4;
        }
    } else if (kind == SLATE_KEY_BACK) {
        uint32_t col = rgb(SL_T_TEXT);
        ok = c_line(ln[0], cx - s, cy, cx + s, cy, col) && c_line(ln[1], cx - s, cy, cx - s * 0.3, cy - s * 0.7, col)
             && c_line(ln[2], cx - s, cy, cx - s * 0.3, cy + s * 0.7, col);
        used = 3;
    } else if (kind == SLATE_KEY_ENTER && n >= 4) {
        uint32_t col = rgb(SL_T_ON_ACCENT);
        ok = c_line(ln[0], cx + s, cy - s, cx + s, cy + s * 0.3, col)
             && c_line(ln[1], cx + s, cy + s * 0.3, cx - s, cy + s * 0.3, col)
             && c_line(ln[2], cx - s, cy + s * 0.3, cx - s * 0.4, cy - s * 0.3, col)
             && c_line(ln[3], cx - s, cy + s * 0.3, cx - s * 0.4, cy + s * 0.9, col);
        used = 4;
    }
    for (int j = used; ok && j < n; j++) {
        ok = c_vis(ln[j], false);
    }
    return ok;
}

static bool draw_key(int i)
{
    if (i >= K->lay.n) {
        return c_vis(K->kbg[i], false) && c_vis(K->ktx[i], false) && draw_glyph(i);
    }
    const slate_ctl_box_t *b = &K->lay.key[i];
    bool enter = K->keys[i].kind == SLATE_KEY_ENTER;
    return c_box(K->kbg[i], b->x, local_y(b->y), b->w, b->h) && c_color(K->kbg[i], SLATE_PROP_FILL, key_fill(i))
           && c_vis(K->kbg[i], true) && c_num(K->ktx[i], SLATE_PROP_X, b->x + b->w / 2.0)
           && c_num(K->ktx[i], SLATE_PROP_Y, local_y(b->y) + (b->h - K->lh) / 2)
           && c_color(K->ktx[i], SLATE_PROP_COLOR, rgb(enter ? SL_T_ON_ACCENT : SL_T_TEXT)) && draw_label(i)
           && c_vis(K->ktx[i], true) && draw_glyph(i);
}

/* the layout of K->page, and every key place drawn from it */
static bool draw_page(void)
{
    int rows[SLATE_KB_ROWS];
    slate_kb_page(K->page, &K->keys, rows);
    if (K->round) {
        slate_kb_layout_round(K->sw, K->sh, K->key_h, K->gap, K->page, &K->lay);
    } else {
        slate_kb_layout_rect(K->sw, K->sh, K->key_h, K->gap, K->page, &K->lay);
    }
    for (int i = 0; i < SLATE_KB_KEYS_MAX; i++) {
        if (!draw_key(i)) {
            return false;
        }
    }
    return true;
}

/* after a change of the shift: the letters' labels and the shift's glyph */
static bool draw_shift(void)
{
    if (K->page != SLATE_KB_LETTERS) {
        return true;
    }
    for (int i = 0; i < K->lay.n; i++) {
        if ((K->keys[i].kind == SLATE_KEY_CHAR && !draw_label(i))
            || (K->keys[i].kind == SLATE_KEY_SHIFT && !draw_glyph(i))) {
            return false;
        }
    }
    return true;
}

/* ---- the copy of the field (Round) ---- */

static bool draw_copy(sl_obj_t *f)
{
    if (!K->round || !f) {
        return true;
    }
    const char *s;
    size_t n;
    int cur;
    bool dots;
    const struct display_font_entry *font;
    sl_text_state(f, &s, &n, &cur, &dots, &font);
    int count = slate_te_count(s, n);
    if (count < 0) {
        count = 0;
        n = 0;
    }
    cur = cur < 0 ? 0 : cur > count ? count : cur;
    int *xs = emalloc(((size_t)count + 1) * sizeof *xs);
    xs[0] = 0;
    if (n) {
        slate_te_xs(font, s, n, dots, xs);
    }
    K->fscroll = slate_te_scroll(K->fscroll, xs[cur], xs[count], K->fview_w, SLATE_TE_PAD);
    zval rv;
    zval *ph = zend_read_property(f->std.ce, &f->std, "placeholder", sizeof("placeholder") - 1, 1, &rv);
    bool ok = c_set(K->ftext, SLATE_PROP_TEXT, slate_v_text(n ? s : ""))
              && c_num(K->ftext, SLATE_PROP_X, -K->fscroll) && c_vis(K->ftext, !dots)
              && c_set(K->fph, SLATE_PROP_TEXT,
                       slate_v_text(ph && Z_TYPE_P(ph) == IS_STRING ? Z_STRVAL_P(ph) : ""))
              && c_vis(K->fph, count == 0) && c_vis(K->fdots, dots)
              && c_num(K->fcur, SLATE_PROP_X, xs[cur] - K->fscroll - SLATE_TE_CURSOR_W / 2);
    if (ok && dots) {
        int first = K->fscroll / SLATE_TE_DOT_PITCH;
        for (int j = 0; ok && j < K->ndots; j++) {
            int k = first + j;
            ok = c_vis(K->fdot[j], k < count)
                 && c_num(K->fdot[j], SLATE_PROP_X, k * SLATE_TE_DOT_PITCH + SLATE_TE_DOT_PITCH / 2 - K->fscroll);
        }
    }
    efree(xs);
    return ok;
}

/* ---- building ---- */

/* the lines key place i needs over the three pages */
static int lines_of(int i)
{
    int most = 0;
    for (int p = SLATE_KB_LETTERS; p <= SLATE_KB_SYMBOLS; p++) {
        const slate_key_t *keys;
        int rows[SLATE_KB_ROWS];
        if (i >= slate_kb_page(p, &keys, rows)) {
            continue;
        }
        int kind = keys[i].kind;
        int need = kind == SLATE_KEY_SHIFT || kind == SLATE_KEY_ENTER ? 4 : kind == SLATE_KEY_BACK ? 3 : 0;
        most = need > most ? need : most;
    }
    return most;
}

static bool line_part(uint32_t id)
{
    return c_num(id, SLATE_PROP_WIDTH, 2) && c_set(id, SLATE_PROP_CAPS, slate_v_enum(SLATE_CAPS_ROUND));
}

static bool build_round(const sl_theme_t *th)
{
    slate_kb_layout_t l;
    slate_kb_layout_round(K->sw, K->sh, K->key_h, K->gap, SLATE_KB_LETTERS, &l);
    slate_ctl_box_t fb = l.field, cb = l.close;
    K->fview_w = fb.w - 2 * SLATE_TE_PAD - SLATE_TE_EYE;
    if (K->fview_w < 1) {
        K->fview_w = 1;
    }
    int nd = K->fview_w / SLATE_TE_DOT_PITCH + 2;
    K->ndots = nd > DOTS_MAX ? DOTS_MAX : nd;
    double ty = (SLATE_TE_H - K->lh) / 2;
    if (!(K->fbg = make(SLATE_EL_ROUNDRECT, K->group)) || !c_box(K->fbg, fb.x, fb.y, fb.w, SLATE_TE_H)
        || !c_num(K->fbg, SLATE_PROP_RADIUS, th->radius) || !c_color(K->fbg, SLATE_PROP_FILL, rgb(SL_T_WELL))
        || !c_num(K->fbg, SLATE_PROP_BORDER, 1.5) || !c_color(K->fbg, SLATE_PROP_BORDER_COLOR, rgb(SL_T_ACCENT))
        || !(K->fview = make(SLATE_EL_GROUP, K->group))
        || !c_box(K->fview, fb.x + SLATE_TE_PAD, fb.y, K->fview_w, SLATE_TE_H)
        || !c_set(K->fview, SLATE_PROP_CLIP, slate_v_bool(true))
        || !(K->ftext = make(SLATE_EL_TEXT, K->fview)) || !c_set(K->ftext, SLATE_PROP_FONT, slate_v_font(K->font))
        || !c_color(K->ftext, SLATE_PROP_COLOR, rgb(SL_T_TEXT)) || !c_num(K->ftext, SLATE_PROP_Y, ty)
        || !(K->fph = make(SLATE_EL_TEXT, K->fview)) || !c_set(K->fph, SLATE_PROP_FONT, slate_v_font(K->font))
        || !c_color(K->fph, SLATE_PROP_COLOR, rgb(SL_T_TEXT_MUTED)) || !c_num(K->fph, SLATE_PROP_Y, ty)
        || !(K->fdots = make(SLATE_EL_GROUP, K->fview))) {
        return false;
    }
    for (int j = 0; j < K->ndots; j++) {
        if (!(K->fdot[j] = make(SLATE_EL_CIRCLE, K->fdots)) || !c_num(K->fdot[j], SLATE_PROP_Y, SLATE_TE_H / 2)
            || !c_num(K->fdot[j], SLATE_PROP_R, SLATE_TE_DOT_R)
            || !c_color(K->fdot[j], SLATE_PROP_FILL, rgb(SL_T_TEXT))) {
            return false;
        }
    }
    double cx = cb.x + cb.w / 2.0, cy = cb.y + cb.h / 2.0;
    return (K->fcur = make(SLATE_EL_ROUNDRECT, K->fview)) && c_box(K->fcur, 0, ty, SLATE_TE_CURSOR_W, K->lh)
           && c_num(K->fcur, SLATE_PROP_RADIUS, 1) && c_color(K->fcur, SLATE_PROP_FILL, rgb(SL_T_ACCENT))
           && (K->xbg = make(SLATE_EL_ROUNDRECT, K->group)) && c_box(K->xbg, cb.x, cb.y, cb.w, cb.h)
           && c_num(K->xbg, SLATE_PROP_RADIUS, KEY_RADIUS) && c_color(K->xbg, SLATE_PROP_FILL, rgb(SL_T_KEY))
           && (K->xl[0] = make(SLATE_EL_LINE, K->group)) && line_part(K->xl[0])
           && c_line(K->xl[0], cx - 7, cy - 7, cx + 7, cy + 7, rgb(SL_T_TEXT))
           && (K->xl[1] = make(SLATE_EL_LINE, K->group)) && line_part(K->xl[1])
           && c_line(K->xl[1], cx - 7, cy + 7, cx + 7, cy - 7, rgb(SL_T_TEXT))
           && c_ease(K->xbg, 1u << SLATE_PROP_FILL, SLATE_CTL_PRESS_MS);
}

/* the elements, once per engine generation; false with an exception */
static bool build(void)
{
    zend_object *tho = sl_theme_current();
    int sw, sh;
    if (!tho || !sl_screen(&sw, &sh)) {
        return true;   /* never with a running Slate */
    }
    const sl_theme_t *th = sl_theme_of(tho);
    if (!K) {
        K = pemalloc(sizeof *K, 1);
    }
    memset(K, 0, sizeof *K);
    K->pressed = K->long_key = -1;
    K->round = th->shape == 1;
    K->sw = sw;
    K->sh = sh;
    K->key_h = th->key_h;
    K->gap = th->key_gap;
    K->H = 4 * th->key_h + 5 * th->key_gap;
    K->oy = K->round ? 0 : sh - K->H;
    memcpy(K->c, th->c, sizeof K->c);
    K->font = th->font_key;
    K->lh = K->font ? slate_text_bbox(0, 0, " ", K->font, SLATE_ALIGN_LEFT, 0).y1 : 0;
    uint32_t layer = sl_top_layer();
    if (!layer) {
        return false;
    }
    uint32_t g = sl_id_new();
    if (!c_new(g, SLATE_EL_GROUP) || !c_vis(g, false)
        || !(K->round ? c_num(g, SLATE_PROP_OPACITY, 0) : c_num(g, SLATE_PROP_Y, sh))) {
        return false;
    }
    /* flat group (SLATE_PROP_FLAT), as a Dialog's panel: on Round each part is drawn with its own opacity during the
     * fade instead of composing the whole keyboard apart at every frame (37-38 ms a frame against 62-64 on the board) */
    if (!c_set(g, SLATE_PROP_FLAT, slate_v_bool(true))) {
        return false;
    }
    K->group = g;
    K->gen = sl_g.gen;
    bool ok;
    if (K->round) {
        ok = (K->panel = make(SLATE_EL_ROUNDRECT, g)) && c_box(K->panel, 0, 0, sw, sh)
             && c_color(K->panel, SLATE_PROP_FILL, rgb(SL_T_BG)) && build_round(th);
    } else {
        ok = (K->panel = make(SLATE_EL_ROUNDRECT, g)) && c_box(K->panel, 0, 0, sw, K->H)
             && c_color(K->panel, SLATE_PROP_FILL, rgb(SL_T_BG)) && (K->line = make(SLATE_EL_LINE, g))
             && c_num(K->line, SLATE_PROP_WIDTH, 1) && c_line(K->line, 0, 0.5, sw, 0.5, rgb(SL_T_BORDER));
    }
    for (int i = 0; ok && i < SLATE_KB_KEYS_MAX; i++) {
        ok = (K->kbg[i] = make(SLATE_EL_ROUNDRECT, g)) && c_num(K->kbg[i], SLATE_PROP_RADIUS, KEY_RADIUS)
             && (K->ktx[i] = make(SLATE_EL_TEXT, g)) && c_set(K->ktx[i], SLATE_PROP_FONT, slate_v_font(K->font))
             && c_set(K->ktx[i], SLATE_PROP_ALIGN, slate_v_enum(SLATE_ALIGN_CENTER));
        K->nln[i] = (uint8_t)lines_of(i);
        for (int j = 0; ok && j < K->nln[i]; j++) {
            ok = (K->kln[i][j] = make(SLATE_EL_LINE, g)) && line_part(K->kln[i][j]);
        }
    }
    ok = ok && (K->pop = make(SLATE_EL_ROUNDRECT, g)) && c_num(K->pop, SLATE_PROP_RADIUS, KEY_RADIUS + POP_PAD)
         && c_color(K->pop, SLATE_PROP_FILL, rgb(SL_T_RAISED)) && c_num(K->pop, SLATE_PROP_BORDER, 1)
         && c_color(K->pop, SLATE_PROP_BORDER_COLOR, rgb(SL_T_BORDER_STRONG)) && c_vis(K->pop, false);
    for (int j = 0; ok && j < SLATE_KB_ACCENTS_MAX; j++) {
        ok = (K->pcell[j] = make(SLATE_EL_ROUNDRECT, g)) && c_num(K->pcell[j], SLATE_PROP_RADIUS, KEY_RADIUS)
             && c_vis(K->pcell[j], false) && (K->ptx[j] = make(SLATE_EL_TEXT, g))
             && c_set(K->ptx[j], SLATE_PROP_FONT, slate_v_font(K->font))
             && c_set(K->ptx[j], SLATE_PROP_ALIGN, slate_v_enum(SLATE_ALIGN_CENTER)) && c_vis(K->ptx[j], false);
    }
    /* the first page, then the pressed look's ease (after the first values: nothing fades in) */
    ok = ok && draw_page();
    for (int i = 0; ok && i < SLATE_KB_KEYS_MAX; i++) {
        ok = c_ease(K->kbg[i], 1u << SLATE_PROP_FILL, SLATE_CTL_PRESS_MS);
    }
    ok = ok && c_add(g, layer);
    if (!ok) {
        K->group = 0;   /* built again at the next opening (what was made stays until the Slate stops) */
    }
    return ok;
}

/* ---- the pressed look, the popup, the timers ---- */

static bool look(int i, bool down)
{
    if (i == CLOSE_KEY) {
        uint32_t f = rgb(SL_T_KEY);
        return !K->xbg || c_color(K->xbg, SLATE_PROP_FILL, down ? slate_ctl_pressed(f, K->c[SL_T_TEXT]) : f);
    }
    if (i < 0 || i >= K->lay.n) {
        return true;
    }
    uint32_t f = key_fill(i);
    return c_color(K->kbg[i], SLATE_PROP_FILL, down ? slate_ctl_pressed(f, K->c[SL_T_TEXT]) : f);
}

static void timers_off(void)
{
    sl_ctl_timer_clear_for(SL_TIMER_LONG, NULL);
    sl_ctl_timer_clear_for(SL_TIMER_REPEAT, NULL);
    K->long_key = -1;
    K->back = false;
}

static bool draw_popup_sel(void)
{
    bool ok = true;
    for (int j = 0; ok && j < K->nacc; j++) {
        bool sel = j == K->psel;
        ok = c_color(K->pcell[j], SLATE_PROP_FILL, rgb(sel ? SL_T_ACCENT : SL_T_KEY))
             && c_color(K->ptx[j], SLATE_PROP_COLOR, rgb(sel ? SL_T_ON_ACCENT : SL_T_TEXT));
    }
    return ok;
}

static bool popup_hide(void)
{
    if (!K->popup) {
        return true;
    }
    K->popup = false;
    bool ok = c_vis(K->pop, false);
    for (int j = 0; ok && j < K->nacc; j++) {
        ok = c_vis(K->pcell[j], false) && c_vis(K->ptx[j], false);
    }
    K->nacc = 0;
    return ok;
}

static bool popup_show(int k)
{
    int n = slate_kb_accents(key_cp(k), K->acc);
    if (n <= 0) {
        return true;
    }
    K->popup = true;
    K->pkey = k;
    K->nacc = n;
    K->pbox = slate_kb_popup(&K->lay, k, n, K->sw);
    K->psel = -1;   /* nothing until the finger goes onto a cell: lifted in place, it types nothing */
    const slate_ctl_box_t *b = &K->pbox;
    int cw = K->lay.key[k].w;
    bool ok = c_box(K->pop, b->x - POP_PAD, local_y(b->y) - POP_PAD, b->w + 2 * POP_PAD, b->h + 2 * POP_PAD)
              && c_vis(K->pop, true);
    for (int j = 0; ok && j < n; j++) {
        char buf[3];
        utf8(K->acc[j], buf);
        double x0 = b->x + j * (cw + K->lay.gap);
        ok = c_box(K->pcell[j], x0, local_y(b->y), cw, b->h) && c_vis(K->pcell[j], true)
             && c_num(K->ptx[j], SLATE_PROP_X, x0 + cw / 2.0)
             && c_num(K->ptx[j], SLATE_PROP_Y, local_y(b->y) + (b->h - K->lh) / 2)
             && c_set(K->ptx[j], SLATE_PROP_TEXT, slate_v_text(buf)) && c_vis(K->ptx[j], true);
    }
    return ok && draw_popup_sel();
}

/* the popup's cell under (x, y), -1: none. The popup's own box, grown by key_h only on the side away from its key
   (a finger going past it still picks a cell; the key's side never does: lifted on the key, nothing is typed) */
static int popup_cell(int x, int y)
{
    const slate_ctl_box_t *b = &K->pbox;
    if (K->nacc <= 0 || b->w <= 0 || x < b->x || x >= b->x + b->w) {
        return -1;
    }
    bool above = K->pkey >= 0 && b->y < K->lay.key[K->pkey].y;
    int y0 = above ? b->y - K->lay.key_h : b->y, y1 = above ? b->y + b->h : b->y + b->h + K->lay.key_h;
    if (y < y0 || y >= y1) {
        return -1;
    }
    return (x - b->x) * K->nacc / b->w;
}

/* SL_TIMER_LONG: the long press of the key still pressed opens its accents (the key's pressed look goes) */
static void long_due(zend_object *obj)
{
    (void)obj;
    if (!live() || !K->open || K->long_key < 0 || K->long_key != K->pressed || K->popup) {
        return;
    }
    sl_anim_flush();
    int k = K->long_key;
    K->long_key = -1;
    if (look(k, false)) {
        popup_show(k);
    }
}

/* SL_TIMER_REPEAT: backspace again while the finger stays on it */
static void repeat_due(zend_object *obj)
{
    (void)obj;
    sl_obj_t *f = sl_text_focused();
    if (!live() || !K->open || !K->back || !f) {
        return;
    }
    sl_anim_flush();
    if (sl_ctl_timer_set(SL_TIMER_REPEAT, SLATE_KB_REPEAT_MS, repeat_due, NULL)) {
        sl_text_backspace(f);   /* an exception from onChange() stops the timer's pass there */
    }
}

/* the long press of key place i, when its key has accents */
static bool arm_long(int i)
{
    K->long_key = -1;
    sl_ctl_timer_clear_for(SL_TIMER_LONG, NULL);
    uint32_t acc[SLATE_KB_ACCENTS_MAX];
    if (i < 0 || i >= K->lay.n || K->keys[i].kind != SLATE_KEY_CHAR || slate_kb_accents(key_cp(i), acc) <= 0) {
        return true;
    }
    K->long_key = i;
    return sl_ctl_timer_set(SL_TIMER_LONG, SLATE_KB_LONG_MS, long_due, NULL);
}

/* the key place (or the x) under (x, y); -1: none */
static int key_at(int x, int y)
{
    if (K->round) {
        const slate_ctl_box_t *c = &K->lay.close;
        if (x >= c->x && x < c->x + c->w && y >= c->y && y < c->y + c->h) {
            return CLOSE_KEY;
        }
    }
    return slate_kb_hit(&K->lay, x, y);
}

/* the pressed key becomes i (its look follows; leaving backspace stops its repeat, leaving a key its long press) */
static bool press_to(int i)
{
    if (K->pressed == i) {
        return true;
    }
    int was = K->pressed;
    K->pressed = i;
    if (K->back) {
        K->back = false;
        sl_ctl_timer_clear_for(SL_TIMER_REPEAT, NULL);
    }
    return look(was, false) && look(i, true) && arm_long(i);
}

/* ---- the actions ---- */

static bool set_shift(int shift)
{
    if (K->shift == shift) {
        return true;
    }
    K->shift = shift;
    return draw_shift();
}

/* key place i acts (the Released on it); the state first, the field (PHP) last */
static void act(int i, int64_t t_us)
{
    sl_obj_t *f = sl_text_focused();
    if (!f || i < 0 || i >= K->lay.n) {
        return;
    }
    const slate_key_t *k = &K->keys[i];
    switch (k->kind) {
    case SLATE_KEY_CHAR: {
        uint32_t cp = key_cp(i);
        if (K->shift == SHIFT_ONCE && !set_shift(SHIFT_OFF)) {
            return;
        }
        sl_text_insert(f, cp);
        return;
    }
    case SLATE_KEY_SPACE:
        sl_text_insert(f, ' ');
        return;
    case SLATE_KEY_SHIFT:
        if (K->shift == SHIFT_ONCE && t_us - K->shift_us < (int64_t)SLATE_KB_SHIFT_DOUBLE_MS * 1000) {
            set_shift(SHIFT_LOCK);
        } else if (K->shift != SHIFT_OFF) {
            set_shift(SHIFT_OFF);
        } else {
            K->shift_us = t_us;
            set_shift(SHIFT_ONCE);
        }
        return;
    case SLATE_KEY_PAGE:
        K->page = k->to;
        K->shift = SHIFT_OFF;
        draw_page();
        return;
    case SLATE_KEY_ENTER:
        sl_text_submit(f);
        return;
    default:
        return;
    }
}

static void touch_reset(void);

static void kb_press(const sl_touch_t *p)
{
    if (K->pressed != -1 || K->popup) {
        touch_reset();   /* a touch whose Released was lost */
    }
    K->lx = p->x;
    K->ly = p->y;
    int i = key_at(p->x, p->y);
    if (!press_to(i) || i < 0 || K->keys[i].kind != SLATE_KEY_BACK) {
        return;
    }
    sl_obj_t *f = sl_text_focused();
    K->back = true;
    if (f && sl_ctl_timer_set(SL_TIMER_REPEAT, SLATE_KB_REPEAT_FIRST_MS, repeat_due, NULL)) {
        sl_text_backspace(f);
    }
}

static void kb_move(const sl_touch_t *p)
{
    K->lx = p->x;
    K->ly = p->y;
    if (K->popup) {
        int sel = popup_cell(p->x, p->y);
        if (sel != K->psel) {
            K->psel = sel;
            draw_popup_sel();
        }
        return;
    }
    press_to(key_at(p->x, p->y));
}

static void kb_release(const sl_touch_t *p)
{
    int was = K->pressed;
    K->pressed = -1;
    timers_off();
    if (!look(was, false)) {
        return;
    }
    sl_obj_t *f = sl_text_focused();
    if (K->popup) {
        int sel = popup_cell(p->x, p->y);
        uint32_t cp = sel >= 0 ? K->acc[sel] : 0;
        if (!popup_hide() || sel < 0 || (K->shift == SHIFT_ONCE && !set_shift(SHIFT_OFF))) {
            return;
        }
        if (f) {
            sl_text_insert(f, cp);
        }
        return;
    }
    int i = key_at(p->x, p->y);
    if (i == CLOSE_KEY) {
        if (f) {
            sl_text_blur(f);
        }
        return;
    }
    if (i >= 0 && K->keys[i].kind == SLATE_KEY_BACK) {
        return;   /* backspace acts at its Pressed only */
    }
    act(i, p->t_us);
}

/* the keyboard's touch goes (no action) */
static void touch_reset(void)
{
    int was = K->pressed;
    K->pressed = -1;
    timers_off();
    look(was, false);
    popup_hide();
}

/* ---- opening and closing ---- */

/* The y of e in its scene from the code's values: the $y of e and its ancestors, less the scroll drawn of each Scroll
   above e, plus the offset a control gives its children (sl_ctl_child_y: a Dialog's panel and content), at rest. */
static double chain_y(sl_obj_t *e)
{
    double y = 0;
    for (sl_obj_t *a = e, *child = NULL; a && a->base != SL_SCENE; child = a, a = a->parent) {
        y += sl_slot_num(a, "y");
        if (child && a->base == SL_SCROLL) {
            sl_scroll_sync(a);
            y -= sl_slot_num(a, "scrollY");
        }
        if (child && SL_CTL(a)) {
            y += sl_ctl_child_y(a, child);
        }
    }
    return y;
}

/* The top of field f in its scene's coordinates (the scene root's own y, which the keyboard moves, left out). From
   one frame of the hit table: the field's origin less the origin of its highest ancestor with an entry (both drawn
   in the same frame: the root's drawn y cancels out, whatever the lift tween did), plus that ancestor's place from
   chain_y(). Without an entry (no frame yet): chain_y() of the field. */
static int field_top(sl_obj_t *f)
{
    for (int attempt = 0; attempt < 8; attempt++) {
        int ox, fy, ey;
        uint32_t seq0, seq;
        if (!sl_touch_origin(f->id, &ox, &fy, &seq0)) {
            break;
        }
        sl_obj_t *e = f;
        ey = fy;
        bool mixed = false;
        for (sl_obj_t *a = f->parent; a && a->base != SL_SCENE && !mixed; a = a->parent) {
            int ay;
            if (sl_touch_origin(a->id, &ox, &ay, &seq)) {
                mixed = seq != seq0;   /* the engine published another frame between the lookups: again */
                e = a;
                ey = ay;
            }
        }
        if (!mixed) {
            return fy - ey + (int)lround(chain_y(e));
        }
    }
    return (int)lround(chain_y(f));
}

/* Rect: the scene shown lifted so that f stays above the panel */
static bool lift_to(sl_obj_t *f)
{
    zend_object *scene = sl_shown_scene();
    if (K->round || !scene) {
        return true;
    }
    uint32_t sid = sl_obj(scene)->id;
    int top = field_top(f);
    int lift = top + SLATE_TE_H + SLATE_TE_RING + SLATE_KB_LIFT - (K->sh - K->H);
    if (lift > top) {
        lift = top;   /* a panel that leaves no room: the field's top stays on the screen */
    }
    lift = lift < 0 ? 0 : lift;
    if (lift == K->lift && (sid == K->lift_id || lift == 0)) {
        return true;
    }
    stop_tween(&K->t_lift);
    if (K->lift_id && K->lift_id != sid && !c_num(K->lift_id, SLATE_PROP_Y, 0)) {
        return false;   /* another scene's root (show() closes the keyboard at once: not expected) */
    }
    K->lift_id = sid;
    K->lift = lift;
    return tween1(sid, SLATE_PROP_Y, -lift, SLATE_KB_RISE_MS, false, &K->t_lift);
}

/* the end of the closing: the group hidden */
static void hide_due(zend_object *obj, uint32_t id, bool stopped)
{
    (void)obj;
    if (stopped || !live() || K->t_hide != id) {
        return;
    }
    K->t_hide = 0;
    if (!K->open) {
        K->t_lift = 0;    /* the scene back at 0 in the same time */
        K->lift_id = 0;
        c_vis(K->group, false);
    }
}

bool sl_kb_show(sl_obj_t *f)
{
    if (!sl_g.engine || !f) {
        return true;
    }
    sl_anim_flush();
    if (!live() && !build()) {
        return false;
    }
    if (!live()) {
        return true;
    }
    if (!K->open) {
        K->open = true;
        K->fscroll = 0;
        if (K->t_hide) {
            sl_ctl_unwait(K->t_hide);
            stop_tween(&K->t_hide);
        }
        stop_tween(&K->t_rise);
        if (K->page != SLATE_KB_LETTERS || K->shift != SHIFT_OFF) {
            K->page = SLATE_KB_LETTERS;
            K->shift = SHIFT_OFF;
            if (!draw_page()) {
                return false;
            }
        }
        if (!c_vis(K->group, true)
            || !(K->round ? tween1(K->group, SLATE_PROP_OPACITY, 1, SLATE_KB_FADE_MS, false, &K->t_rise)
                          : tween1(K->group, SLATE_PROP_Y, K->oy, SLATE_KB_RISE_MS, false, &K->t_rise))) {
            return false;
        }
    }
    /* the copy's cursor on (the field's blink starts on with the focus; it may have closed in the off phase) */
    return lift_to(f) && draw_copy(f) && (!K->round || c_num(K->fcur, SLATE_PROP_OPACITY, 1));
}

void sl_kb_hide(bool now)
{
    if (!K) {
        return;
    }
    if (!live()) {
        /* no engine (stop()), or not built in this one: only the state goes */
        K->group = 0;
        K->open = false;
        K->pressed = K->long_key = -1;
        K->back = K->popup = false;
        K->nacc = 0;
        K->t_rise = K->t_hide = K->t_lift = 0;
        K->lift = 0;
        K->lift_id = 0;
        return;
    }
    if (!K->open && (!now || (!K->t_hide && !K->lift_id))) {
        return;   /* closed (closing: only now ends it) */
    }
    bool was_open = K->open;
    K->open = false;
    if (sl_touch_st.owner == SL_OWN_KEYS) {
        sl_touch_st.owner = SL_OWN_DEAD;   /* the rest of its touch reaches nobody (a keyboard opened again too) */
    }
    touch_reset();
    stop_tween(&K->t_rise);
    stop_tween(&K->t_lift);
    if (now) {
        if (K->t_hide) {
            sl_ctl_unwait(K->t_hide);
            stop_tween(&K->t_hide);
        }
        c_vis(K->group, false);
        c_num(K->group, K->round ? SLATE_PROP_OPACITY : SLATE_PROP_Y, K->round ? 0 : K->sh);
        if (K->lift_id) {
            c_num(K->lift_id, SLATE_PROP_Y, 0);
        }
        K->lift = 0;
        K->lift_id = 0;
        return;
    }
    if (!was_open) {
        return;
    }
    if (K->lift_id && K->lift) {
        tween1(K->lift_id, SLATE_PROP_Y, 0, SLATE_KB_RISE_MS, false, &K->t_lift);   /* lift_id kept until the end */
    }
    K->lift = 0;
    bool ok = K->round ? tween1(K->group, SLATE_PROP_OPACITY, 0, SLATE_KB_FADE_MS, true, &K->t_hide)
                       : tween1(K->group, SLATE_PROP_Y, K->sh, SLATE_KB_RISE_MS, true, &K->t_hide);
    if (ok && K->t_hide) {
        sl_ctl_wait(K->t_hide, NULL, hide_due, K->round ? SLATE_KB_FADE_MS : SLATE_KB_RISE_MS);
    }
}

void sl_kb_field_changed(sl_obj_t *f)
{
    if (live() && K->open && K->round && f && f == sl_text_focused()) {
        draw_copy(f);
    }
}

void sl_kb_cursor(sl_obj_t *f, bool on)
{
    if (sl_kb_covers() && f && f == sl_text_focused()) {
        c_num(K->fcur, SLATE_PROP_OPACITY, on ? 1 : 0);   /* an exception (no memory) is the caller's */
    }
}

bool sl_kb_covers(void)
{
    return live() && K->open && K->round;
}

void sl_kb_raise(uint32_t layer)
{
    if (!live() || !layer) {
        return;
    }
    slate_cmd_t rm = { .kind = SLATE_CMD_REMOVE, .id = K->group };
    if (sl_push(&rm)) {
        c_add(K->group, layer);
    }
}

void sl_kb_stop(void)
{
    if (K) {
        pefree(K, 1);
        K = NULL;
    }
}

bool sl_kb_route(int kind, const sl_touch_t *p, zend_object *scene)
{
    sl_touch_state_t *st = &sl_touch_st;
    if (kind == SL_TOUCH_PRESS) {
        sl_obj_t *f = sl_text_focused();
        if (!live() || !K->open || !f) {
            return false;
        }
        sl_anim_flush();
        if (!K->round && p->y < K->sh - K->H) {
            if (sl_touch_hit(p->x, p->y, scene) == f) {
                return false;   /* the focused field: the scene's (the cursor moves) */
            }
            st->owner = SL_OWN_DEAD;   /* a tap outside: the focus goes, the rest of the touch reaches nobody */
            st->taken = true;
            sl_text_blur(f);
            return true;
        }
        st->owner = SL_OWN_KEYS;
        st->taken = true;   /* its Gesture is not the scene's either */
        st->press = st->last = *p;
        kb_press(p);
        return true;
    }
    st->last = *p;
    if (!live() || !K->open) {
        return true;   /* closed meanwhile: the rest of the touch reaches nobody */
    }
    sl_anim_flush();
    if (kind == SL_TOUCH_RELEASE) {
        kb_release(p);
    } else {
        kb_move(p);
    }
    return true;
}

#endif
