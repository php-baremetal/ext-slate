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
 * The module `slate` and Baremetal\Slate\Slate: the object that takes a display's panel (display_claim()), starts
 * the compositor task (engine.h) on its band path, paces it on the TE pulses (display_vsync_hook()) when the
 * panel has them, shows one Scene at a time (at once, or with a transition: php_slate_anim.c, transitions) and
 * routes the touch events of its Touch device to the elements of that scene, or to its onTouch() (php_slate_touch.c;
 * none during a transition).
 *
 * Delivery. The commands of the PHP task are handed to the compositor when the PHP task returns to the event loop
 * (bm_events_on_idle() of ext-events: after each delivered event in the event-driven runtime, after each loop()
 * in init-loop), at show() and at commit(). So the changes made by one listener are one batch: one frame.
 *
 * One Slate at a time: the compositor and its rasterizers are not reentrant (engine.h). A second Slate, on any
 * panel, throws \LogicException while the first one lives.
 *
 * Kept scenes. $keepScenes (int >= 0, default 2) and $keptBudget (?int KB, default null) are the limits of the
 * caches the scenes left keep (engine.h, Kept scenes: slate_engine_set_keep, at start and at every write); a scene
 * left keeps them unless its Scene::$keepCache is false (read at the show() that leaves it: the SHOW's keep).
 *
 * Theme (slate-controls). $theme (public readonly Theme) is a Theme of the defaults from the start; theme() replaces
 * it until the first show(). The controls read it when they are made (php_slate_control.c).
 *
 * Toasts (slate-controls). toast() shows a pill above everything in a top layer of the Slate (engine.h, Top layer):
 * the layer (a GROUP made the top layer) is made at the first toast; each toast is a group of parts without a PHP
 * object (tg: tbg, tdot, ttext) with ids of their own (sl_id_new()), faded up (t1) and, after $ms, out (t2, chained
 * after t1): internal tweens (SL_TWEEN_CTL, no TweenDone). The end of t2 frees the toast (sl_ctl_wait), as does a new
 * toast, which replaces the one shown at once: nothing stays in the layer, caches included, once a toast is over.
 * The on-screen keyboard (php_slate_keyboard.c) lives in the same layer (sl_top_layer()); a toast goes under it.
 */
#include <limits.h>
#include <stdint.h>
#include <string.h>

#include "php.h"
#include "ext/standard/info.h"
#include "ext/spl/spl_exceptions.h"
#include "zend_exceptions.h"
#include "zend_interfaces.h"
#include "zend_smart_str.h"

#include "bm_board.h"
#include "bm_input.h"
#include "controls.h"
#include "display_panel.h"
#include "event_bus_php.h"
#include "php_slate.h"
#include "raster.h"
#include "slate_config.h"

sl_state_t sl_g;
zend_class_entry *sl_slate_ce;

static zend_object_handlers slate_handlers;

#define TOUCH_CLASSES 4

typedef struct {
    zend_object *display, *touch, *source, *scene;
    slate_engine_t *engine;
    bool hook;                                   /* display_vsync_hook() set */
    bool touching;                               /* sl_touch_start() done */
    int finger;                                  /* the id of the finger followed (-1: none down) */
    int sw, sh;                                  /* the screen */
#if SLATE_HAS_CONTROLS
    bool shown;                                  /* show() was called (the theme is fixed from then on) */
    uint32_t layer;                              /* the toasts' top layer (0: not made yet) */
    uint32_t tg, tparts[3];                      /* the toast shown: its group and parts (0: none) */
    uint32_t tend;                               /* its fade-out (t2), whose end frees it */
#endif
    zend_class_entry *touch_ce[TOUCH_CLASSES];   /* the touch event classes watched */
    zend_object std;
} sl_slate_t;

static sl_slate_t *slate_of(zend_object *o)
{
    return (sl_slate_t *)((char *)o - XtOffsetOf(sl_slate_t, std));
}

static zend_property_info *s_keep_pi, *s_budget_pi;   /* Slate::$keepScenes, Slate::$keptBudget */
#if SLATE_HAS_CONTROLS
static zend_property_info *s_theme_pi;                /* Slate::$theme */
#endif

/* The limits of the kept scenes to the engine: $keepScenes, and $keptBudget in bytes (null: none of its own; 0 KB:
   nothing kept). */
static void sl_keep_apply(sl_slate_t *s)
{
    if (!s->engine) {
        return;
    }
    zval *k = OBJ_PROP(&s->std, s_keep_pi->offset), *b = OBJ_PROP(&s->std, s_budget_pi->offset);
    zend_long scenes = Z_TYPE_P(k) == IS_LONG ? Z_LVAL_P(k) : 2;
    size_t bytes = 0;
    if (Z_TYPE_P(b) == IS_LONG) {
        zend_ulong kb = (zend_ulong)Z_LVAL_P(b);
        if (kb == 0) {
            scenes = 0;
        }
        bytes = kb > SIZE_MAX / 1024 ? SIZE_MAX : (size_t)kb * 1024;
    }
    slate_engine_set_keep(s->engine, scenes > INT_MAX ? INT_MAX : (int)scenes, bytes);
}

/* Scene::$keepCache of scene (true unless it is false). */
static bool scene_keeps(zend_object *scene)
{
    zval rv;
    zval *v = zend_read_property(sl_scene_ce, scene, "keepCache", sizeof("keepCache") - 1, 1, &rv);
    return !v || Z_TYPE_P(v) != IS_FALSE;
}

/* The engine the TE hook wakes: set once it runs, cleared before it stops (the hook is removed first). */
static slate_engine_t *s_vsync_engine;

/* ---- the engine glue ---- */

bool sl_check(void)
{
    if (!sl_g.engine) {
        return true;
    }
    const char *err = slate_engine_error(sl_g.engine);
    if (err) {
        zend_throw_exception_ex(spl_ce_RuntimeException, 0, "Slate: %s", err);
        return false;
    }
    return true;
}

bool sl_push(const slate_cmd_t *c)
{
    if (!sl_g.engine) {
        return true;
    }
    if (!sl_check()) {
        return false;
    }
    switch (slate_cmd_push(slate_engine_cmds(sl_g.engine), c)) {
    case SLATE_CMD_OK:
        return true;
    case SLATE_CMD_NO_MEM:
        zend_throw_exception(spl_ce_RuntimeException, "Slate: out of memory for the changes of the scene", 0);
        return false;
    case SLATE_CMD_BAD_PIXELS:
        zend_throw_exception(spl_ce_RuntimeException,
                             "Slate: the canvas pixels were refused (an empty rectangle, or more than 2 MB)", 0);
        return false;
    case SLATE_CMD_BAD_ARG:   /* a TWEEN or EASE without its spec, a SHOW with a bad transition: the PHP layer sends
                                 them whole and checked */
        zend_throw_exception(spl_ce_RuntimeException, "Slate: an animation command was refused", 0);
        return false;
    }
    return false;
}

/* The TE interrupt (display_vsync_hook()): ISR-safe, it only wakes the engine. */
static void sl_vsync(void *arg)
{
    (void)arg;
    slate_engine_t *e = __atomic_load_n(&s_vsync_engine, __ATOMIC_ACQUIRE);
    if (e) {
        slate_engine_vsync(e);
    }
}

/* The claimed panel's news (display_claim_ex(), PHP task): asleep, no frames; awake, frames again; its picture
   lost (wake re-initialised it), the whole screen again. */
static void sl_panel(void *arg, display_panel_event_t event)
{
    (void)arg;
    if (!sl_g.engine) {
        return;
    }
    switch (event) {
    case DISPLAY_PANEL_SLEEP:
        slate_engine_pause(sl_g.engine, true);
        break;
    case DISPLAY_PANEL_WAKE:
        slate_engine_pause(sl_g.engine, false);
        break;
    case DISPLAY_PANEL_LOST:
        slate_engine_redraw(sl_g.engine);
        break;
    }
}

/* Back in the event loop (bm_events_on_idle()): the batch of the listener that just returned goes; the images, the
   animations and the transitions catch up their lost events. Plain C. One hook for all of Slate's users (ext-events keeps 4). */
static unsigned s_idle_users;

static void sl_idle(void *arg)
{
    (void)arg;
    unsigned u = s_idle_users;
    if ((u & SL_IDLE_SLATE) && sl_g.engine) {
        sl_deliver();
    }
    if (u & SL_IDLE_IMAGES) {
        sl_images_idle();
    }
    if (u & SL_IDLE_ANIM) {
        sl_anim_idle();
    }
    if (u & SL_IDLE_TRANS) {
        sl_trans_idle();
    }
}

bool sl_idle_use(unsigned user, bool on)
{
    unsigned was = s_idle_users;
    unsigned now = on ? was | user : was & ~user;
    if (!was && now && !bm_events_on_idle(sl_idle, NULL)) {
        return false;
    }
    s_idle_users = now;
    if (was && !now) {
        bm_events_off_idle(sl_idle, NULL);
    }
    return true;
}

static void call0(zend_object *obj, const char *lcname)
{
    zend_function *fn = zend_hash_str_find_ptr(&obj->ce->function_table, lcname, strlen(lcname));
    if (fn) {
        zend_call_known_instance_method_with_0_params(fn, obj, NULL);
    }
}

/* One finger until Slate routes several (a multi-touch controller raises one event per finger): the id of the first
   Pressed is followed until its Released; other ids are ignored. ext-input 1.0 has no id: 0. */
static bool sl_finger_ok(sl_slate_t *s, zend_object *event)
{
    zval rv;
    zval *zid = zend_read_property(event->ce, event, "id", sizeof("id") - 1, 1, &rv);
    int id = (zid && Z_TYPE_P(zid) == IS_LONG) ? (int)Z_LVAL_P(zid) : 0;
    zend_string *name = event->ce->name;
    if (zend_string_equals_literal_ci(name, "Baremetal\\Input\\Gesture")) {
        return true;
    }
    if (zend_string_equals_literal_ci(name, "Baremetal\\Input\\Pressed")) {
        if (s->finger >= 0 && s->finger != id) {
            return false;
        }
        s->finger = id;
        return true;
    }
    if (id != s->finger) {
        return false;
    }
    if (zend_string_equals_literal_ci(name, "Baremetal\\Input\\Released")) {
        s->finger = -1;
    }
    return true;
}

/* A touch event of the bus, when it comes from this Slate's Touch: to the elements of the active scene or to its
   onTouch() (php_slate_touch.c); none while a transition runs (from its show() to its end). */
static void sl_touch(zend_object *event, void *arg)
{
    sl_slate_t *s = arg;
    if (!s->engine || !s->scene || !s->touch) {
        return;
    }
    zval rv;
    zval *dev = zend_read_property(event->ce, event, "device", sizeof("device") - 1, 1, &rv);
    if (!dev || Z_TYPE_P(dev) != IS_OBJECT || Z_OBJ_P(dev) != s->touch) {
        return;
    }
    if (!sl_finger_ok(s, event)) {
        return;
    }
    if (sl_trans_running()) {
        sl_touch_unseen(event);
        return;
    }
    sl_anim_flush();
    sl_touch_route(event, s->scene);
}

static const char *const touch_classes[TOUCH_CLASSES] = {
    "baremetal\\input\\pressed", "baremetal\\input\\moved", "baremetal\\input\\released", "baremetal\\input\\gesture",
};

/* Stops what s started: TE hook, engine, panel claim, hooks of ext-events; drops its references. */
static void sl_stop(sl_slate_t *s)
{
    s->finger = -1;
    if (s->engine) {
        for (int i = 0; i < TOUCH_CLASSES; i++) {
            if (s->touch_ce[i]) {
                bm_events_unwatch(s->touch_ce[i], sl_touch, s);
                s->touch_ce[i] = NULL;
            }
        }
        if (s->touching) {
            sl_touch_stop(s->engine);   /* the touch under way goes; the hit table and the Hold watch too */
            s->touching = false;
        }
        sl_idle_use(SL_IDLE_SLATE, false);
        if (s->hook) {
            display_vsync_hook(s->display, NULL, NULL);   /* before the stop: no pulse uses the engine after */
            s->hook = false;
        }
        __atomic_store_n(&s_vsync_engine, NULL, __ATOMIC_RELEASE);
        sl_images_engine(NULL);   /* no image listener kicks the engine after */
        slate_engine_t *e = s->engine;
        s->engine = NULL;
        sl_g.engine = NULL;
        sl_g.slate = NULL;
        /* the focus goes without a notification (no engine: nothing sent; the next realization draws the rest) */
        sl_text_leave(true);
        if (!slate_engine_stop(e)) {
            /* read after the stop, which gives the reason it failed; e is not freed when it returns false */
            const char *err = slate_engine_error(e);
            php_error_docref(NULL, E_WARNING, "Slate: the compositor did not stop cleanly (%s); its memory stays",
                             err ? err : "the panel did not finish a band");
        }
        sl_anim_engine(NULL);   /* after the stop: the listener ran on the engine's task; no tween will end */
        sl_due_stop();          /* HoldDue: no more Hold, no more ends of the controls' animations */
#if SLATE_HAS_CONTROLS
        sl_ctl_due_stop();      /* the waiters go (no PHP call); the toast with its engine */
        sl_ctl_timer_stop();    /* the controls' timer: its slots go without running */
        sl_kb_stop();           /* the keyboard's state (its elements went with the engine) */
        s->layer = s->tg = s->tend = 0;
        memset(s->tparts, 0, sizeof s->tparts);
#endif
        display_release(s->display);
    }
    zend_object *o;
    if ((o = s->scene)) {
        s->scene = NULL;
        OBJ_RELEASE(o);
    }
    if ((o = s->source)) {
        s->source = NULL;
        OBJ_RELEASE(o);
    }
    if ((o = s->touch)) {
        s->touch = NULL;
        OBJ_RELEASE(o);
    }
    if ((o = s->display)) {
        s->display = NULL;
        OBJ_RELEASE(o);
    }
}

/* new Slate($display, $touch): false with an exception. */
static bool sl_start(sl_slate_t *s, zend_object *display, zend_object *touch)
{
    if (s->engine || s->display) {
        zend_throw_error(NULL, "Slate is already constructed");
        return false;
    }
    if (sl_g.slate) {
        sl_slate_t *other = slate_of(sl_g.slate);
        zend_throw_exception_ex(spl_ce_LogicException, 0,
                                "Slate: a Slate already drives %s; only one Slate can run at a time",
                                other->display ? display_panel_name(other->display) : "a panel");
        return false;
    }
    const display_panel_ops_t *ops;
    void *panel;
    display_panel_of(display, &ops, &panel);
    if (!ops) {
        zend_throw_error(NULL, "%s is not initialised", display_panel_name(display));
        return false;
    }
    if (!ops->band) {
        zend_throw_exception_ex(spl_ce_LogicException, 0, "Slate: %s has no band path", display_panel_name(display));
        return false;
    }
    if (!display_claim_ex(display, "Slate", sl_panel, NULL)) {
        zend_throw_exception_ex(spl_ce_LogicException, 0,
                                "Slate: cannot take the panel of %s: another renderer drives it, or its flush did "
                                "not end in time", display_panel_name(display));
        return false;
    }
    bool has_te = display_vsync_hook(display, sl_vsync, NULL);
    slate_engine_t *e = slate_engine_start(ops->band, panel, ops->width, ops->height, ops->refresh_hz, has_te);
    if (!e) {
        if (has_te) {
            display_vsync_hook(display, NULL, NULL);
        }
        display_release(display);
        zend_throw_exception(spl_ce_RuntimeException,
                             "Slate: cannot start the compositor (no memory for its buffers, or no task)", 0);
        return false;
    }
    __atomic_store_n(&s_vsync_engine, e, __ATOMIC_RELEASE);
    sl_images_engine(e);   /* an image that finishes loading wakes it */
    sl_anim_engine(e);     /* the tween listener (set at MINIT, copied by the start) drains its dones */
    GC_ADDREF(display);
    s->display = display;
    s->engine = e;
    s->sw = ops->width;
    s->sh = ops->height;
    s->hook = has_te;
    s->finger = -1;
    sl_g.engine = e;
    sl_g.slate = &s->std;
    if (++sl_g.gen == 0) {
        sl_g.gen = 1;
    }
    sl_idle_use(SL_IDLE_SLATE, true);
    sl_keep_apply(s);
#if SLATE_HAS_CONTROLS
    zval *th = OBJ_PROP(&s->std, s_theme_pi->offset);
    zval_ptr_dtor(th);
    sl_theme_default(th);   /* the neutral theme until theme() */
    /* HoldDue: the ends of the controls' animations wake the PHP task through it (and the Hold, with a touch) */
    if (!sl_due_start(touch != NULL)) {
        sl_stop(s);
        return false;
    }
#endif
    if (touch) {
        GC_ADDREF(touch);
        s->touch = touch;
        zval rv;
        ZVAL_UNDEF(&rv);
        zend_call_method_with_0_params(touch, touch->ce, NULL, "events", &rv);
        if (EG(exception)) {
            zval_ptr_dtor(&rv);
            sl_stop(s);
            return false;
        }
        if (Z_TYPE(rv) == IS_OBJECT) {
            s->source = Z_OBJ(rv);   /* the reference of the return value */
        } else {
            zval_ptr_dtor(&rv);
        }
        for (int i = 0; i < TOUCH_CLASSES; i++) {
            zend_class_entry *ce = zend_hash_str_find_ptr(CG(class_table), touch_classes[i], strlen(touch_classes[i]));
            if (ce && bm_events_watch(ce, sl_touch, s)) {
                s->touch_ce[i] = ce;
            }
        }
        s->touching = true;
        if (!sl_touch_start(e)) {
            sl_stop(s);
            return false;
        }
    }
    return true;
}

zend_object *sl_shown_scene(void)
{
    return sl_g.slate ? slate_of(sl_g.slate)->scene : NULL;
}

bool sl_screen(int *w, int *h)
{
    if (!sl_g.slate || !slate_of(sl_g.slate)->engine) {
        return false;
    }
    *w = slate_of(sl_g.slate)->sw;
    *h = slate_of(sl_g.slate)->sh;
    return true;
}

#if SLATE_HAS_CONTROLS
zend_object *sl_theme_current(void)
{
    if (!sl_g.slate) {
        return NULL;
    }
    zval *th = OBJ_PROP(sl_g.slate, s_theme_pi->offset);
    return Z_TYPE_P(th) == IS_OBJECT ? Z_OBJ_P(th) : NULL;
}
#endif

static sl_slate_t *running(zval *this_ptr)
{
    sl_slate_t *s = slate_of(Z_OBJ_P(this_ptr));
    if (!s->engine) {
        zend_throw_error(NULL, "Slate is not running (it was not constructed, or it stopped)");
        return NULL;
    }
    return s;
}

/* ---- Slate ---- */

ZEND_BEGIN_ARG_INFO_EX(arginfo_slate_ctor, 0, 0, 1)
    ZEND_ARG_OBJ_INFO(0, display, Baremetal\\Output\\Display, 0)
    ZEND_ARG_OBJ_INFO_WITH_DEFAULT_VALUE(0, touch, Baremetal\\Input\\Touch, 1, "null")
ZEND_END_ARG_INFO()

PHP_METHOD(SlateSlate, __construct)
{
    zend_object *display, *touch = NULL;
    ZEND_PARSE_PARAMETERS_START(1, 2)
        Z_PARAM_OBJ_OF_CLASS(display, display_ce())
        Z_PARAM_OPTIONAL
        Z_PARAM_OBJ_OF_CLASS_OR_NULL(touch, bm_input_touch_ce())
    ZEND_PARSE_PARAMETERS_END();
    if (!sl_start(slate_of(Z_OBJ_P(ZEND_THIS)), display, touch)) {
        RETURN_THROWS();
    }
}

/* The class among the loaded ones that implements iface and declares a public static onboard(); *n is how many
   do (their names in names). */
static zend_class_entry *onboard_class(zend_class_entry *iface, int *n, smart_str *names)
{
    zend_class_entry *found = NULL, *ce;
    zend_string *key;
    *n = 0;
    ZEND_HASH_FOREACH_STR_KEY_PTR(CG(class_table), key, ce) {
        if (!key || !zend_string_equals_ci(key, ce->name)) {
            continue;   /* an alias (class_alias()) or a runtime key: the class is counted under its own name */
        }
        if (ce->type == ZEND_USER_CLASS && !(ce->ce_flags & ZEND_ACC_LINKED)) {
            continue;
        }
        if (ce->ce_flags & (ZEND_ACC_INTERFACE | ZEND_ACC_TRAIT | ZEND_ACC_ENUM | ZEND_ACC_EXPLICIT_ABSTRACT_CLASS
                            | ZEND_ACC_IMPLICIT_ABSTRACT_CLASS)) {
            continue;
        }
        if (!iface || !instanceof_function(ce, iface)) {
            continue;
        }
        zend_function *fn = zend_hash_str_find_ptr(&ce->function_table, "onboard", sizeof("onboard") - 1);
        if (!fn || fn->common.scope != ce || !(fn->common.fn_flags & ZEND_ACC_STATIC)
            || !(fn->common.fn_flags & ZEND_ACC_PUBLIC)) {
            continue;
        }
        if (*n > 0) {
            smart_str_appends(names, ", ");
        }
        smart_str_append(names, ce->name);
        found = ce;
        (*n)++;
    } ZEND_HASH_FOREACH_END();
    smart_str_0(names);
    return found;
}

static zend_object *call_onboard(zend_class_entry *ce)
{
    zend_function *fn = zend_hash_str_find_ptr(&ce->function_table, "onboard", sizeof("onboard") - 1);
    zval rv;
    ZVAL_UNDEF(&rv);
    zend_call_known_function(fn, NULL, ce, &rv, 0, NULL, NULL);
    if (EG(exception)) {
        zval_ptr_dtor(&rv);
        return NULL;
    }
    if (Z_TYPE(rv) != IS_OBJECT) {
        zval_ptr_dtor(&rv);
        zend_throw_error(NULL, "Slate::onboard(): %s::onboard() did not return an object", ZSTR_VAL(ce->name));
        return NULL;
    }
    return Z_OBJ(rv);
}

ZEND_BEGIN_ARG_WITH_RETURN_OBJ_INFO_EX(arginfo_slate_onboard, 0, 0, Baremetal\\Slate\\Slate, 0)
ZEND_END_ARG_INFO()

/* Slate::onboard(): the display (and the touch device) of the board, from the loaded driver classes that have an
   onboard() method: exactly one display driver when the board has a `display` block; a touch driver when the
   board has a `touch` block and exactly one is loaded. */
PHP_METHOD(SlateSlate, onboard)
{
    ZEND_PARSE_PARAMETERS_NONE();
    const char *hint = "build it with new Slate($display, $touch)";
    if (sl_g.slate) {   /* before the drivers' onboard(): they would open the panel Slate drives */
        sl_slate_t *other = slate_of(sl_g.slate);
        zend_throw_exception_ex(spl_ce_LogicException, 0,
                                "Slate: a Slate already drives %s; only one Slate can run at a time",
                                other->display ? display_panel_name(other->display) : "a panel");
        RETURN_THROWS();
    }
    if (!bm_board_type("display")) {
        zend_throw_exception_ex(spl_ce_LogicException, 0, "Slate::onboard(): the board has no display block; %s",
                                hint);
        RETURN_THROWS();
    }
    int n;
    smart_str names = {0};
    zend_class_entry *dce = onboard_class(display_ce(), &n, &names);
    if (n != 1) {
        if (n == 0) {
            zend_throw_exception_ex(spl_ce_LogicException, 0,
                                    "Slate::onboard(): no display driver with an onboard() method is loaded; %s",
                                    hint);
        } else {
            zend_throw_exception_ex(spl_ce_LogicException, 0,
                                    "Slate::onboard(): %d display drivers have an onboard() method (%s); %s", n,
                                    ZSTR_VAL(names.s), hint);
        }
        smart_str_free(&names);
        RETURN_THROWS();
    }
    smart_str_free(&names);
    zend_class_entry *tce = NULL;
    if (bm_board_type("touch")) {
        smart_str tnames = {0};
        tce = onboard_class(bm_input_touch_ce(), &n, &tnames);
        if (n > 1) {
            zend_throw_exception_ex(spl_ce_LogicException, 0,
                                    "Slate::onboard(): %d touch drivers have an onboard() method (%s); %s", n,
                                    ZSTR_VAL(tnames.s), hint);
            smart_str_free(&tnames);
            RETURN_THROWS();
        }
        smart_str_free(&tnames);
    }
    zend_object *display = call_onboard(dce);
    if (!display) {
        RETURN_THROWS();
    }
    zend_object *touch = tce ? call_onboard(tce) : NULL;
    if (tce && !touch) {
        OBJ_RELEASE(display);
        RETURN_THROWS();
    }
    object_init_ex(return_value, sl_slate_ce);
    bool ok = sl_start(slate_of(Z_OBJ_P(return_value)), display, touch);
    OBJ_RELEASE(display);
    if (touch) {
        OBJ_RELEASE(touch);
    }
    if (!ok) {
        zval_ptr_dtor(return_value);
        ZVAL_UNDEF(return_value);
        RETURN_THROWS();
    }
}

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_slate_show, 0, 1, IS_VOID, 0)
    ZEND_ARG_OBJ_INFO(0, s, Baremetal\\Slate\\Scene, 0)
    ZEND_ARG_OBJ_INFO_WITH_DEFAULT_VALUE(0, t, Baremetal\\Slate\\Transition, 1, "null")
