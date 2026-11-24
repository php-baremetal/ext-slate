---
eyebrow: 'ext-slate · PHP API'
lede:    'The slate-debug option builds a profiler: frames per second near the top of the screen and one line of timings per second on the console.'
see_also:
  - { href: './performance.md', meta: 'API' }
  - { href: './effects-and-options.md', meta: 'API' }
prev: { label: 'Performance', href: './performance.md' }
next: { label: 'C API of the graphics layer', href: '../reference/c-api.md' }
---

# Debug

Set `"slate-debug": true` in `extra.baremetal.options` and build again. Without the option the profiler is not
compiled and costs nothing.

## On screen

A small counter, centred horizontally an eighth of the height from the top (inside the visible circle of a round
panel), shows the frames per second of the scene. Slate draws it above everything, and redraws only its own box
when the number changes: it does not count as a frame of the scene.

## On the console

Once a second:

<!-- @code-block language="text" label="console" -->
```text
slate: 58.9 fps | frame 9.8 ms (compose 6.1, wait 3.7) | dirty 31% in 3 rects | 42 elements, 17 drawn, 9 culled | cache 2 hit 0 miss | cmds 12
```
<!-- @endcode-block -->

| Field | Meaning |
| --- | --- |
| `fps` | Frames of the scene composed in the last second. |
| `frame` | Average time of a frame, from its start to its last band handed to the panel. |
| `compose` | Of which drawing. |
| `wait` | Of which waiting for the panel (a free band buffer, a band accepted). A high wait means the panel's bus is the limit, not the drawing. |
| `dirty ... in ... rects` | Share of the screen composed per frame, and in how many rectangles. |
| `elements` | Elements alive in the compositor. |
| `drawn`, `culled` | Elements drawn and skipped because an opaque element covers them, per frame (counted once per band they touch). |
| `cache ... hit ... miss` | Cached images reused, and built (or not available), per frame. |
| `cmds` | Changes applied in the second. |
| `scroll ... fr, ... px/ms, jitter ...%, gap ... ms, moved ...%` | Only in a second where a scroll moved: the frames that moved one, its mean speed, how unevenly it moved (the mean change of speed from one frame to the next, relative to the speed: 0 for a perfectly even motion), the longest time between two frames of a motion, and (double-buffered panels with `carry`) the share of the screen copied per such frame instead of composed (see [Scroll](scroll.md#cache-and-performance)). |
| `carry ... in ... rects (... ms)` | Only on a double-buffered panel whose driver copies between its frames (see [Performance](performance.md)), in a second where frames used it: the share of the screen copied from the frame shown instead of composed, per frame that copied, in how many rectangles, and the time those copies took in the frame (mostly the wait for the panel's switch, which the first band would make otherwise; the copy itself is the driver's, in its own task). |

The lines are printed after the frame in progress has handed over its last band, so the console (slow, and
blocking while it writes) never counts in a frame's times. On the board a small task below the compositor's priority
writes them (a line of 250 characters takes about 22 ms at 115200 baud), so the compositor does not wait for the
console either: before, the frame after each line came late once a second.

A second without frames prints its line too, with every value at 0:

<!-- @code-block language="text" label="a still screen" -->
```text
slate: 0.0 fps | frame 0.0 ms (compose 0.0, wait 0.0) | dirty 0% in 0 rects | 42 elements, 0 drawn, 0 culled | cache 0 hit 0 miss | cmds 0
```
<!-- @endcode-block -->

That is the expected state of a screen that does not change: no frame is composed.

## Over budget

A frame longer than the panel's period (16.7 ms at 60 Hz, 1000 divided by the refresh rate) prints, at most
once a second:

<!-- @code-block language="text" label="console" -->
```text
slate: frame 23.4 ms over budget in Home
```
<!-- @endcode-block -->

`Home` is the short class name of the scene shown. Look at what changed in that scene during the second: large
translucent areas, gradients over a big surface, or a cached group whose content changes every frame (see
[Performance](./performance.md)).
