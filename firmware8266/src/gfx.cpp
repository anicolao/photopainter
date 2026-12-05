#include "gfx.h"
#include <stdlib.h>
#include <string.h>
#include "vendor/qrcodegen.h"
#include "font_sans14.h"
#include "font_bold18.h"
#include "font_bold26.h"
#include "font_mono18.h"

void gfx_rect(int x, int y, int w, int h, epd_color_t c) {
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++)
            epd_set_pixel(i, j, c);
}

static font_glyph_t glyph(const font_t *f, char ch) {
    unsigned char u = (unsigned char)ch;
    if (u < 32 || u > 126) u = '?';
    font_glyph_t g;
    memcpy_P(&g, &f->glyphs[u - 32], sizeof(g));
    return g;
}

int gfx_text_width(const font_t *f, const char *s) {
    int w = 0;
    for (; *s; s++) w += glyph(f, *s).advance;
    return w;
}

int gfx_text(const font_t *f, int x, int y, const char *s, epd_color_t c) {
    for (; *s; s++) {
        font_glyph_t g = glyph(f, *s);
        int stride = (g.width + 7) / 8;
        const uint8_t *b = f->bitmap + g.offset;
        for (int row = 0; row < f->height; row++)
            for (int col = 0; col < g.width; col++)
                if (pgm_read_byte(b + row * stride + col / 8) & (0x80 >> (col % 8)))
                    epd_set_pixel(x + col, y + row, c);
        x += g.advance;
    }
    return x;
}

int gfx_text_wrapped(const font_t *f, int x, int y, int w, const char *s, epd_color_t c) {
    char line[128];
    while (*s) {
        /* take as many words as fit */
        int len = 0, last_break = -1, width = 0;
        while (s[len] && s[len] != '\n') {
            width += glyph(f, s[len]).advance;
            if (width > w && len > 0) break;
            if (s[len] == ' ') last_break = len;
            len++;
            if (len >= (int)sizeof(line) - 1) break;
        }
        int take = len;
        if (s[len] && s[len] != '\n' && last_break > 0) take = last_break;
        memcpy(line, s, take);
        line[take] = 0;
        gfx_text(f, x, y, line, c);
        y += f->height;
        s += take;
        while (*s == ' ' || *s == '\n') s++;
    }
    return y;
}

int gfx_qr(int x, int y, int max_side, const char *text) {
    const size_t len = qrcodegen_BUFFER_LEN_FOR_VERSION(8);
    uint8_t *qr = (uint8_t *)malloc(2 * len), *tmp = qr + len;
    if (!qr) return -1;
    if (!qrcodegen_encodeText(text, tmp, qr, qrcodegen_Ecc_MEDIUM, 1, 8, qrcodegen_Mask_AUTO, true)) { free(qr); return -1; }
    int n = qrcodegen_getSize(qr);
    int scale = max_side / (n + 8);
    if (scale < 1) scale = 1;
    int side = (n + 8) * scale;
    gfx_rect(x, y, side, side, EPD_WHITE);
    for (int j = 0; j < n; j++)
        for (int i = 0; i < n; i++)
            if (qrcodegen_getModule(qr, i, j))
                gfx_rect(x + (i + 4) * scale, y + (j + 4) * scale, scale, scale, EPD_BLACK);
    free(qr);
    return side;
}