ZEND_END_ARG_INFO()

/* show(): nothing for the scene shown (also the one a running transition goes to). A running transition ends first:
   onLeave() of the scene it leaves now (its TransitionDone follows). Without a transition: onLeave() of the scene
   shown until now, build() the first time, onEnter(). With one: build() the first time, onEnter() at once, and at
   its end onLeave() of the scene left and TransitionDone (sl_trans_*). The change is delivered at once (with what
   onEnter() did). */
PHP_METHOD(SlateSlate, show)
{
    zend_object *scene, *tobj = NULL;
    ZEND_PARSE_PARAMETERS_START(1, 2)
        Z_PARAM_OBJ_OF_CLASS(scene, sl_scene_ce)
        Z_PARAM_OPTIONAL
        Z_PARAM_OBJ_OF_CLASS_OR_NULL(tobj, sl_transition_ce)
    ZEND_PARSE_PARAMETERS_END();
    sl_slate_t *s = running(ZEND_THIS);
    if (!s || !sl_check()) {
        RETURN_THROWS();
    }
    sl_anim_flush();
    if (!sl_trans_settle() || !s->engine) {
        RETURN_THROWS();
    }
#if SLATE_HAS_CONTROLS
    s->shown = true;   /* the theme is fixed from a show() that got this far */
#endif
    if (s->scene == scene) {
        sl_deliver();
        return;
    }
    slate_trans_t tr;
    bool trans = sl_transition_of(tobj, &tr);
    if (trans && (!sl_trans_ready() || !sl_trans_reserve())) {
        RETURN_THROWS();   /* the scene stays, and the touch with it */
    }
    sl_touch_cancel_now();   /* the element holding the finger: Cancel before any onLeave() */
    if (EG(exception) || !s->engine) {
        RETURN_THROWS();
    }
#if SLATE_HAS_CONTROLS
    /* the focused field loses the focus without a notification, and the keyboard goes at once */
    sl_text_leave(true);
    /* the dialogs of the scene left that are closing end now (their animation would pause with the scene) */
    if (s->scene && (!sl_dialog_leave(sl_obj(s->scene)) || !s->engine)) {
        RETURN_THROWS();
    }
#endif
    if (trans && !sl_trans_reserve()) {
        RETURN_THROWS();   /* again: an onCancel() that ran a transition of its own used the node (else at once) */
    }
    if (!sl_trans_leave() || !s->engine) {
        RETURN_THROWS();
    }
    if (s->scene && !trans) {
        call0(s->scene, "onleave");
        if (EG(exception) || !s->engine) {
            RETURN_THROWS();
        }
    }
    sl_obj_t *so = sl_obj(scene);
    if (!so->built) {
        so->built = true;
        call0(scene, "build");
        if (EG(exception) || !s->engine) {
            /* a build() that failed: the scene is emptied and built again by the next show(); the scene shown
               until now stays (without a transition its onLeave() already ran) */
            so->built = false;
            zval *zv;
            ZEND_HASH_FOREACH_VAL(&so->children, zv) {
                sl_obj(Z_OBJ_P(zv))->parent = NULL;
            } ZEND_HASH_FOREACH_END();
            zend_hash_clean(&so->children);
            RETURN_THROWS();
        }
    }
    if (!sl_realize(so)) {
        RETURN_THROWS();
    }
    slate_cmd_t c = { .kind = SLATE_CMD_SHOW, .id = so->id, .data = sl_short_name(scene->ce),
                      .v = slate_v_color(0xFF000000u), .tr = tr, .keep = s->scene && scene_keeps(s->scene) };
    if (!sl_push(&c)) {
        RETURN_THROWS();
    }
    zend_object *old = s->scene;
    if (trans) {
        sl_trans_add(old, scene);   /* onLeave() of old at its end */
    }
    GC_ADDREF(scene);
    s->scene = scene;
    if (old) {
        OBJ_RELEASE(old);
    }
    call0(scene, "onenter");
    if (s->engine) {
        sl_deliver();
    }
    if (EG(exception)) {
        RETURN_THROWS();
    }
}

