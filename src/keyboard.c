/* keyboard.c - the on-screen keyboard's pure rules (keyboard.h). */
#include "slate_config.h"
#include "keyboard.h"

#include <math.h>
#include <string.h>

#include "textedit.h"

#if SLATE_HAS_CONTROLS

#define CH(c) { SLATE_KEY_CHAR, 2, 0, (c), NULL }
#define KEY(kind, u) { (kind), (u), 0, 0, NULL }
#define PAGE(to, u, label) { SLATE_KEY_PAGE, (u), (to), 0, (label) }

static const slate_key_t LETTERS[] = {
    CH('q'), CH('w'), CH('e'), CH('r'), CH('t'), CH('y'), CH('u'), CH('i'), CH('o'), CH('p'),
    CH('a'), CH('s'), CH('d'), CH('f'), CH('g'), CH('h'), CH('j'), CH('k'), CH('l'),
    KEY(SLATE_KEY_SHIFT, 3), CH('z'), CH('x'), CH('c'), CH('v'), CH('b'), CH('n'), CH('m'), KEY(SLATE_KEY_BACK, 3),
    PAGE(SLATE_KB_NUMBERS, 3, "?123"), CH(','), KEY(SLATE_KEY_SPACE, 10), CH('.'),
    KEY(SLATE_KEY_ENTER, 3),
};
static const int LETTERS_ROWS[SLATE_KB_ROWS] = { 10, 9, 9, 5 };

static const slate_key_t NUMBERS[] = {
    CH('1'), CH('2'), CH('3'), CH('4'), CH('5'), CH('6'), CH('7'), CH('8'), CH('9'), CH('0'),
    CH('-'), CH('/'), CH(':'), CH(';'), CH('('), CH(')'), CH('$'), CH('&'), CH('@'), CH('"'),
    PAGE(SLATE_KB_SYMBOLS, 3, "#+="), CH('.'), CH(','), CH('?'), CH('!'), CH('\''), KEY(SLATE_KEY_BACK, 3),
    PAGE(SLATE_KB_LETTERS, 4, "ABC"), KEY(SLATE_KEY_SPACE, 12), KEY(SLATE_KEY_ENTER, 4),
};

static const slate_key_t SYMBOLS[] = {
    CH('['), CH(']'), CH('{'), CH('}'), CH('#'), CH('%'), CH('^'), CH('*'), CH('+'), CH('='),
    CH('_'), CH('\\'), CH('|'), CH('~'), CH('<'), CH('>'), CH('`'), CH(0xA3), CH(0xA5), CH(0xA7),
    PAGE(SLATE_KB_NUMBERS, 3, "123"), CH('.'), CH(','), CH('?'), CH('!'), CH('\''), KEY(SLATE_KEY_BACK, 3),
    PAGE(SLATE_KB_LETTERS, 4, "ABC"), KEY(SLATE_KEY_SPACE, 12), KEY(SLATE_KEY_ENTER, 4),
};
static const int OTHER_ROWS[SLATE_KB_ROWS] = { 10, 10, 7, 3 };

int slate_kb_page(int p, const slate_key_t **keys, int rows[SLATE_KB_ROWS])
{
    const int *r;
    int n;
    switch (p) {
    case SLATE_KB_LETTERS: *keys = LETTERS; r = LETTERS_ROWS; n = (int)(sizeof LETTERS / sizeof LETTERS[0]); break;
    case SLATE_KB_NUMBERS: *keys = NUMBERS; r = OTHER_ROWS; n = (int)(sizeof NUMBERS / sizeof NUMBERS[0]); break;
    case SLATE_KB_SYMBOLS: *keys = SYMBOLS; r = OTHER_ROWS; n = (int)(sizeof SYMBOLS / sizeof SYMBOLS[0]); break;
    default:
        *keys = LETTERS;
        memset(rows, 0, sizeof(int) * SLATE_KB_ROWS);
        return 0;
    }
    memcpy(rows, r, sizeof(int) * SLATE_KB_ROWS);
    return n;
}

uint32_t slate_kb_upper(uint32_t cp)
{
    if ((cp >= 'a' && cp <= 'z') || (cp >= 0xE0 && cp <= 0xFE && cp != 0xF7)) {
        return cp - 0x20;
    }
    return cp;
}

