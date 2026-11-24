/* keyboard.h - Slate's on-screen keyboard, pure rules: the three pages, the shift, the Latin-1 accents and the
   layouts on a rectangular screen (a panel at the bottom) and on a round one (the whole screen, a copy of the field
   at the top, rows cut to the circle's chord). Pure C, no ESP-IDF and no PHP. */
#ifndef SLATE_KEYBOARD_H
#define SLATE_KEYBOARD_H

#include <stdint.h>

#include "controls.h"

#define SLATE_KB_ROWS 4
#define SLATE_KB_KEYS_MAX 33          /* the letters page */
#define SLATE_KB_ACCENTS_MAX 7
#define SLATE_KB_LONG_MS 400          /* a press that opens the accents */
#define SLATE_KB_SHIFT_DOUBLE_MS 300  /* two shifts: the lock */
#define SLATE_KB_REPEAT_FIRST_MS 400  /* backspace */
#define SLATE_KB_REPEAT_MS 80
#define SLATE_KB_RISE_MS 250          /* Rect: the panel and the scene */
#define SLATE_KB_FADE_MS 200          /* Round */
#define SLATE_KB_LIFT 8               /* Rect: the field ends this far above the panel */
#define SLATE_KB_ROUND_SIDE 8         /* Round: a row at most the chord minus 8 px each side */
#define SLATE_KB_ROUND_TOP_PCT 14     /* Round: the copy of the field at 14 % of the height */

typedef enum { SLATE_KB_LETTERS, SLATE_KB_NUMBERS, SLATE_KB_SYMBOLS } slate_kb_page_t;
typedef enum { SLATE_KEY_CHAR, SLATE_KEY_SHIFT, SLATE_KEY_BACK, SLATE_KEY_ENTER, SLATE_KEY_SPACE,
               SLATE_KEY_PAGE } slate_key_kind_t;
typedef struct {
    uint8_t kind;      /* slate_key_kind_t */
    uint8_t units;     /* width in half keys: a letter 2, shift / backspace / ?123 / enter 3, ABC / enter 4 on the
                          other pages, space 10 or 12 */
    uint8_t to;        /* SLATE_KEY_PAGE: the page it opens */
    uint16_t cp;       /* SLATE_KEY_CHAR: its codepoint (lowercase on the letters page) */
    const char *label; /* ASCII ("?123", "ABC", "#+=", "123"); NULL: drawn (shift,
                          backspace, enter) or the character itself (cp), space: none */
} slate_key_t;

/* The keys of page p, row after row; rows[i]: the keys of row i. Returns their number (0 and rows 0s: no such
   page). */
int slate_kb_page(int p, const slate_key_t **keys, int rows[SLATE_KB_ROWS]);
/* the uppercase of a Latin-1 letter (a-z, à-þ but ÷; ß and ÿ stay: no uppercase in Latin-1); anything else as is */
uint32_t slate_kb_upper(uint32_t cp);
/* the accented variants of a e i o u y c n s (either case: the variants in the same case), into out; their number
   (0: none). a: à á â ä ã å æ; e: è é ê ë; i: ì í î ï; o: ò ó ô ö õ ø; u: ù ú û ü; y: ý ÿ; c: ç; n: ñ; s: ß
   (Y: Ý only; S: none) */
int slate_kb_accents(uint32_t cp, uint32_t out[SLATE_KB_ACCENTS_MAX]);

typedef struct {
    slate_ctl_box_t key[SLATE_KB_KEYS_MAX];   /* screen coordinates */
    int n;
    int row_of[SLATE_KB_KEYS_MAX];
    slate_ctl_box_t panel;   /* Rect: the panel (0, sh - H, sw, H); Round: the screen */
    slate_ctl_box_t field;   /* Round: the copy of the field (h SLATE_TE_H); Rect: zeros */
    slate_ctl_box_t close;   /* Round: the x key, 44 x 44 at the copy's right; Rect: zeros */
    int key_h, gap;
} slate_kb_layout_t;

/* Rect: H = 4 key_h + 5 gap, at the bottom; the unit u = (sw - 11 gap) / 10 (a letter: u), a key of k half units
   k * u / 2 + (k / 2 - 1) * gap (a 3: 1.5 u + gap / 2), each row centred, rows gap apart from the panel's top + gap.
   Positions in float, rounded at the end (x0 rounded, x1 rounded, w = x1 - x0). */
void slate_kb_layout_rect(int sw, int sh, int key_h, int gap, int page, slate_kb_layout_t *out);
/* the chord of the screen's circle (centre (sw / 2, sh / 2), r min(sw, sh) / 2) at y (0 outside) */
double slate_kb_chord(int sw, int sh, double y);
/* Round: the copy of the field at y0 = sh * 14 / 100, SLATE_TE_H high, as wide as the chord at y0 minus 2 x 8,
   centred (the x key inside it at the right, centred in its height); the rows under it from y0 + SLATE_TE_H + gap.
   key_h = min(key_h, (sh - band_top - 8 - 3 gap) / 4). Each row's room: min(chord at its top, chord at its bottom)
   - 2 x 8; a row's unit as in Rect but from its own room, so that the row fills it: (room - (units / 2 - 1) gap) /
   (units / 2). The band's top t runs from the first possible to sh - 8 - (4 key_h + 3 gap), one pixel at a time: the
   one whose narrowest key over the three pages is widest wins (ties: the higher). The same band for the three
   pages. */
void slate_kb_layout_round(int sw, int sh, int key_h, int gap, int page, slate_kb_layout_t *out);
/* the key under (x, y): each key's box grown by gap / 2 on its left and top and by gap - gap / 2 on its right and
   bottom (a gap is its neighbours', an odd one too; where two grown boxes overlap after rounding, the first key in
   page order wins); -1: none */
int slate_kb_hit(const slate_kb_layout_t *l, int x, int y);
/* the accents' popup of key k with n variants: cells as wide as the key, key_h high, in a row centred on the key,
   gap above it; cut to [8, sw - 8] (moved, not shrunk); above the screen's top: below the key. k outside the
   layout or n <= 0: a zero box */
slate_ctl_box_t slate_kb_popup(const slate_kb_layout_t *l, int k, int n, int sw);
/* the cell of the popup under x (its row, any y within the popup grown by key_h): 0..n-1, -1: none (n <= 0 too) */
int slate_kb_popup_hit(slate_ctl_box_t pop, int n, int x, int y, int key_h);

#endif
