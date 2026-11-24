/* slate_config.h - Slate's build options, read once for every source of the package.
   The build defines PHPBM_OPTION_SLATE_EFFECTS_<VALUE> (1 or 0 for each value of the slate-effects set) and
   PHPBM_OPTION_SLATE_DEBUG in phpbm_options.h, PHPBM_OPTION_SLATE_IMAGES_<VALUE> for the slate-images set (png) and
   PHPBM_OPTION_SLATE_CONTROLS for slate-controls. Without that header (or without a macro) every effect, image format
   and the controls are built and the debug profiler is not. An effect that is off is not compiled: its graphics-layer entry is NULL and a paint
   that would need it draws nothing (the PHP API throws before it gets there). */
#ifndef SLATE_CONFIG_H
#define SLATE_CONFIG_H

#if defined(__has_include)
#if __has_include("phpbm_options.h")
#include "phpbm_options.h"
#endif
#endif

#ifndef PHPBM_OPTION_SLATE_EFFECTS_GRADIENTS
#define PHPBM_OPTION_SLATE_EFFECTS_GRADIENTS 1
#endif
#ifndef PHPBM_OPTION_SLATE_EFFECTS_SHADOWS
#define PHPBM_OPTION_SLATE_EFFECTS_SHADOWS 1
#endif
#ifndef PHPBM_OPTION_SLATE_EFFECTS_BLUR
#define PHPBM_OPTION_SLATE_EFFECTS_BLUR 1
#endif
#ifndef PHPBM_OPTION_SLATE_IMAGES_PNG
#define PHPBM_OPTION_SLATE_IMAGES_PNG 1
#endif
#ifndef PHPBM_OPTION_SLATE_DEBUG
#define PHPBM_OPTION_SLATE_DEBUG 0
#endif
#ifndef PHPBM_OPTION_SLATE_CONTROLS
#define PHPBM_OPTION_SLATE_CONTROLS 1
#endif

#define SLATE_HAS_GRADIENTS (PHPBM_OPTION_SLATE_EFFECTS_GRADIENTS != 0)
#define SLATE_HAS_SHADOWS (PHPBM_OPTION_SLATE_EFFECTS_SHADOWS != 0)
#define SLATE_HAS_BLUR (PHPBM_OPTION_SLATE_EFFECTS_BLUR != 0)
#define SLATE_DEBUG (PHPBM_OPTION_SLATE_DEBUG != 0)
/* PNG decoded on the board (png.c, inflate.c); .sli images are always supported. */
#define SLATE_HAS_PNG (PHPBM_OPTION_SLATE_IMAGES_PNG != 0)
/* The theme, its enums, Control and the controls (php_slate_theme.c, php_slate_control.c, php_slate_ctl_*.c); without
   them their classes are absent. */
#define SLATE_HAS_CONTROLS (PHPBM_OPTION_SLATE_CONTROLS != 0)
/* The graphics layer's blur: the blur effect, and the alpha-only blur that makes a shadow. */
#define SLATE_GFX_BLUR (SLATE_HAS_BLUR || SLATE_HAS_SHADOWS)

/* Internal RAM the compositor's scratch leaves free (engine.c, ext_scratch): a scratch block is kept only when a
   block of this many bytes is still free beside it, else a smaller one is tried, then none (a group's fade is then
   flat, and a shadow or blur is built in external RAM). 8 KB: on Waveshare ESP32-S3-Touch-LCD-5B with Wi-Fi up, the
   free internal RAM is in blocks of 13 KB at most, so a larger floor left Slate without scratch at every dialog,
   and the shadows built in PSRAM then cost the RGB panel a bounce refill each time (22 in two minutes); with 8 KB
   none was lost and the lowest DMA-capable free RAM was 10.7 KB, at Wi-Fi's association (1.3 KB before the floor,
   the 8 KB main task stack and mbedTLS in PSRAM). It is also more than the ESP32-S3's RTC
   heap holds in one block, so the block left is DMA-capable. 0: no floor. */
#ifndef SLATE_SCRATCH_FLOOR
#define SLATE_SCRATCH_FLOOR 8192
#endif

#endif
