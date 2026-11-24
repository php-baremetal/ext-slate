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
 * The theme of the controls: the final class Theme (its tokens as public readonly properties, and as C fields for the
 * controls: sl_theme_t) and the enums Size, Variant, Shape, ChoiceStyle, ScreenShape, Orientation and CardVariant. A
 * Slate starts with a Theme of the defaults (sl_theme_default(), no check of the fonts: a firmware without the
 * 'default' font gets no font, and its texts draw nothing); Slate::theme() replaces it before the first show()
 * (php_slate.c). A control reads the theme of the running Slate when it is made (php_slate_control.c).
 *
 * The constructor checks every token in the order of its parameters and throws the \ValueError of the first one out
 * of range: a colour is 0xRRGGBB (0..0xFFFFFF), $radius 0..64, $small / $medium / $large 24..128, a font a name of
 * the firmware's fonts (extra.baremetal.fonts), as Text::$font; then the tokens of 1.4.0, after the 23 of 1.3.0 (so
 * positional calls of 1.3.0 keep their meaning): $shape (ScreenShape), $key (a colour), $keyH 32..80, $keyGap 2..16,
 * $fontKey (a font), $stepDragPx 8..96.
 */
#include <string.h>

#include "php.h"
#include "zend_enum.h"
#include "zend_exceptions.h"

#include "php_slate.h"

#if SLATE_HAS_CONTROLS

zend_class_entry *sl_theme_ce, *sl_size_ce, *sl_variant_ce, *sl_shape_ce, *sl_choice_style_ce, *sl_shape_screen_ce,
    *sl_orientation_ce, *sl_card_variant_ce;

static zend_object_handlers theme_handlers;

#define N_COLORS 14
#define N_NUMS 18   /* the colours, radius, small, medium, large */
#define N_TOKENS 29
/* the tokens of 1.4.0, after the 23 of 1.3.0 */
enum { T_SHAPE = 23, T_KEY, T_KEY_H, T_KEY_GAP, T_FONT_KEY, T_STEP_DRAG };

/* The tokens in the order of the constructor's parameters (and of the properties). */
static const char *const s_tok[N_TOKENS] = {
    "bg", "surface", "raised", "well", "border", "borderStrong", "text", "textMuted", "textDim", "accent", "onAccent",
    "danger", "info", "success", "radius", "small", "medium", "large", "font", "fontSmall", "fontTitle", "fontMono",
    "fontDisplay", "shape", "key", "keyH", "keyGap", "fontKey", "stepDragPx",
};
#define DEF_KEY 0x1A222D
#define DEF_KEY_H 48
#define DEF_KEY_GAP 6
#define DEF_STEP_DRAG 24

/* The tokens of 1.4.0 as the constructor takes them. */
typedef struct {
    zend_object *shape;   /* a ScreenShape case (NULL: Rect) */
    zend_long key, key_h, key_gap, step_drag;
    zend_string *font_key;
} theme_more_t;
static const zend_long s_def[N_NUMS] = {
    0x0F1115, 0x161A20, 0x1C2129, 0x111419, 0x262C35, 0x343B46, 0xE8EAED, 0xA0A7B2, 0x5C6370, 0x4C8DFF, 0xFFFFFF,
    0xFF5D5D, 0x5CC8FF, 0x4ADE80, 12, 40, 48, 56,
};
static uint32_t s_off[N_TOKENS];

/* ---- enums ---- */

static const char *const size_names[] = { "Small", "Medium", "Large" };   /* slate_ctl_size_t order */
static const char *const screen_names[] = { "Rect", "Round" };

int sl_enum_case(const zval *v, const char *const *names, int n)
{
    if (Z_TYPE_P(v) != IS_OBJECT || !(Z_OBJCE_P(v)->ce_flags & ZEND_ACC_ENUM)) {
        return 0;
    }
    zval *name = zend_enum_fetch_case_name(Z_OBJ_P(v));
    for (int i = 0; i < n; i++) {
        if (Z_TYPE_P(name) == IS_STRING && strcmp(Z_STRVAL_P(name), names[i]) == 0) {
            return i;
        }
    }
    return 0;
}

int sl_size_of(const zval *v)
{
    return sl_enum_case(v, size_names, 3);
}

static zend_class_entry *pure_enum(const char *name, const char *const *cases, int n)
{
    zend_class_entry *ce = zend_register_internal_enum(name, IS_UNDEF, NULL);
    for (int i = 0; i < n; i++) {
        zend_enum_add_case_cstr(ce, cases[i], NULL);
    }
    return ce;
}

/* ---- Theme ---- */

/* Checks (check) and writes the tokens: nums (the colours, radius, small, medium, large), fonts (5 names) and more
   (the tokens of 1.4.0). false with the \ValueError of the first token out of range, nothing written. */
