/* textedit.c - the text of a TextField (textedit.h). */
#include "slate_config.h"
#include "textedit.h"

#include <stdlib.h>
#include <string.h>

#include "display_text.h"

#if SLATE_HAS_CONTROLS

bool slate_te_ok(uint32_t cp)
{
    return (cp >= 0x20 && cp <= 0x7E) || (cp >= 0xA0 && cp <= 0xFF);
}

int slate_te_count(const char *s, size_t n)
{
    const char *p = s, *end = s + n;
    int count = 0;
    while (p < end) {
        if (!slate_te_ok(display_text_utf8(&p, end))) {   /* U+FFFD of a bad sequence too */
            return -1;
        }
        count++;
    }
    return count;
}

size_t slate_te_offset(const char *s, size_t n, int i)
{
    const char *p = s, *end = s + n;
    for (; i > 0 && p < end; i--) {
        display_text_utf8(&p, end);
    }
    return (size_t)(p - s);
}

bool slate_te_insert(char *buf, size_t *n, int max, int i, uint32_t cp)
{
    int count = slate_te_count(buf, *n);
    if (!slate_te_ok(cp) || count < 0 || count >= max) {
        return false;
    }
    i = i < 0 ? 0 : i > count ? count : i;
    size_t at = slate_te_offset(buf, *n, i), len = cp < 0x80 ? 1 : 2;
    memmove(buf + at + len, buf + at, *n - at + 1);   /* with the NUL */
    if (len == 1) {
        buf[at] = (char)cp;
    } else {
        buf[at] = (char)(0xC0 | (cp >> 6));
        buf[at + 1] = (char)(0x80 | (cp & 0x3F));
    }
    *n += len;
    return true;
}

bool slate_te_backspace(char *buf, size_t *n, int i)
{
    int count = slate_te_count(buf, *n);
    if (count < 0) {
        return false;
    }
    if (i > count) {
        i = count;
    }
    if (i <= 0) {
        return false;
    }
    size_t from = slate_te_offset(buf, *n, i - 1), to = slate_te_offset(buf, *n, i);
    memmove(buf + from, buf + to, *n - to + 1);   /* with the NUL */
    *n -= to - from;
    return true;
}

void slate_te_xs(const struct display_font_entry *font, const char *s, size_t n, bool password, int *xs)
{
    display_text_font_t f = { 0 };
    bool usable = !password && display_text_font_entry(&f, font);
    const char *p = s, *end = s + n;
    int k = 0, x = 0;
    xs[0] = 0;
    while (p < end) {
        uint32_t cp = display_text_utf8(&p, end);
        if (password) {
            x += SLATE_TE_DOT_PITCH;
        } else if (usable) {
            x += display_text_advance(&f, display_text_glyph(&f, cp));
        }
        xs[++k] = x;
    }
}

int slate_te_nearest(const int *xs, int count, int x)
{
    int best = 0;
    long bd = labs((long)xs[0] - x);
    for (int k = 1; k <= count; k++) {
        long d = labs((long)xs[k] - x);
        if (d < bd) {   /* strictly nearer: a tie keeps the left one */
            best = k;
            bd = d;
        }
    }
    return best;
}

int slate_te_scroll(int scroll, int cur_x, int text_w, int view_w, int margin)
{
    if (cur_x - scroll > view_w - margin) {
        scroll = cur_x - (view_w - margin);
    }
    if (cur_x - scroll < margin) {
        scroll = cur_x - margin;
    }
    int most = text_w + margin - view_w;
    if (scroll > most) {
        scroll = most;
    }
    return scroll < 0 ? 0 : scroll;
}

#endif
