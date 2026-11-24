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
 * Card (a Control, php_slate_control.c): a themed container, w x h from its constructor, whose PHP children (add(),
 * remove()) live in the card's coordinates and are cut to its rectangle. Its parts, bottom to top:
 *   - bg: a ROUNDRECT 0..w x h, radius the theme's + 4, after $variant:
 *       Plain: surface, a border of 1 in border;
 *       Gradient: a vertical gradient from surface 4 % toward white (top) to surface (bottom), a border of 1 in
 *         border; without the gradients built, surface (as Plain);
 *       Outline: no fill (the text's RGB at alpha 0, so the pressed look only slides the alpha), a border of 1 in
 *         borderStrong.
 *     $shadow is Group's ?Shadow, but a Card's goes to bg (push_set of php_slate_elements.c asks
 *     sl_card_shadow_part()), outside the content's clip, so it is not cut away. The constructor's bool: true sets
 *     new Shadow(0, 10, 30, black at 50 %) (CARD_SHADOW_*), false null; without the shadows built a Shadow cannot be
 *     made (its constructor throws), so true leaves it null, without an error.
 *     $selected: its border 1.5 in accent. FILL eases in SLATE_CTL_PRESS_MS (the pressed look), BORDER and
 *     BORDER_COLOR in SELECT_MS: an element has one EASE setting, so the card sends the EASE of the change's time
 *     before its SETs, and only when it differs from the last one sent (a jump, a change of $variant: none);
 *   - veil: a ROUNDRECT as bg, accent at 10 %, OPACITY 0, 1 with $selected, eased in SELECT_MS;
 *   - content: a GROUP 0..w x h with CLIP, the engine parent of the PHP children (ops->child_parent). The engine's
 *     clip is a rectangle (scene.h): in the corners a child that reaches the edge shows a few pixels past the curve
 *     (the docs: keep content radius px from the corners).
 *
 * The touch. A Card takes the touch only when it has an action: $touchable is false by default (the class redeclares
 * Element's) and becomes true by itself when the class overrides onTap() (decided once, when the object is made) or
 * an on(TouchType::Tap) callback is set (sl_card_tap_changed(), called by on() and off() of Tap: false again at
 * off(Tap) without onTap()). A write of $touchable by the code (sl_card_touch_written(), from the elements' write)
 * wins from then on, true or false, and so does a subclass that declares its own $touchable. Touchable, the card has
 * the pressed look on bg (slate_ctl_pressed() of its fill; a gradient's stops each, a jump: the engine eases solid
 * colours only). A touchable child is above the card in the hit table: it takes the touch first.
 */
#include <string.h>

#include "php.h"
#include "zend_enum.h"
#include "zend_exceptions.h"

#include "controls.h"
#include "php_slate.h"
#include "raster.h"

#if SLATE_HAS_CONTROLS

static zend_class_entry *sl_card_ce;
static uint32_t s_off_variant, s_off_selected;
static zend_string *s_x_name, *s_y_name, *s_touchable_name, *s_shadow_name;

enum { CV_PLAIN, CV_GRADIENT, CV_OUTLINE };
static const char *const variant_names[] = { "Plain", "Gradient", "Outline" };

#define SELECT_MS 200
#define CARD_SHADOW_ARGB 0x80000000u   /* the constructor's shadow: black at 50 %, (0, 10), blur 30 */
#define CARD_SHADOW_DY 10
#define CARD_SHADOW_BLUR 30
#define VEIL_PCT 10
#define GRAD_PCT 4                /* the top of the gradient: surface this much toward white */

typedef struct {
    bool built;          /* the constructor ran: the parts exist */
    bool explicit_touch; /* $touchable was written by the code (or declared by a subclass): no automatic change */
    bool tap_method;     /* the class overrides onTap() */
    bool auto_write;     /* the card itself writes $touchable now */
    bool down;           /* the pressed look */
    uint32_t gen;        /* the generation whose parts are realized (0: none): no SET before their NEW */
    int ease_ms;         /* the EASE sent to bg (0: none) */
    int bg, veil, content;
} card_t;

static card_t *card_of(const sl_obj_t *o)
{
    return o->ctl && o->base == SL_CARD ? (card_t *)o->ctl->st : NULL;
}

static bool live(const sl_obj_t *o, const card_t *c)
{
    return c && c->built && c->gen == sl_g.gen && sl_realized(o);
}

static int variant_of(sl_obj_t *o)
{
    return sl_enum_case(OBJ_PROP(&o->std, s_off_variant), variant_names, 3);
}

static bool slot_bool(sl_obj_t *o, uint32_t off)
{
    return Z_TYPE_P(OBJ_PROP(&o->std, off)) == IS_TRUE;
}

/* bg's EASE: FILL, BORDER and BORDER_COLOR in ms (0: none, a SET jumps), sent when it differs from the last one. */
static bool ease_bg(sl_obj_t *o, card_t *c, int ms)
{
    if (c->ease_ms == ms) {
        return true;
    }
    c->ease_ms = ms;
    uint32_t mask = ms ? (1u << SLATE_PROP_FILL) | (1u << SLATE_PROP_BORDER) | (1u << SLATE_PROP_BORDER_COLOR) : 0;
    return sl_part_ease(o, c->bg, mask, ms ? ms : 1, SLATE_EASE_OUT_CUBIC);
}

/* bg's FILL: the variant's, pressed or not. */
static bool send_fill(sl_obj_t *o, card_t *c, const sl_theme_t *th)
{
    const uint32_t *t = th->c;
    int v = variant_of(o);
    uint32_t text = t[SL_T_TEXT] & 0xFFFFFFu;
#if SLATE_HAS_GRADIENTS
    if (v == CV_GRADIENT) {
        uint32_t top = sl_rgb(slate_ctl_mix(t[SL_T_SURFACE], 0xFFFFFF, GRAD_PCT)), bottom = sl_rgb(t[SL_T_SURFACE]);
        if (c->down) {
            top = slate_ctl_pressed(top, text);
            bottom = slate_ctl_pressed(bottom, text);
        }
        slate_stop_t stops[2] = { { .argb = top, .at = 0 }, { .argb = bottom, .at = 1 } };
        slate_paint_grad_t grad = { .stops = stops, .ns = 2, .radial = false, .angle = 90 };
        slate_paint_t paint = { .argb = 0, .grad = &grad };
        return sl_part_set(o, c->bg, SLATE_PROP_FILL, slate_v_paint(paint));   /* the stops are copied at the push */
    }
#endif
    uint32_t fill = v == CV_OUTLINE ? text : sl_rgb(t[SL_T_SURFACE]);   /* Outline: alpha 0 */
    if (c->down) {
        fill = slate_ctl_pressed(fill, text);
    }
    return sl_part_set(o, c->bg, SLATE_PROP_FILL, slate_v_color(fill));
}

/* bg's BORDER and BORDER_COLOR: 1.5 in accent when selected, else 1 in the variant's colour. */
static bool send_border(sl_obj_t *o, card_t *c, const sl_theme_t *th)
{
    const uint32_t *t = th->c;
    bool sel = slot_bool(o, s_off_selected);
    uint32_t col = sel ? t[SL_T_ACCENT] : variant_of(o) == CV_OUTLINE ? t[SL_T_BORDER_STRONG] : t[SL_T_BORDER];
    return sl_part_set(o, c->bg, SLATE_PROP_BORDER, slate_v_num(sel ? 1.5f : 1.0f))
           && sl_part_set(o, c->bg, SLATE_PROP_BORDER_COLOR, slate_v_color(sl_rgb(col)));
}

/* bg's SHADOW from $shadow (Group's slot): at the realization only (later writes: push_set). */
static bool send_shadow(sl_obj_t *o, card_t *c)
{
    zval *z = sl_slot(o, "shadow");
    if (!z || Z_TYPE_P(z) != IS_OBJECT) {
        return true;   /* none: the engine's default */
    }
    return sl_part_set(o, c->bg, SLATE_PROP_SHADOW, sl_shadow_value(Z_OBJ_P(z)));
}

/* ---- ops ---- */

static bool card_realize(sl_obj_t *o)
{
    card_t *c = card_of(o);
    sl_theme_t *th = sl_ctl_theme(o);
    if (!c || !c->built || !th) {
        return true;
    }
    c->gen = sl_g.gen;
    c->ease_ms = 0;   /* a new engine: no EASE yet */
    float w = o->ctl->w, h = o->ctl->h, r = (float)(th->radius + 4);
    const uint32_t *t = th->c;
    for (int i = 0; i < 2; i++) {
        int p = i ? c->veil : c->bg;
        if (!sl_part_set(o, p, SLATE_PROP_W, slate_v_num(w)) || !sl_part_set(o, p, SLATE_PROP_H, slate_v_num(h))
            || !sl_part_set(o, p, SLATE_PROP_RADIUS, slate_v_num(r))) {
            return false;
        }
    }
    if (!send_fill(o, c, th) || !send_border(o, c, th)
        || !send_shadow(o, c)
        || !sl_part_set(o, c->veil, SLATE_PROP_FILL, slate_v_color(slate_ctl_alpha(t[SL_T_ACCENT], VEIL_PCT)))
        || !sl_part_set(o, c->veil, SLATE_PROP_OPACITY, slate_v_num(slot_bool(o, s_off_selected) ? 1.0f : 0.0f))
        || !sl_part_ease(o, c->veil, 1u << SLATE_PROP_OPACITY, SELECT_MS, SLATE_EASE_OUT_CUBIC)
        || !sl_part_set(o, c->content, SLATE_PROP_W, slate_v_num(w))
        || !sl_part_set(o, c->content, SLATE_PROP_H, slate_v_num(h))
        || !sl_part_set(o, c->content, SLATE_PROP_CLIP, slate_v_bool(true))) {
        return false;
    }
    return true;
}

static void card_pressed(sl_obj_t *o, bool down)
{
    card_t *c = card_of(o);
    if (!c || c->down == down) {
        return;
    }
    c->down = down;
    sl_theme_t *th = sl_ctl_theme(o);
    if (live(o, c) && th && ease_bg(o, c, SLATE_CTL_PRESS_MS)) {
        send_fill(o, c, th);   /* an exception (no memory for the change) is the caller's */
    }
}

static bool card_write(sl_obj_t *o, const char *name, zval *slot, zval *old)
{
    card_t *c = card_of(o);
    sl_theme_t *th = sl_ctl_theme(o);
    if (!live(o, c) || !th || zend_is_identical(slot, old)) {
        return true;   /* not drawn: the realization sends the values */
    }
    if (strcmp(name, "selected") == 0) {
        return ease_bg(o, c, SELECT_MS) && send_border(o, c, th)
               && sl_part_set(o, c->veil, SLATE_PROP_OPACITY, slate_v_num(slot_bool(o, s_off_selected) ? 1.0f : 0.0f));
    }
    /* $variant: a jump */
    return ease_bg(o, c, 0) && send_fill(o, c, th) && send_border(o, c, th);
}

static uint32_t card_child_parent(sl_obj_t *o, sl_obj_t *child)
{
    (void)child;
    card_t *c = card_of(o);
    return c && c->built ? o->ctl->parts[c->content].id : 0;
}

static const sl_ctl_ops_t card_ops = {
    .realize = card_realize,
    .pressed = card_pressed,
    .write = card_write,
    .child_parent = card_child_parent,
};

/* ---- $touchable ---- */

/* The touchable the card's actions give: onTap() overridden or a Tap callback (tap_cb). Written through the elements'
   handler (TOUCHABLE sent, the touch noted or rechecked), not counted as the code's write. */
static void auto_touchable(sl_obj_t *o, card_t *c, bool tap_cb)
{
    bool want = c->tap_method || tap_cb;
    if (c->explicit_touch || (Z_TYPE_P(sl_slot(o, "touchable")) == IS_TRUE) == want) {
        return;
    }
    zval zv;
    ZVAL_BOOL(&zv, want);
    c->auto_write = true;
    o->std.handlers->write_property(&o->std, s_touchable_name, &zv, NULL);
    c->auto_write = false;
}

void sl_card_init(sl_obj_t *o)
{
    card_t *c = ecalloc(1, sizeof *c);
    c->bg = c->veil = c->content = -1;
    o->ctl->st = c;
    zend_class_entry *ce = o->std.ce;
    zend_property_info *pi = zend_hash_find_ptr(&ce->properties_info, s_touchable_name);
    c->explicit_touch = pi && pi->ce != sl_card_ce;   /* a subclass's own default wins */
    zend_function *fn = zend_hash_str_find_ptr(&ce->function_table, "ontap", sizeof("ontap") - 1);
    c->tap_method = fn && !(fn->type == ZEND_INTERNAL_FUNCTION && fn->common.scope == sl_element_ce);
    if (!c->explicit_touch && c->tap_method) {
        /* the slot directly: the object is being made (sl_obj_create notes a touchable after this) */
        zval *slot = sl_slot(o, "touchable");
        if (slot) {
            zval_ptr_dtor(slot);
            ZVAL_TRUE(slot);
        }
    }
}

void sl_card_tap_changed(sl_obj_t *o, bool tap_cb)
{
    card_t *c = card_of(o);
    if (c) {
        auto_touchable(o, c, tap_cb);
    }
}

uint32_t sl_card_shadow_part(sl_obj_t *o)
{
    card_t *c = card_of(o);
    return live(o, c) ? o->ctl->parts[c->bg].id : 0;
}

void sl_card_touch_written(sl_obj_t *o)
{
    card_t *c = card_of(o);
    if (c && !c->auto_write) {
        c->explicit_touch = true;
    }
}

/* ---- the class ---- */

PHP_METHOD(SlateCard, __construct)
{
    zval *x, *y;
    zend_long w, h;
    zend_object *variant = NULL;
    bool shadow = false;
    ZEND_PARSE_PARAMETERS_START(4, 6)
        Z_PARAM_NUMBER(x)
        Z_PARAM_NUMBER(y)
        Z_PARAM_LONG(w)
        Z_PARAM_LONG(h)
        Z_PARAM_OPTIONAL
        Z_PARAM_OBJ_OF_CLASS(variant, sl_card_variant_ce)
        Z_PARAM_BOOL(shadow)
    ZEND_PARSE_PARAMETERS_END();
    zend_object *obj = Z_OBJ_P(ZEND_THIS);
    sl_obj_t *o = sl_obj(obj);
    const char *cls = ZSTR_VAL(obj->ce->name);
    if (!sl_ctl_need_slate(o)) {
        RETURN_THROWS();
    }
    card_t *c = card_of(o);
    if (!c || c->built) {
        zend_throw_error(NULL, "%s is already constructed", cls);
        RETURN_THROWS();
    }
    if (w < 1 || w > 32767) {
        zend_value_error("%s::$w must be between 1 and 32767", cls);
        RETURN_THROWS();
    }
    if (h < 1 || h > 32767) {
        zend_value_error("%s::$h must be between 1 and 32767", cls);
        RETURN_THROWS();
    }
    zval *vslot = OBJ_PROP(obj, s_off_variant);
    zval_ptr_dtor(vslot);
    ZVAL_OBJ_COPY(vslot, variant ? variant : zend_enum_get_case_cstr(sl_card_variant_ce, "Gradient"));
#if SLATE_HAS_SHADOWS
    if (shadow) {
        /* the card's shadow: a Shadow, as new Shadow(0, 10, 30, 0x80000000) makes it */
        zval sh, args[4];
        object_init_ex(&sh, sl_shadow_ce);
        ZVAL_LONG(&args[0], 0);
        ZVAL_LONG(&args[1], CARD_SHADOW_DY);
        ZVAL_LONG(&args[2], CARD_SHADOW_BLUR);
#if SIZEOF_ZEND_LONG == 8
        ZVAL_LONG(&args[3], (zend_long)CARD_SHADOW_ARGB);
#else
        ZVAL_DOUBLE(&args[3], (double)CARD_SHADOW_ARGB);   /* above 0x7FFFFFFF on a 32-bit PHP: a float, as a literal */
#endif
        zend_call_known_instance_method(Z_OBJCE(sh)->constructor, Z_OBJ(sh), NULL, 4, args);
        if (!EG(exception)) {
            obj->handlers->write_property(obj, s_shadow_name, &sh, NULL);   /* not drawn yet: no command */
        }
        zval_ptr_dtor(&sh);
        if (EG(exception)) {
            RETURN_THROWS();
        }
    }
#else
    (void)shadow;   /* a Shadow cannot be made without the shadows built: $shadow stays null */
#endif
    obj->handlers->write_property(obj, s_x_name, x, NULL);
    if (!EG(exception)) {
        obj->handlers->write_property(obj, s_y_name, y, NULL);
    }
    if (EG(exception)) {
        RETURN_THROWS();
    }
    o->ctl->w = (int16_t)w;
    o->ctl->h = (int16_t)h;
    zval *zw = sl_slot(o, "w"), *zh = sl_slot(o, "h");
    if (zw && zh) {
        zval_ptr_dtor(zw);
        ZVAL_LONG(zw, w);
        zval_ptr_dtor(zh);
        ZVAL_LONG(zh, h);
    }
    c->bg = sl_part_add(o, SLATE_EL_ROUNDRECT, -1);
    c->veil = sl_part_add(o, SLATE_EL_ROUNDRECT, -1);
    c->content = sl_part_add(o, SLATE_EL_GROUP, -1);
    if (EG(exception)) {
        RETURN_THROWS();
    }
    c->built = true;
}

#define T_NUM (MAY_BE_LONG | MAY_BE_DOUBLE)

ZEND_BEGIN_ARG_INFO_EX(arginfo_card_ctor, 0, 0, 4)
    ZEND_ARG_TYPE_MASK(0, x, T_NUM, NULL)
    ZEND_ARG_TYPE_MASK(0, y, T_NUM, NULL)
    ZEND_ARG_TYPE_INFO(0, w, IS_LONG, 0)
    ZEND_ARG_TYPE_INFO(0, h, IS_LONG, 0)
    ZEND_ARG_OBJ_INFO_WITH_DEFAULT_VALUE(0, variant, Baremetal\\Slate\\CardVariant, 0,
                                         "\\Baremetal\\Slate\\CardVariant::Gradient")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, shadow, _IS_BOOL, 0, "false")
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_card_pressed, 0, 1, IS_VOID, 0)
    ZEND_ARG_TYPE_INFO(0, down, _IS_BOOL, 0)
ZEND_END_ARG_INFO()

static const zend_function_entry card_methods[] = {
    PHP_ME(SlateCard, __construct, arginfo_card_ctor, ZEND_ACC_PUBLIC)
    ZEND_MALIAS(SlateControl, pressed, builtinPressed, arginfo_card_pressed, ZEND_ACC_PROTECTED)
    PHP_FE_END
};

static uint32_t declare(zend_class_entry *ce, const char *name, zend_type t, zval *dv)
{
    zval undef;
    ZVAL_UNDEF(&undef);
    zend_property_info *pi = zend_declare_typed_property(ce, zend_string_init_interned(name, strlen(name), 1),
                                                         dv ? dv : &undef, ZEND_ACC_PUBLIC, NULL, t);
    return pi->offset;
}

void sl_card_register(void)
{
    s_x_name = zend_string_init_interned("x", 1, 1);
    s_y_name = zend_string_init_interned("y", 1, 1);
    s_touchable_name = zend_string_init_interned("touchable", sizeof("touchable") - 1, 1);
    s_shadow_name = zend_string_init_interned("shadow", sizeof("shadow") - 1, 1);
    zend_class_entry ce;
    INIT_NS_CLASS_ENTRY(ce, "Baremetal\\Slate", "Card", card_methods);
    sl_card_ce = zend_register_internal_class_ex(&ce, sl_control_ce);   /* not final: an app may extend it */
    sl_card_ce->ce_flags |= ZEND_ACC_NOT_SERIALIZABLE;
    static const char variant_cls[] = "Baremetal\\Slate\\CardVariant";
    zend_string *vname = zend_string_init_interned(variant_cls, sizeof variant_cls - 1, 1);
    s_off_variant = declare(sl_card_ce, "variant", (zend_type)ZEND_TYPE_INIT_CLASS(vname, 0, 0), NULL);
    zend_type b = (zend_type)ZEND_TYPE_INIT_CODE(_IS_BOOL, 0, 0);
    zval dv;
    ZVAL_FALSE(&dv);
    s_off_selected = declare(sl_card_ce, "selected", b, &dv);
    /* touchable only with an action: Element's $touchable redeclared false (its slot; sl_card_init) */
    declare(sl_card_ce, "touchable", b, &dv);
    sl_ctl_class(sl_card_ce, SL_CARD, &card_ops);
}

#endif
