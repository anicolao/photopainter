#include "pmic.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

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
#define REG_PWRON_STAT  0x20   /* what powered the system on (latched) */
#define REG_PWROFF_STAT 0x21   /* why it last powered off (latched): bit3 VSYS under-voltage, ... */
#define REG_VBUS_ILIM   0x16   /* bits2:0 input current limit: 0=100 1=500 2=900 3=1000 4=1500 5=2000 mA */
#define REG_VOFF        0x24   /* bits2:0 VSYS power-off threshold, 2.6 V + 0.1 V steps */
#define REG_IPRECHG     0x61   /* bits1:0 precharge current, 25 mA steps */
#define REG_ICC         0x62   /* bits4:0 constant charge current: 11 = 500 mA */
#define REG_ITERM       0x63   /* bits3:0 termination current, 25 mA steps */

static int s_on_reason = -1, s_off_reason = -1;
int pmic_power_on_reason(void) { return s_on_reason; }
int pmic_power_off_reason(void) { return s_off_reason; }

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
    uint8_t on = 0, off = 0, ilim = 0, voff = 0, icc = 0;
    if (rd(REG_PWRON_STAT, &on) == ESP_OK) s_on_reason = on;
    if (rd(REG_PWROFF_STAT, &off) == ESP_OK) s_off_reason = off;
    rd(REG_VBUS_ILIM, &ilim);
    rd(REG_VOFF, &voff);
    rd(REG_ICC, &icc);
    ESP_LOGI(TAG, "AXP2101: DCDC_EN=0x%02x LDO_EN=0x%02x STATUS=0x%02x PWRON=0x%02x PWROFF=0x%02x "
             "ILIM=0x%02x VOFF=0x%02x ICC=0x%02x", dcdc, ldo, st, on, off, ilim, voff, icc);

    /* Power path and charger as Waveshare's BSP sets them, set explicitly
     * rather than relying on the chip's OTP defaults (on this unit they
     * already match: ILIM=5, ICC=11). */
    uint8_t v;
    if (rd(REG_VBUS_ILIM, &v) == ESP_OK) wr(REG_VBUS_ILIM, (v & 0xF8) | 5);     /* 2000 mA */
    if (rd(REG_IPRECHG, &v) == ESP_OK) wr(REG_IPRECHG, (v & 0xFC) | 2);         /* 50 mA */
    if (rd(REG_ICC, &v) == ESP_OK) wr(REG_ICC, (v & 0xE0) | 11);                /* 500 mA */
    if (rd(REG_ITERM, &v) == ESP_OK) wr(REG_ITERM, (v & 0xF0) | 1);             /* 25 mA */

    /* DC1 and ALDO1..4 at 3.3 V, all on (as Waveshare's BSP configures them) */
    wr(REG_DC1_V, (3300 - 1500) / 100);
    for (int i = 0; i < 4; i++) wr(REG_ALDO1_V + i, (3300 - 500) / 100);
    wr(REG_DCDC_EN, dcdc | 0x01);
    wr(REG_LDO_EN0, ldo | 0x0F);

    /* battery voltage ADC + fuel gauge */
    if (rd(REG_ADC_EN, &v) == ESP_OK) wr(REG_ADC_EN, v | 0x01);
    if (rd(REG_GAUGE_EN, &v) == ESP_OK) wr(REG_GAUGE_EN, v | 0x08);
    /* the ADC and gauge need a moment after enabling; without this the boot
     * report has no battery reading */
    for (int i = 0; i < 20 && (pmic_battery_mv() <= 0 || pmic_battery_percent() < 0); i++)
        vTaskDelay(pdMS_TO_TICKS(50));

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
