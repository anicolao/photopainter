#include "epd.h"
#include <Arduino.h>
#include <SPI.h>
#include <string.h>
#include <LittleFS.h>

/* Waveshare e-Paper ESP8266 Driver Board wiring (its Loader_esp8266 epd.h) */
#define PIN_BUSY 5
#define PIN_RST  2
#define PIN_DC   4
#define PIN_CS   15   /* SCK 14, DIN 13: hardware SPI */

#define FB_FILE  "/fb.bin"
#define FB_TMP   "/fb.tmp"
#define BAND_ROWS 50

enum { CTRL_UNKNOWN, CTRL_UC8176, CTRL_SSD1683 };
static int s_ctrl = CTRL_UNKNOWN;
static uint32_t s_busy_ms;

/* the band being drawn by epd_render() */
static uint8_t *s_band;
static int s_band_y0;

void epd_fill(epd_color_t c) {
    if (s_band) memset(s_band, c * 0x55, BAND_ROWS * EPD_STRIDE);
}

void epd_set_pixel(int x, int y, epd_color_t c) {
    y -= s_band_y0;
    if (!s_band || x < 0 || y < 0 || x >= EPD_WIDTH || y >= BAND_ROWS) return;
    uint8_t *p = s_band + y * EPD_STRIDE + (x >> 2);
    int sh = 6 - 2 * (x & 3);
    *p = (*p & ~(3 << sh)) | (c << sh);
}

static File s_rows;
static int s_rows_written;

bool epd_rows_begin(void) {
    s_rows = LittleFS.open(FB_TMP, "w");
    s_rows_written = 0;
    return (bool)s_rows;
}

bool epd_rows_write(const uint8_t *row) {
    if (!s_rows || s_rows.write(row, EPD_STRIDE) != EPD_STRIDE) return false;
    s_rows_written++;
    return true;
}

bool epd_rows_end(bool commit) {
    if (s_rows) s_rows.close();
    if (!commit || s_rows_written != EPD_HEIGHT) {
        LittleFS.remove(FB_TMP);
        return false;
    }
    LittleFS.remove(FB_FILE);
    return LittleFS.rename(FB_TMP, FB_FILE);
}

bool epd_render(const std::function<void()> &draw) {
    s_band = (uint8_t *)malloc(BAND_ROWS * EPD_STRIDE);
    bool ok = s_band && epd_rows_begin();
    for (s_band_y0 = 0; ok && s_band_y0 < EPD_HEIGHT; s_band_y0 += BAND_ROWS) {
        epd_fill(EPD_WHITE);
        draw();
        for (int r = 0; ok && r < BAND_ROWS && s_band_y0 + r < EPD_HEIGHT; r++)
            ok = epd_rows_write(s_band + r * EPD_STRIDE);
        yield();
    }
    free(s_band);
    s_band = NULL;
    s_band_y0 = 0;
    return epd_rows_end(ok);
}

const char *epd_controller(void) {
    return s_ctrl == CTRL_UC8176 ? "UC8176" : s_ctrl == CTRL_SSD1683 ? "SSD1683" : "";
}

/* ------------------------------------------------------------------ bus */

static void cmd(uint8_t c) {
    digitalWrite(PIN_DC, LOW);
    digitalWrite(PIN_CS, LOW);
    SPI.transfer(c);
    digitalWrite(PIN_CS, HIGH);
}

static void data(uint8_t d) {
    digitalWrite(PIN_DC, HIGH);
    digitalWrite(PIN_CS, LOW);
    SPI.transfer(d);
    digitalWrite(PIN_CS, HIGH);
}

static bool busy(void) {
    int v = digitalRead(PIN_BUSY);
    return s_ctrl == CTRL_UC8176 ? v == LOW : v == HIGH;
}

static bool wait_idle(uint32_t timeout_ms) {
    uint32_t t0 = millis();
    while (busy()) {
        if (millis() - t0 > timeout_ms) return false;
        delay(10);   /* yields to Wi-Fi */
    }
    s_busy_ms = millis() - t0;
    return true;
}

static void reset_and_detect(void) {
    pinMode(PIN_BUSY, INPUT);
    pinMode(PIN_RST, OUTPUT);
    pinMode(PIN_DC, OUTPUT);
    pinMode(PIN_CS, OUTPUT);
    digitalWrite(PIN_CS, HIGH);
    SPI.begin();
    SPI.beginTransaction(SPISettings(4000000, MSBFIRST, SPI_MODE0));
    digitalWrite(PIN_RST, HIGH); delay(20);
    digitalWrite(PIN_RST, LOW);  delay(5);
    digitalWrite(PIN_RST, HIGH); delay(150);
    /* idle level: UC8176 BUSY_N idles high; SSD1683 BUSY idles low */
    if (s_ctrl == CTRL_UNKNOWN) {
        s_ctrl = digitalRead(PIN_BUSY) == HIGH ? CTRL_UC8176 : CTRL_SSD1683;
        Serial.printf("epd: controller %s (BUSY idles %s)\n", epd_controller(),
                      s_ctrl == CTRL_UC8176 ? "high" : "low");
    }
}

