/*
 * Minimal PNG decoder for indexed-colour images, straight into the panel
 * framebuffer. Inflate uses the miniz copy in ROM.
 *
 * Supported: colour type 3 (palette), bit depth 1/2/4/8, no interlace, size
 * exactly EPD_WIDTH x EPD_HEIGHT. Each palette entry maps to the nearest panel
 * colour once, so images rendered for this panel (palette RGB = the panel's
 * reference colours, as the hm chart function produces) map exactly, and
 * anything else gets nearest-colour without dithering.
 */
#include "app.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "miniz.h"
#include "esp_heap_caps.h"
#include "epd.h"

/* Reference colours: keep in step with hm/functions/src/targets.ts (spectra6,
 * acep565) and functions/src/dither.ts. */
static const struct { uint8_t code, r, g, b; } PANEL[] = {
    { EPD_BLACK, 0, 0, 0 },      { EPD_WHITE, 255, 255, 255 }, { EPD_YELLOW, 255, 230, 0 },
    { EPD_RED, 200, 0, 0 },      { EPD_BLUE, 0, 40, 200 },     { EPD_GREEN, 0, 140, 40 },
#if CONFIG_PP_BOARD_XIAO_5IN65F
    { EPD_ORANGE, 230, 120, 0 },
#endif
};

static uint8_t nearest(uint8_t r, uint8_t g, uint8_t b) {
    int best = 0, bd = 1 << 30;
    for (int i = 0; i < (int)(sizeof(PANEL) / sizeof(PANEL[0])); i++) {
        int dr = r - PANEL[i].r, dg = g - PANEL[i].g, db = b - PANEL[i].b;
        int d = dr * dr * 3 + dg * dg * 4 + db * db * 2;
        if (d < bd) { bd = d; best = i; }
    }
    return PANEL[best].code;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static uint8_t paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

bool png_to_framebuffer(const uint8_t *png, size_t len, char *err, size_t errlen) {
    static const uint8_t SIG[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
#define FAIL(...) do { snprintf(err, errlen, __VA_ARGS__); goto out; } while (0)
    bool ok = false;
    uint8_t *idat = NULL, *raw = NULL;
    tinfl_decompressor *inf = NULL;
    uint32_t w = 0, h = 0;
    int depth = 0, ctype = -1, interlace = 0, npal = 0;
    uint8_t lut[256];
    memset(lut, EPD_WHITE, sizeof(lut));
    size_t idat_len = 0;

    if (len < 8 || memcmp(png, SIG, 8) != 0) FAIL("not a PNG");
    idat = heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!idat) FAIL("out of memory");
    for (size_t p = 8; p + 12 <= len;) {
        uint32_t n = be32(png + p);
        const uint8_t *type = png + p + 4, *d = png + p + 8;
        if (n > len - p - 12) FAIL("truncated PNG");
        if (!memcmp(type, "IHDR", 4) && n >= 13) {
            w = be32(d); h = be32(d + 4); depth = d[8]; ctype = d[9]; interlace = d[12];
        } else if (!memcmp(type, "PLTE", 4)) {
            npal = n / 3;
            for (int i = 0; i < npal && i < 256; i++) lut[i] = nearest(d[3 * i], d[3 * i + 1], d[3 * i + 2]);
        } else if (!memcmp(type, "IDAT", 4)) {
            memcpy(idat + idat_len, d, n);
            idat_len += n;
        } else if (!memcmp(type, "IEND", 4)) {
            break;
        }
        p += 12 + n;
    }
    if (ctype != 3) FAIL("PNG colour type %d; need an indexed (palette) image", ctype);
    if (depth != 1 && depth != 2 && depth != 4 && depth != 8) FAIL("PNG bit depth %d", depth);
    if (interlace) FAIL("interlaced PNG");
    if (!npal) FAIL("PNG has no palette");
    if (w != EPD_WIDTH || h != EPD_HEIGHT) FAIL("image is %lux%lu; panel is %dx%d", (unsigned long)w, (unsigned long)h, EPD_WIDTH, EPD_HEIGHT);

    size_t stride = (w * depth + 7) / 8, raw_len = h * (stride + 1);
    raw = heap_caps_malloc(raw_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    inf = malloc(sizeof(tinfl_decompressor));
    if (!raw || !inf) FAIL("out of memory");
    tinfl_init(inf);
    size_t in_len = idat_len, out_len = raw_len;
    tinfl_status st = tinfl_decompress(inf, idat, &in_len, raw, raw, &out_len,
                                       TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    if (st != TINFL_STATUS_DONE || out_len != raw_len) FAIL("PNG data corrupt (inflate %d, %u/%u bytes)", st, (unsigned)out_len, (unsigned)raw_len);

    /* undo row filters in place; bytes-per-pixel is 1 for indexed images */
    for (uint32_t y = 0; y < h; y++) {
        uint8_t *row = raw + y * (stride + 1), f = row[0], *cur = row + 1;
        const uint8_t *prev = y ? raw + (y - 1) * (stride + 1) + 1 : NULL;
        for (size_t x = 0; x < stride; x++) {
            int a = x ? cur[x - 1] : 0, b = prev ? prev[x] : 0, c = x && prev ? prev[x - 1] : 0;
            switch (f) {
            case 0: break;
            case 1: cur[x] += a; break;
            case 2: cur[x] += b; break;
            case 3: cur[x] += (a + b) / 2; break;
            case 4: cur[x] += paeth(a, b, c); break;
            default: FAIL("bad PNG filter %d", f);
            }
        }
    }

    if (!epd_framebuffer()) FAIL("no framebuffer");   /* allocates it if nothing has drawn yet */
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *cur = raw + y * (stride + 1) + 1;
        for (uint32_t x = 0; x < w; x++) {
            int bit = x * depth, idx = (cur[bit >> 3] >> (8 - depth - (bit & 7))) & ((1 << depth) - 1);
            epd_set_pixel(x, y, idx < npal ? lut[idx] : EPD_WHITE);
        }
    }
    ok = true;
out:
    free(inf);
    heap_caps_free(raw);
    heap_caps_free(idat);
    return ok;
#undef FAIL
}
