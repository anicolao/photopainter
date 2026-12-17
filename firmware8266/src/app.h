#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "store.h"

#define FW_VERSION "0.3.13-esp8266"
#define MAX_SCAN 16

extern char g_device_id[5];      /* e.g. "9FE0" */
extern char g_ap_ssid[33];
extern char g_ap_pass[17];
extern char g_hostname[32];

typedef struct {
    char ssid[33];
    int8_t rssi;
    bool secure;
} scan_entry_t;

/* ---- screens.cpp ---- */
typedef enum {
    SETUP_FIRST_BOOT,       /* no saved networks */
    SETUP_NOT_FOUND,        /* saved networks, none visible */
    SETUP_CONNECT_FAILED,   /* visible saved networks failed */
} setup_reason_t;

typedef struct {
    setup_reason_t reason;
    const scan_entry_t *nearby; int n_nearby;      /* visible, not saved */
    const char *missing[MAX_SAVED]; int n_missing; /* saved, not visible */
    const char *failed[MAX_SAVED]; int n_failed;   /* saved, visible, failed */
    const char *failed_why[MAX_SAVED];
} setup_info_t;

void screen_setup(const setup_info_t *info);
void screen_connected(const char *ssid, const char *ip);
bool screen_is(const char *sig);
bool screen_shows_content(void);
/* Refresh with the framebuffer as drawn (then free it); reports
 * displayRefreshed with extra fields and the image attached. Takes extra. */
struct cJSON;
void screen_show_content(const char *sig, struct cJSON *extra, const char *image_id, const uint8_t *png, size_t len);

/* ---- content.cpp ---- */
/* Show the frame's content URL (or the Connected screen) once; returns
 * seconds until the next check. */
int content_step(const char *ssid, const char *ip);

/* ---- portal.cpp ---- */
void portal_start(bool setup_mode);
void portal_set_scan(const scan_entry_t *list, int n);
void portal_loop(void);

/* ---- app.cpp ---- */
int wifi_scan(scan_entry_t *out, int max);   /* sorted by RSSI, deduped */

/* ---- ota.cpp: over-the-air updates (docs/OTA_DESIGN.md) ---- */
/* Timer wakes between update checks (a cold boot always checks): every wake,
 * now that wakes are hours apart. */
#define OTA_EVERY_WAKES 1
/* Install the board's published version if it differs; restarts on success. */
void ota_check(bool cold, uint32_t wakes, uint32_t supply_mv);
/* Save the wall clock (plus secs_ahead) for the next start; see app.cpp. */
void app_remember_clock(uint32_t secs_ahead);
/* Where this wake has got to (stage, plus a detail such as a host): reported
 * by the next wake if this one overruns its deadline. */
void app_stage(const char *stage, const char *detail);
