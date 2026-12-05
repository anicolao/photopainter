/*
 * Streaming PNG decoder for small indexed images, using as little RAM as the
 * ESP8266 needs it to: the zlib stream is inflated through a 4 KB circular
 * dictionary, each completed row is unfiltered against the previous one,
 * mapped to panel colours and written to the stored frame.
 */
#include "png.h"
#include "epd.h"
#include <Arduino.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "vendor/miniz/miniz.h"

#define DICT_SIZE 4096   /* power of two; the largest zlib window accepted */

/* Reference colours: keep in step with hm/functions/src/targets.ts (bwr42). */
static const struct { uint8_t code, r, g, b; } PANEL[] = {
    { EPD_WHITE, 255, 255, 255 }, { EPD_BLACK, 0, 0, 0 }, { EPD_RED, 200, 0, 0 },
};

static uint8_t nearest(uint8_t r, uint8_t g, uint8_t b) {
    int best = 0;
    long bd = 1L << 30;
    for (int i = 0; i < 3; i++) {
        long dr = r - PANEL[i].r, dg = g - PANEL[i].g, db = b - PANEL[i].b;
        long d = dr * dr * 3 + dg * dg * 4 + db * db * 2;
        if (d < bd) { bd = d; best = i; }
    }
    return PANEL[best].code;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static uint8_t paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

typedef struct {
    int depth;
    size_t stride;          /* packed pixel bytes per row */
    uint8_t lut[4];
    uint8_t *cur, *prev;    /* filter byte + stride, each */
    size_t fill;            /* bytes of cur filled */
    uint32_t rows;
    uint8_t out[EPD_STRIDE];
    char *err; size_t errlen;
} rows_t;

/* A complete raw row: unfilter, map to panel codes, store. */
static bool emit_row(rows_t *r) {
    uint8_t f = r->cur[0], *cur = r->cur + 1;
    const uint8_t *prev = r->rows ? r->prev + 1 : NULL;
    for (size_t x = 0; x < r->stride; x++) {
        int a = x ? cur[x - 1] : 0, b = prev ? prev[x] : 0, c = x && prev ? prev[x - 1] : 0;
        switch (f) {
        case 0: break;
        case 1: cur[x] += a; break;
        case 2: cur[x] += b; break;
        case 3: cur[x] += (a + b) / 2; break;
        case 4: cur[x] += paeth(a, b, c); break;
        default: snprintf(r->err, r->errlen, "bad PNG filter %d", f); return false;
        }
    }
    for (int x = 0; x < EPD_STRIDE; x++) {
        uint8_t o = 0;
        for (int k = 0; k < 4; k++) {
            int px = 4 * x + k, idx;
            if (r->depth == 2) idx = (cur[px >> 2] >> (6 - 2 * (px & 3))) & 3;
            else idx = (cur[px >> 3] >> (7 - (px & 7))) & 1;
            o |= r->lut[idx] << (6 - 2 * k);
        }
        r->out[x] = o;
    }
    if (!epd_rows_write(r->out)) { snprintf(r->err, r->errlen, "can't store the frame (flash)"); return false; }
    uint8_t *t = r->prev; r->prev = r->cur; r->cur = t;
    r->fill = 0;
    r->rows++;
    if ((r->rows & 15) == 0) yield();
    return true;
}

bool png_to_frame(const uint8_t *png, size_t len, char *err, size_t errlen) {
    static const uint8_t SIG[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
#define FAIL(...) do { snprintf(err, errlen, __VA_ARGS__); goto out; } while (0)
    bool ok = false, rows_open = false;
    uint8_t *idat = NULL, *dict = NULL;
    tinfl_decompressor *inf = NULL;
    uint32_t w = 0, h = 0;
    int ctype = -1, interlace = 0, npal = 0;
    size_t idat_len = 0, in_ofs = 0, dict_ofs = 0;
    rows_t r;
    memset(&r, 0, sizeof(r));
    memset(r.lut, EPD_WHITE, sizeof(r.lut));
    r.err = err; r.errlen = errlen;

    if (len < 8 || memcmp(png, SIG, 8) != 0) FAIL("not a PNG");
    for (size_t p = 8; p + 12 <= len;) {
        uint32_t n = be32(png + p);
        const uint8_t *type = png + p + 4, *d = png + p + 8;
        if (n > len - p - 12) FAIL("truncated PNG");
        if (!memcmp(type, "IHDR", 4) && n >= 13) {
            w = be32(d); h = be32(d + 4); r.depth = d[8]; ctype = d[9]; interlace = d[12];
        } else if (!memcmp(type, "PLTE", 4)) {
            npal = n / 3;
            for (int i = 0; i < npal && i < 4; i++) r.lut[i] = nearest(d[3 * i], d[3 * i + 1], d[3 * i + 2]);
        } else if (!memcmp(type, "IDAT", 4)) {
            idat_len += n;
        } else if (!memcmp(type, "IEND", 4)) {
            break;
        }
        p += 12 + n;
    }
    if (ctype != 3) FAIL("PNG colour type %d; need an indexed (palette) image", ctype);
    if (w != EPD_WIDTH || h != EPD_HEIGHT) FAIL("image is %lux%lu; panel is %dx%d", (unsigned long)w, (unsigned long)h, EPD_WIDTH, EPD_HEIGHT);
    if (r.depth != 1 && r.depth != 2) FAIL("%d-bit PNG; this frame takes 1- or 2-bit images (chart target=bwr42)", r.depth);
    if (interlace) FAIL("interlaced PNG");
    if (!npal) FAIL("PNG has no palette");

    /* join the IDAT chunks (a chart is a few KB) */
    idat = (uint8_t *)malloc(idat_len ? idat_len : 1);
    if (!idat) FAIL("out of memory (%u bytes compressed)", (unsigned)idat_len);
    idat_len = 0;
    for (size_t p = 8; p + 12 <= len;) {
        uint32_t n = be32(png + p);
        if (!memcmp(png + p + 4, "IDAT", 4)) { memcpy(idat + idat_len, png + p + 8, n); idat_len += n; }
        if (!memcmp(png + p + 4, "IEND", 4)) break;
        p += 12 + n;
    }
    if (idat_len < 2) FAIL("PNG has no image data");
    if ((256u << (idat[0] >> 4)) > DICT_SIZE)   /* zlib CINFO: window = 2^(CINFO+8) */
        FAIL("PNG compressed with a %u KB window; this frame needs %u KB or less (chart target=bwr42)",
             (256u << (idat[0] >> 4)) / 1024, DICT_SIZE / 1024);

    r.stride = (w * r.depth + 7) / 8;
    r.cur = (uint8_t *)malloc(r.stride + 1);
    r.prev = (uint8_t *)malloc(r.stride + 1);
    dict = (uint8_t *)malloc(DICT_SIZE);
    inf = (tinfl_decompressor *)malloc(sizeof(tinfl_decompressor));
    if (!r.cur || !r.prev || !dict || !inf) FAIL("out of memory (free heap %u)", ESP.getFreeHeap());
    if (!epd_rows_begin()) FAIL("can't store the frame (flash)");
    rows_open = true;
    tinfl_init(inf);
    for (;;) {
        size_t in_bytes = idat_len - in_ofs, out_bytes = DICT_SIZE - dict_ofs;
        tinfl_status st = tinfl_decompress(inf, idat + in_ofs, &in_bytes, dict, dict + dict_ofs, &out_bytes,
                                           TINFL_FLAG_PARSE_ZLIB_HEADER);
        in_ofs += in_bytes;
        for (size_t i = 0; i < out_bytes; i++) {
            if (r.rows >= h) FAIL("PNG has more data than %lu rows", (unsigned long)h);
            r.cur[r.fill++] = dict[dict_ofs + i];
            if (r.fill == r.stride + 1 && !emit_row(&r)) goto out;
        }
        dict_ofs = (dict_ofs + out_bytes) & (DICT_SIZE - 1);
        if (st == TINFL_STATUS_DONE) break;
        if (st != TINFL_STATUS_HAS_MORE_OUTPUT) FAIL("PNG data corrupt (inflate %d)", st);
    }
    if (r.rows != h) FAIL("PNG ends after %lu of %lu rows", (unsigned long)r.rows, (unsigned long)h);
    ok = true;
out:
    if (rows_open && !epd_rows_end(ok) && ok) {
        snprintf(err, errlen, "can't store the frame (flash)");
        ok = false;
    }
    free(inf);
    free(dict);
    free(r.cur);
    free(r.prev);
    free(idat);
    return ok;
#undef FAIL
}
