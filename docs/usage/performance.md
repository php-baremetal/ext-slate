---
eyebrow: 'ext-slate · PHP API'
lede:    'What a frame costs and how to keep it short: only the dirty part is composed, opaque elements hide what is under them, and caches keep shadows, blur and heavy groups as images.'
see_also:
  - { href: './debug.md', meta: 'API' }
  - { href: './effects-and-options.md', meta: 'API' }
prev: { label: 'Effects and build options', href: './effects-and-options.md' }
next: { label: 'Debug', href: './debug.md' }
---

# Performance

## How a frame is made

1. The changes a listener made are handed to the compositor together when PHP returns to the event loop.
2. The compositor applies them and computes the dirty area: for every change, the screen box of the element
   before and after it (shadows and anti-aliased edges included). Up to 32 rectangles are kept; two are merged
   only when their common box costs fewer extra pixels than a separate region (about 1000), so changes far apart
   (a dozen dots moving across the screen) stay small separate regions instead of one large rectangle. A change
   of an `Arc`'s `$from` or `$to` marks only the part of the ring between the old and the new end, with its caps:
   a gauge that moves by a few degrees redraws a few hundred pixels, not the whole arc. A change of the radius,
   opacity, border or border colour of a `Circle` that draws only its border (a ring: no fill, no shadow) marks only
   the ring before and after, in bands of side runs: a growing ripple redraws its ring, not its whole box. A `Circle`
   filled with one colour that moves by less than a quarter of its radius marks only the band around its outline
   (its inside keeps its colour). A `RoundRect` or `Circle`
   with a `$shadow` sits on whole pixels: a move that leaves it on the same pixel changes nothing. A property set
   to the value it already has changes nothing, and `set(x: .., y: ..)` is one move: the box before and the box
   after, not the one in between.
3. At the next TE pulse of the panel (or at its refresh rate without TE) it composes only those rectangles, in
   bands of rows: while the panel receives one band, the next one is drawn. Bands live in internal RAM; a region
   narrower than the screen takes as many rows as a band buffer holds. What is under the changes is copied from the
   underlay when there is one (see below) instead of being drawn again, except where an opaque element covers it.
