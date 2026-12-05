#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* Decode an indexed (palette) PNG of exactly EPD_WIDTH x EPD_HEIGHT, bit
 * depth 1 or 2, row by row into the stored frame (epd_rows_*), mapping each
 * palette entry to the nearest panel colour. The zlib stream must use a
 * window of at most 4 KB (the chart function's bwr42 target uses 512 bytes);
 * the usual 32 KB window doesn't fit this board's RAM, and the error says so. */
bool png_to_frame(const uint8_t *png, size_t len, char *err, size_t errlen);
