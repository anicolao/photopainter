/*
 * PhotoPainter firmware: boot, join a known Wi-Fi network and show the frame's
 * content URL (content.c), or fall back to a setup access point with a QR code
 * on the e-ink panel and a captive-portal web page for Wi-Fi configuration.
 */
#include "app.h"
#include <string.h>
#include "esp_log.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "mdns.h"
#include "pmic.h"
#include "cloud.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_idf_version.h"
#include "esp_core_dump.h"
#include "esp_app_desc.h"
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
    cJSON_AddBoolToObject(d, "vbus", pmic_vbus_present());
    cJSON_AddBoolToObject(d, "charging", pmic_charging());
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
    cJSON_AddStringToObject(d, "resetReason", reset_reason());
    add_crash(d);
    add_power(d);
    /* raw AXP2101 latches: why the PMIC last cut and restored power */
    if (pmic_power_on_reason() >= 0) cJSON_AddNumberToObject(d, "pmicOn", pmic_power_on_reason());
    if (pmic_power_off_reason() >= 0) cJSON_AddNumberToObject(d, "pmicOff", pmic_power_off_reason());
    cJSON *disp = cJSON_AddObjectToObject(d, "display");
    cJSON_AddNumberToObject(disp, "width", 800);
    cJSON_AddNumberToObject(disp, "height", 480);
    cJSON_AddStringToObject(disp, "palette", "spectra6");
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

static bool visible(const scan_entry_t *scan, int n, const char *ssid) {
    for (int i = 0; i < n; i++)
        if (strcmp(scan[i].ssid, ssid) == 0) return true;
    return false;
}

void app_main(void) {
    ESP_LOGI(TAG, "PhotoPainter firmware %s", FW_VERSION);
    nvs_init();
    cloud_init();  /* queue events/log lines from here on; delivered once online */
    pmic_init();   /* panel power rails must be on before any refresh */
    wifi_mgr_init();
    report_boot();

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
                if (wifi_mgr_connect(saved[i].ssid, saved[i].pass, 20000, &r)) {
                    char ip[16];
                    wifi_mgr_ip(ip, sizeof(ip));
                    ESP_LOGI(TAG, "online: '%s' %s", saved[i].ssid, ip);
                    report_wifi(saved[i].ssid, ip, esp_timer_get_time() - t0);
                    char note[160];
                    if (netstore_get_str("note", note, sizeof(note))) {
                        cloud_log('I', "setup", note);
                        netstore_set_str("note", "");
                    }
                    cloud_start();
                    start_mdns();
                    portal_set_scan(scan, n_scan);
                    portal_start(false);
                    content_start(saved[i].ssid, ip);   /* content, or the Connected screen */
                    return;   /* stay awake serving the web UI (no sleep policy yet) */
                }
                info.failed[info.n_failed] = saved[i].ssid;
                info.failed_why[info.n_failed++] = wifi_mgr_reason_str(r);
            }
        }
        for (int i = 0; i < n_saved; i++)
            if (!visible(scan, n_scan, saved[i].ssid)) info.missing[info.n_missing++] = saved[i].ssid;
        info.reason = info.n_failed ? SETUP_CONNECT_FAILED : SETUP_NOT_FOUND;
    }

    /* Setup mode */
    static scan_entry_t nearby[MAX_SCAN];
    for (int s = 0; s < n_scan; s++) {
        bool is_saved = false;
        for (int i = 0; i < n_saved; i++) is_saved |= strcmp(scan[s].ssid, saved[i].ssid) == 0;
        if (!is_saved) nearby[info.n_nearby++] = scan[s];
    }
    info.nearby = nearby;
    ESP_LOGI(TAG, "entering setup mode (reason %d)", info.reason);
    wifi_mgr_start_ap();
    portal_set_scan(scan, n_scan);
    portal_start(true);
    screen_setup(&info);
    ESP_LOGI(TAG, "setup ready: join '%s' (password '%s'), open http://192.168.4.1/", g_ap_ssid, g_ap_pass);
}