/* Black and red plane bytes for two framebuffer bytes (8 pixels).
 * Plane bit 1 = white (no ink) for both planes as the controllers' "old"
 * convention; SSD1683's red RAM is 1 = red, so it is inverted when sent. */
static void planes(uint8_t a, uint8_t b, uint8_t *blk, uint8_t *red) {
    uint16_t px = (uint16_t)a << 8 | b;
    uint8_t k = 0xFF, r = 0xFF;
    for (int i = 0; i < 8; i++) {
        uint8_t c = (px >> (14 - 2 * i)) & 3;
        if (c == EPD_BLACK) k &= ~(0x80 >> i);
        else if (c == EPD_RED) r &= ~(0x80 >> i);
    }
    *blk = k;
    *red = r;
}

static bool send_plane(uint8_t command, bool red_plane, bool invert) {
    File f = LittleFS.open(FB_FILE, "r");
    if (!f) return false;
    uint8_t buf[2 * EPD_STRIDE];
    cmd(command);
    digitalWrite(PIN_DC, HIGH);
    digitalWrite(PIN_CS, LOW);
    for (int y = 0; y < EPD_HEIGHT; y += 2) {
        if (f.read(buf, sizeof(buf)) != sizeof(buf)) { digitalWrite(PIN_CS, HIGH); f.close(); return false; }
        for (size_t i = 0; i < sizeof(buf); i += 2) {
            uint8_t k, r;
            planes(buf[i], buf[i + 1], &k, &r);
            uint8_t v = red_plane ? r : k;
            SPI.transfer(invert ? ~v : v);
        }
        yield();
    }
    digitalWrite(PIN_CS, HIGH);
    f.close();
    return true;
}

static bool show_uc8176(void) {
    cmd(0x06); data(0x17); data(0x17); data(0x17);   /* booster soft start */
    cmd(0x04);                                        /* power on */
    if (!wait_idle(5000)) return false;
    cmd(0x00); data(0x0F);                            /* panel setting: LUT from OTP, KWR */
    if (!send_plane(0x10, false, false) ||            /* black: 0 = black */
        !send_plane(0x13, true, false)) return false; /* red: 0 = red */
    cmd(0x12);                                        /* refresh */
    delay(100);
    bool ok = wait_idle(60000);
    cmd(0x50); data(0xF7);                            /* border floating */
    cmd(0x02);                                        /* power off */
    wait_idle(5000);
    cmd(0x07); data(0xA5);                            /* deep sleep */
    return ok;
}

static bool show_ssd1683(void) {
    if (!wait_idle(5000)) return false;
    cmd(0x12);                                        /* software reset */
    if (!wait_idle(5000)) return false;
    cmd(0x3C); data(0x05);                            /* border waveform */
    cmd(0x18); data(0x80);                            /* internal temperature sensor */
    cmd(0x11); data(0x03);                            /* data entry: x+, y+ */
    cmd(0x44); data(0x00); data(EPD_WIDTH / 8 - 1);   /* RAM x range */
    cmd(0x45); data(0x00); data(0x00); data((EPD_HEIGHT - 1) & 0xFF); data((EPD_HEIGHT - 1) >> 8);
    cmd(0x4E); data(0x00);                            /* RAM x counter */
    cmd(0x4F); data(0x00); data(0x00);                /* RAM y counter */
    if (!wait_idle(5000)) return false;
    if (!send_plane(0x24, false, false) ||            /* B/W RAM: 0 = black */
        !send_plane(0x26, true, true)) return false;  /* red RAM: 1 = red */
    cmd(0x22); data(0xF7);                            /* full update sequence */
    cmd(0x20);
    delay(100);
    bool ok = wait_idle(60000);
    cmd(0x10); data(0x01);                            /* deep sleep */
    return ok;
}

bool epd_show(void) {
    if (!LittleFS.exists(FB_FILE)) return false;
    reset_and_detect();
    uint32_t t0 = millis();
    bool ok = s_ctrl == CTRL_UC8176 ? show_uc8176() : show_ssd1683();
    SPI.endTransaction();
    Serial.printf("epd: refresh %s in %lu ms (busy %lu ms)\n", ok ? "done" : "TIMED OUT",
                  (unsigned long)(millis() - t0), (unsigned long)s_busy_ms);
    return ok;
}