ZEND_BEGIN_ARG_WITH_RETURN_OBJ_INFO_EX(arginfo_slate_scene, 0, 0, Baremetal\\Slate\\Scene, 1)
ZEND_END_ARG_INFO()

PHP_METHOD(SlateSlate, scene)
{
    ZEND_PARSE_PARAMETERS_NONE();
    sl_slate_t *s = slate_of(Z_OBJ_P(ZEND_THIS));
    if (!s->scene) {
        RETURN_NULL();
    }
    RETURN_OBJ_COPY(s->scene);
}

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_slate_commit, 0, 0, IS_VOID, 0)
ZEND_END_ARG_INFO()

/* commit(): delivers the pending changes now, for a script that does not return to an event loop. */
PHP_METHOD(SlateSlate, commit)
{
    ZEND_PARSE_PARAMETERS_NONE();
    sl_slate_t *s = running(ZEND_THIS);
    if (!s || !sl_check()) {
        RETURN_THROWS();
    }
    sl_anim_flush();
    if (!sl_trans_settle()) {
        RETURN_THROWS();
    }
    if (s->engine) {   /* an onLeave() may have dropped the Slate */
        sl_deliver();
    }
}

#if SLATE_HAS_CONTROLS
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_slate_theme, 0, 1, IS_STATIC, 0)
    ZEND_ARG_OBJ_INFO(0, theme, Baremetal\\Slate\\Theme, 0)
