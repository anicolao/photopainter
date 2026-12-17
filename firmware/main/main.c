/*
 * PhotoPainter firmware: boot, join a known Wi-Fi network and show the frame's
 * content URL (content.c), or fall back to a setup access point with a QR code
 * on the e-ink panel and a captive-portal web page for Wi-Fi configuration.
 */
#include "app.h"
#include <string.h>
#include <stdlib.h>
#include <sys/time.h>
#include "esp_log.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "mdns.h"
#include "pmic.h"
#include "epd.h"
#include "cloud.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_idf_version.h"
#include "esp_core_dump.h"
#include "esp_app_desc.h"
#include "esp_sleep.h"
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "main";

static void nvs_init(void) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "erasing NVS (%s)", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

static void start_mdns(void) {
    if (mdns_init() != ESP_OK) return;
    mdns_hostname_set(g_hostname);
    mdns_instance_name_set(g_ap_ssid);
    mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    mdns_service_add(NULL, "_photopainter", "_tcp", 80, NULL, 0);
}

static const char *reset_reason(void) {
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_EXT: return "external";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_DEEPSLEEP: return "deep-sleep wake";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_USB: return "usb";
    case ESP_RST_JTAG: return "jtag";
    default: return "unknown";
    }
}

static void add_power(cJSON *d) {
    int mv = pmic_battery_mv(), pct = pmic_battery_percent();
    if (mv > 0) cJSON_AddNumberToObject(d, "batteryMv", mv);
    if (pct >= 0) cJSON_AddNumberToObject(d, "batteryPercent", pct);
#if CONFIG_PP_BOARD_PHOTOPAINTER   /* no PMIC elsewhere: nothing to report */
    cJSON_AddBoolToObject(d, "vbus", pmic_vbus_present());
    cJSON_AddBoolToObject(d, "charging", pmic_charging());
#endif
}

/* Status heartbeat contents (called by the cloud task every 15 minutes). */
void cloud_fill_status(cJSON *d) {
    add_power(d);
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) cJSON_AddNumberToObject(d, "rssi", ap.rssi);
    cJSON_AddNumberToObject(d, "freeHeap", esp_get_free_heap_size());
}

/* If the last run panicked, summarise the saved core dump into the boot event
 * and erase it. Decode with: xtensa-esp32s3-elf-addr2line -pfiaC -e build/photopainter.elf <pc> <backtrace...> */
static void add_crash(cJSON *d) {
    if (esp_core_dump_image_check() != ESP_OK) return;
    esp_core_dump_summary_t *s = calloc(1, sizeof(*s));
    if (s && esp_core_dump_get_summary(s) == ESP_OK) {
        cJSON *c = cJSON_AddObjectToObject(d, "crash");
        char buf[16 * 11 + 1] = "";
        cJSON_AddStringToObject(c, "task", s->exc_task);
        snprintf(buf, sizeof(buf), "0x%08lx", (unsigned long)s->exc_pc);
        cJSON_AddStringToObject(c, "pc", buf);
        buf[0] = 0;
        for (uint32_t i = 0; i < s->exc_bt_info.depth && i < 16; i++)
            snprintf(buf + strlen(buf), sizeof(buf) - strlen(buf), "%s0x%08lx", i ? " " : "",
                     (unsigned long)s->exc_bt_info.bt[i]);
        cJSON_AddStringToObject(c, "backtrace", buf);
        cJSON_AddBoolToObject(c, "backtraceCorrupted", s->exc_bt_info.corrupted);
        cJSON_AddNumberToObject(c, "cause", s->ex_info.exc_cause);
        snprintf(buf, sizeof(buf), "0x%08lx", (unsigned long)s->ex_info.exc_vaddr);
        cJSON_AddStringToObject(c, "vaddr", buf);
        cJSON_AddStringToObject(c, "elf", (const char *)s->app_elf_sha256);   /* NUL-terminated hex */
        ESP_LOGW(TAG, "previous run crashed in task %s at 0x%08lx", s->exc_task, (unsigned long)s->exc_pc);
    }
    free(s);
    esp_core_dump_image_erase();
}