static bool theme_fill(sl_theme_t *t, const zend_long *nums, zend_string *const *fonts, const theme_more_t *more,
                       bool check)
{
    const struct display_font_entry *f[5], *fk;
    for (int i = 0; i < N_NUMS && check; i++) {
        zend_long v = nums[i];
        if (i < N_COLORS && (v < 0 || v > 0xFFFFFF)) {
            zend_value_error("Baremetal\\Slate\\Theme::$%s must be a color, 0xRRGGBB", s_tok[i]);
            return false;
        }
        if (i == N_COLORS && (v < 0 || v > 64)) {
            zend_value_error("Baremetal\\Slate\\Theme::$radius must be between 0 and 64");
            return false;
        }
        if (i > N_COLORS && (v < 24 || v > 128)) {
            zend_value_error("Baremetal\\Slate\\Theme::$%s must be between 24 and 128", s_tok[i]);
            return false;
        }
    }
    for (int i = 0; i < 5; i++) {
        f[i] = sl_font_find(ZSTR_VAL(fonts[i]), ZSTR_LEN(fonts[i]));
        if (!f[i] && check) {
            sl_font_error("Baremetal\\Slate\\Theme", s_tok[N_NUMS + i], fonts[i]);
            return false;
        }
    }
    if (check && (more->key < 0 || more->key > 0xFFFFFF)) {
        zend_value_error("Baremetal\\Slate\\Theme::$key must be a color, 0xRRGGBB");
        return false;
    }
    if (check && (more->key_h < 32 || more->key_h > 80)) {
        zend_value_error("Baremetal\\Slate\\Theme::$keyH must be between 32 and 80");
        return false;
    }
    if (check && (more->key_gap < 2 || more->key_gap > 16)) {
        zend_value_error("Baremetal\\Slate\\Theme::$keyGap must be between 2 and 16");
        return false;
    }
    fk = sl_font_find(ZSTR_VAL(more->font_key), ZSTR_LEN(more->font_key));
    if (!fk && check) {
        sl_font_error("Baremetal\\Slate\\Theme", s_tok[T_FONT_KEY], more->font_key);
        return false;
    }
    if (check && (more->step_drag < 8 || more->step_drag > 96)) {
        zend_value_error("Baremetal\\Slate\\Theme::$stepDragPx must be between 8 and 96");
        return false;
    }
    for (int i = 0; i < N_NUMS; i++) {
        zval *slot = OBJ_PROP(&t->std, s_off[i]);
        zval_ptr_dtor(slot);
        ZVAL_LONG(slot, nums[i]);
    }
    for (int i = 0; i < 5; i++) {
        zval *slot = OBJ_PROP(&t->std, s_off[N_NUMS + i]);
        zval_ptr_dtor(slot);
        ZVAL_STR_COPY(slot, fonts[i]);
    }
    zend_object *shape = more->shape ? more->shape : zend_enum_get_case_cstr(sl_shape_screen_ce, "Rect");
    const zend_long more_nums[] = { more->key, more->key_h, more->key_gap };
    zval *slot = OBJ_PROP(&t->std, s_off[T_SHAPE]);
    zval_ptr_dtor(slot);
    ZVAL_OBJ_COPY(slot, shape);
    for (int i = 0; i < 3; i++) {
        slot = OBJ_PROP(&t->std, s_off[T_KEY + i]);
        zval_ptr_dtor(slot);
        ZVAL_LONG(slot, more_nums[i]);
    }
    slot = OBJ_PROP(&t->std, s_off[T_FONT_KEY]);
    zval_ptr_dtor(slot);
    ZVAL_STR_COPY(slot, more->font_key);
    slot = OBJ_PROP(&t->std, s_off[T_STEP_DRAG]);
    zval_ptr_dtor(slot);
    ZVAL_LONG(slot, more->step_drag);
    for (int i = 0; i < N_COLORS; i++) {
        t->c[i] = (uint32_t)nums[i] & 0xFFFFFFu;
    }
    t->radius = (int)nums[N_COLORS];
    for (int i = 0; i < 3; i++) {
        t->size_h[i] = (int)nums[N_COLORS + 1 + i];
    }
    t->font = f[0];
    t->font_small = f[1];
    t->font_title = f[2];
    t->font_mono = f[3];
    t->font_display = f[4];
    zval zs;
    ZVAL_OBJ(&zs, shape);
    t->shape = (uint8_t)sl_enum_case(&zs, screen_names, 2);
    t->c[SL_T_KEY] = (uint32_t)more->key & 0xFFFFFFu;
    t->key_h = (int)more->key_h;
    t->key_gap = (int)more->key_gap;
    t->step_drag = (int)more->step_drag;
    t->font_key = fk;
    return true;
}

