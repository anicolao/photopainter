#pragma once
#include <stdint.h>
#include <pgmspace.h>

/* generated font tables live in flash; read them with pgm_read_* / memcpy_P */
#define FONT_DATA PROGMEM

typedef struct {
    uint32_t offset;   /* into bitmap */
    uint8_t  width;    /* bitmap width in pixels (rows are (width+7)/8 bytes) */
    uint8_t  advance;  /* cursor advance */
} font_glyph_t;

typedef struct {
    uint8_t height;            /* line height */
    uint8_t ascent;
    const font_glyph_t *glyphs; /* ASCII 32..126, in flash */
    const uint8_t *bitmap;      /* in flash */
} font_t;
