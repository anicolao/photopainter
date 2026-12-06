/*
 * Waveshare 13.3" e-Paper HAT+ (E): 1200x1600 Spectra 6, driven by two
 * controllers, each owning one 600-pixel-wide half (CS_M the left, CS_S the
 * right). Command sequence from Waveshare's EPD_13in3e.c (MIT licence); it was
 * verified on a Raspberry Pi with the same HAT before this port.
 *
 * Commands and their data go in one chip-select frame; this panel does not
 * use DC (held low). BUSY is low while the panel is busy. PWR switches the
 * HAT's panel supply: on for init/refresh, off (and held off through deep
 * sleep) by epd_sleep().
 *
 * Wiring on a Seeed XIAO ESP32S3 (pad label: GPIO):
 *   DIN D10:9  SCLK D8:7  CS_M D5:6  CS_S D4:5  RST D3:4  DC D7:44
 *   BUSY D1:2  PWR D0:1  VCC 3V3  GND GND
 * D2 (GPIO3) is the microSD chip select on the Sense expansion board, which
 * shares D8/D9/D10 with the panel; it is driven high so the card ignores the
 * panel's traffic. DC is on D7 to keep D2 free for that.
 */
#include "epd.h"
#include <string.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "epd";

#define PIN_MOSI 9
#define PIN_SCK  7
#define PIN_CS_M 6
#define PIN_CS_S 5
#define PIN_RST  4
#define PIN_DC   44
#define PIN_SD_CS 3  /* Sense board microSD chip select: keep deselected */
#define PIN_BUSY 2   /* low = busy */
#define PIN_PWR  1   /* high = panel powered */

#define ROW      (EPD_WIDTH / 2)          /* bytes per framebuffer row */
#define HALF     (ROW / 2)                /* bytes per row for one controller */
#define FB_LEN   (ROW * EPD_HEIGHT)
#define ROWS_PER_CHUNK 13
#define CHUNK    (HALF * ROWS_PER_CHUNK)  /* 3900 bytes */

enum { CS_M = 1, CS_S = 2, CS_ALL = 3 };

static spi_device_handle_t s_spi;
static uint8_t *s_fb;
static uint8_t *s_dma;   /* internal DMA-capable bounce buffer */
static bool s_bus_ready;

static void spi_tx(const uint8_t *d, size_t len) {
    spi_transaction_t t = { .length = len * 8, .tx_buffer = d };
    ESP_ERROR_CHECK(spi_device_polling_transmit(s_spi, &t));
}

static void cs(int which, int level) {
    if (which & CS_M) gpio_set_level(PIN_CS_M, level);
    if (which & CS_S) gpio_set_level(PIN_CS_S, level);
}

/* One command and its data in a single chip-select frame. */
static void send(int which, uint8_t c, const uint8_t *d, size_t n) {
    cs(which, 0);
    s_dma[0] = c;
    memcpy(s_dma + 1, d, n);
    spi_tx(s_dma, n + 1);
    cs(CS_ALL, 1);
}

#define SEND(which, c, ...) do { static const uint8_t _d[] = { __VA_ARGS__ }; send(which, c, _d, sizeof(_d)); } while (0)

static esp_err_t wait_busy(const char *what, int timeout_ms) {
    int waited = 0;
    while (gpio_get_level(PIN_BUSY) == 0) {
        if (waited >= timeout_ms) {
            ESP_LOGE(TAG, "busy timeout after %d ms (%s)", waited, what);
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
        waited += 10;
    }
    vTaskDelay(pdMS_TO_TICKS(20));
    return ESP_OK;
}

static esp_err_t bus_init(void) {
    if (s_bus_ready) return ESP_OK;
    s_fb = heap_caps_malloc(FB_LEN, MALLOC_CAP_SPIRAM);
    s_dma = heap_caps_malloc(CHUNK, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s_fb || !s_dma) return ESP_ERR_NO_MEM;

    spi_bus_config_t bus = {
        .mosi_io_num = PIN_MOSI, .miso_io_num = -1, .sclk_io_num = PIN_SCK,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = CHUNK,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));
    spi_device_interface_config_t dev = {
        .clock_speed_hz = 8 * 1000 * 1000, .mode = 0, .spics_io_num = -1,
        .queue_size = 1, .flags = SPI_DEVICE_HALFDUPLEX,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &dev, &s_spi));

    gpio_hold_dis(PIN_PWR);   /* held low through deep sleep by epd_sleep() */
    gpio_config_t out = {
        .pin_bit_mask = (1ULL << PIN_RST) | (1ULL << PIN_DC) | (1ULL << PIN_CS_M) |
                        (1ULL << PIN_CS_S) | (1ULL << PIN_PWR) | (1ULL << PIN_SD_CS),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&out);
    gpio_config_t in = { .pin_bit_mask = 1ULL << PIN_BUSY, .mode = GPIO_MODE_INPUT };
    gpio_config(&in);
    gpio_set_level(PIN_SD_CS, 1);
    /* every panel line low while the panel is unpowered: no back-powering it */
    gpio_set_level(PIN_DC, 0);
    cs(CS_ALL, 0);
    gpio_set_level(PIN_RST, 0);
    gpio_set_level(PIN_PWR, 0);
    s_bus_ready = true;
    return ESP_OK;
}

