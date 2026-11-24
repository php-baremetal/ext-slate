/* textedit.h - the text of a TextField: printable Latin-1 in UTF-8, edited at a cursor counted in characters, its
   x positions in a font (display_text.h) or as password dots, and the horizontal scroll that keeps the cursor in
   view. Pure C, no ESP-IDF and no PHP. */
#ifndef SLATE_TEXTEDIT_H
#define SLATE_TEXTEDIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "display_font.h"

#define SLATE_TE_H 54
#define SLATE_TE_PAD 12          /* inner padding, and the cursor's margin when the text scrolls */
#define SLATE_TE_EYE 44          /* the reveal key at the right */
#define SLATE_TE_MIN_W 80
#define SLATE_TE_MAX_LEN 256
#define SLATE_TE_BLINK_MS 500
#define SLATE_TE_CURSOR_W 2
#define SLATE_TE_RING 4          /* the focus ring, accent at 12 % */
#define SLATE_TE_DOT_PITCH 14    /* a password dot every 14 px, radius 4 */
#define SLATE_TE_DOT_R 4
#define SLATE_TE_BYTES(max) ((size_t)(max) * 2 + 1)   /* a buffer for max characters and the NUL */

/* accepted codepoint: U+0020..U+007E, U+00A0..U+00FF */
bool slate_te_ok(uint32_t cp);
/* the characters of s[0..n), -1 when it is not well-formed UTF-8 of accepted codepoints only */
int slate_te_count(const char *s, size_t n);
/* the byte offset of character i (0..count) of a valid s */
size_t slate_te_offset(const char *s, size_t n, int i);
/* cp inserted at character i of buf (valid, *n bytes, NUL-terminated, room for SLATE_TE_BYTES(max)): false (buf
   unchanged) when cp is not accepted or buf already holds max characters */
bool slate_te_insert(char *buf, size_t *n, int max, int i, uint32_t cp);
/* the character before i removed: false at i <= 0 */
bool slate_te_backspace(char *buf, size_t *n, int i);
/* xs[0..count]: the x of each boundary from 0; password: k * SLATE_TE_DOT_PITCH; font NULL or unusable: 0s */
void slate_te_xs(const struct display_font_entry *font, const char *s, size_t n, bool password, int *xs);
/* the boundary nearest x (ties: the left one), 0..count */
int slate_te_nearest(const int *xs, int count, int x);
/* the scroll (>= 0) after the cursor moved to cur_x: the cursor kept within [margin, view_w - margin] of the view,
   and never more scroll than text_w + margin - view_w (at least 0) */
int slate_te_scroll(int scroll, int cur_x, int text_w, int view_w, int margin);

#endif
