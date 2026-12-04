#include "gfx.h"
#include <string.h>
#include "qrcode.h"
#include "font_sans20.h"
#include "font_bold28.h"
#include "font_bold40.h"
#include "font_mono28.h"

void gfx_rect(int x, int y, int w, int h, epd_color_t c) {
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++)
            epd_set_pixel(i, j, c);
}

static const font_glyph_t *glyph(const font_t *f, char ch) {
    unsigned char u = (unsigned char)ch;
    if (u < 32 || u > 126) u = '?';
    return &f->glyphs[u - 32];
}

int gfx_text_width(const font_t *f, const char *s) {
    int w = 0;
    for (; *s; s++) w += glyph(f, *s)->advance;
    return w;
}

int gfx_text(const font_t *f, int x, int y, const char *s, epd_color_t c) {
    for (; *s; s++) {
        const font_glyph_t *g = glyph(f, *s);
        int stride = (g->width + 7) / 8;
        const uint8_t *b = f->bitmap + g->offset;
        for (int row = 0; row < f->height; row++)
            for (int col = 0; col < g->width; col++)
                if (b[row * stride + col / 8] & (0x80 >> (col % 8)))
                    epd_set_pixel(x + col, y + row, c);
        x += g->advance;
    }
    return x;
}

int gfx_text_wrapped(const font_t *f, int x, int y, int w, const char *s, epd_color_t c) {
    char line[128];
    while (*s) {
        /* take as many words as fit */
        int len = 0, last_break = -1, width = 0;
        while (s[len] && s[len] != '\n') {
            width += glyph(f, s[len])->advance;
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

/* esp_qrcode_generate() calls back without a context pointer */
static int s_qr_x, s_qr_y, s_qr_max, s_qr_side;

static void qr_draw(esp_qrcode_handle_t qr) {
    int n = esp_qrcode_get_size(qr);
    int scale = s_qr_max / (n + 8);
    if (scale < 1) scale = 1;
    s_qr_side = (n + 8) * scale;
    gfx_rect(s_qr_x, s_qr_y, s_qr_side, s_qr_side, EPD_WHITE);
    for (int j = 0; j < n; j++)
        for (int i = 0; i < n; i++)
            if (esp_qrcode_get_module(qr, i, j))
                gfx_rect(s_qr_x + (i + 4) * scale, s_qr_y + (j + 4) * scale, scale, scale, EPD_BLACK);
}

int gfx_qr(int x, int y, int max_side, const char *text) {
    esp_qrcode_config_t cfg = {
        .display_func = qr_draw, .max_qrcode_version = 10, .qrcode_ecc_level = ESP_QRCODE_ECC_MED,
    };
    s_qr_x = x; s_qr_y = y; s_qr_max = max_side; s_qr_side = -1;
    esp_qrcode_generate(&cfg, text);
    return s_qr_side;
}