ZEND_END_ARG_INFO()

/* theme(): the theme of the controls made from now on, before the first show(). */
PHP_METHOD(SlateSlate, theme)
{
    zend_object *theme;
    ZEND_PARSE_PARAMETERS_START(1, 1)
        Z_PARAM_OBJ_OF_CLASS(theme, sl_theme_ce)
    ZEND_PARSE_PARAMETERS_END();
    sl_slate_t *s = running(ZEND_THIS);
    if (!s) {
        RETURN_THROWS();
    }
    if (s->shown) {
        zend_throw_error(NULL, "the theme is set before the first show()");
        RETURN_THROWS();
    }
    zval *slot = OBJ_PROP(&s->std, s_theme_pi->offset);
    zval old;
    ZVAL_COPY_VALUE(&old, slot);
    ZVAL_OBJ_COPY(slot, theme);
    zval_ptr_dtor(&old);
    RETURN_OBJ_COPY(&s->std);
}
#endif

#if SLATE_HAS_CONTROLS
/* ---- toasts ---- */

static bool cmd_new(uint32_t id, slate_el_kind_t kind)
{
    slate_cmd_t c = { .kind = SLATE_CMD_NEW, .id = id, .el = kind };
    return sl_push(&c);
}

static bool cmd_set(uint32_t id, slate_prop_t prop, slate_value_t v)
{
    slate_cmd_t c = { .kind = SLATE_CMD_SET, .id = id, .prop = prop, .v = v };
    return sl_push(&c);
}