esp_err_t epd_init(void) {
    esp_err_t err = bus_init();
    if (err != ESP_OK) return err;
    gpio_set_level(PIN_PWR, 1);
    vTaskDelay(pdMS_TO_TICKS(50));
    cs(CS_ALL, 1);
    for (int i = 0, v = 1; i < 5; i++, v ^= 1) {   /* reset: 1 0 1 0 1, 30 ms each */
        gpio_set_level(PIN_RST, v);
        vTaskDelay(pdMS_TO_TICKS(30));
    }
    if ((err = wait_busy("reset", 10000)) != ESP_OK) return err;

    SEND(CS_M,   0x74, 0xC0, 0x1C, 0x1C, 0xCC, 0xCC, 0xCC, 0x15, 0x15, 0x55); /* AN_TM */
    SEND(CS_ALL, 0xF0, 0x49, 0x55, 0x13, 0x5D, 0x05, 0x10);                   /* CMD66 */
    SEND(CS_ALL, 0x00, 0xDF, 0x69);                                           /* PSR */
    SEND(CS_ALL, 0x50, 0xF7);                                                 /* CDI */
    SEND(CS_ALL, 0x60, 0x03, 0x03);                                           /* TCON */
    SEND(CS_ALL, 0x86, 0x10);                                                 /* AGID */
    SEND(CS_ALL, 0xE3, 0x22);                                                 /* PWS */
    SEND(CS_ALL, 0xE0, 0x01);                                                 /* CCSET */
    SEND(CS_ALL, 0x61, 0x04, 0xB0, 0x03, 0x20);                               /* TRES 1200x800 each */
    SEND(CS_M,   0x01, 0x0F, 0x00, 0x28, 0x2C, 0x28, 0x38);                   /* PWR */
    SEND(CS_M,   0xB6, 0x07);                                                 /* EN_BUF */
    SEND(CS_M,   0x06, 0xE8, 0x28);                                           /* BTST_P */
    SEND(CS_M,   0xB7, 0x01);                                                 /* BOOST_VDDP_EN */
    SEND(CS_M,   0x05, 0xE8, 0x28);                                           /* BTST_N */
    SEND(CS_M,   0xB0, 0x01);                                                 /* BUCK_BOOST_VDDN */
    SEND(CS_M,   0xB1, 0x02);                                                 /* TFT_VCOM_POWER */
    ESP_LOGI(TAG, "panel initialised");
    return ESP_OK;
}

uint8_t *epd_framebuffer(void) { bus_init(); return s_fb; }

void epd_fill(epd_color_t c) {
    bus_init();
    memset(s_fb, (c << 4) | c, FB_LEN);
}

void epd_set_pixel(int x, int y, epd_color_t c) {
    if (!s_fb && bus_init() != ESP_OK) return;
    if ((unsigned)x >= EPD_WIDTH || (unsigned)y >= EPD_HEIGHT) return;
    uint8_t *p = &s_fb[y * ROW + (x >> 1)];
    if (x & 1) *p = (*p & 0xF0) | c;
    else       *p = (*p & 0x0F) | (c << 4);
}

/* Stream one controller's half of every row: CS low, DTM, rows, CS high. */
static void send_half(int which, size_t col) {
    cs(which, 0);
    s_dma[0] = 0x10;   /* DTM */
    spi_tx(s_dma, 1);
    for (int y = 0; y < EPD_HEIGHT; y += ROWS_PER_CHUNK) {
        int rows = EPD_HEIGHT - y < ROWS_PER_CHUNK ? EPD_HEIGHT - y : ROWS_PER_CHUNK;
        for (int r = 0; r < rows; r++) memcpy(s_dma + r * HALF, s_fb + (y + r) * ROW + col, HALF);
        spi_tx(s_dma, rows * HALF);
    }
    cs(CS_ALL, 1);
}

esp_err_t epd_refresh(void) {
    int64_t t0 = esp_log_timestamp();
    send_half(CS_M, 0);
    send_half(CS_S, HALF);
    ESP_LOGI(TAG, "frame sent in %lu ms", (unsigned long)(esp_log_timestamp() - t0));

    esp_err_t err;
    SEND(CS_ALL, 0x04);                                    /* power on */
    if ((err = wait_busy("power on", 30000)) != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(50));
    SEND(CS_ALL, 0x12, 0x00);                              /* display refresh */
    if ((err = wait_busy("refresh", 120000)) != ESP_OK) return err;
    SEND(CS_ALL, 0x02, 0x00);                              /* power off */
    err = wait_busy("power off", 10000);
    ESP_LOGI(TAG, "refresh done in %lu ms", (unsigned long)(esp_log_timestamp() - t0));
    return err;
}

void epd_sleep(void) {
    if (!s_bus_ready) return;
    SEND(CS_ALL, 0x07, 0xA5);   /* deep sleep */
    vTaskDelay(pdMS_TO_TICKS(10));
    /* cut the panel supply and keep it cut through ESP deep sleep */
    cs(CS_ALL, 0);
    gpio_set_level(PIN_RST, 0);
    gpio_set_level(PIN_PWR, 0);
    gpio_hold_en(PIN_PWR);
    gpio_deep_sleep_hold_en();
}