static zend_string *s_default_font;

/* The C fields of the defaults, from the object's creation (the constructor writes the tokens given). */
static void theme_c_defaults(sl_theme_t *t)
{
    for (int i = 0; i < N_COLORS; i++) {
        t->c[i] = (uint32_t)s_def[i];
    }
    t->radius = (int)s_def[N_COLORS];
    for (int i = 0; i < 3; i++) {
        t->size_h[i] = (int)s_def[N_COLORS + 1 + i];
    }
    const struct display_font_entry *f = sl_font_find("default", 7);
    t->font = t->font_small = t->font_title = t->font_mono = t->font_display = f;
    t->shape = 0;
    t->c[SL_T_KEY] = DEF_KEY;
    t->key_h = DEF_KEY_H;
    t->key_gap = DEF_KEY_GAP;
    t->step_drag = DEF_STEP_DRAG;
    t->font_key = f;
}

static void more_defaults(theme_more_t *m)
{
    m->shape = NULL;
    m->key = DEF_KEY;
    m->key_h = DEF_KEY_H;
    m->key_gap = DEF_KEY_GAP;
    m->step_drag = DEF_STEP_DRAG;
    m->font_key = s_default_font;
}

static zend_object *theme_create(zend_class_entry *ce)
{
    sl_theme_t *t = zend_object_alloc(sizeof(sl_theme_t), ce);
    zend_object_std_init(&t->std, ce);
    object_properties_init(&t->std, ce);
    t->std.handlers = &theme_handlers;
    theme_c_defaults(t);
    return &t->std;
}

void sl_theme_default(zval *rv)
{
    object_init_ex(rv, sl_theme_ce);
    zend_string *fonts[5] = { s_default_font, s_default_font, s_default_font, s_default_font, s_default_font };
    theme_more_t more;
    more_defaults(&more);
    theme_fill(sl_theme_of(Z_OBJ_P(rv)), s_def, fonts, &more, false);
}

PHP_METHOD(SlateTheme, __construct)
{
    zend_long n[N_NUMS];
    memcpy(n, s_def, sizeof n);
    zend_string *f[5] = { s_default_font, s_default_font, s_default_font, s_default_font, s_default_font };
    theme_more_t m;
    more_defaults(&m);
    ZEND_PARSE_PARAMETERS_START(0, N_TOKENS)
        Z_PARAM_OPTIONAL
        Z_PARAM_LONG(n[0]) Z_PARAM_LONG(n[1]) Z_PARAM_LONG(n[2]) Z_PARAM_LONG(n[3]) Z_PARAM_LONG(n[4])
        Z_PARAM_LONG(n[5]) Z_PARAM_LONG(n[6]) Z_PARAM_LONG(n[7]) Z_PARAM_LONG(n[8]) Z_PARAM_LONG(n[9])
        Z_PARAM_LONG(n[10]) Z_PARAM_LONG(n[11]) Z_PARAM_LONG(n[12]) Z_PARAM_LONG(n[13]) Z_PARAM_LONG(n[14])
        Z_PARAM_LONG(n[15]) Z_PARAM_LONG(n[16]) Z_PARAM_LONG(n[17])
        Z_PARAM_STR(f[0]) Z_PARAM_STR(f[1]) Z_PARAM_STR(f[2]) Z_PARAM_STR(f[3]) Z_PARAM_STR(f[4])
        Z_PARAM_OBJ_OF_CLASS(m.shape, sl_shape_screen_ce)
        Z_PARAM_LONG(m.key) Z_PARAM_LONG(m.key_h) Z_PARAM_LONG(m.key_gap)
        Z_PARAM_STR(m.font_key)
        Z_PARAM_LONG(m.step_drag)
    ZEND_PARSE_PARAMETERS_END();
    zend_object *obj = Z_OBJ_P(ZEND_THIS);
    if (!Z_ISUNDEF_P(OBJ_PROP(obj, s_off[0]))) {
        zend_throw_error(NULL, "Cannot modify readonly property %s::$bg", ZSTR_VAL(obj->ce->name));
        RETURN_THROWS();
    }
    if (!theme_fill(sl_theme_of(obj), n, f, &m, true)) {
        RETURN_THROWS();
    }
}

