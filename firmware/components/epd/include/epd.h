/*
 * Driver for the 7.3" 800x480 Spectra 6 panel (GDEP073E01) on the
 * Waveshare ESP32-S3-PhotoPainter. Pin assignment and init sequence come
 * from Waveshare's reference BSP (port_bsp/display_bsp.cpp).
 *
 * The framebuffer is 4 bits per pixel, two pixels per byte, high nibble =
 * left pixel, in logical (as-viewed) orientation. epd_refresh() applies the
 * panel mounting rotation when it sends the frame.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#define EPD_WIDTH  800
#define EPD_HEIGHT 480

/* Native Spectra 6 color indices. */
typedef enum {
    EPD_BLACK  = 0,
    EPD_WHITE  = 1,
    EPD_YELLOW = 2,
    EPD_RED    = 3,
    EPD_BLUE   = 5,
    EPD_GREEN  = 6,
} epd_color_t;

esp_err_t epd_init(void);
uint8_t  *epd_framebuffer(void);           /* EPD_WIDTH*EPD_HEIGHT/2 bytes */
void      epd_fill(epd_color_t c);
void      epd_set_pixel(int x, int y, epd_color_t c);
/* Send framebuffer and run a full refresh (~20 s). Blocks. */
esp_err_t epd_refresh(void);
/* Put the controller into deep sleep (needs epd_init() to wake). */
void      epd_sleep(void);
