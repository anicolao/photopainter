/*
 * PhotoPainter firmware, stage 1: boot, join a known Wi-Fi network, or
 * fall back to a setup access point with a QR code on the e-ink panel and a
 * captive-portal web page for Wi-Fi configuration.
 */
#include "app.h"
#include <string.h>
#include "esp_log.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "mdns.h"
#include "pmic.h"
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

static bool visible(const scan_entry_t *scan, int n, const char *ssid) {
    for (int i = 0; i < n; i++)
        if (strcmp(scan[i].ssid, ssid) == 0) return true;
    return false;
}

void app_main(void) {
    ESP_LOGI(TAG, "PhotoPainter firmware %s", FW_VERSION);
    nvs_init();
    pmic_init();   /* panel power rails must be on before any refresh */
    wifi_mgr_init();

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
                if (wifi_mgr_connect(saved[i].ssid, saved[i].pass, 20000, &r)) {
                    char ip[16];
                    wifi_mgr_ip(ip, sizeof(ip));
                    ESP_LOGI(TAG, "online: '%s' %s", saved[i].ssid, ip);
                    start_mdns();
                    portal_set_scan(scan, n_scan);
                    portal_start(false);
                    screen_connected(saved[i].ssid, ip);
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
