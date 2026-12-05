#pragma once
#include <stdint.h>

/* where generated font tables live (the ESP8266 build puts them in flash) */
#ifndef FONT_DATA
#define FONT_DATA
#endif

typedef struct {
    uint32_t offset;   /* into bitmap */
    uint8_t  width;    /* bitmap width in pixels (rows are (width+7)/8 bytes) */
    uint8_t  advance;  /* cursor advance */
} font_glyph_t;

typedef struct {
    uint8_t height;            /* line height */
    uint8_t ascent;
    const font_glyph_t *glyphs; /* ASCII 32..126 */
    const uint8_t *bitmap;
} font_t;