ZEND_BEGIN_ARG_INFO_EX(arginfo_theme_ctor, 0, 0, 0)
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, bg, IS_LONG, 0, "0x0F1115")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, surface, IS_LONG, 0, "0x161A20")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, raised, IS_LONG, 0, "0x1C2129")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, well, IS_LONG, 0, "0x111419")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, border, IS_LONG, 0, "0x262C35")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, borderStrong, IS_LONG, 0, "0x343B46")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, text, IS_LONG, 0, "0xE8EAED")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, textMuted, IS_LONG, 0, "0xA0A7B2")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, textDim, IS_LONG, 0, "0x5C6370")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, accent, IS_LONG, 0, "0x4C8DFF")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, onAccent, IS_LONG, 0, "0xFFFFFF")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, danger, IS_LONG, 0, "0xFF5D5D")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, info, IS_LONG, 0, "0x5CC8FF")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, success, IS_LONG, 0, "0x4ADE80")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, radius, IS_LONG, 0, "12")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, small, IS_LONG, 0, "40")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, medium, IS_LONG, 0, "48")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, large, IS_LONG, 0, "56")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, font, IS_STRING, 0, "'default'")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, fontSmall, IS_STRING, 0, "'default'")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, fontTitle, IS_STRING, 0, "'default'")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, fontMono, IS_STRING, 0, "'default'")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, fontDisplay, IS_STRING, 0, "'default'")
    ZEND_ARG_OBJ_INFO_WITH_DEFAULT_VALUE(0, shape, Baremetal\\Slate\\ScreenShape, 0,
                                         "\\Baremetal\\Slate\\ScreenShape::Rect")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, key, IS_LONG, 0, "0x1A222D")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, keyH, IS_LONG, 0, "48")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, keyGap, IS_LONG, 0, "6")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, fontKey, IS_STRING, 0, "'default'")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, stepDragPx, IS_LONG, 0, "24")
ZEND_END_ARG_INFO()

static const zend_function_entry theme_methods[] = {
    PHP_ME(SlateTheme, __construct, arginfo_theme_ctor, ZEND_ACC_PUBLIC)
    PHP_FE_END
};

void sl_theme_register(void)
{
    static const char *const variant_names[] = { "Primary", "Secondary", "Ghost", "Danger", "Outline" };
    static const char *const shape_names[] = { "Pill", "Rounded" };
    static const char *const style_names[] = { "Segmented", "Chips", "List", "Nav" };
    sl_size_ce = pure_enum("Baremetal\\Slate\\Size", size_names, 3);
    sl_variant_ce = pure_enum("Baremetal\\Slate\\Variant", variant_names, 5);
    sl_shape_ce = pure_enum("Baremetal\\Slate\\Shape", shape_names, 2);
    sl_choice_style_ce = pure_enum("Baremetal\\Slate\\ChoiceStyle", style_names, 4);
    static const char *const orientation_names[] = { "Horizontal", "Vertical" };
    static const char *const card_names[] = { "Plain", "Gradient", "Outline" };
    sl_shape_screen_ce = pure_enum("Baremetal\\Slate\\ScreenShape", screen_names, 2);
    sl_orientation_ce = pure_enum("Baremetal\\Slate\\Orientation", orientation_names, 2);
    sl_card_variant_ce = pure_enum("Baremetal\\Slate\\CardVariant", card_names, 3);

    s_default_font = zend_string_init_interned("default", 7, 1);
    memcpy(&theme_handlers, zend_get_std_object_handlers(), sizeof theme_handlers);
    theme_handlers.offset = XtOffsetOf(sl_theme_t, std);
    theme_handlers.clone_obj = NULL;
    zend_class_entry ce;
    INIT_NS_CLASS_ENTRY(ce, "Baremetal\\Slate", "Theme", theme_methods);
    sl_theme_ce = zend_register_internal_class(&ce);
    sl_theme_ce->ce_flags |= ZEND_ACC_FINAL | ZEND_ACC_NO_DYNAMIC_PROPERTIES | ZEND_ACC_NOT_SERIALIZABLE;
    sl_theme_ce->create_object = theme_create;
    static const char screen_name[] = "Baremetal\\Slate\\ScreenShape";
    zend_string *screen_cls = zend_string_init_interned(screen_name, sizeof screen_name - 1, 1);
    for (int i = 0; i < N_TOKENS; i++) {
        zval undef;
        ZVAL_UNDEF(&undef);
        bool num = i < N_NUMS || i == T_KEY || i == T_KEY_H || i == T_KEY_GAP || i == T_STEP_DRAG;
        zend_type t = i == T_SHAPE ? (zend_type)ZEND_TYPE_INIT_CLASS(screen_cls, 0, 0)
                      : num        ? (zend_type)ZEND_TYPE_INIT_CODE(IS_LONG, 0, 0)
                                   : (zend_type)ZEND_TYPE_INIT_CODE(IS_STRING, 0, 0);
        zend_property_info *pi = zend_declare_typed_property(
            sl_theme_ce, zend_string_init_interned(s_tok[i], strlen(s_tok[i]), 1), &undef,
            ZEND_ACC_PUBLIC | ZEND_ACC_READONLY, NULL, t);
        s_off[i] = pi->offset;
    }
}

#endif
