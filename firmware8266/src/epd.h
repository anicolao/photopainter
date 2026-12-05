/*
 * 4.2" 400x300 black/white/red e-paper on Waveshare's e-Paper ESP8266 Driver
 * Board. Two controllers have shipped on this panel: the original Waveshare
 * 4.2" (B) has a UC8176 (IL0398), the V2 (Good Display GDEY042Z98) an
 * SSD1683. They differ in commands and in the BUSY pin's polarity, which is
 * how the driver tells them apart after a reset.
 *
 * A whole frame (30 KB at 2 bits per pixel) doesn't fit in the ESP8266's free
 * RAM next to Wi-Fi and TLS, so the framebuffer is a file on flash: screens
 * are drawn into it 50 rows at a time (epd_render), the PNG decoder streams
 * rows into it (epd_rows_*), and epd_show() reads it back twice, once for the
 * black plane and once for the red one.
 *
 * Pixels: 2 bits each, 4 per byte, leftmost in the top bits (a 2-bit PNG
 * row's layout); 100 bytes per row.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <functional>

#define EPD_WIDTH  400
#define EPD_HEIGHT 300
#define EPD_STRIDE (EPD_WIDTH / 4)

typedef enum { EPD_WHITE = 0, EPD_BLACK = 1, EPD_RED = 2 } epd_color_t;

/* Run draw() once per band; it draws the whole screen with epd_fill /
 * epd_set_pixel (and gfx_*), and only the current band is kept. */
bool epd_render(const std::function<void()> &draw);
void epd_fill(epd_color_t c);
void epd_set_pixel(int x, int y, epd_color_t c);

/* Stream a frame of EPD_HEIGHT rows of EPD_STRIDE bytes; on success the
 * previous frame is replaced, otherwise kept. */
bool epd_rows_begin(void);
bool epd_rows_write(const uint8_t *row);
bool epd_rows_end(bool commit);

/* Reset, send the stored frame, run a full refresh (~15-20 s) and put the
 * controller to sleep. Returns false on a BUSY timeout or missing frame. */
bool epd_show(void);
/* "UC8176" or "SSD1683" once detected, else "". */
const char *epd_controller(void);
