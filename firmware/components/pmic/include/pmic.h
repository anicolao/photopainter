/* Minimal AXP2101 PMIC support for the PhotoPainter (I2C SDA 47 / SCL 48, addr 0x34).
 * Boards without the PMIC (CONFIG_PP_BOARD_PHOTOPAINTER unset) get stubs that
 * report every reading as unavailable, except the battery voltage and charge
 * where a divider is fitted (CONFIG_PP_BATTERY_ADC_GPIO). */
#pragma once
#include <stdbool.h>
#include "esp_err.h"

/* Recover the I2C bus, verify the chip answers consistently, and (configure:
 * on a cold boot) set the charger and the 3.3 V rails the board's peripherals
 * run from. Every init turns the panel's and the audio codecs' rails on (the
 * codecs share the I2C bus and clamp it when unpowered) and the unused rails
 * off. If the bus can't be verified nothing
 * is written and the battery readers below return "unavailable". */
esp_err_t pmic_init(bool configure);
/* Battery voltage in mV, or -1 if unavailable / no battery / implausible. */
int  pmic_battery_mv(void);
/* Fuel-gauge state of charge 0..100, or -1. */
int  pmic_battery_percent(void);
bool pmic_vbus_present(void);
bool pmic_charging(void);

/* AXP2101 power-on source / power-off cause registers as read at boot (raw), or -1. */
int pmic_power_on_reason(void);
int pmic_power_off_reason(void);

/* What we last told the PMIC we were doing; kept in its scratch registers,
 * which survive an ESP reset but not a PMIC power loss. */
enum { PMIC_STATE_AWAKE = 1, PMIC_STATE_ASLEEP = 2 };
void pmic_set_state(int state);
/* Just before deep sleep: turn off the panel's rail (pmic_init turns it back
 * on) and record PMIC_STATE_ASLEEP. */
void pmic_sleep_prepare(void);
/* At init: 1 if our marker survived (the PMIC kept power since we last ran),
 * 0 if not (it powered up fresh), -1 unknown. */
int pmic_kept_power(void);
/* At init, if kept: the state recorded by the previous run, else -1. */
int pmic_prev_state(void);
