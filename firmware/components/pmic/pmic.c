#include "pmic.h"
#include "driver/i2c_master.h"
#include "esp_log.h"

static const char *TAG = "pmic";

#define PIN_SDA 47
#define PIN_SCL 48
#define ADDR    0x34

/* AXP2101 registers */
#define REG_STATUS1     0x00   /* bit5 VBUS good, bit3 battery present */
#define REG_STATUS2     0x01   /* bits6:5 charge direction: 01 = charging */
#define REG_ADC_EN      0x30   /* bit0 battery voltage */
#define REG_VBAT_H      0x34
#define REG_DCDC_EN     0x80
#define REG_DC1_V       0x82
#define REG_LDO_EN0     0x90   /* bit0..3 ALDO1..4 */
#define REG_ALDO1_V     0x92   /* ALDO1..4 at 0x92..0x95, (mV-500)/100 */
#define REG_GAUGE_EN    0x18   /* bit3 fuel gauge */
#define REG_BAT_PERCENT 0xA4

static i2c_master_dev_handle_t s_dev;

static esp_err_t rd(uint8_t reg, uint8_t *v) {
    return i2c_master_transmit_receive(s_dev, &reg, 1, v, 1, 100);
}

static esp_err_t wr(uint8_t reg, uint8_t v) {
    uint8_t b[2] = { reg, v };
    return i2c_master_transmit(s_dev, b, 2, 100);
}

esp_err_t pmic_init(void) {
    if (s_dev) return ESP_OK;
    i2c_master_bus_config_t bc = {
        .i2c_port = 0, .sda_io_num = PIN_SDA, .scl_io_num = PIN_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    esp_err_t err = i2c_new_master_bus(&bc, &bus);
    if (err != ESP_OK) return err;
    i2c_device_config_t dc = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = ADDR,
                               .scl_speed_hz = 100000 };
    if ((err = i2c_master_bus_add_device(bus, &dc, &s_dev)) != ESP_OK) return err;

    uint8_t dcdc, ldo, st;
    if ((err = rd(REG_LDO_EN0, &ldo)) != ESP_OK) {
        ESP_LOGE(TAG, "AXP2101 not responding: %s", esp_err_to_name(err));
        return err;
    }
    rd(REG_DCDC_EN, &dcdc);
    rd(REG_STATUS1, &st);
    ESP_LOGI(TAG, "AXP2101: DCDC_EN=0x%02x LDO_EN=0x%02x STATUS=0x%02x", dcdc, ldo, st);

    /* DC1 and ALDO1..4 at 3.3 V, all on (as Waveshare's BSP configures them) */
    wr(REG_DC1_V, (3300 - 1500) / 100);
    for (int i = 0; i < 4; i++) wr(REG_ALDO1_V + i, (3300 - 500) / 100);
    wr(REG_DCDC_EN, dcdc | 0x01);
    wr(REG_LDO_EN0, ldo | 0x0F);

    /* battery voltage ADC + fuel gauge */
    uint8_t v;
    if (rd(REG_ADC_EN, &v) == ESP_OK) wr(REG_ADC_EN, v | 0x01);
    if (rd(REG_GAUGE_EN, &v) == ESP_OK) wr(REG_GAUGE_EN, v | 0x08);

    rd(REG_LDO_EN0, &ldo);
    ESP_LOGI(TAG, "rails on: LDO_EN=0x%02x; battery %d mV (%d%%), vbus %d, charging %d",
             ldo, pmic_battery_mv(), pmic_battery_percent(), pmic_vbus_present(), pmic_charging());
    return ESP_OK;
}

int pmic_battery_mv(void) {
    uint8_t st, h, l;
    if (!s_dev || rd(REG_STATUS1, &st) != ESP_OK || !(st & 0x08)) return -1;
    if (rd(REG_VBAT_H, &h) != ESP_OK || rd(REG_VBAT_H + 1, &l) != ESP_OK) return -1;
    return ((h & 0x3F) << 8) | l;
}

int pmic_battery_percent(void) {
    uint8_t st, p;
    if (!s_dev || rd(REG_STATUS1, &st) != ESP_OK || !(st & 0x08)) return -1;
    if (rd(REG_BAT_PERCENT, &p) != ESP_OK || p > 100) return -1;
    return p;
}

bool pmic_vbus_present(void) {
    uint8_t st;
    return s_dev && rd(REG_STATUS1, &st) == ESP_OK && (st & 0x20);
}

bool pmic_charging(void) {
    uint8_t st;
    return s_dev && rd(REG_STATUS2, &st) == ESP_OK && ((st >> 5) & 0x03) == 0x01;
}