static bool cmd_add(uint32_t id, uint32_t parent)
{
    slate_cmd_t c = { .kind = SLATE_CMD_ADD, .id = id, .parent = parent };
    return sl_push(&c);
}

uint32_t sl_top_layer(void)
{
    if (!sl_g.slate) {
        return 0;
    }
    sl_slate_t *s = slate_of(sl_g.slate);
    if (!s->engine) {
        return 0;
    }
    if (!s->layer) {
        uint32_t layer = sl_id_new();
        slate_cmd_t top = { .kind = SLATE_CMD_TOP, .id = layer };
        if (!cmd_new(layer, SLATE_EL_GROUP) || !sl_push(&top)) {
            return 0;
        }
        s->layer = layer;
    }
    return s->layer;
}

/* The toast shown goes: FREE of its parts and its group (its tweens stop with it); its waiter too. false with an
   exception (what is left stays until the Slate stops). */
static bool toast_drop(sl_slate_t *s)
{
    if (!s->tg) {
        return true;
    }
    sl_ctl_unwait(s->tend);
    uint32_t ids[4] = { s->tparts[0], s->tparts[1], s->tparts[2], s->tg };
    s->tg = s->tend = 0;
    memset(s->tparts, 0, sizeof s->tparts);
    for (int i = 0; i < 4; i++) {
        slate_cmd_t c = { .kind = SLATE_CMD_FREE, .id = ids[i] };
        if (!sl_push(&c)) {
            return false;
        }
    }
    return true;
}