int slate_kb_accents(uint32_t cp, uint32_t out[SLATE_KB_ACCENTS_MAX])
{
    static const struct { char base; uint8_t n; uint8_t v[SLATE_KB_ACCENTS_MAX]; } TABLE[] = {
        { 'a', 7, { 0xE0, 0xE1, 0xE2, 0xE4, 0xE3, 0xE5, 0xE6 } },
        { 'e', 4, { 0xE8, 0xE9, 0xEA, 0xEB } },
        { 'i', 4, { 0xEC, 0xED, 0xEE, 0xEF } },
        { 'o', 6, { 0xF2, 0xF3, 0xF4, 0xF6, 0xF5, 0xF8 } },
        { 'u', 4, { 0xF9, 0xFA, 0xFB, 0xFC } },
        { 'y', 2, { 0xFD, 0xFF } },
        { 'c', 1, { 0xE7 } },
        { 'n', 1, { 0xF1 } },
        { 's', 1, { 0xDF } },
    };
    bool upper = cp >= 'A' && cp <= 'Z';
    uint32_t lower = upper ? cp + 0x20 : cp;
    for (size_t t = 0; t < sizeof TABLE / sizeof TABLE[0]; t++) {
        if ((uint32_t)(unsigned char)TABLE[t].base != lower) {
            continue;
        }
        int n = 0;
        for (int i = 0; i < TABLE[t].n; i++) {
            uint32_t v = TABLE[t].v[i];
            if (upper) {
                uint32_t u = slate_kb_upper(v);
                if (u == v) {
                    continue;   /* no uppercase in Latin-1 (ß, ÿ) */
                }
                v = u;
            }
            out[n++] = v;
        }
        return n;
    }
    return 0;
}

