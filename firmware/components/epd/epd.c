#include "epd.h"
#include <string.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "epd";

/* PhotoPainter (ESP32-S3) wiring */
#define PIN_DC   8
#define PIN_CS   9
#define PIN_SCK  10
#define PIN_MOSI 11
#define PIN_RST  12
#define PIN_BUSY 13   /* low = busy */

/* The panel is mounted upside-down relative to the frame's natural
 * landscape orientation (Waveshare's BSP rotates 800-wide images by 180). */
#define EPD_ROTATE_180 1

#define FB_LEN   (EPD_WIDTH * EPD_HEIGHT / 2)
#define CHUNK    4000

static spi_device_handle_t s_spi;
static uint8_t *s_fb;
static uint8_t *s_dma;   /* internal DMA-capable bounce buffer */
static bool s_bus_ready;

static void spi_tx(const uint8_t *d, size_t len) {
    spi_transaction_t t = { .length = len * 8, .tx_buffer = d };
    ESP_ERROR_CHECK(spi_device_polling_transmit(s_spi, &t));
}

static void cmd(uint8_t c) {
    gpio_set_level(PIN_DC, 0);
    gpio_set_level(PIN_CS, 0);
    s_dma[0] = c;
    spi_tx(s_dma, 1);
    gpio_set_level(PIN_CS, 1);
}

static void data(const uint8_t *d, size_t n) {
    gpio_set_level(PIN_DC, 1);
    gpio_set_level(PIN_CS, 0);
    memcpy(s_dma, d, n);
    spi_tx(s_dma, n);
    gpio_set_level(PIN_CS, 1);
}

#define CMD(c, ...) do { static const uint8_t _d[] = { __VA_ARGS__ }; cmd(c); data(_d, sizeof(_d)); } while (0)

static esp_err_t wait_busy(int timeout_ms) {
    int waited = 0;
    while (gpio_get_level(PIN_BUSY) == 0) {
        if (waited >= timeout_ms) {
            ESP_LOGE(TAG, "busy timeout after %d ms", waited);
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
        waited += 10;
    }
    return ESP_OK;
}

static void reset(void) {
    gpio_set_level(PIN_RST, 1); vTaskDelay(pdMS_TO_TICKS(50));
    gpio_set_level(PIN_RST, 0); vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(PIN_RST, 1); vTaskDelay(pdMS_TO_TICKS(50));
}

static esp_err_t bus_init(void) {
    if (s_bus_ready) return ESP_OK;
    s_fb = heap_caps_malloc(FB_LEN, MALLOC_CAP_SPIRAM);
    if (!s_fb) s_fb = heap_caps_malloc(FB_LEN, MALLOC_CAP_8BIT);
    s_dma = heap_caps_malloc(CHUNK, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s_fb || !s_dma) return ESP_ERR_NO_MEM;

    spi_bus_config_t bus = {
        .mosi_io_num = PIN_MOSI, .miso_io_num = -1, .sclk_io_num = PIN_SCK,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = CHUNK,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));
    spi_device_interface_config_t dev = {
        .clock_speed_hz = 10 * 1000 * 1000, .mode = 0, .spics_io_num = -1,
        .queue_size = 1, .flags = SPI_DEVICE_HALFDUPLEX,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &dev, &s_spi));

    gpio_config_t out = {
        .pin_bit_mask = (1ULL << PIN_RST) | (1ULL << PIN_DC) | (1ULL << PIN_CS),
        .mode = GPIO_MODE_OUTPUT, .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&out);
    gpio_config_t in = {
        .pin_bit_mask = 1ULL << PIN_BUSY, .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&in);
    gpio_set_level(PIN_CS, 1);
    gpio_set_level(PIN_RST, 1);
    s_bus_ready = true;
    return ESP_OK;
}

