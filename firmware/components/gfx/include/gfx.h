#pragma once
#include "epd.h"
#include "font.h"

extern const font_t font_sans20, font_bold28, font_bold40, font_mono28;

void gfx_rect(int x, int y, int w, int h, epd_color_t c);
/* Draws text with top-left at (x,y); returns x after the last glyph. */
int  gfx_text(const font_t *f, int x, int y, const char *s, epd_color_t c);
int  gfx_text_width(const font_t *f, const char *s);
/* Word-wrap text into a box of the given width; returns y after last line. */
int  gfx_text_wrapped(const font_t *f, int x, int y, int w, const char *s, epd_color_t c);
/* Render a QR code for text with its top-left at (x,y), modules of `scale`
 * pixels, plus a 4-module quiet zone. Returns the total side length, or -1. */
int  gfx_qr(int x, int y, int max_side, const char *text);