static void report_boot(void) {
    cJSON *d = cJSON_CreateObject();
    cJSON_AddStringToObject(d, "deviceId", g_device_id);
    cJSON_AddStringToObject(d, "fw", FW_VERSION);
    cJSON_AddStringToObject(d, "idf", esp_get_idf_version());
#if CONFIG_PP_BOARD_XIAO_13IN3E
    cJSON_AddStringToObject(d, "board", "XIAO ESP32S3 + 13.3\" e-Paper HAT+ (E)");
#elif CONFIG_PP_BOARD_XIAO_5IN65F
    cJSON_AddStringToObject(d, "board", "XIAO ESP32S3 + 5.65\" e-Paper HAT (F)");
#endif
    cJSON_AddStringToObject(d, "resetReason", reset_reason());
    add_crash(d);
    add_power(d);
    /* raw AXP2101 latches: why the PMIC last cut and restored power */
    if (pmic_power_on_reason() >= 0) cJSON_AddNumberToObject(d, "pmicOn", pmic_power_on_reason());
    if (pmic_power_off_reason() >= 0) cJSON_AddNumberToObject(d, "pmicOff", pmic_power_off_reason());
    /* did the PMIC keep power through whatever restarted us, and what was the
     * ESP doing then? Tells a battery/PMIC power loss from an ESP-only reset. */
    if (pmic_kept_power() >= 0) cJSON_AddBoolToObject(d, "pmicKept", pmic_kept_power());
    if (pmic_prev_state() >= 0)
        cJSON_AddStringToObject(d, "pmicPrev", pmic_prev_state() == PMIC_STATE_ASLEEP ? "asleep"
                                             : pmic_prev_state() == PMIC_STATE_AWAKE ? "awake" : "unknown");
    cJSON *disp = cJSON_AddObjectToObject(d, "display");
    cJSON_AddNumberToObject(disp, "width", EPD_WIDTH);
    cJSON_AddNumberToObject(disp, "height", EPD_HEIGHT);
    cJSON_AddStringToObject(disp, "palette", EPD_PALETTE);
    cloud_event("boot", d);
}

static void report_wifi(const char *ssid, const char *ip, int64_t connect_us) {
    cJSON *d = cJSON_CreateObject();
    wifi_ap_record_t ap = {0};
    esp_wifi_sta_get_ap_info(&ap);
    cJSON_AddStringToObject(d, "ssid", ssid);
    cJSON_AddNumberToObject(d, "rssi", ap.rssi);
    cJSON_AddNumberToObject(d, "channel", ap.primary);
    cJSON_AddStringToObject(d, "ip", ip);
    cJSON_AddNumberToObject(d, "connectMs", (double)(connect_us / 1000));
    cloud_event("wifiConnected", d);
}

/* After a cold boot (power button, USB plug, flash) stay reachable this long
 * for the local web UI before the first sleep. */
#define AWAKE_AFTER_COLD_BOOT_S 120

/* ------------------------------------------------------- wake schedule */

static bool clock_now(time_t *now) {
    *now = time(NULL);
    return *now > 1735689600;   /* after 2025-01-01: set by SNTP, kept through deep sleep */
}

/* Seconds until the whole hour nearest to approx_s from now (at most
 * SLEEP_LIMIT_S away), so the frame's own wakes fall on the hour. Without
 * the clock, approx_s. */
static int to_whole_hour(int approx_s) {
    time_t now;
    if (!clock_now(&now)) return approx_s;
    time_t t = (now + approx_s + 1800) / 3600 * 3600;
    if (t - now > SLEEP_LIMIT_S) t -= 3600;
    return (int)(t - now);
}

/* Seconds until the first whole hour at least margin_s from now; without the
 * clock, fallback_s. */
static int to_next_hour(int margin_s, int fallback_s) {
    time_t now;
    if (!clock_now(&now)) return fallback_s;
    return (int)((now + margin_s + 3599) / 3600 * 3600 - now);
}

