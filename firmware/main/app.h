#pragma once
#include <time.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_wifi_types.h"

#define FW_VERSION "0.5.12"
#define MAX_SAVED 8
#define MAX_SCAN  20

/* ---- netstore.c: persistent list of known Wi-Fi networks (NVS) ---- */
typedef struct {
    char ssid[33];
    char pass[65];
} saved_net_t;

int  netstore_load(saved_net_t *out, int max);          /* returns count */
bool netstore_add(const char *ssid, const char *pass);  /* most recent first */
bool netstore_forget(const char *ssid);
/* Setup-AP password: generated once, stable across boots. */
void netstore_ap_password(char *out, size_t len);
bool netstore_get_str(const char *key, char *out, size_t len);
void netstore_set_str(const char *key, const char *val);

/* ---- wifi_mgr.c ---- */
typedef struct {
    char ssid[33];
    int8_t rssi;
    wifi_auth_mode_t auth;
} scan_entry_t;

typedef enum {
    SETUP_FIRST_BOOT,       /* no saved networks */
    SETUP_NOT_FOUND,        /* saved networks, none visible */
    SETUP_CONNECT_FAILED,   /* visible saved networks failed */
} setup_reason_t;

extern char g_device_id[5];      /* e.g. "9FE0" */
extern char g_ap_ssid[33];
extern char g_ap_pass[17];
extern char g_hostname[32];

void wifi_mgr_init(void);
int  wifi_mgr_scan(scan_entry_t *out, int max);         /* sorted by RSSI, deduped */
/* Blocking connect attempt. Returns true on IP. *reason gets the last
 * disconnect reason code on failure. */
bool wifi_mgr_connect(const char *ssid, const char *pass, int timeout_ms, uint8_t *reason);
void wifi_mgr_start_ap(void);
int  wifi_mgr_ap_clients(void);                          /* stations on our setup network */
bool wifi_mgr_is_connected(void);
void wifi_mgr_ip(char *out, size_t len);
const char *wifi_mgr_reason_str(uint8_t reason);

/* ---- portal.c ---- */
void portal_start(bool setup_mode);
void portal_set_scan(const scan_entry_t *list, int n);

/* ---- screens.c ---- */
typedef struct {
    setup_reason_t reason;
    const scan_entry_t *nearby; int n_nearby;      /* visible, not saved */
    const char *missing[MAX_SAVED]; int n_missing; /* saved, not visible */
    const char *failed[MAX_SAVED]; int n_failed;   /* saved, visible, failed */
    const char *failed_why[MAX_SAVED];
    int open_min;          /* setup stays open this long without a visitor */
    time_t open_until;     /* ... until then, and opens again at next_open */
    time_t next_open;      /* (both 0: the clock isn't set) */
} setup_info_t;

void screen_setup(const setup_info_t *info);
void screen_connected(const char *ssid, const char *ip);
/* Does the panel show exactly this screen (signature), or any fetched content? */
bool screen_is(const char *sig);
bool screen_shows_content(void);
/* Refresh with the framebuffer as already drawn; reports displayRefreshed
 * (screen "content") with extra fields and the image attached. Takes extra. */
struct cJSON;
void screen_show_content(const char *sig, struct cJSON *extra, const char *image_id, const uint8_t *png, size_t len);

/* ---- png.c ---- */
/* Decode an indexed PNG of exactly the panel size into the framebuffer. */
bool png_to_framebuffer(const uint8_t *png, size_t len, char *err, size_t errlen);

/* ---- content.c ---- */
/* Wake schedule. The frame wakes on its own every HEARTBEAT_S, moved to the
 * nearest whole hour (so its wakes are predictable: 10:00, 13:00, ...), or
 * sooner when the content server's X-Next-Wake-In asks (the weight chart:
 * 07:00, then every few minutes until the day's reading is in). Never longer
 * than SLEEP_LIMIT_S. */
#define HEARTBEAT_S   (3 * 3600)
#define SLEEP_LIMIT_S (3 * 3600 + 30 * 60)
/* What content_run returns when the server sets no schedule. */
#define CONTENT_MAX_SLEEP_S SLEEP_LIMIT_S
/* Without Wi-Fi the frame shows the setup screen and opens its setup network
 * for this long (longer after a cold boot, when someone is likely at hand),
 * then sleeps until the next whole hour and tries again. */
#define SETUP_OPEN_S      (10 * 60)
#define SETUP_OPEN_COLD_S (30 * 60)
/* Local time for the times shown on the setup screen (POSIX TZ). */
#define FRAME_TZ "EST5EDT,M3.2.0,M11.1.0"
/* Show the frame's content URL (or the Connected screen) once; blocks and
 * returns seconds until the next check: the sooner of the server's
 * X-Next-Wake-In and CONTENT_MAX_SLEEP_S. */
int content_run(const char *ssid, const char *ip);
/* Where this wake has got to (stage, plus a detail such as a host): reported
 * by the next wake if this one overruns its deadline. */
void app_stage(const char *stage, const char *detail);

/* ---- ota.c: over-the-air updates (docs/OTA_DESIGN.md) ---- */
/* Timer wakes between update checks (a cold boot always checks): every wake,
 * now that wakes are hours apart. */
#define OTA_EVERY_WAKES 1
/* At startup: note whether this image is on probation, report a rollback. */
void ota_boot(void);
/* This image works (online, status delivered): cancel the rollback. */
void ota_mark_healthy(void);
/* Install the board's published version if it differs; restarts on success. */
void ota_check(bool cold, uint32_t wakes);
