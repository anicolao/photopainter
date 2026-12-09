/*
 * Waveshare 5.65" e-Paper (F): 600x448 7-colour ACeP. Command sequence from
 * Waveshare's EPD_5in65f (MIT licence), as in pi/epd5in65f.py, which runs
 * this panel on the Raspberry Pi frame.
 *
 * DC low = command, high = data. BUSY is high when the panel is idle (after
 * power off the controller lowers it). The HAT has no power switch: between
 * refreshes the controller is put into deep sleep, which only a reset pulse
 * ends, and RST is held high through ESP deep sleep so a floating line can't
 * wake it.
 *
 * Wiring on a Seeed XIAO ESP32S3 (pad label: GPIO):
 *   DIN D10:9  CLK D8:7  CS D5:6  DC D4:5  RST D3:4  BUSY D1:2
 *   VCC 3V3  GND GND
 * D9 (GPIO8) is left for the battery divider (CONFIG_PP_BATTERY_ADC_GPIO).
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
#define PIN_CS   6
#define PIN_DC   5
#define PIN_RST  4
#define PIN_BUSY 2   /* high = idle */

#define FB_LEN   (EPD_WIDTH * EPD_HEIGHT / 2)   /* 134,400 bytes */
#define CHUNK    4096

static spi_device_handle_t s_spi;
static uint8_t *s_fb;
static uint8_t *s_dma;   /* internal DMA-capable bounce buffer */
static bool s_bus_ready;

static void spi_tx(const uint8_t *d, size_t len) {
    spi_transaction_t t = { .length = len * 8, .tx_buffer = d };
    ESP_ERROR_CHECK(spi_device_polling_transmit(s_spi, &t));
}

static void cmd(uint8_t c, const uint8_t *d, size_t n) {
    gpio_set_level(PIN_DC, 0);
    gpio_set_level(PIN_CS, 0);
    s_dma[0] = c;
    spi_tx(s_dma, 1);
    gpio_set_level(PIN_CS, 1);
    if (!n) return;
    gpio_set_level(PIN_DC, 1);
    gpio_set_level(PIN_CS, 0);
    memcpy(s_dma, d, n);
    spi_tx(s_dma, n);
    gpio_set_level(PIN_CS, 1);
}

#define CMD(c, ...) do { static const uint8_t _d[] = { __VA_ARGS__ }; cmd(c, _d, sizeof(_d)); } while (0)
#define CMD0(c) cmd(c, NULL, 0)

/* Wait until BUSY reads `level`. */
static esp_err_t wait_busy(int level, const char *what, int timeout_ms) {
    int waited = 0;
    while (gpio_get_level(PIN_BUSY) != level) {
        if (waited >= timeout_ms) {
            ESP_LOGE(TAG, "busy timeout after %d ms (%s)", waited, what);
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
        waited += 10;
    }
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
        .clock_speed_hz = 4 * 1000 * 1000, .mode = 0, .spics_io_num = -1,
        .queue_size = 1, .flags = SPI_DEVICE_HALFDUPLEX,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &dev, &s_spi));

    gpio_hold_dis(PIN_RST);   /* held high through deep sleep by epd_sleep() */
    gpio_config_t out = {
        .pin_bit_mask = (1ULL << PIN_RST) | (1ULL << PIN_DC) | (1ULL << PIN_CS),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&out);
    gpio_config_t in = { .pin_bit_mask = 1ULL << PIN_BUSY, .mode = GPIO_MODE_INPUT };
    gpio_config(&in);
    gpio_set_level(PIN_CS, 1);
    gpio_set_level(PIN_DC, 0);
    gpio_set_level(PIN_RST, 1);
    s_bus_ready = true;
    return ESP_OK;
}

esp_err_t epd_init(void) {
    esp_err_t err = bus_init();
    if (err != ESP_OK) return err;
    gpio_set_level(PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(600));
    gpio_set_level(PIN_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(2));
    gpio_set_level(PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(200));
    if ((err = wait_busy(1, "reset", 10000)) != ESP_OK) return err;

    CMD(0x00, 0xEF, 0x08);                    /* panel setting */
    CMD(0x01, 0x37, 0x00, 0x23, 0x23);        /* power setting */
    CMD(0x03, 0x00);                          /* power off sequence */
    CMD(0x06, 0xC7, 0xC7, 0x1D);              /* booster soft start */
    CMD(0x30, 0x3C);                          /* PLL */
    CMD(0x41, 0x00);                          /* temperature sensor */
    CMD(0x50, 0x37);                          /* VCOM and data interval */
    CMD(0x60, 0x22);                          /* TCON */
    CMD(0x61, 0x02, 0x58, 0x01, 0xC0);        /* resolution 600x448 */
    CMD(0xE3, 0xAA);                          /* power saving */
    vTaskDelay(pdMS_TO_TICKS(100));
    CMD(0x50, 0x37);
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
    uint8_t *p = &s_fb[y * (EPD_WIDTH / 2) + (x >> 1)];
    if (x & 1) *p = (*p & 0xF0) | c;
    else       *p = (*p & 0x0F) | (c << 4);
}

esp_err_t epd_refresh(void) {
    int64_t t0 = esp_log_timestamp();
    CMD(0x61, 0x02, 0x58, 0x01, 0xC0);
    CMD0(0x10);                                 /* data start */
    gpio_set_level(PIN_DC, 1);
    gpio_set_level(PIN_CS, 0);
    for (size_t off = 0; off < FB_LEN; off += CHUNK) {
        size_t n = FB_LEN - off < CHUNK ? FB_LEN - off : CHUNK;
        memcpy(s_dma, s_fb + off, n);
        spi_tx(s_dma, n);
    }
    gpio_set_level(PIN_CS, 1);
    ESP_LOGI(TAG, "frame sent in %lu ms", (unsigned long)(esp_log_timestamp() - t0));

    esp_err_t err;
    CMD0(0x04);                                 /* power on */
    if ((err = wait_busy(1, "power on", 30000)) != ESP_OK) return err;
    CMD0(0x12);                                 /* display refresh */
    vTaskDelay(pdMS_TO_TICKS(100));
    if ((err = wait_busy(1, "refresh", 120000)) != ESP_OK) return err;
    CMD0(0x02);                                 /* power off */
    err = wait_busy(0, "power off", 30000);
    ESP_LOGI(TAG, "refresh done in %lu ms", (unsigned long)(esp_log_timestamp() - t0));
    return err;
}

void epd_sleep(void) {
    if (!s_bus_ready) return;
    vTaskDelay(pdMS_TO_TICKS(500));
    CMD(0x07, 0xA5);   /* deep sleep; a reset pulse wakes it */
    vTaskDelay(pdMS_TO_TICKS(10));
    /* no supply switch on this HAT: park the lines idle and hold RST high so
     * nothing wakes the controller during ESP deep sleep */
    gpio_set_level(PIN_CS, 1);
    gpio_set_level(PIN_DC, 0);
    gpio_set_level(PIN_RST, 1);
    gpio_hold_en(PIN_RST);
    gpio_deep_sleep_hold_en();
}
