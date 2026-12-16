#include "pmic.h"
#include "sdkconfig.h"

#if CONFIG_PP_BOARD_PHOTOPAINTER
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"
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
#define REG_CHIP_ID     0x03   /* reads 0x4A on an AXP2101 */
#define REG_DATA_BUF    0x04   /* 0x04..0x07: scratch bytes, kept while the PMIC has power */
#define REG_ADC_EN      0x30   /* bit0 battery voltage */
#define REG_VBAT_H      0x34
#define REG_DCDC_EN     0x80   /* bit0 DC1 */
#define REG_DC1_V       0x82   /* bits4:0 (mV-1500)/100 */
#define REG_LDO_EN0     0x90   /* bit0..3 ALDO1..4 */
#define REG_ALDO1_V     0x92   /* ALDO1..4 at 0x92..0x95, bits4:0 (mV-500)/100 */
#define REG_GAUGE_WDT   0x18   /* bit3 fuel gauge, bit0 PMIC watchdog */
#define REG_WDT_CFG     0x19   /* bits5:4 watchdog action, bits2:0 timeout */
#define REG_BAT_PERCENT 0xA4
#define REG_PWRON_STAT  0x20   /* what powered the PMIC on (latched) */
#define REG_PWROFF_STAT 0x21   /* why it last powered off (latched) */
#define REG_VBUS_ILIM   0x16   /* bits2:0 input current limit: 5 = 2000 mA */
#define REG_VOFF        0x24   /* bits2:0 VSYS power-off threshold, 2.6 V + 0.1 V steps */
#define REG_IPRECHG     0x61   /* bits1:0 precharge current, 25 mA steps */
#define REG_ICC         0x62   /* bits4:0 constant charge current: 11 = 500 mA */
#define REG_ITERM       0x63   /* bits3:0 termination current, 25 mA steps */

#define ALDO3_AUDIO 0x04      /* REG_LDO_EN0 bit for ALDO3, the codecs' Audio_VCC */
#define ALDO4_EPD   0x08      /* REG_LDO_EN0 bit for ALDO4, the panel's EPD_VCC */

#define CHIP_ID 0x4A
#define MARKER  0x5A           /* in DATA_BUF[0]: we have set this PMIC up since it last powered on */

static int s_on_reason = -1, s_off_reason = -1, s_kept = -1, s_prev_state = -1;
int pmic_power_on_reason(void) { return s_on_reason; }
int pmic_power_off_reason(void) { return s_off_reason; }
int pmic_kept_power(void) { return s_kept; }
int pmic_prev_state(void) { return s_prev_state; }

static i2c_master_dev_handle_t s_dev;
static bool s_ok;   /* bus verified: reads are trustworthy */

static esp_err_t rd1(uint8_t reg, uint8_t *v) {
    return i2c_master_transmit_receive(s_dev, &reg, 1, v, 1, 100);
}

/* Read twice and require agreement: a disturbed bus returns inconsistent or
 * bit-shifted bytes, and a register we then modify must not be garbage. */