4. Nothing changed, nothing composed: a still screen costs no frame, no band and no wake-up of the compositor. The
   one declared exception is the cursor of a `TextField` with the focus: it blinks twice a second, redrawing only
   its 2 px rectangle ([Text input](./text-input.md#what-a-field-costs)).

At most one frame per TE pulse: changes made faster than the panel refreshes are merged into the next frame.

## No tearing

A panel such as the ST77916 refreshes its picture from its own memory, top to bottom, once per TE period (16.7 ms at
60 Hz). A band written while that refresh passes over it shows split for one refresh: a moving element tears. With a
TE pin, the compositor measures the period from the pulses and knows where the refresh is at any moment; before
sending a band it checks that the refresh will not cross it while it is written, and otherwise waits until the
refresh has passed it. Each band appears whole, in one refresh.

Every band of a frame goes behind the refresh that the frame's pulse started, never ahead of it, so the whole frame
appears in the next refresh, wherever its bands are on the screen. A band that went ahead would appear one refresh
earlier than the others, and whether it can depends on its row and on how long the bands before it took: an element
moving across the screen would then skip or repeat a step now and then. The cost is a steady delay of one refresh
between the pulse that starts a frame and the refresh that shows it.

- It applies to frames that change at most half of the screen, which is where tearing shows (a moving pointer, a
  dot, a gauge), and, on a panel that refreshes top to bottom (an ST77916 in its default orientation), to
  larger ones that end early enough for their last band to be written before the next pulse: a `Scroll` view of
  280 x 232 under the title of a 360 x 360 screen races (measured: no band written under the refresh while it
  scrolls, 60 frames per second as before). On a panel turned upside down or on its side the bands are still composed
  top to bottom, against its refresh, so a larger frame is sent as before. A larger frame that reaches the end
  of the refresh (a whole screen) takes about a refresh or more to send, so a refresh shows it partly drawn whatever
  the order; it is sent as before, as fast as it is composed.
- While a band waits for the refresh, the compositor draws the next band into the other band buffer; it sleeps
  only when both wait, and that counts as `wait` in the debug line. A frame whose last band is
  near the bottom of the screen ends just after the next pulse (it waits for the refresh to pass the bottom rows);
  the next frame then starts at once.
- Without a TE pin, or with a panel driver that does not tell the order of its refresh, frames are sent as they
  are composed.
- **Double-buffered panels.** A panel driver can keep two frames (ext-display 1.2, `frames` 2; an RGB panel with
  `frames: 2`). Slate then writes each frame into the frame the panel does not show and presents it: the panel
  switches at the end of the frame it is reading, so a frame shows whole however long it took to compose, and Slate
  does not race the scan. Each frame draws its changes and those of the frame before (the hidden frame missed them),
  so a small change costs about twice its area; the first frame after the start or after a lost picture is drawn
  whole twice. A driver that can copy between its frames (ext-display 1.2, `carry`; the MIPI-DSI driver) saves most
  of that: the changes of the frame before that the frame does not draw again are copied from the frame shown
  instead of composed, so a small change costs its area plus a copy (the after-start and lost-picture frames are
  still composed whole twice). The debug line then ends with `carry ...`. The wait for the switch counts as `wait` in the debug line. A frame is never shown half sent: when
  the switch does not come in time (while the flash is written, for example) the frame is dropped and sent again at
  the next refresh, and a frame whose present times out stays hidden until the next one shows it.

## What costs

| Work | Cost |
| --- | --- |
| Opaque fills (a `RoundRect` or `Circle` with an opaque color and opacity 1, a `Canvas`) | Cheapest: whole spans are written as they are; only the anti-aliased edge pixels are blended. Opaque elements also hide what is under them: an element fully covered by an opaque one above it is not drawn at all, nor the background. |
| Alpha (a color with alpha, `$opacity` below 1) | Every covered pixel is blended with what is under it, and nothing under it can be skipped. |
| A group with `$opacity` below 1 | Composed apart (in strips, in internal RAM), then blended as a whole. The strips come from a scratch area of internal RAM that the Slate takes when such a group is first drawn, as much as the group needs (3 bytes per pixel of two strips of its width, at most a band's worth: 43 KB on a 360-wide panel), and gives back when no frame has needed all of it for a second, or another scene is shown: the rest of the program, Wi-Fi for one, has that RAM meanwhile. When internal RAM is short it takes less, which means more, smaller strips: it always leaves a block of 8 KB of internal RAM free, for Wi-Fi and DMA, and with less than that it takes none and the group fades flat (each child with the opacity, overlaps show through). |
| Gradients | A color is computed for every pixel (integer steps and a dither). |
| `Text` | Proportional to the glyph pixels; anti-aliased fonts (2 or 4 bits per pixel) blend their edges. |
| Shadows and blur | Expensive to build (a blur of the image), cheap to reuse: they are kept in a cache and rebuilt only when what they depend on changes. |
| `Image` | An opaque `.sli` image at opacity 1 is copied run by run (a run of one color is a fill) and hides what is under it, like an opaque fill: a full-screen background image costs about what a copy of the screen costs. Transparent runs are skipped; semi-transparent pixels (anti-aliased edges, shadows drawn into the image) are blended; at an `$opacity` below 1 every pixel is blended. The image is read from external RAM in order, as a cache is. |
| `Canvas::dirty()` | The changed rectangle is copied to the compositor; send small rectangles when only a part changed. A canvas lives twice, in PHP memory and in the compositor's (2 bytes per pixel each, at most 2 MB for 1024 x 1024), plus a copy of the rectangle in flight at each `dirty()`. |

So: prefer opaque backgrounds for large areas, keep translucent elements small, and give heavy content a cache.

### Opaque groups

Slate knows which elements are opaque from what they are (a solid fill, an opaque image, a canvas), not from what
a cached group draws: a card made of an opaque image, a text and a few badges, kept as one image, hides nothing under
it, and in a `Scroll` over a background that is not one colour its moves are composed. When the content covers the
group's box, say so with `$opaque`: `true` for the whole box, or the radius of its rounded corners.

```php
final class Card extends Group
{
    public function __construct(int $x, int $y)
    {
        parent::__construct($x, $y, 240, 427, cache: true, opaque: 22);   // the card's image: radius 22
        $this->add(new Image(0, 0, 'card.sli'), new Text(120, 200, 'Espresso', align: Align::Center));
    }
}
```

The compositor then leaves out what is under the box (without the corners) where the card is drawn from its cache,
and a scroll's move copies the card from the frame shown. It is a promise: Slate does not check it, and where the
content is not opaque the screen keeps what was there before.

## Caches

A `Group` with `$cache`, a `$shadow` or a `$blur`, and a `RoundRect` or `Circle` with a `$shadow`, are drawn
through images kept in external RAM (PSRAM):

- moving the element, changing its opacity or its visibility reuses the image;
- a change of something inside (any property of a child, a child added or removed) rebuilds it at the next
  frame that needs it.

When another scene is shown, the caches of the scene left stay while there is room (`Slate::$keepScenes`, default
2 scenes, and `Slate::$keptBudget`; see [Returning to a scene](./scenes.md#returning-to-a-scene)): showing it again
costs no build. They stay in the budget below, and they are the first to go when the scene shown or the underlay
needs room there, the scene left first before the others, and when an image cannot be loaded for lack of memory
(see [Images](./images.md#memory)); a scene whose caches went builds its shadows and blurs again at its first
frame. Keeping them costs no work per frame; with `$keepScenes = 0` (or `Scene::$keepCache =
false`) the caches of a scene go when it is left, as in 1.1.

A change of anything inside a group with `$cache`, a `$shadow` or a `$blur` redraws the group's whole box, since
its image is built again.

Give `$cache` to a group that is drawn often but changes rarely (a dial behind a moving needle, a static card),
not to one whose content changes every frame: it would be rebuilt every frame.

Cached elements sit on whole pixels: their position is rounded to the nearest pixel, so an animation that moves
them by fractions of a pixel shifts the image instead of rebuilding it. Elements without a cache keep their
sub-pixel position and anti-aliasing.

The caches together stay under a budget: half of the largest block of external RAM found when the Slate starts,
at most 2 MB, or twice the underlay when the screen is larger than about 1024 x 512 (1280 x 720: at most 3.5 MB,
since the underlay alone takes 1.76 MB of it). The external RAM left outside PHP decides how much of that cap a
board gets: on the ESP32 SDK, raise `firmware-reserve` to give the caches more room. Past it, the elements that do not fit are drawn directly, and a group drawn that way loses its
blur and shadow until memory frees up. On a board without PSRAM the budget is 0: nothing is cached, shadows and
group blur are not drawn, and internal RAM stays free for the bands, Wi-Fi and DMA. Images are outside this budget but
in the same external RAM, the part the SDK leaves outside PHP (on the esp32 SDK, the `firmware-reserve` option):
see [Images](./images.md#memory).

## Images

An image is read from external RAM by the band that needs its rows, and only the runs inside the part being
redrawn are drawn. A still image is part of the underlay like other elements; an opaque one at opacity 1 counts
as cheap (a copy), so a full-screen background image alone does not make an underlay. When an image finishes
loading, only its box is composed again; until then it draws and covers nothing.

Loading happens in a task of low priority, one image at a time: PHP and the frames go on meanwhile. A `.sli` is
read as it is: its load time is the time to read the file (from flash, or from the microSD card). A PNG decoded on
the board costs much more time and, for a moment, about twice its `.sli` size in memory (see
[Images](./images.md#memory)): convert the project's images with phpbm (the assets of `composer.json`) and keep
on-board PNG for files that arrive otherwise. To show a page without waiting for its images, preload them while
the page before is shown (`Images::preload()`).

### Loading times

Measured on an ESP32-S3 at 240 MHz with PSRAM, the microSD card on an SPI bus at 20 MHz (the board of the
`06-display/slate-images` example), the time the loading task takes for one image:

| Image | From flash | From the microSD |
| --- | --- | --- |
| `.sli`, an icon of 72 x 72 (8.6 KB) | 2.4 ms | not measured |
| `.sli`, a photo of 360 x 360 (241 KB) | 24.5 ms (about 10 MB/s) | 168 ms (about 1.4 MB/s) |
| PNG, an RGBA icon of 72 x 72 (3.7 KB) | 11.2 ms | 16.9 ms |
| PNG, an RGBA picture of 160 x 100 (5.0 KB) | not measured | 35.8 ms |
| PNG, an RGB photo of 360 x 360 (39.9 KB) | 303 ms | 348 ms |

A `.sli` costs the time to read its bytes. A PNG costs its decoding, about 2.2 µs per pixel whatever its
compression (from 3 to 8 ms per KB of PNG file for these images), plus the read. A `wait()` returns 2 to 5 ms
after the image is ready.

What this means for a page change, with a 360 x 360 photo from the microSD as background and an icon from flash:

| | From `show()` to the complete page |
| --- | --- |
| Images not in memory | about 200 ms: the first frame (23 ms) shows the page without them, a second frame adds them when they are loaded |
| Images preloaded (`Images::preload()`) | 27 ms: one frame of 20.5 ms, with everything |

A full-screen opaque `.sli` with an icon and a line of text over it takes about 20 ms to compose. Elements moving
over a still photo are cheap: with a 360 x 360 photo, four icons, six translucent dots and an icon moving at
60 Hz, the frames come at 60 per second (frame 14 ms, composing 4.2 ms, medians over 20 s).

## The underlay

The elements at the bottom of the scene that have not changed for a couple of frames (a full-screen gradient, a
dial, labels: the run from the bottom up to the first one that moves) are kept, drawn on the background color, as
one screen-sized image in external RAM, the underlay. A frame then copies the underlay under the parts that
changed and draws only the elements above it: a radial gradient behind moving elements is not computed again in
every frame. The pixels are the same as when everything is drawn.

- It is made piece by piece, from the parts the frames draw anyway, so it adds no slow frame.
- A change to one of those bottom elements, another scene or another background color starts it again.
- An element animated only by tweens with `$fps` (a glow that breathes in steps, see
  [Animations](./animations.md#animate)) stays in it, with everything above it, in spite of its changes (up to 16
  such elements): a step gives up only that element's area in the underlay, drawn again with the frame that
  composes the step. Without steps the element would end the run at its first change, and every still element
  above it (a dial, labels) would be drawn again wherever something moves over it, in every frame.
- It is made only when the bottom holds something that costs more to draw than to copy (a gradient, an `Arc`,
  a `Line`, `Text`, a border); a plain colored background is drawn directly.
- It takes 2 bytes per pixel of the screen (about 270 KB on a 360 x 360 panel) from the caches' budget, and it
  gives the memory back as soon as an element's cache needs it: caches come first. The kept caches of the scenes
  left go before it.
- Elements drawn through an image (a `Group` with `$cache`, `$shadow`, `$blur` or `$opacity` below 1, a shape
  with a `$shadow`) end the run: the underlay holds only what is drawn directly.
- During a transition between scenes it is not used and its memory is given back; it is made again for the new
  scene after the end.

## One Slate at a time

The compositor and its rasterizers are a single instance: one Slate runs at a time in the firmware, whatever
the number of panels. It runs in its own task, on core 0 (PHP runs on core 1); a listener that keeps PHP busy
does not delay the frames already handed over, and a long frame does not block PHP. Core 0 was chosen by
measuring on an ESP32-S3: with the compositor on PHP's core the busy scene below drops from about 55 to about 42
frames per second, and the gauge example has almost four times as many uneven steps.

## Full-screen times

What a whole new screen costs (a `show()` of a scene that fills a 360 x 360 panel), measured with `slate-debug`
on an ESP32-S3 at 240 MHz with a 32 KB instruction cache, with PSRAM, on a QSPI panel (ST77916): the frame time is
the composing of the bands plus the wait for the panel. About 12.5 ms is the floor, the time to send a whole screen
to the panel: below it the drawing hides behind the transfer.

| Scene | Frame | Of which composing |
| --- | --- | --- |
| One opaque `RoundRect` | 12.6 ms | 4.7 ms |
| A full-screen `RoundRect` at half alpha over an opaque one | 14.5 ms | 13.2 ms |
| A full-screen `LinearGradient` (two stops) | 12.9 ms | 5.5 ms |
| A `Circle` of radius 180 with a `RadialGradient` | 42 to 43 ms | 42 to 43 ms |
| A `Circle` of radius 170 | 13.2 ms | 7.2 ms |
| A `RoundRect` 320 x 320 with radius 40 | 12.9 ms | 5.9 ms |
| 16 lines of `Text` | 13.3 ms | 10.2 ms |
| An `Arc` of radius 150, width 20 | 13.4 ms | 10.2 ms |
| A 240 x 240 `RoundRect` with `Shadow(0, 6, 14, 0xA0000000)`, first frame (the shadow is built) | 31.5 ms | 28.8 ms |
| A full-screen `Group` with `opacity: 0.6` (a `RoundRect` and a `Circle` inside) | 50.3 ms | 50.1 ms |
| A 240 x 240 `Group` with `blur: 8`, first frame | 135 ms | 135 ms |
| A 240 x 240 `Group` with a `Shadow`, first frame | 60 to 125 ms | 60 to 125 ms |

The pixel code of Slate is compiled for speed even when the firmware is built for size. A radial gradient
costs most of the shapes because its rows are cut into short pieces, each with its own square roots; keep large
radial fills for screens that are not redrawn often. The blur and the shadow of a group are built once, at the
first frame, and reused when the group moves; the time of a group's shadow depends on where its images land in
external RAM, and changes from one firmware build to the next. The `slate-bench` example runs these scenes.

## A busy scene

Twelve translucent dots orbiting at different speeds, a gradient card with a shadow sliding left and right, a group
whose opacity pulses, a progress ring and a frame counter, all changed every 1/60 s by a PHP timer, over a
full-screen `RadialGradient` and a ring track; the IMU polled at 100 Hz and Wi-Fi connecting at the same time
(ESP32-S3 at 240 MHz, 360 x 360 QSPI panel, `slate-debug` on, 60 s):

| | First version | Regions and underlay (16 KB instruction cache) | Now (32 KB instruction cache) |
| --- | --- | --- | --- |
| Frames per second | 14 | 24 | 55 |
| Composing a frame (median) | 58 ms | 27 ms | 13 ms |
| Dirty share of the screen, regions | 43 %, 2 | 18 %, 11 | 16 %, 10 |

The changed elements stay in their own small regions, and the radial gradient and the track under them are copied
from the underlay instead of computed again. What is left is the drawing of the moving elements themselves, and on
the ESP32-S3 much of it is spent fetching code and external data: the compositor and the PHP interpreter on the
other core share the instruction cache and the external RAM, so in a busy scene a small element costs several
times what it costs alone (measured: a band composed while the PHP listener runs takes 1.5 to 2 times as long). The
work that remains is about one refresh period per frame, so some frames still miss a refresh. The
gauge example (a dial, an arc moved by the IMU and an orbiting dot) runs at 60 frames per second.

## Animations and transitions

Tweens and transitions cost nothing in PHP: the compositor samples them at every refresh of the panel and composes
only what they changed. Measured on an ESP32-S3 at 240 MHz with the 360 x 360 QSPI panel and its TE pin, on the
pages of the `06-display/slate-transitions` example (each page keeps its own tweens running, `repeat: -1`, also
during the transitions), page changes driven by a timer, four runs of six to twelve transitions of each kind; with
and without `slate-debug`, the same within 1 frame per second:

| Transition | Frames | Frames per second | Frame, average / longest | Longest frame with `keepScenes = 0` |
| --- | --- | --- | --- | --- |
| `push`, 300 ms | 16 to 19 | 57 to 58 (53 to 60) | 15.1 / 21 ms | 25 ms |
| `cover`, 350 ms (a panel over the page) | 20 to 22 | 59 to 60 | 13.7 / 28 ms (the panel's first time) | 28 ms, every time |
| `uncover`, 300 ms | 17 to 18 | 59 to 60 | 14.4 / 17 ms | 25 ms |
| `fade`, 400 ms | 8 to 9 | 19 to 22 | 42 to 49 / 70 ms | 84 ms |

- During a slide (`push`, `cover`, `uncover`) the whole screen is composed at every frame, both scenes band by band:
  a frame costs about what the two pages cost together, here 13 to 17 ms, so the panel's 60 refreshes a second are
  nearly all met. The frame after the end composes the new page alone (13 to 20 ms).
- A `fade` composes the scene coming in apart and blends it over the other one, as a full-screen group with an
  `$opacity` below 1 is (about 50 ms, see [Full-screen times](#full-screen-times)): about 20 frames per second. It
  is still smooth enough for a short fade; for large, busy pages a slide costs less.
- **Kept caches.** With the default `Slate::$keepScenes = 2`, a page with a shadow that is shown again builds
  nothing: no cache was built in any of the 48 transitions after the first visit of each page. With
  `$keepScenes = 0` each return builds the shadow again, in the first frame of the transition: 4 to 8 ms more for
  that frame in a slide, 15 ms more in a fade. Keeping the caches of two pages took 84 KB of PSRAM here (a card and
  a panel with a shadow, about 42 KB each).
- **Many tweens.** Circles moving with `animate(['x' => ..., 'y' => ...], repeat: -1, yoyo: true)`, each with
  its own time, over an opaque background: 20 of them run at 60 frames per second, composing 3.7 ms per frame (9 %
  of the screen dirty); 50 of them also at 60, composing 8 ms (20 % dirty).
- **Memory.** Without Wi-Fi, through all of the above: at least 80 KB of internal RAM free at every frame, PSRAM
  free never under 630 KB of the 1.3 MB left outside PHP. The compositor's task used at most 6.3 KB of its stack (a shadow built during a fade); the stack is 10 KB, which leaves room for deeper
  nesting of cached and blurred groups inside a fade.
- **Waiting between frames.** The compositor's task sleeps until the next TE pulse or deadline; with the 1 kHz
  tick of the esp32 SDK even a wait of a millisecond blocks. Measured: one wait in 150 s returned without blocking
  (0.2 ms in all).

## Scroll

A `Scroll` costs nothing in PHP either: Slate routes the touches to it, and the compositor runs the drag, the
inertia, the snapping and the springs at every refresh of the panel, composing only the view. Measured on an
ESP32-S3 at 240 MHz with the 360 x 360 QSPI panel and its TE pin, on the pages of the `06-display/slate-scroll`
example (views of 240 x 240 and 240 x 180), with touches sent by a timer every 16 ms, two rounds of each case:

| Case | Frames per second | Frame, average / longest | Compose, average / longest |
| --- | --- | --- | --- |
| A list of 40 rows (48 px, a card, a dot, two texts), no cache: drag | 60 | 13.9 / 14.6 ms | 7.6 / 11.1 ms |
| The same list: inertia after a fling | 55 (see below) | 13.5 / 13.9 ms | 7.0 / 9.4 ms |
| The same list, snapping on the rows (`snapY: 48`) | 57 to 60 | 13.6 / 13.9 ms | 5.7 / 6.9 ms |
| The same list, spring back from past an edge | 53 to 54 (see below) | 13.5 / 13.7 ms | 6.9 / 8.0 ms |
| The same list, `scrollTo()` 300 and 600 ms | 60 | 13.5 / 13.7 ms | 5.7 / 6.4 ms |
| A list of 12 rows with `$cache` (240 x 576, in the cache): drag | 58 | 15.8 / 18.7 ms | 13.5 / 16.0 ms |
| The same list with `$cache`: inertia | 60 | 15.9 / 17.6 ms | 12.8 / 13.9 ms |
| The same list with `$cache`: spring back from past an edge | 40 (see below) | 16.0 / 16.7 ms | 12.6 / 13.1 ms |
| The same list without `$cache`: inertia | 60 | 13.5 / 13.9 ms | 6.9 / 7.8 ms |
| The same list without `$cache`: spring back from past an edge | 38 (see below) | 13.6 / 13.8 ms | 6.9 / 7.9 ms |
| A carousel of six cards (`snapX: 240`): drag, snap | 58 to 60 | 11.6 / 12.3 ms | 5.0 / 9.2 ms |
| A 720 x 720 grid on both axes: drag | 60 | 14.4 / 17.4 ms | 10.1 / 13.8 ms |
| The same grid: inertia | 54 (see below) | 13.6 / 15.3 ms | 9.1 / 11.7 ms |
| The same grid: spring back from a corner | 53 (see below) | 13.6 / 14.3 ms | 8.2 / 9.5 ms |
| `push` between the pages | 60 | 14.4 / 15.3 ms | 10.4 / 11.8 ms |

- **Every frame is shorter than a refresh.** The longest frame of a moving list, uncached, is 14.6 ms, under the
  16.7 ms of the panel's refresh. The rates under 60 during inertia and springs come from their slow end: when the
  content moves less than a pixel between two refreshes nothing changes on the screen, and no frame is composed. The springs of the 12-row list are the lowest, 37 to 40 frames per second: its overshoot is
  short, so the slow tail is a large share of it, and the frames it does draw are as short as in the other cases. If
  your board shows about 38 fps there, it is this effect, not a slow frame.
- **`$cache` on a list.** The 40-row list is 1.38 MB as one image, over the caches' budget: it is composed directly,
  as without `$cache`, at the same rates. The 12-row list fits, but copying its image costs more than composing its
  few simple rows (compose 12.8 ms against 6.9 ms), and building it takes one frame of about 50 ms when the page is
  first shown. Keep `$cache` for a small content with costly children (shadows, blurs, gradients).
- **Snapping and springs** cost what a frame of the same content costs: the curve and the spring are a few
  operations per axis per frame.
- **Memory.** Through all of the above, without Wi-Fi: at least 77 KB of internal RAM free at every frame, PSRAM
  free never under 560 KB (with the cache of the 12-row list), and the compositor's task used at most 4.1 KB of its
  10 KB stack.

## Touch

A scene without touchable elements costs nothing more for touch: no table, no work per frame. With touchable
elements the compositor writes a table of where they are after each frame that changed something, on its own task,
once the frame has gone to the panel, and PHP looks the finger up in it at each `Pressed`. Measured on an ESP32-S3
at 240 MHz with the 360 x 360 QSPI panel, with touch events built by a timer and delivered through the same path as
the touch screen's, two rounds of each case:

| Scene | Entries in the table | Building the table, average / longest | Frames |
| --- | --- | --- | --- |
| 50 touchable rectangles, a spinner that changes every frame | 50 | 0.43 / 0.58 ms, after every frame | 60 per second, 13.6 ms on average: as with none touchable (60, 13.5 ms) |
| The same, nothing moving | 50 | none: no frame, no table | none |
| The busy scene above, its 18 moving elements touchable | 18 | 0.34 / 1.8 ms, after every frame | 55.8 to 55.9 per second, against 56.2 to 56.5 with none touchable; compose 12.6 to 12.7 ms in both |
| A list of 40 touchable rows (a group of four elements each) in a `Scroll`, while it scrolls | 8 to 9 | 0.75 / 1.9 ms, after every frame | drag 60, inertia 55 per second: as before the rows were touchable |
| A carousel of eight touchable cards (`06-display/slate-touch`) while it moves | 4 to 5 | 0.32 to 0.36 / 0.76 ms | |

- **It does not lengthen a frame.** The table is built after the frame, in the time the compositor would otherwise
  wait for the next refresh. Only a scene whose frames already fill the refresh loses frames to it: the busy scene,
  about half a frame per second. Scrolling scenes that are bound by the refresh can lose up to about one frame per
  second: a list springing back 53.6 against 54.7, a 2D area at its corner 52.4 against 53.3, a 2D drag 59.5 against
  60.1. These differences are within the spread between measuring sessions, so they are not proof of a cost, but do
  not expect them to be zero.
- **It grows with the touchable elements walked, not with the ones you see.** The 40 rows of the list are all
  walked at every frame of a scroll, although five are in the view, and the box of a touchable group is the box of
  its children. Make a row or a card touchable as a whole (its children are part of its area) rather than each of
  its parts, and keep the touchable elements of a long list few.
- **From the touch to the handler.** From the `$time` of the touch event to the first line of `onPress()` or of
  the `Tap` callback, through Slate's routing on the PHP task: 0.4 to 0.5 ms (median) on a still screen, 0.7 ms
  while the compositor draws every refresh, 1.7 ms at most. The time the touch controller takes to report the
  finger comes before it.
- **Memory**, in external RAM: two tables of 20 bytes per touchable element (the one read and the one being
  written) and an index of the touchable elements; about 3.6 KB for 50. The tables keep their largest size while
  the Slate runs: a scene with many touchable elements leaves that memory in use after it is left, until the
  Slate stops.

## Controls

A control is one PHP object, and its parts are elements of the compositor: it costs per frame what the same
shapes and texts would cost drawn by hand, and nothing when it does not change. A control that turns (a `Spinner`,
a spinning `ProgressRing`, the active step of a `StepList`) stops turning while it or a group it is in has
`$visible = false`, and one turning out of a `Scroll`'s view draws nothing and does not make the touch table be
built again. Measured on an ESP32-S3 at
240 MHz with the 360 x 360 QSPI panel, on the pages of the `06-display/slate-controls` example, with touch events
built by a timer and delivered through the same path as the touch screen's, two rounds of each case:

| Scene | Touchable entries in the table | Building the table, average / longest | Frames |
| --- | --- | --- | --- |
| The settings list (six rows: four switches, a segmented choice, a slider, a touchable row) dragged | 6 | 0.26 to 0.40 / 0.9 ms | 60 per second, 8.3 to 10.8 ms (composing 5.2 to 10.4 ms) |
| The same list with its rows four times over (25 touchable controls) dragged | 6 to 7 | 0.71 to 0.83 / 1.7 ms | 60 per second, 8.2 to 8.6 ms (composing 6.3 to 7.7 ms) |
| The same, flung (inertia) | 5 to 7 | 0.54 to 0.78 / 1.9 ms | 7.3 to 8.3 ms |
| The brew: a `ProgressRing` (radius 90), a `ProgressBar` with a glow, a `StepList` and a `Spinner` changing every frame | 3 | 0.25 to 0.30 / 0.5 ms | 60 per second, 11.0 to 11.2 ms (composing 3.6 to 5.2 ms) |
| 50 icons 20 x 20 moving every frame, plain | none | | 60 per second, 10.9 ms (composing 6.6 to 6.7 ms) |
| The same 50 icons tinted (`TINT`, as the controls draw them) | none | | 60 per second, 10.9 ms (composing 5.1 to 5.2 ms) |
| A `Dialog` opening or closing (the scrim fading over the whole screen, the panel rising and fading element by element) | | | 34 to 49 ms a frame (37 to 45 on average, by dialog and direction), 7 to 9 frames in the 300 ms; at the first opening the shadow is built before the animation (31 to 36 ms), in no frame |

- **The table grows with the touchable controls walked.** In a `Scroll` every touchable row and control is walked
  after each frame of the motion, also the ones out of the view: about 30 µs each with the list of 25. It runs
  after the frame, in the time the compositor would wait for the next refresh, so at 8 to 9 ms a frame the list
  keeps 60 frames per second. Make a row touchable as a whole when its parts need no touch of their own, and keep
  the touchable controls of a long list few.
- **Tinted icons cost no more than plain ones.** The tint fills the icon's alpha with one colour and reads no
  colours from the image: with 50 icons in motion it composed faster than the plain images.
- **A dialog is the expensive moment.** Its scrim covers the whole screen at 88 % and fades, and its panel rises
  over it with a large shadow while it fades, so every frame of the 300 ms of the opening and of the closing
  composes the whole screen: 34 to 48 ms a frame for the language dialog (37 to 40 on average), 45 to 49 ms for the
  power-off one (43 to 45 on average: its page has a disabled button, a group at 40 % composed apart, that a
  translucent panel no longer hides), 7 to 9 frames. The panel fades element by element (each part with its own opacity times
  the panel's); faded as one image composed apart it took 73 to 88 ms a frame, and kept opaque 31 to 42. The first
  opening builds the shadow before the animation starts (31 to 36 ms, no frame is longer for it, and the animation
  does not skip that time). Its memory (about 120 KB of PSRAM for each of the example's dialogs)
  stays while the dialog is closed, so opening it again builds nothing, and is given back first when another cache
  needs the room. The rest of the time an open dialog costs nothing.
- **From the touch to the pressed look.** From the `$time` of the touch event to the first line of `pressed()` of a
  `Button`, through Slate's routing and the button's own work on the PHP task: 0.66 ms (median, 0.63 to 1.2 ms) on
  a still screen, 0.64 ms (0.62 to 1.8 ms) while a spinner turns. The look then shows at the next frame of the
  compositor (at most one refresh, 16.7 ms, plus the composing of the button), easing in 80 ms. A callback of
  `on(TouchType::Press)` runs after the button's look is sent: 1.5 to 1.6 ms. The time the touch controller takes
  to report the finger comes before all of it.
- **Memory per control**, PHP and external RAM (50 of each made and shown):

  | Made with | PHP | Compositor, about |
  | --- | --- | --- |
  | `RoundRect` (for comparison) | 410 B | 60 B |
  | `Text` (for comparison) | 434 B | 75 B |
  | `Button` | 714 to 757 B | 250 B |
  | `Toggle` | 618 B | 260 B |
  | `Slider` | 730 B | 170 B |
  | `Choice`, three segments | 762 B | 740 B |
  | `SettingRow` with a `Toggle` | 1410 B | 650 B |

  The compositor keeps about 92 bytes per part, plus the texts. Its figures are those of a second round: they move
  with the pools of external RAM, and a first round, which grows the pools, gives more (up to three times). A list
  of 25 rows with their controls takes an estimated 50 KB in all (25 times the `SettingRow` with a `Toggle`, PHP
  and compositor).
- **Firmware.** The controls and the theme take about 54 KB of flash (55 056 bytes: the same script built with
  `slate-controls` at `true` and at `false`); see [Effects and build options](./effects-and-options.md#build-options).

## Controls, part 2

Measured the same way on the pages of the `06-display/slate-controls-2` example (ScreenShape::Round, 360 x 360),
with touch events built by a timer and delivered through the same path as the touch screen's, two sessions:

| Scene | Frames |
| --- | --- |
| A `Stepper` key held (the repeat, the value and the pressed look) | 9.4 ms a frame (composing 2.3 ms), one frame per step |
| A vertical `Stepper` in a `Dialog`, held or dragged | 8.2 to 10.1 ms (composing 1.7 to 2.1 ms) |
| A `SlideButton` at rest with its hint (the chevrons and the shine band) | 60 per second, 12.2 ms (composing 4.4 ms) |
| The knob dragged | 12.2 ms (composing 9.8 ms) |
| A `HoldButton` filling | 60 per second, 12.0 ms (composing 4.9 ms) |
| The round keyboard fading in or out (200 ms) | 37 to 38 ms a frame on average (44 at most); the first opening 43 ms (51 at most) |
| Typing on the round keyboard (a key every 260 ms) | 7.4 ms a frame (composing 2.3 ms) |
| The cursor blinking, nothing else changing | 2 frames per second of 42 pixels (the 2 x 21 px cursor), 4.3 ms each |

- **From the key to the character.** From the release of a key (the event sent) to the end of the frame that
  draws the character: 20 ms (median, 10 to 29 ms), that is the routing, at most one refresh of waiting and the
  frame. `onChange()` of the field runs 2.1 ms after the release. The time the touch controller takes to report the
  finger comes before it.
- **The round keyboard's fade is the expensive moment.** It covers the whole screen. Its group is flat, like a
  `Dialog`'s panel: each part is drawn with its own opacity times the group's, instead of the whole keyboard being
  composed apart at every frame. That gives 37 to 38 ms a frame, against 62 to 64 ms for a group composed apart;
  while it fades, the parts show through each other. The rest of the time it costs what the keys that change cost. A
  `CACHE` on the keyboard's group was measured and is not used: every keystroke and every blink of the cursor
  recomposes the whole screen (80 ms a frame, 100 ms from the key to the character), with about 150 KB more of
  external RAM held.
- **A still field costs two small frames a second.** With the focus, the cursor wakes the compositor twice a
  second (its task wakes 6 times a second: the change, the panel's refresh, the touch table, which is built again
  after each blink in 0.3 ms); each frame draws only the cursor. Without the focus a field costs nothing.
- **Memory.** The keyboard takes about 26 KB of external RAM at its first opening (no internal RAM) and keeps it
  until the Slate stops. Its fade, being flat, is not composed apart and takes no scratch strips of internal RAM.
  Per control, PHP and external RAM (10 of each made and shown, two rounds):

  | Made with | PHP | Compositor, about |
  | --- | --- | --- |
  | `Button` (for comparison) | 756 to 761 B | 160 B |
  | `HoldButton` | 756 to 761 B | 250 B |
  | `SlideButton` | 788 B | 38 KB with `$hint` (the knob's glow and the shine band are cached images), 10 KB without |
  | `Stepper`, horizontal / vertical | 884 / 948 B | under 1 KB |
  | `Card` | 612 B | under 1 KB; with `shadow: true` 6 to 11 KB (the shadow's image, by size) |
  | `TextField`, w 200 | 988 to 1040 B | 1 to 3 KB |

  Keep the number of `SlideButton`s on a screen small: each holds its own images.
- **Firmware.** ext-slate 1.4.0 is about 49 KB larger than 1.3.0 with the controls built (50 048 bytes, the same
  script); the theme, the controls and the keyboard take about 104 KB in all (106 208 bytes: the same script built
  with `slate-controls` at `true` and at `false`). A scene without the new controls does no more work per frame:
  the busy scene, with the board cold, composes in 12.9 ms with 1.4.0 and 13.1 ms with 1.3.0 (55 frames per second
  with both, four runs of each, alternated).

## Large panels (1024 x 600, RGB)

Measured on the Waveshare ESP32-S3-Touch-LCD-5B: a 1024 x 600 parallel RGB panel (`php-baremetal/esp32-display-rgb`)
refreshed at 29.8 Hz (33.5 ms; a pixel clock of 26 MHz), a GT911 touch controller, an ESP32-S3 at 240 MHz
with 8 MB of octal PSRAM at 80 MHz, the flash in QIO mode, `slate-debug` on. The board file gives the panel **two framebuffers** (`frames: 2`)
and a bounce buffer of **6 rows**. `firmware-reserve` stays at its default: the SDK reserves the 2400 KB of the
framebuffers on top of it. The panel scans its framebuffer in PSRAM by itself. Slate writes each frame into the
framebuffer the panel does not show and presents it; the panel switches at the end of the frame it is reading.
29.8 frames per second is the ceiling.

The highest pixel clock that loses no refill of the bounce buffer on this board, measured, is 26.67 MHz (30.58 Hz).
At 28 MHz (32.1 Hz) the first full-screen frame after the start loses one; at 31.5 MHz (36.1 Hz) page pushes and
dialogs lose them and lines show on the panel. The board file uses 26 MHz, a little under that ceiling, to keep a
margin: 0 refills lost in every run below. Before, it used 21 MHz (24.08 Hz, 41.5 ms); the figures marked "at
24.08 Hz" below were measured there, those marked "at 30.58 Hz" at the ceiling.

The `06-display/slate-controls-wide` example on a tour that never ends (a step every 1.5 s: push to page 2, open
"Power off?", close it, push to page 3, to the Motion page and to page 1, open "Language", close it), 120 s, two
frames, no Wi-Fi:

| | Frames per second: page push / dialog / whole tour | Frame time, median / worst | Composing / waiting, median | Spare CPU lost on a still screen | CPU busy on the tour, core 0 / core 1 |
| --- | --- | --- | --- | --- | --- |
| 29.8 Hz (the board's default) | 6 / 3 to 4 / 7.3 | 66 / 100 ms | 31 / 27 ms | 11.3 % of core 1 | 19 % / 29 % |
| 30.58 Hz (the measured ceiling), for comparison | 6 / 3 to 4 / 7.5 | 64 / 98 ms | 29 / 24 ms | 11.6 % of core 1 | 19 % / 31 % |
| 24.08 Hz, for comparison | 5 / 4 / 6.7 | 75 / 124 ms | 28 / 34 ms | 9.8 % of core 1 | 18 % / 24 % |

Per step at 29.8 Hz (24.08 Hz in brackets): a page push 62 ms a frame (72), composing 23 ms in both; a dialog
opening 93 ms (91), composing 79 ms; a dialog closing 86 ms (82), composing 66 ms. At 30.58 Hz the same steps took
62, 91 and 84 ms. A faster refresh shortens the
wait for the switch, not the composing, so it helps the frames that wait (page pushes, the Motion page) and not
the dialogs, whose composing (about 80 ms) sets their pace. The core 1 pays for it: the bounce buffer is
refilled 24 % more often than at 24.08 Hz.

One frame against two, measured at 24.08 Hz on the tour without the Motion page (90 s per run, two runs of each
variant taken in turn; they agree to within 1 ms):

| | Frames per second: page push / dialog / whole tour | Frame time, median / worst | Composing / waiting, median | Spare CPU lost on a still screen | CPU busy on the tour, core 0 / core 1 |
| --- | --- | --- | --- | --- | --- |
| Two frames | 5 / 4 / 4.0 | 92 / 134 ms | 66 / 35 ms | 9.8 % of core 1 | 17 % / 24 % |
| One frame (`"board-overrides": {"display": {"frames": 1}}`) | 8 / 4 to 5 / 5.0 | 73 / 100 ms | 68 / 7 ms | 9.8 % of core 1 | 21 % / 24 % |

Per step, two frames against one: a page push 75 against 46 ms a frame (composing 26 ms in both), a dialog opening
111 against 81 ms (composing 86 and 79 ms), a dialog closing 104 against 78 ms.

The busy scene above (without the IMU and Wi-Fi), centred at its 360 x 360 size, 40 s:

| | Frames per second | Frame time, median / worst | Composing, median / worst second | CPU busy, core 0 / core 1 |
| --- | --- | --- | --- | --- |
| Two frames, 29.8 Hz (the board's default) | 29.3 | 30.9 / 66.6 ms | 22.5 / 51.8 ms | 76 % / 46 % |
| Two frames, 30.58 Hz (the measured ceiling) | 30.1 | 30.1 / 64.3 ms | 22.6 / 52.7 ms | 78 % / 47 % |
| Two frames, 24.08 Hz | 24.0 | 38.5 / 92.8 ms | 24.6 / 62.9 ms | 67 % / 40 % |
| One frame, 24.08 Hz | 24.1 | 35.6 / 80.2 ms | 22.7 / 68.8 ms | 65 % / 39 % |
| For reference, an earlier measurement: one frame, 24.08 Hz, bounce buffer of 10 rows, flash in DIO mode | 24.1 | 36.4 to 36.9 ms / - | 26 to 28 / 73 ms | 79 % / 61 % |

The CPU figures count the turns of the idle tasks' loop, so the time of the interrupts is in them.

- **Composing costs the same with two frames**; the difference is in the wait (below). Two frames cost no CPU: the
  still screen takes the same share of both cores, the busy scene about the same.
- **The bounce buffer's interrupt stays on core 1**, PHP's core: 11.3 % of it on a still screen with 6 rows at
  29.8 Hz (11.6 % at 30.58 Hz, 9.8 % at 24.08 Hz, 9.5 % there with 10 rows). Measured with the interrupt on
  core 0 (Slate's core, one frame, 10 rows, at 24.08 Hz), it took its 9 % from the compositor: composing a frame of the busy scene went from
  27 to 34 ms (median) and the worst frame from 73 to 95 ms.
- **No bounce buffer** (`"bounce-rows": 0`) costs under 1 % of core 1, but `frames: 2` needs a bounce buffer: the
  driver refuses the pair.
- **Composing costs more than on a 360 x 360 panel**: 23 ms for 4 % of the screen in 11 regions, against 13 ms for
  16 % on the round panel. A band is 10 rows of 1024 pixels (two bands take 40 KB of internal RAM; 20 rows do not
  fit), and the panel's DMA reads its 1.2 MB framebuffer from PSRAM 29.8 times a second while the compositor reads
  the elements there.
- **Full-screen times**, measured with one frame at 24.08 Hz (the `slate-bench` scenes at 1024 x 600): one opaque
  fill 36.9 ms (composing 16.8), a full-screen fill at half alpha over another 58 ms, a `LinearGradient` 37 ms, a
  circle of radius 300 with a `RadialGradient` 94 ms, 28 lines of `Text` 56 ms, an `Arc` of radius 260 37 to 45 ms, a
  400 x 400 `RoundRect` with a shadow 57 ms (the first frame), a full-screen `Group` at opacity 0.6 250 ms. With two
  frames a full-screen frame takes a scan longer (below).
- **PSRAM at 120 MHz** was not built: with the flash at 80 MHz ESP-IDF 6.1 has no timing table for it
  (`MSPI_TIMING_FLASH_CONFIG_TABLE_CORE_CLK_240M_MODULE_CLK_80M_STR_MODE` undeclared); with the flash at 120 MHz too,
  the build stops on the warnings of the flash's high-performance mode.

**Small changes run at the panel's rate.** The example's Motion page (a loading ring turning, a knob going back
and forth, a bar filling, a counter written by PHP at each refresh through `onVsync()`) changes about 2.5 % of the
screen per frame; Slate composes about 5 % in 5 regions (with two frames, the changes of this frame and of the one
before). Measured for 60 s with two frames, no Wi-Fi: **29.8 frames per second** (every refresh), a frame 32.0 ms
from its start to the switch, of which composing 6.7 ms (9.2 at worst) and waiting for the switch 25.3 ms; no
refill of the panel lost; core 0 24 % busy, core 1 28 % (the bounce buffer's interrupt and the PHP listener). At
30.58 Hz the same page ran at 30.6 frames per second, at 24.08 Hz at 24.1 with core 1 21 % busy. On the tour the
push into the Motion page runs at page-push speed and the page then runs at 29.8 again. The limit is the
size of a frame, not the number of things moving: keep what changes in a frame well under 10 % of the screen and
it keeps the panel's pace.

### Why two frames

With one framebuffer the panel reads the frame while Slate writes it. A frame that takes longer than a scan shows
half drawn: a dialog rising over the whole screen composes in 80 to 97 ms, more than two scans of 33.5 ms, so the
panel shows its top half new and its bottom half old, with a horizontal line between them, and a page push shows
half of the old page and half of the new one. With two framebuffers the panel only ever shows whole frames: those
lines and half pages are gone (checked by eye on the tour, with Wi-Fi connected; with one frame they come back).

The cost:

- **One frame of delay**: a frame shows at the switch after it is presented, not while it is written.
- **The wait for the switch.** Slate cannot write the next frame until the panel has switched away from the
  framebuffer it needs, which happens at the end of a scan. Slate counts this time in `wait`. A full-screen frame
  (composing, plus copying 1.2 MB of bands into PSRAM) that ends after the start of a scan waits for the next one:
  a page push lands at two scans (62 ms; at 24.08 Hz 75 ms, against 46 ms with one frame there), about 6 frames
  per second. Small frames do not
  notice it: a frame that changes 4 % of the screen takes 1.6 ms, of which 0.6 ms waiting.
- **Twice the area of a small change.** The hidden framebuffer is two frames old, so Slate draws the dirty regions of
  this frame and of the one before.
- **1200 KB more PSRAM**, taken from `memory_limit` (4608 KB with one frame, 3328 KB with two).

With two frames Slate does not race the scan: the frame shows whole at the switch.

### Memory

Free memory at the steps of the tour, with the board as it is (Wi-Fi buffers in PSRAM, below); internal RAM /
PSRAM. The pixel clock does not change them (two frames at 24.08 Hz: within 4 KB of the same):

| | Two frames (`memory_limit` 3328 KB) | One frame (`memory_limit` 4608 KB), at 24.08 Hz |
| --- | --- | --- |
| PHP starts, before the panel | 135 KB / 3467 KB | 135 KB / 2187 KB |
| After `Slate::onboard()` (the panel with its bounce buffer of 2 x 12 KB; Slate with two bands of 10 rows, 2 x 20 KB, its task and state) | 43 KB / 1060 KB | 44 KB / 980 KB |
| The first page shown | 43 KB / 992 KB | 44 KB / 916 KB |
| Wi-Fi started | 12 KB / 965 KB | 13 KB / 886 KB |
| Wi-Fi online, lowest on the tour | 8 KB / 654 KB (largest block 640 KB) | 9 KB / 562 KB (largest block 544 KB) |

About 7.5 KB of the internal RAM left at the lowest is RTC memory, which DMA cannot use. The PSRAM left to the
program is about the same with one frame and with two: the SDK reserves the framebuffers apart, and the second one
comes out of `memory_limit`. The state for two frames costs Slate about 1.1 KB of internal RAM.

- **Slate's caches** get a budget of half of the largest PSRAM block. The underlay (2 bytes per pixel, 1.2 MB here)
  never fits in it: on this panel every frame draws the background under its changes. A plain colour background
  costs nothing more; a full-screen gradient is drawn again under every change.
- **Slate tries internal RAM first** for some of its buffers (30 KB and 15 KB when a dialog opens, about 13 KB on the
  brew page). With Wi-Fi online they do not fit and Slate takes PSRAM instead, without an error and with the same
  frame times.
- **The `06-display/slate-controls-wide` example** (three pages of controls on plain backgrounds; its Motion page
  caches nothing) holds 130 to 153 KB of caches (its dialogs' panels and the pages kept). A page that pushes in runs at
  about 6 frames per second with two frames (at 24.08 Hz 5, and 8 with one frame: the whole screen changes in every
  frame); a `Dialog` rising over the whole screen at 3 to 4 frames per second (its mask covers the screen). The brew
  page (a ring of radius 150, a bar and a spinner) ran at 24 frames per second with one frame at 24.08 Hz, 12 to
  20 ms a frame (composing 6 to 9 ms).

### Wi-Fi next to Slate

Wi-Fi needs internal RAM that DMA can reach, and the panel's bounce buffer and Slate's bands take most of it. With
ESP-IDF's defaults Wi-Fi's start fails next to a running Slate (`ESP_ERR_NO_MEM`), with one frame or two. The board
file therefore sets two keys of its `network` block (see the SDK's Wi-Fi page, "Memory"):

- `"buffers": "psram"`: Wi-Fi and lwIP allocate in PSRAM first (the start log prints `WiFi/LWIP prefer SPIRAM`).
- `"static-buffers": 4`: 4 static receive buffers, 4 static transmit buffers and a block-ack window of 4 (ESP-IDF
  would use 16 of each in this mode; those buffers stay in internal RAM). 6 of each still fails.

With both, Wi-Fi starts 2 s after the first page, connects in 3 to 8 s and stays online for the whole tour, with
either number of frames; it takes about 26 KB of internal RAM, and about 8 KB stay free (table above). The tour (the
three pages of controls and the two dialogs, without the Motion page) runs as without Wi-Fi: 4.6 frames per second
with two frames (median 86 ms; at 24.08 Hz 4.3, median 92 to 99 ms), 5.6 with one at 24.08 Hz (median 66 ms), and
no refill of the panel lost in 120 s. Once per start, while the station associates, one frame took 0.29 to 0.45 s
with two frames (composing time, not a wait; not seen with one frame). Fewer buffers mean less room for bursts of
incoming data and lower throughput for large transfers such as an OTA image; the throughput was not measured.

### Measuring memory while the panel runs

The panel needs its interrupt on core 1 every 316 µs (a bounce buffer of 6 rows at 26 MHz) to refill the bounce
buffer.
Anything that keeps the interrupts of core 1 off for longer makes the panel lose refills; ESP-IDF restarts the scan
at the next vsync, and when the vsync itself runs late the restart happens in the middle of the screen and the
picture drops by up to about 115 rows for a frame or more. Before esp32-sys-hal 1.0.3, `sys_psram_largest_free()`
walked every block of the PSRAM heap with the heap's lock held: 7 to 17 ms with the interrupts of PHP's core off on
a running Slate, and the picture dropped by about a quarter whenever a script measured memory. It now finds the
size by trying allocations, each holding the lock for microseconds: 0.15 to 0.45 ms in all, and no refill lost in
120 s of the tour measuring every 5 s. The same holds for any C code of your own on core 1: a long critical section
there shows on the panel.

### Writing to flash

A flash write stops the caches of both cores: code and PSRAM cannot be read until it ends. Writing 64 values of
3.8 KB with ext-store (NVS, two keys in turn, so that its pages are written and erased) takes 2.7 s, 53 ms at most
for one write; PHP waits through it, and the tearing bench ran at 20 frames per second instead of 24 in that second
(one frame, at 24.08 Hz). The panel's interrupt stops too, so the picture can show a disturbance during the write.

With two framebuffers the switch waits for the panel's frame; during a flash write the panel's interrupt stops, so
a frame presented then shows after the write (a write longer than 2 s fails the panel: the driver's timeout). Slate
counts the timeout as a failed push and tries again at its next frame, so while writes follow one another without
a break it shows about one frame every 2 s (0.5 frames per second); its commands are still applied between frames.

`CONFIG_SPIRAM_XIP_FROM_PSRAM` (code and read-only data copied to PSRAM, so that a flash write no longer stops them)
was measured and does not fit here: it takes 747 KB of PSRAM (1193 KB free after the start instead of 1940 KB, with
one frame) and 191 ms more at boot, and the panel's framebuffer could then not be allocated
(`no mem for frame buffer`).

## Measuring

Build with the `slate-debug` option: the frames per second appear on screen and the console prints the time
of a frame, the dirty share of the screen and the cache use every second (see [Debug](./debug.md)).