static RTC_DATA_ATTR uint32_t s_wakes;   /* timer wakes since the last cold boot */
/* timer wakes that couldn't get online since the last delivered status, and why */
static RTC_DATA_ATTR uint32_t s_missed;
static RTC_DATA_ATTR char s_missed_why[64];

/* ------------------------------------------------------- wake deadline */

/* A wake normally takes well under a minute (two with a big download and a
 * refresh, more with an update). If one runs past this, a task is stuck
 * without tripping a watchdog: record where, and sleep. The next wake
 * reports it. */
#define WAKE_DEADLINE_S 240
#define DEADLINE_SLEEP_S 60

static esp_timer_handle_t s_deadline;
static const char *volatile s_stage = "boot";
static char s_stage_detail[64];
static RTC_DATA_ATTR char s_dl_stage[24], s_dl_detail[64];
static RTC_DATA_ATTR uint32_t s_dl_ms, s_dl_heap;

void app_stage(const char *stage, const char *detail) {
    strlcpy(s_stage_detail, detail ? detail : "", sizeof(s_stage_detail));
    s_stage = stage;
    ESP_LOGI(TAG, "[%s] %s (%lld ms)", stage, s_stage_detail, esp_timer_get_time() / 1000);
}

/* esp_timer task: whatever is stuck may hold Wi-Fi or I2C locks, so touch
 * neither; deep sleep powers the radio down regardless */
static void on_deadline(void *arg) {
    strlcpy(s_dl_stage, s_stage, sizeof(s_dl_stage));
    strlcpy(s_dl_detail, s_stage_detail, sizeof(s_dl_detail));
    s_dl_ms = (uint32_t)(esp_timer_get_time() / 1000);
    s_dl_heap = esp_get_free_heap_size();
    ESP_LOGE(TAG, "wake deadline: stuck at [%s] %s after %lu ms; sleeping %d s",
             s_dl_stage, s_dl_detail, (unsigned long)s_dl_ms, DEADLINE_SLEEP_S);
    esp_deep_sleep((uint64_t)DEADLINE_SLEEP_S * 1000000ULL);
}

static void deadline_arm(void) {
    const esp_timer_create_args_t a = { .callback = on_deadline, .name = "deadline" };
    if (esp_timer_create(&a, &s_deadline) == ESP_OK)
        esp_timer_start_once(s_deadline, (uint64_t)WAKE_DEADLINE_S * 1000000ULL);
}

static void deadline_disarm(void) {
    if (s_deadline) esp_timer_stop(s_deadline);
}

/* the previous wake's overrun, if any, as an event (cleared once delivered) */
static bool report_deadline(void) {
    if (!s_dl_stage[0]) return false;
    s_dl_stage[sizeof(s_dl_stage) - 1] = s_dl_detail[sizeof(s_dl_detail) - 1] = 0;
    cJSON *d = cJSON_CreateObject();
    cJSON_AddStringToObject(d, "stage", s_dl_stage);
    if (s_dl_detail[0]) cJSON_AddStringToObject(d, "detail", s_dl_detail);
    cJSON_AddNumberToObject(d, "awakeMs", s_dl_ms);
    cJSON_AddNumberToObject(d, "freeHeap", s_dl_heap);
    cJSON_AddNumberToObject(d, "deadlineS", WAKE_DEADLINE_S);
    cJSON_AddStringToObject(d, "fw", FW_VERSION);
    cloud_event("wakeDeadline", d);
    return true;
}

static void sleep_for(int seconds, const char *why) {
    ESP_LOGI(TAG, "sleeping %d s (%s), awake %lld ms", seconds, why, esp_timer_get_time() / 1000);
    if (!cloud_flush(20000)) ESP_LOGW(TAG, "sleeping with undelivered reports");
    esp_wifi_stop();
    pmic_sleep_prepare();
    esp_deep_sleep((uint64_t)seconds * 1000000ULL);
}

static bool visible(const scan_entry_t *scan, int n, const char *ssid) {
    for (int i = 0; i < n; i++)
        if (strcmp(scan[i].ssid, ssid) == 0) return true;
    return false;
}