static esp_err_t rd(uint8_t reg, uint8_t *v) {
    if (!s_ok) return ESP_ERR_INVALID_STATE;
    for (int i = 0; i < 3; i++) {
        uint8_t a, b;
        if (rd1(reg, &a) == ESP_OK && rd1(reg, &b) == ESP_OK && a == b) { *v = a; return ESP_OK; }
    }
    return ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t wr(uint8_t reg, uint8_t v) {
    if (!s_ok) return ESP_ERR_INVALID_STATE;
    uint8_t b[2] = { reg, v };
    return i2c_master_transmit(s_dev, b, 2, 100);
}

/* Set the bits in mask to val; writes only if the register reads reliably
 * and differs. */
static void set_bits(uint8_t reg, uint8_t mask, uint8_t val, const char *what) {
    uint8_t v;
    if (rd(reg, &v) != ESP_OK) { ESP_LOGW(TAG, "%s: unreadable, left alone", what); return; }
    uint8_t n = (v & ~mask) | (val & mask);
    if (n == v) return;
    ESP_LOGI(TAG, "%s: 0x%02x -> 0x%02x", what, v, n);
    wr(reg, n);
}

/* A reset in the middle of an I2C read leaves the PMIC (which keeps power)
 * driving SDA, part-way through a byte; every later read is then shifted by a
 * bit. Clock it out and end with a STOP. */
static void bus_recover(void) {
    gpio_set_level(PIN_SDA, 1);
    gpio_set_level(PIN_SCL, 1);
    gpio_config_t io = { .pin_bit_mask = 1ULL << PIN_SDA | 1ULL << PIN_SCL,
                         .mode = GPIO_MODE_INPUT_OUTPUT_OD, .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config(&io);
    esp_rom_delay_us(10);
    int sda_low = !gpio_get_level(PIN_SDA);
    for (int i = 0; i < 9; i++) {
        gpio_set_level(PIN_SCL, 0); esp_rom_delay_us(5);
        gpio_set_level(PIN_SCL, 1); esp_rom_delay_us(5);
    }
    gpio_set_level(PIN_SCL, 0); esp_rom_delay_us(5);
    gpio_set_level(PIN_SDA, 0); esp_rom_delay_us(5);
    gpio_set_level(PIN_SCL, 1); esp_rom_delay_us(5);
    gpio_set_level(PIN_SDA, 1); esp_rom_delay_us(10);
    if (sda_low) ESP_LOGW(TAG, "I2C bus was held (SDA low); recovered: SDA %d", gpio_get_level(PIN_SDA));
}

static bool verify_bus(void) {
    for (int i = 0; i < 3; i++) {
        uint8_t a = 0, b = 0;
        if (rd1(REG_CHIP_ID, &a) == ESP_OK && rd1(REG_CHIP_ID, &b) == ESP_OK && a == CHIP_ID && b == CHIP_ID)
            return true;
        ESP_LOGW(TAG, "chip ID reads 0x%02x/0x%02x (want 0x%02x); retrying", a, b, CHIP_ID);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return false;
}

esp_err_t pmic_init(bool configure) {
    if (s_dev) return s_ok ? ESP_OK : ESP_ERR_INVALID_STATE;
    bus_recover();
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

    if (!verify_bus()) {
        i2c_master_bus_reset(bus);
        if (!verify_bus()) {
            ESP_LOGE(TAG, "AXP2101 not answering reliably; leaving it untouched, no battery readings");
            return ESP_ERR_INVALID_RESPONSE;
        }
    }
    s_ok = true;

    uint8_t v, buf0 = 0, buf1 = 0;
    if (rd(REG_PWRON_STAT, &v) == ESP_OK) s_on_reason = v;
    if (rd(REG_PWROFF_STAT, &v) == ESP_OK) s_off_reason = v;
    if (rd(REG_DATA_BUF, &buf0) == ESP_OK && rd(REG_DATA_BUF + 1, &buf1) == ESP_OK) {
        s_kept = buf0 == MARKER;
        if (s_kept) s_prev_state = buf1;
    }
    uint8_t dcdc = 0, ldo = 0, st = 0, ilim = 0, voff = 0, icc = 0, gw = 0, wcfg = 0;
    rd(REG_DCDC_EN, &dcdc); rd(REG_LDO_EN0, &ldo); rd(REG_STATUS1, &st); rd(REG_VBUS_ILIM, &ilim);
    rd(REG_VOFF, &voff); rd(REG_ICC, &icc); rd(REG_GAUGE_WDT, &gw); rd(REG_WDT_CFG, &wcfg);
    ESP_LOGI(TAG, "AXP2101: DCDC_EN=0x%02x LDO_EN=0x%02x STATUS=0x%02x PWRON=0x%02x PWROFF=0x%02x ILIM=0x%02x "
             "VOFF=0x%02x ICC=0x%02x GAUGE_WDT=0x%02x WDT_CFG=0x%02x kept=%d prev=%d",
             dcdc, ldo, st, s_on_reason, s_off_reason, ilim, voff, icc, gw, wcfg, s_kept, s_prev_state);

    if (configure) {
        /* Power path, charger and rails as Waveshare's BSP sets them. The
         * PMIC keeps these through deep sleep, so only a cold boot sets them,
         * and only bits that differ are written. */
        set_bits(REG_VBUS_ILIM, 0x07, 5, "VBUS limit 2000 mA");
        set_bits(REG_IPRECHG, 0x03, 2, "precharge 50 mA");
        set_bits(REG_ICC, 0x1F, 11, "charge 500 mA");
        set_bits(REG_ITERM, 0x0F, 1, "termination 25 mA");
        set_bits(REG_DC1_V, 0x1F, (3300 - 1500) / 100, "DC1 3.3 V");
        for (int i = 0; i < 4; i++) set_bits(REG_ALDO1_V + i, 0x1F, (3300 - 500) / 100, "ALDO 3.3 V");
        set_bits(REG_DCDC_EN, 0x01, 0x01, "DC1 on");
        set_bits(REG_ADC_EN, 0x01, 0x01, "battery ADC on");
        set_bits(REG_GAUGE_WDT, 0x09, 0x08, "gauge on, PMIC watchdog off");
    }
    /* Rails (Waveshare schematic): ALDO1 and ALDO2 feed nothing; ALDO4 is
     * the panel's EPD_VCC; ALDO3 feeds the audio codecs and microphones.
     * ALDO3 must stay on even though we never use audio: the ES8311 and
     * ES7210 share this I2C bus, and unpowered they clamp SDA low, after
     * which the PMIC can't be reached to turn anything back on (0.5.10 did
     * that; only a PMIC power cycle recovers). Every wake, not just a cold
     * boot: ALDO1-2 off, ALDO3 on, the panel on for this wake
     * (pmic_sleep_prepare() turns it off again). */
    set_bits(REG_LDO_EN0, 0x0F, ALDO3_AUDIO | ALDO4_EPD, "ALDO3 (audio, I2C) and ALDO4 (panel) on, ALDO1-2 off");
    wr(REG_DATA_BUF, MARKER);
    pmic_set_state(PMIC_STATE_AWAKE);

    /* after the PMIC powers up the gauge needs a few seconds for its first
     * reading; without waiting the boot report has no battery percentage */
    int waits = configure ? 60 : 20;
    for (int i = 0; i < waits && (pmic_battery_mv() <= 0 || pmic_battery_percent() < 0); i++)
        vTaskDelay(pdMS_TO_TICKS(50));

    ESP_LOGI(TAG, "battery %d mV (%d%%), vbus %d, charging %d",
             pmic_battery_mv(), pmic_battery_percent(), pmic_vbus_present(), pmic_charging());
    return ESP_OK;
}

void pmic_set_state(int state) {
    wr(REG_DATA_BUF + 1, (uint8_t)state);
}

void pmic_sleep_prepare(void) {
    /* The panel keeps its image unpowered and is reset and initialised
     * before every refresh, so its rail can go off until the next wake. */
    set_bits(REG_LDO_EN0, ALDO4_EPD, 0, "ALDO4 (panel) off for sleep");
    pmic_set_state(PMIC_STATE_ASLEEP);
}

int pmic_battery_mv(void) {
    uint8_t st, h, l;
    if (rd(REG_STATUS1, &st) != ESP_OK || !(st & 0x08)) return -1;
    if (rd(REG_VBAT_H, &h) != ESP_OK || rd(REG_VBAT_H + 1, &l) != ESP_OK) return -1;
    int mv = ((h & 0x3F) << 8) | l;
    return mv > 2500 && mv < 4600 ? mv : -1;
}

int pmic_battery_percent(void) {
    uint8_t st, p;
    if (rd(REG_STATUS1, &st) != ESP_OK || !(st & 0x08)) return -1;
    if (rd(REG_BAT_PERCENT, &p) != ESP_OK || p > 100) return -1;
    return p;
}

bool pmic_vbus_present(void) {
    uint8_t st;
    return rd(REG_STATUS1, &st) == ESP_OK && (st & 0x20);
}

bool pmic_charging(void) {
    uint8_t st;
    return rd(REG_STATUS2, &st) == ESP_OK && ((st >> 5) & 0x03) == 0x01;
}

#elif defined(CONFIG_PP_BATTERY_ADC_GPIO) && CONFIG_PP_BATTERY_ADC_GPIO >= 0
/* No PMIC; the battery is read through a divider into an ADC1 pin
 * (CONFIG_PP_BATTERY_ADC_GPIO, ratio CONFIG_PP_BATTERY_DIVIDER_X1000). With
 * megohm resistors the pin needs a capacitor to ground to be read accurately.
 * One reading at boot, before Wi-Fi loads the cell. */
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_log.h"

static const char *TAG = "battery";
static int s_mv = -1;

/* Resting Li-ion voltage -> state of charge, roughly (no fuel gauge). */
static const struct { int mv, pct; } CURVE[] = {
    { 4150, 100 }, { 4050, 90 }, { 3970, 80 }, { 3900, 70 }, { 3840, 60 }, { 3790, 50 },
    { 3750, 40 }, { 3710, 30 }, { 3670, 20 }, { 3610, 10 }, { 3500, 5 }, { 3300, 0 },
};

esp_err_t pmic_init(bool configure) {
    (void)configure;
    adc_unit_t unit;
    adc_channel_t ch;
    adc_oneshot_unit_handle_t adc = NULL;
    adc_cali_handle_t cali = NULL;
    esp_err_t err = adc_oneshot_io_to_channel(CONFIG_PP_BATTERY_ADC_GPIO, &unit, &ch);
    if (err == ESP_OK && unit != ADC_UNIT_1) err = ESP_ERR_INVALID_ARG;   /* ADC2 is Wi-Fi's */
    adc_oneshot_unit_init_cfg_t ucfg = { .unit_id = ADC_UNIT_1 };
    if (err == ESP_OK) err = adc_oneshot_new_unit(&ucfg, &adc);
    adc_oneshot_chan_cfg_t ccfg = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    if (err == ESP_OK) err = adc_oneshot_config_channel(adc, ch, &ccfg);
    adc_cali_curve_fitting_config_t kcfg = { .unit_id = ADC_UNIT_1, .chan = ch, .atten = ADC_ATTEN_DB_12,
                                             .bitwidth = ADC_BITWIDTH_DEFAULT };
    if (err == ESP_OK) err = adc_cali_create_scheme_curve_fitting(&kcfg, &cali);
    int sum = 0, n = 0;
    for (int i = 0; err == ESP_OK && i < 16; i++) {
        int raw, mv;
        if (adc_oneshot_read(adc, ch, &raw) == ESP_OK && adc_cali_raw_to_voltage(cali, raw, &mv) == ESP_OK) {
            sum += mv;
            n++;
        }
    }
    if (cali) adc_cali_delete_scheme_curve_fitting(cali);
    if (adc) adc_oneshot_del_unit(adc);
    if (err != ESP_OK || !n) {
        ESP_LOGE(TAG, "can't read GPIO %d: %s", CONFIG_PP_BATTERY_ADC_GPIO, esp_err_to_name(err));
        return err != ESP_OK ? err : ESP_FAIL;
    }
    int mv = (int)((int64_t)sum / n * CONFIG_PP_BATTERY_DIVIDER_X1000 / 1000);
    /* no cell, or no divider: USB's charger output or a floating pin */
    s_mv = mv > 2500 && mv < 4500 ? mv : -1;
    ESP_LOGI(TAG, "battery %d mV (%d%%)", mv, pmic_battery_percent());
    return ESP_OK;
}

int pmic_battery_mv(void) { return s_mv; }

int pmic_battery_percent(void) {
    if (s_mv < 0) return -1;
    const int n = sizeof(CURVE) / sizeof(CURVE[0]);
    if (s_mv >= CURVE[0].mv) return 100;
    for (int i = 1; i < n; i++)
        if (s_mv >= CURVE[i].mv)   /* between CURVE[i] and CURVE[i-1] */
            return CURVE[i].pct + (s_mv - CURVE[i].mv) * (CURVE[i - 1].pct - CURVE[i].pct) /
                                  (CURVE[i - 1].mv - CURVE[i].mv);
    return 0;
}

bool pmic_vbus_present(void) { return false; }
bool pmic_charging(void) { return false; }
int  pmic_power_on_reason(void) { return -1; }
int  pmic_power_off_reason(void) { return -1; }
void pmic_set_state(int state) { (void)state; }
void pmic_sleep_prepare(void) {}
int  pmic_kept_power(void) { return -1; }
int  pmic_prev_state(void) { return -1; }

#else  /* no PMIC on this board: nothing to set up, no battery readings */

esp_err_t pmic_init(bool configure) { (void)configure; return ESP_ERR_NOT_SUPPORTED; }
int  pmic_battery_mv(void) { return -1; }
int  pmic_battery_percent(void) { return -1; }
bool pmic_vbus_present(void) { return false; }
bool pmic_charging(void) { return false; }
int  pmic_power_on_reason(void) { return -1; }
int  pmic_power_off_reason(void) { return -1; }
void pmic_set_state(int state) { (void)state; }
void pmic_sleep_prepare(void) {}
int  pmic_kept_power(void) { return -1; }
int  pmic_prev_state(void) { return -1; }

#endif
