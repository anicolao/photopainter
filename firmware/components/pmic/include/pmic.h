/* Minimal AXP2101 PMIC support for the PhotoPainter (I2C SDA 47 / SCL 48, addr 0x34). */
#pragma once
#include <stdbool.h>
#include "esp_err.h"

/* Enable the 3.3 V rails the board's peripherals (incl. the e-paper panel) run from. */
esp_err_t pmic_init(void);
/* Battery voltage in mV, or -1 if unavailable / no battery. */
int  pmic_battery_mv(void);
/* Fuel-gauge state of charge 0..100, or -1. */
int  pmic_battery_percent(void);
bool pmic_vbus_present(void);
bool pmic_charging(void);

/* AXP2101 power-on source / power-off cause registers as read at boot (raw), or -1. */
int pmic_power_on_reason(void);
int pmic_power_off_reason(void);