/* The end of a toast's fade-out (sl_ctl_due_run): it goes. */
static void toast_due(zend_object *obj, uint32_t id, bool stopped)
{
    (void)obj;
    if (stopped || !sl_g.slate) {
        return;   /* the Slate stopped: sl_stop() forgets the toast */
    }
    sl_slate_t *s = slate_of(sl_g.slate);
    if (s->engine && s->tg && s->tend == id) {
        s->tend = 0;   /* its waiter ran */
        toast_drop(s);
    }
}

static bool tween_group(uint32_t el, uint32_t id, uint32_t after, int ms, int delay, int n,
                        const slate_tween_prop_t *props)
{
    slate_tween_spec_t spec;
    memset(&spec, 0, sizeof spec);
    spec.tween = id;
    spec.after = after;
    spec.ms = ms;
    spec.delay_ms = delay;
    spec.ease = SLATE_EASE_OUT_CUBIC;
    spec.n = (uint8_t)n;
    memcpy(spec.props, props, (size_t)n * sizeof *props);
    slate_cmd_t c = { .kind = SLATE_CMD_TWEEN, .id = el, .data = &spec };
    return sl_push(&c);
}

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_slate_toast, 0, 1, IS_STATIC, 0)
    ZEND_ARG_TYPE_INFO(0, text, IS_STRING, 0)
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, ms, IS_LONG, 0, "2500")
ZEND_END_ARG_INFO()