void app_main(void) {
    ESP_LOGI(TAG, "PhotoPainter firmware %s", FW_VERSION);
    setenv("TZ", FRAME_TZ, 1);   /* local time, for the setup screen */
    tzset();
    nvs_init();
    cloud_init();  /* queue events/log lines from here on; delivered once online */
    /* A timer wake from deep sleep is routine: it reports one status record
     * (telemetry), not boot/Wi-Fi events, so the event log stays small. */
    bool woke = esp_reset_reason() == ESP_RST_DEEPSLEEP;
    if (!woke) s_dl_stage[0] = 0;   /* RTC memory: only a timer wake carries a record over */
    deadline_arm();
    bool overran = report_deadline();
    /* panel power rails must be on before any refresh; the PMIC keeps its
     * settings through deep sleep, so only a cold boot writes them */
    pmic_init(!woke);
    wifi_mgr_init();
    if (woke) s_wakes++;
    else { s_wakes = 0; s_missed = 0; s_missed_why[0] = 0; report_boot(); }
    /* After a power cycle or reset (not our own restart, e.g. after an
     * update) don't trust the record of what the panel shows: the reset may
     * have cut a refresh short, or the panel may have been reconnected (a
     * refresh with the ribbon reversed still "succeeds"). Redraw instead. */
    if (!woke && esp_reset_reason() != ESP_RST_SW) netstore_set_str("last_screen", "");
    ota_boot();

    static saved_net_t saved[MAX_SAVED];
    static scan_entry_t scan[MAX_SCAN];
    int n_saved = netstore_load(saved, MAX_SAVED);
    int n_scan = wifi_mgr_scan(scan, MAX_SCAN);

    setup_info_t info = { .reason = SETUP_FIRST_BOOT };
    if (n_saved > 0) {
        bool any_visible = false;
        for (int attempt = 0; attempt < 2 && !any_visible; attempt++) {
            if (attempt) {
                vTaskDelay(pdMS_TO_TICKS(3000));
                n_scan = wifi_mgr_scan(scan, MAX_SCAN);
            }
            for (int i = 0; i < n_saved; i++) any_visible |= visible(scan, n_scan, saved[i].ssid);
        }
        /* try visible saved networks, in scan (signal) order */
        for (int s = 0; s < n_scan; s++) {
            for (int i = 0; i < n_saved; i++) {
                if (strcmp(scan[s].ssid, saved[i].ssid) != 0) continue;
                uint8_t r = 0;
                int64_t t0 = esp_timer_get_time();
                app_stage("wifi", saved[i].ssid);
                if (wifi_mgr_connect(saved[i].ssid, saved[i].pass, 20000, &r)) {
                    char ip[16];
                    wifi_mgr_ip(ip, sizeof(ip));
                    int64_t connect_us = esp_timer_get_time() - t0;
                    ESP_LOGI(TAG, "online: '%s' %s", saved[i].ssid, ip);
                    if (!woke) {
                        report_wifi(saved[i].ssid, ip, connect_us);
                        char note[160];
                        if (netstore_get_str("note", note, sizeof(note)) && note[0]) {
                            cloud_log('I', "setup", note);
                            netstore_set_str("note", "");
                        }
                    }
                    cloud_start();
                    if (!woke) {
                        start_mdns();
                        portal_set_scan(scan, n_scan);
                        portal_start(false);
                    }
                    /* updates first: whatever goes wrong later in a wake, a fix can still arrive */
                    app_stage("ota", NULL);
                    ota_check(!woke, s_wakes);
                    int sleep_s = content_run(saved[i].ssid, ip);   /* content, or the Connected screen */
                    /* the server's time if sooner, else our own heartbeat, on the hour */
                    int beat = to_whole_hour(HEARTBEAT_S);
                    if (sleep_s > beat) sleep_s = beat;
                    app_stage("report", NULL);
                    cJSON *st = cJSON_CreateObject();
                    cJSON_AddStringToObject(st, "wake", woke ? "timer" : reset_reason());
                    cJSON_AddNumberToObject(st, "wakes", s_wakes);
                    cJSON_AddNumberToObject(st, "connectMs", (double)(connect_us / 1000));
                    cJSON_AddNumberToObject(st, "awakeMs", (double)(esp_timer_get_time() / 1000));
                    cJSON_AddNumberToObject(st, "sleepS", sleep_s);
                    if (s_missed) {
                        cJSON_AddNumberToObject(st, "missedWakes", s_missed);
                        cJSON_AddStringToObject(st, "missedWhy", s_missed_why);
                    }
                    cloud_status_now(st);
                    if (cloud_flush(20000)) {
                        s_missed = 0; s_missed_why[0] = 0;
                        if (overran) s_dl_stage[0] = 0;
                        ota_mark_healthy();   /* a new image has proved itself: keep it */
                    }
                    app_stage("sleep", NULL);
                    if (!woke) {
                        deadline_disarm();   /* awake on purpose, for the local web UI */
                        ESP_LOGI(TAG, "cold boot: staying awake %d s for the local web UI", AWAKE_AFTER_COLD_BOOT_S);
                        vTaskDelay(pdMS_TO_TICKS(AWAKE_AFTER_COLD_BOOT_S * 1000));
                    }
                    sleep_for(sleep_s, "next content check");
                }
                info.failed[info.n_failed] = saved[i].ssid;
                info.failed_why[info.n_failed++] = wifi_mgr_reason_str(r);
            }
        }
        for (int i = 0; i < n_saved; i++)
            if (!visible(scan, n_scan, saved[i].ssid)) info.missing[info.n_missing++] = saved[i].ssid;
        info.reason = info.n_failed ? SETUP_CONNECT_FAILED : SETUP_NOT_FOUND;
    }

    if (woke) {
        /* no Wi-Fi: show the setup screen (with when it is open) and open setup for a while */
        ESP_LOGW(TAG, "no Wi-Fi on timer wake; opening setup for %d min", SETUP_OPEN_S / 60);
        s_missed++;
        if (info.n_failed) snprintf(s_missed_why, sizeof(s_missed_why), "%s: %s", info.failed[0], info.failed_why[0]);
        else snprintf(s_missed_why, sizeof(s_missed_why), "no saved network visible (%d networks seen)", n_scan);
    }

    /* Setup mode (stays awake) */
    static scan_entry_t nearby[MAX_SCAN];
    for (int s = 0; s < n_scan; s++) {
        bool is_saved = false;
        for (int i = 0; i < n_saved; i++) is_saved |= strcmp(scan[s].ssid, saved[i].ssid) == 0;
        if (!is_saved) nearby[info.n_nearby++] = scan[s];
    }
    info.nearby = nearby;
    /* Open for a while, then sleep until the next whole hour and try the
     * saved networks again: someone who has to fix the Wi-Fi knows when to
     * come back. A visitor keeps it open until they have been gone a while. */
    int open_s = woke ? SETUP_OPEN_S : SETUP_OPEN_COLD_S;
    time_t now;
    info.open_min = open_s / 60;
    if (clock_now(&now)) {
        info.open_until = now + open_s;
        info.next_open = (info.open_until + 5 * 60 + 3599) / 3600 * 3600;   /* as to_next_hour, then */
    }
    ESP_LOGI(TAG, "entering setup mode (reason %d) for %d min", info.reason, info.open_min);
    deadline_disarm();   /* setup mode stays awake on purpose */
    app_stage("setup", NULL);
    wifi_mgr_start_ap();
    portal_set_scan(scan, n_scan);
    portal_start(true);
    screen_setup(&info);
    ESP_LOGI(TAG, "setup ready: join '%s' (password '%s'), open http://192.168.4.1/", g_ap_ssid, g_ap_pass);
    int64_t close_us = esp_timer_get_time() + (int64_t)open_s * 1000000;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        int64_t t = esp_timer_get_time();
        if (wifi_mgr_ap_clients() > 0 && t + (int64_t)SETUP_OPEN_S * 1000000 > close_us)
            close_us = t + (int64_t)SETUP_OPEN_S * 1000000;
        if (t > close_us) sleep_for(to_next_hour(5 * 60, 3600 - open_s), "setup unused");
    }
}
