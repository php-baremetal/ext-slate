/* debug.h - Slate's profiler (built only with the slate-debug option, SLATE_DEBUG in slate_config.h; without it
   this header declares nothing and debug.c compiles to nothing). Pure C, no ESP-IDF and no PHP.

   The engine feeds it every frame it composes for the scene (frames that only redraw the FPS overlay are left
   out) and the commands it applies; once a second (slate_debug_tick) it gives the line the engine prints:
     slate: 58.9 fps | frame 9.8 ms (compose 6.1, wait 3.7) | dirty 31% in 3 rects | 42 elements, 17 drawn,
     9 culled | cache 2 hit 0 miss | cmds 12 | carry 12% in 4 rects (0.4 ms) | scroll 24 fr, 1.20 px/ms, jitter 18%, gap 41 ms
   (one line; the carry part only in a second where frames carried, see slate_debug_carry; the scroll part only in a
   second where a scroll moved, see slate_debug_scroll): fps over the second; per frame averages of the time from the start of the frame to its last band
   handed over (compose = drawing, wait = blocked on the panel: free band buffers and accepted pushes), of the
   share of the screen composed, of the dirty rectangles and of the compositor's drawn, culled, cache hit and
   miss counts; elements alive in the engine; commands applied in the second. A second without frames prints its
   line too ("slate: 0.0 fps | frame 0.0 ms ..."): a still screen shows that it costs nothing. A frame longer than the budget
   (1000 / refresh rate ms) gives "slate: frame <ms> ms over budget in <scene>", at most once a second.
   Nothing here prints: the engine prints the lines after the frame it is composing has handed over its last band, outside
   the frame's timings, so the console (slow, and blocking) does not delay a frame or count in it.
   Engine task only. */
#ifndef SLATE_DEBUG_H
#define SLATE_DEBUG_H

#include "slate_config.h"

#if SLATE_DEBUG
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "compose.h"

#define SLATE_DEBUG_PERIOD_US 1000000

typedef struct {
    int64_t start_us;           /* the second being measured started here */
    uint32_t frames, rects, drawn, culled, hit, miss, cmds;
    uint64_t frame_us, compose_us, wait_us, area;
    uint32_t carry_frames, carry_rects;   /* frames that carried (display_band_ops_t::carry), their rectangles */
    uint64_t carry_area, carry_us;
    uint64_t blit_area;                       /* scroll moves copied (slate_debug_blit) */
    uint32_t sc_frames, sc_dv_n, sc_gap_us;   /* scroll frames (slate_debug_scroll), the ones with a step before */
    double sc_v, sc_dv;                       /* sums of the speed and of its change from the frame before */
    bool warned;                /* an over-budget line was given in this second */
    uint32_t over_us;           /* a frame over budget whose line is still to print (0: none) */
    char over_scene[48];
} slate_debug_t;

void slate_debug_init(slate_debug_t *d, int64_t now_us);
void slate_debug_cmds(slate_debug_t *d, uint32_t n);
/* One frame of the scene: times in microseconds, the dirty rectangles it started with, the compositor's stats.
   Keeps the over-budget line (frame_us > budget_us, at most once a second) naming scene, for slate_debug_over. */
void slate_debug_frame(slate_debug_t *d, uint32_t frame_us, uint32_t compose_us, uint32_t wait_us, int rects,
                       const slate_stats_t *st, uint32_t budget_us, const char *scene);
/* A frame carried rects rectangles of px pixels from the frame shown in us (the carry ops: mostly the wait for the
   switch; the copy itself is the driver's). The line then ends with " | carry 12% in 4 rects (0.4 ms)" (per frame
   that carried: the share of the screen, the rectangles, the time in the ops). */
void slate_debug_carry(slate_debug_t *d, uint64_t px, int rects, uint32_t us);
/* A frame that moved a scroll: its speed over the frame (the step from the frame before / dt_us, px/ms), dv the
   change of that speed from the frame before (< 0: no frame before it in this motion), dt_us the time since that
   frame. The line then ends with " | scroll 24 fr, 1.20 px/ms, jitter 18%, gap 41 ms": the frames that moved a
   scroll, their mean speed, the mean change of speed from frame to frame relative to the mean speed (0 for a perfectly
   even motion: the smoothness), the longest time between two frames of a motion. */
void slate_debug_scroll(slate_debug_t *d, float v, float dv, uint32_t dt_us);
/* A frame copied px pixels of scroll content from the frame shown instead of composing them: the scroll part of the
   line then ends with ", moved N%" (the share of the screen, per frame that moved a scroll). */
void slate_debug_blit(slate_debug_t *d, uint64_t px);
/* The over-budget line kept by slate_debug_frame, into line (once); false when there is none. */
bool slate_debug_over(slate_debug_t *d, char *line, size_t cap);
/* When the second is over: writes the statistics line into line, *fps, starts
   the next second and returns true; false before. */
bool slate_debug_tick(slate_debug_t *d, int64_t now_us, uint32_t elements, uint32_t screen_px, float *fps,
                      char *line, size_t cap);
/* When the current second ends. */
static inline int64_t slate_debug_due(const slate_debug_t *d) { return d->start_us + SLATE_DEBUG_PERIOD_US; }
#endif

#endif