/* toast(): a pill above everything for 300 + ms + 300 ms; a new one replaces the one shown at once. */
PHP_METHOD(SlateSlate, toast)
{
    zend_string *text;
    zend_long ms = 2500;
    ZEND_PARSE_PARAMETERS_START(1, 2)
        Z_PARAM_STR(text)
        Z_PARAM_OPTIONAL
        Z_PARAM_LONG(ms)
    ZEND_PARSE_PARAMETERS_END();
    sl_slate_t *s = running(ZEND_THIS);
    if (!s || !sl_check()) {
        RETURN_THROWS();
    }
    if (ms < 500) {
        zend_value_error("%s::toast(): ms must be at least 500", ZSTR_VAL(sl_slate_ce->name));
        RETURN_THROWS();
    }
    if (ms > INT32_MAX - 1000) {
        ms = INT32_MAX - 1000;   /* a delay the engine takes (and the waiter's time) */
    }
    sl_anim_flush();
    zend_object *tho = sl_theme_current();
    if (!tho) {
        RETURN_THROWS();   /* never: a running Slate has its theme */
    }
    const sl_theme_t *th = sl_theme_of(tho);
    const char *str = ZSTR_VAL(text);
    int tw = 0, lh = 0;
    if (th->font) {
        slate_rect_t r = slate_text_bbox(0, 0, str, th->font, SLATE_ALIGN_LEFT, 0);
        tw = r.x1 - r.x0;
        lh = slate_text_bbox(0, 0, " ", th->font, SLATE_ALIGN_LEFT, 0).y1;
    }
    /* the pill at most the screen's width - 64: a longer text is cut (TEXT's max width) */
    int tmax = s->sw - 64 - (SLATE_CTL_TOAST_PAD + SLATE_CTL_TOAST_DOT + SLATE_CTL_TOAST_GAP + SLATE_CTL_TOAST_PAD);
    if (tmax < 1) {
        tmax = 1;
    }
    if (tw > tmax) {
        tw = tmax;
    }
    slate_ctl_box_t b = slate_ctl_toast(s->sw, s->sh, tw);
    if (!sl_top_layer()) {
        RETURN_THROWS();
    }
    if (!toast_drop(s)) {
        RETURN_THROWS();
    }
    uint32_t tg = sl_id_new(), bg = sl_id_new(), dot = sl_id_new(), tx = sl_id_new();
    /* recorded first: a refusal midway leaves them to the next toast_drop() */
    s->tg = tg;
    s->tparts[0] = bg;
    s->tparts[1] = dot;
    s->tparts[2] = tx;
    const float h = SLATE_CTL_TOAST_H, dot_r = SLATE_CTL_TOAST_DOT / 2;
    bool ok = cmd_new(tg, SLATE_EL_GROUP) && cmd_set(tg, SLATE_PROP_X, slate_v_num(b.x))
              && cmd_set(tg, SLATE_PROP_Y, slate_v_num((float)(b.y + SLATE_CTL_DIALOG_RISE)))
              && cmd_set(tg, SLATE_PROP_OPACITY, slate_v_num(0))
              && cmd_new(bg, SLATE_EL_ROUNDRECT) && cmd_set(bg, SLATE_PROP_W, slate_v_num(b.w))
              && cmd_set(bg, SLATE_PROP_H, slate_v_num(h)) && cmd_set(bg, SLATE_PROP_RADIUS, slate_v_num(h / 2))
              && cmd_set(bg, SLATE_PROP_FILL, slate_v_color(sl_rgb(th->c[SL_T_SURFACE])))
              && cmd_set(bg, SLATE_PROP_BORDER, slate_v_num(1))
              && cmd_set(bg, SLATE_PROP_BORDER_COLOR, slate_v_color(sl_rgb(th->c[SL_T_BORDER_STRONG])))
#if SLATE_HAS_SHADOWS
              && cmd_set(bg, SLATE_PROP_SHADOW, slate_v_shadow(0, 10, sl_blur_radius(30), 0x80000000u))
#endif
              && cmd_new(dot, SLATE_EL_CIRCLE)
              && cmd_set(dot, SLATE_PROP_X, slate_v_num(SLATE_CTL_TOAST_PAD + dot_r))
              && cmd_set(dot, SLATE_PROP_Y, slate_v_num(h / 2)) && cmd_set(dot, SLATE_PROP_R, slate_v_num(dot_r))
              && cmd_set(dot, SLATE_PROP_FILL, slate_v_color(sl_rgb(th->c[SL_T_ACCENT])))
              && cmd_new(tx, SLATE_EL_TEXT)
              && cmd_set(tx, SLATE_PROP_X,
                         slate_v_num(SLATE_CTL_TOAST_PAD + SLATE_CTL_TOAST_DOT + SLATE_CTL_TOAST_GAP))
              && cmd_set(tx, SLATE_PROP_Y, slate_v_num((float)((SLATE_CTL_TOAST_H - lh) / 2)))
              && cmd_set(tx, SLATE_PROP_TEXT, slate_v_text(str)) && cmd_set(tx, SLATE_PROP_FONT, slate_v_font(th->font))
              && cmd_set(tx, SLATE_PROP_MAX_WIDTH, slate_v_num((float)tmax))
              && cmd_set(tx, SLATE_PROP_COLOR, slate_v_color(sl_rgb(th->c[SL_T_TEXT])))
              && cmd_add(bg, tg) && cmd_add(dot, tg) && cmd_add(tx, tg) && cmd_add(tg, s->layer);
    if (!ok) {
        RETURN_THROWS();
    }
    sl_kb_raise(s->layer);   /* the on-screen keyboard stays above the toast (the same batch) */
    if (EG(exception)) {
        RETURN_THROWS();
    }
    uint32_t t1 = sl_tween_ctl_id(false), t2 = t1 ? sl_tween_ctl_id(true) : 0;
    if (!t2) {
        RETURN_THROWS();
    }
    slate_tween_prop_t up[2] = {
        { .prop = SLATE_PROP_OPACITY, .type = SLATE_VAL_NUM, .to.num = 1 },
        { .prop = SLATE_PROP_Y, .type = SLATE_VAL_NUM, .to.num = b.y },
    };
    slate_tween_prop_t out = { .prop = SLATE_PROP_OPACITY, .type = SLATE_VAL_NUM, .to.num = 0 };
    if (!tween_group(tg, t1, 0, SLATE_CTL_DIALOG_MS, 0, 2, up)
        || !tween_group(tg, t2, t1, SLATE_CTL_DIALOG_MS, (int)ms, 1, &out)) {
        RETURN_THROWS();
    }
    s->tend = t2;
    if (!sl_ctl_wait(t2, NULL, toast_due, SLATE_CTL_DIALOG_MS + (int)ms + SLATE_CTL_DIALOG_MS)) {
        RETURN_THROWS();
    }
    RETURN_OBJ_COPY(&s->std);
}
#endif

static const zend_function_entry slate_methods[] = {
    PHP_ME(SlateSlate, __construct, arginfo_slate_ctor, ZEND_ACC_PUBLIC)
    PHP_ME(SlateSlate, onboard, arginfo_slate_onboard, ZEND_ACC_PUBLIC | ZEND_ACC_STATIC)
    PHP_ME(SlateSlate, show, arginfo_slate_show, ZEND_ACC_PUBLIC)
    PHP_ME(SlateSlate, scene, arginfo_slate_scene, ZEND_ACC_PUBLIC)
    PHP_ME(SlateSlate, commit, arginfo_slate_commit, ZEND_ACC_PUBLIC)
#if SLATE_HAS_CONTROLS
    PHP_ME(SlateSlate, theme, arginfo_slate_theme, ZEND_ACC_PUBLIC)
    PHP_ME(SlateSlate, toast, arginfo_slate_toast, ZEND_ACC_PUBLIC)
#endif
    PHP_FE_END
};

static zend_object *slate_create(zend_class_entry *ce)
{
    sl_slate_t *s = zend_object_alloc(sizeof(sl_slate_t), ce);
    memset(s, 0, XtOffsetOf(sl_slate_t, std));
    zend_object_std_init(&s->std, ce);
    object_properties_init(&s->std, ce);
    s->std.handlers = &slate_handlers;
    return &s->std;
}

static void slate_dtor(zend_object *obj)
{
    sl_stop(slate_of(obj));
    zend_objects_destroy_object(obj);
}

static void slate_free(zend_object *obj)
{
    sl_stop(slate_of(obj));
    zend_object_std_dtor(obj);
}

static HashTable *slate_gc(zend_object *obj, zval **table, int *n)
{
    sl_slate_t *s = slate_of(obj);
    zend_get_gc_buffer *buf = zend_get_gc_buffer_create();
    zend_object *refs[] = { s->display, s->touch, s->source, s->scene };
    for (size_t i = 0; i < sizeof refs / sizeof refs[0]; i++) {
        if (refs[i]) {
            zend_get_gc_buffer_add_obj(buf, refs[i]);
        }
    }
    zend_get_gc_buffer_use(buf, table, n);
    return zend_std_get_properties(obj);   /* $keepScenes, $keptBudget, $theme and dynamic ones */
}

/* $keepScenes and $keptBudget: PHP's typed write, then the range (the old value back on a refusal), then the engine.
   No cache slot: every write comes here. */
static zval *slate_write_property(zend_object *obj, zend_string *name, zval *value, void **cache_slot)
{
    bool scenes = zend_string_equals(name, s_keep_pi->name);
    if (!scenes && !zend_string_equals(name, s_budget_pi->name)) {
        return zend_std_write_property(obj, name, value, cache_slot);
    }
    zval *slot = OBJ_PROP(obj, (scenes ? s_keep_pi : s_budget_pi)->offset);
    zval old;
    ZVAL_COPY_VALUE(&old, slot);   /* an int or null */
    zend_std_write_property(obj, name, value, NULL);
    if (EG(exception)) {
        return &EG(error_zval);
    }
    if (Z_TYPE_P(slot) == IS_LONG && Z_LVAL_P(slot) < 0) {
        ZVAL_COPY_VALUE(slot, &old);
        zend_value_error("%s must be 0 or more", scenes ? "keepScenes" : "keptBudget");
        return &EG(error_zval);
    }
    sl_keep_apply(slate_of(obj));
    return slot;
}