static slate_ctl_box_t box(int x, int y, int w, int h)
{
    slate_ctl_box_t b = { (int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h };
    return b;
}

/* a key of k half units for unit u */
static double key_w(int k, double u, int gap)
{
    return k * u / 2 + (k / 2.0 - 1) * gap;
}

/* the cnt keys of a row from keys[from], unit u, centred on cx at y; positions rounded at the end */
static void lay_row(const slate_key_t *keys, int from, int cnt, int row, double u, int gap, double cx, int y,
                    int key_h, slate_kb_layout_t *out)
{
    double total = (cnt - 1) * (double)gap;
    for (int i = from; i < from + cnt; i++) {
        total += key_w(keys[i].units, u, gap);
    }
    double left = cx - total / 2;
    for (int i = from; i < from + cnt; i++) {
        double right = left + key_w(keys[i].units, u, gap);
        long x0 = lround(left), x1 = lround(right);
        out->key[i] = box((int)x0, y, (int)(x1 - x0), key_h);
        out->row_of[i] = row;
        left = right + gap;
    }
}

void slate_kb_layout_rect(int sw, int sh, int key_h, int gap, int page, slate_kb_layout_t *out)
{
    memset(out, 0, sizeof *out);
    const slate_key_t *keys;
    int rows[SLATE_KB_ROWS];
    int H = 4 * key_h + 5 * gap;
    out->n = slate_kb_page(page, &keys, rows);
    out->panel = box(0, sh - H, sw, H);
    out->key_h = key_h;
    out->gap = gap;
    double u = (sw - 11.0 * gap) / 10;
    for (int r = 0, from = 0; r < SLATE_KB_ROWS; from += rows[r], r++) {
        lay_row(keys, from, rows[r], r, u, gap, sw / 2.0, sh - H + gap + r * (key_h + gap), key_h, out);
    }
}

double slate_kb_chord(int sw, int sh, double y)
{
    double r = (sw < sh ? sw : sh) / 2.0, dy = y - sh / 2.0;
    if (!(fabs(dy) < r)) {
        return 0;
    }
    return 2 * sqrt(r * r - dy * dy);
}

/* Round: the unit of a row whose top is y (its room, minus 8 px each side, filled exactly) */
static double round_unit(int sw, int sh, int y, int key_h, int gap, int units)
{
    double room = fmin(slate_kb_chord(sw, sh, y), slate_kb_chord(sw, sh, y + key_h)) - 2 * SLATE_KB_ROUND_SIDE;
    double half = units / 2.0;
    return (room - (half - 1) * gap) / half;
}

static int row_units(const slate_key_t *keys, int from, int cnt)
{
    int u = 0;
    for (int i = from; i < from + cnt; i++) {
        u += keys[i].units;
    }
    return u;
}

/* the narrowest key over the three pages with the band's top at t */
static double round_narrowest(int sw, int sh, int t, int key_h, int gap)
{
    double narrow = INFINITY;
    for (int p = SLATE_KB_LETTERS; p <= SLATE_KB_SYMBOLS; p++) {
        const slate_key_t *keys;
        int rows[SLATE_KB_ROWS];
        slate_kb_page(p, &keys, rows);
        for (int r = 0, from = 0; r < SLATE_KB_ROWS; from += rows[r], r++) {
            double u = round_unit(sw, sh, t + r * (key_h + gap), key_h, gap, row_units(keys, from, rows[r]));
            for (int i = from; i < from + rows[r]; i++) {
                narrow = fmin(narrow, key_w(keys[i].units, u, gap));
            }
        }
    }
    return narrow;
}

void slate_kb_layout_round(int sw, int sh, int key_h, int gap, int page, slate_kb_layout_t *out)
{
    memset(out, 0, sizeof *out);
    const slate_key_t *keys;
    int rows[SLATE_KB_ROWS];
    out->n = slate_kb_page(page, &keys, rows);
    out->panel = box(0, 0, sw, sh);
    out->gap = gap;

    int y0 = sh * SLATE_KB_ROUND_TOP_PCT / 100;
    int fw = (int)floor(slate_kb_chord(sw, sh, y0)) - 2 * SLATE_KB_ROUND_SIDE;
    fw = fw < 0 ? 0 : fw;
    out->field = box((sw - fw) / 2, y0, fw, SLATE_TE_H);
    out->close = box(out->field.x + fw - SLATE_TE_EYE, y0 + (SLATE_TE_H - SLATE_TE_EYE) / 2, SLATE_TE_EYE,
                     SLATE_TE_EYE);

    int first = y0 + SLATE_TE_H + gap;
    int most = (sh - first - SLATE_KB_ROUND_SIDE - 3 * gap) / 4;
    key_h = key_h < most ? key_h : most;
    key_h = key_h < 1 ? 1 : key_h;
    out->key_h = key_h;

    int last = sh - SLATE_KB_ROUND_SIDE - (4 * key_h + 3 * gap);
    int best_t = first;
    double best = round_narrowest(sw, sh, first, key_h, gap);
    for (int t = first + 1; t <= last; t++) {
        double w = round_narrowest(sw, sh, t, key_h, gap);
        if (w > best) {   /* ties: the higher band stays */
            best = w;
            best_t = t;
        }
    }

    for (int r = 0, from = 0; r < SLATE_KB_ROWS; from += rows[r], r++) {
        int y = best_t + r * (key_h + gap);
        double u = round_unit(sw, sh, y, key_h, gap, row_units(keys, from, rows[r]));
        lay_row(keys, from, rows[r], r, u, gap, sw / 2.0, y, key_h, out);
    }
}

int slate_kb_hit(const slate_kb_layout_t *l, int x, int y)
{
    /* gap / 2 before a key, the rest after it: an odd gap leaves no pixel to nobody */
    int before = l->gap / 2, after = l->gap - l->gap / 2;
    for (int i = 0; i < l->n; i++) {
        const slate_ctl_box_t *k = &l->key[i];
        if (x >= k->x - before && x < k->x + k->w + after && y >= k->y - before && y < k->y + k->h + after) {
            return i;
        }
    }
    return -1;
}

slate_ctl_box_t slate_kb_popup(const slate_kb_layout_t *l, int k, int n, int sw)
{
    if (k < 0 || k >= l->n || n <= 0) {
        return box(0, 0, 0, 0);
    }
    const slate_ctl_box_t *key = &l->key[k];
    int w = n * key->w + (n - 1) * l->gap;
    int x = key->x + (key->w - w) / 2;
    if (x + w > sw - 8) {
        x = sw - 8 - w;
    }
    if (x < 8) {
        x = 8;   /* wider than the screen: the left edge wins */
    }
    int y = key->y - l->gap - l->key_h;
    if (y < 0) {
        y = key->y + key->h + l->gap;
    }
    return box(x, y, w, l->key_h);
}

int slate_kb_popup_hit(slate_ctl_box_t pop, int n, int x, int y, int key_h)
{
    if (n <= 0 || pop.w <= 0 || x < pop.x || x >= pop.x + pop.w || y < pop.y - key_h
        || y >= pop.y + pop.h + key_h) {
        return -1;
    }
    return (x - pop.x) * n / pop.w;
}

#endif