esp_err_t epd_init(void) {
    esp_err_t err = bus_init();
    if (err != ESP_OK) return err;
    gpio_set_pull_mode(PIN_BUSY, GPIO_PULLUP_ONLY);   /* epd_sleep() floats it */
    gpio_set_level(PIN_CS, 1);                        /* and drives CS low */
    reset();
    if (wait_busy(5000) != ESP_OK) return ESP_ERR_TIMEOUT;
    vTaskDelay(pdMS_TO_TICKS(50));

    CMD(0xAA, 0x49, 0x55, 0x20, 0x08, 0x09, 0x18);   /* CMDH */
    CMD(0x01, 0x3F);                                 /* PWR */
    CMD(0x00, 0x5F, 0x69);                           /* PSR */
    CMD(0x03, 0x00, 0x54, 0x00, 0x44);               /* POFS */
    CMD(0x05, 0x40, 0x1F, 0x1F, 0x2C);               /* BTST1 */
    CMD(0x06, 0x6F, 0x1F, 0x17, 0x49);               /* BTST2 */
    CMD(0x08, 0x6F, 0x1F, 0x1F, 0x22);               /* BTST3 */
    CMD(0x30, 0x03);                                 /* PLL */
    CMD(0x50, 0x3F);                                 /* CDI */
    CMD(0x60, 0x02, 0x00);                           /* TCON */
    CMD(0x61, 0x03, 0x20, 0x01, 0xE0);               /* TRES 800x480 */
    CMD(0x84, 0x01);
    CMD(0xE3, 0x2F);                                 /* PWS */
    ESP_LOGI(TAG, "panel initialised");
    return ESP_OK;
}

uint8_t *epd_framebuffer(void) { bus_init(); return s_fb; }

void epd_fill(epd_color_t c) {
    bus_init();
    memset(s_fb, (c << 4) | c, FB_LEN);
}

void epd_set_pixel(int x, int y, epd_color_t c) {
    if (!s_fb && bus_init() != ESP_OK) return;   /* first drawing call may be this one */
    if ((unsigned)x >= EPD_WIDTH || (unsigned)y >= EPD_HEIGHT) return;
    uint8_t *p = &s_fb[(y * EPD_WIDTH + x) >> 1];
    if (x & 1) *p = (*p & 0xF0) | c;
    else       *p = (*p & 0x0F) | (c << 4);
}

esp_err_t epd_refresh(void) {
    int64_t t0 = esp_log_timestamp();
    cmd(0x10);  /* DTM: frame data */
    gpio_set_level(PIN_DC, 1);
    gpio_set_level(PIN_CS, 0);
    for (size_t off = 0; off < FB_LEN; off += CHUNK) {
        size_t n = FB_LEN - off < CHUNK ? FB_LEN - off : CHUNK;
#if EPD_ROTATE_180
        /* 180 degrees: reverse byte order and swap the two pixels per byte */
        for (size_t i = 0; i < n; i++) {
            uint8_t b = s_fb[FB_LEN - 1 - (off + i)];
            s_dma[i] = (uint8_t)((b << 4) | (b >> 4));
        }
#else
        memcpy(s_dma, s_fb + off, n);
#endif
        spi_tx(s_dma, n);
    }
    gpio_set_level(PIN_CS, 1);

    esp_err_t err;
    cmd(0x04);                                       /* power on */
    if ((err = wait_busy(5000)) != ESP_OK) return err;
    CMD(0x06, 0x6F, 0x1F, 0x17, 0x49);               /* BTST2 */
    CMD(0x12, 0x00);                                 /* display refresh */
    if ((err = wait_busy(60000)) != ESP_OK) return err;
    CMD(0x02, 0x00);                                 /* power off */
    err = wait_busy(5000);
    ESP_LOGI(TAG, "refresh done in %lu ms", (unsigned long)(esp_log_timestamp() - t0));
    return err;
}

void epd_sleep(void) {
    CMD(0x07, 0xA5);   /* deep sleep */
    /* The panel's rail (EPD_VCC) is switched off before the ESP sleeps; a
     * control line left high, or pulled up, would feed it through the
     * controller's input protection instead. Drive them low (RST low holds
     * the controller in reset meanwhile) and drop the pull-ups; epd_init()
     * and reset() restore them. */
    gpio_set_level(PIN_CS, 0);
    gpio_set_level(PIN_DC, 0);
    gpio_set_level(PIN_RST, 0);
    gpio_set_pull_mode(PIN_CS, GPIO_FLOATING);
    gpio_set_pull_mode(PIN_DC, GPIO_FLOATING);
    gpio_set_pull_mode(PIN_RST, GPIO_FLOATING);
    gpio_set_pull_mode(PIN_BUSY, GPIO_FLOATING);
}