static bool slate_own(zend_string *name)
{
    return zend_string_equals(name, s_keep_pi->name) || zend_string_equals(name, s_budget_pi->name);
}

/* No reference to them (it would change them without the check and without reaching the engine). */
static zval *slate_read_property(zend_object *obj, zend_string *name, int type, void **cache_slot, zval *rv)
{
    if (type != BP_VAR_R && type != BP_VAR_IS && slate_own(name)) {
        zend_throw_error(NULL, "Cannot take a reference to %s::$%s", ZSTR_VAL(obj->ce->name), ZSTR_VAL(name));
        return &EG(uninitialized_zval);
    }
    return zend_std_read_property(obj, name, type, cache_slot, rv);
}

static zval *slate_get_property_ptr_ptr(zend_object *obj, zend_string *name, int type, void **cache_slot)
{
    if (slate_own(name)) {
        return NULL;   /* compound assignments and ++ go through read + write */
    }
    return zend_std_get_property_ptr_ptr(obj, name, type, cache_slot);
}

static void slate_unset_property(zend_object *obj, zend_string *name, void **cache_slot)
{
    if (slate_own(name)) {
        zend_throw_error(NULL, "Cannot unset %s::$%s", ZSTR_VAL(obj->ce->name), ZSTR_VAL(name));
        return;
    }
    zend_std_unset_property(obj, name, cache_slot);
}

/* ---- module ---- */

PHP_MINIT_FUNCTION(slate)
{
    (void)type;
    (void)module_number;
    sl_effects_register();
    sl_elements_register();
    sl_scene_register();
    sl_images_register();
    sl_anim_register();
    sl_scroll_register();
    sl_touch_register();
#if SLATE_HAS_CONTROLS
    sl_theme_register();
    sl_controls_register();
#endif

    memcpy(&slate_handlers, zend_get_std_object_handlers(), sizeof slate_handlers);
    slate_handlers.offset = XtOffsetOf(sl_slate_t, std);
    slate_handlers.dtor_obj = slate_dtor;
    slate_handlers.free_obj = slate_free;
    slate_handlers.clone_obj = NULL;
    slate_handlers.get_gc = slate_gc;
    slate_handlers.write_property = slate_write_property;
    slate_handlers.read_property = slate_read_property;
    slate_handlers.get_property_ptr_ptr = slate_get_property_ptr_ptr;
    slate_handlers.unset_property = slate_unset_property;

    zend_class_entry ce;
    INIT_NS_CLASS_ENTRY(ce, "Baremetal\\Slate", "Slate", slate_methods);
    sl_slate_ce = zend_register_internal_class(&ce);
    sl_slate_ce->ce_flags |= ZEND_ACC_FINAL | ZEND_ACC_NOT_SERIALIZABLE;
    sl_slate_ce->create_object = slate_create;
    zval dv;
    ZVAL_LONG(&dv, 2);
    s_keep_pi = zend_declare_typed_property(sl_slate_ce, zend_string_init_interned("keepScenes", 10, 1), &dv,
                                            ZEND_ACC_PUBLIC, NULL, (zend_type)ZEND_TYPE_INIT_CODE(IS_LONG, 0, 0));
    ZVAL_NULL(&dv);
    s_budget_pi = zend_declare_typed_property(sl_slate_ce, zend_string_init_interned("keptBudget", 10, 1), &dv,
                                              ZEND_ACC_PUBLIC, NULL, (zend_type)ZEND_TYPE_INIT_CODE(IS_LONG, 1, 0));
#if SLATE_HAS_CONTROLS
    ZVAL_UNDEF(&dv);
    static const char theme_cls[] = "Baremetal\\Slate\\Theme";
    zend_string *theme_name = zend_string_init_interned(theme_cls, sizeof theme_cls - 1, 1);
    s_theme_pi = zend_declare_typed_property(sl_slate_ce, zend_string_init_interned("theme", 5, 1), &dv,
                                             ZEND_ACC_PUBLIC | ZEND_ACC_READONLY, NULL,
                                             (zend_type)ZEND_TYPE_INIT_CLASS(theme_name, 0, 0));
#endif
    return SUCCESS;
}

/* The end of the request (or of the program): the running Slate stops, even when no destructor ran (a fatal
   error). Before the modules it depends on shut down (ext-display, ext-input, ext-events come later). */
PHP_RSHUTDOWN_FUNCTION(slate)
{
    (void)type;
    (void)module_number;
    if (sl_g.slate) {
        sl_stop(slate_of(sl_g.slate));
    }
    sl_images_rshutdown();
    sl_anim_rshutdown();
    sl_scroll_rshutdown();
    sl_touch_rshutdown();
    return SUCCESS;
}

PHP_MINFO_FUNCTION(slate)
{
    (void)zend_module;
    php_info_print_table_start();
    php_info_print_table_row(2, "Slate", "enabled");
    php_info_print_table_row(2, "gradients", SLATE_HAS_GRADIENTS ? "built" : "not built");
    php_info_print_table_row(2, "shadows", SLATE_HAS_SHADOWS ? "built" : "not built");
    php_info_print_table_row(2, "blur", SLATE_HAS_BLUR ? "built" : "not built");
    php_info_print_table_row(2, "png", SLATE_HAS_PNG ? "built" : "not built");
    php_info_print_table_row(2, "debug", SLATE_DEBUG ? "on" : "off");
    php_info_print_table_row(2, "controls", SLATE_HAS_CONTROLS ? "built" : "not built");
    php_info_print_table_end();
}

static const zend_module_dep slate_deps[] = {
    ZEND_MOD_REQUIRED("events")
    ZEND_MOD_REQUIRED("display")
    ZEND_MOD_REQUIRED("input")
    ZEND_MOD_END
};

zend_module_entry slate_module_entry = {
    STANDARD_MODULE_HEADER_EX,
    NULL,
    slate_deps,
    "slate",
    NULL,
    PHP_MINIT(slate),
    NULL,
    NULL,
    PHP_RSHUTDOWN(slate),
    PHP_MINFO(slate),
    "1.4.0",
    STANDARD_MODULE_PROPERTIES
};
