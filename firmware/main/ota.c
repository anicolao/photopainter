/*
 * Over-the-air updates (docs/OTA_DESIGN.md).
 *
 * The admin site publishes signed builds and a manifest naming the version
 * each board should run. On a cold boot and every OTA_EVERY_WAKES timer wakes
 * the frame reads the manifest; if its board's version differs from ours and
 * hasn't failed here before, it downloads the image into the other OTA slot
 * and restarts into it. esp_ota_end() rejects any image not signed with the
 * key that signed the running app (CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT).
 *
 * A new image boots "pending verify" and must call ota_mark_healthy() (after
 * it has delivered a status record); otherwise the bootloader goes back to
 * the previous image on the next reset, and that image reports the rollback
 * and leaves the failed version alone.
 */
#include "app.h"
#include <string.h>
#include "cloud.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "ota";

#define SITE       "https://anicolao.github.io/photopainter/firmware/"
#define MANIFEST   SITE "manifest.json"
#define MAX_TRIES  3

#if CONFIG_PP_BOARD_XIAO_13IN3E
#define OTA_BOARD "xiao13in3e"
#elif CONFIG_PP_BOARD_XIAO_5IN65F
#define OTA_BOARD "xiao5in65f"
#else
#define OTA_BOARD "photopainter"
#endif

static bool s_pending;

void ota_boot(void) {
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    s_pending = esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
    if (s_pending) ESP_LOGI(TAG, "new firmware %s on probation until it reports in", FW_VERSION);

    /* did the bootloader just abandon an update? report it once */
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    esp_app_desc_t d;
    if (bad && esp_ota_get_partition_description(bad, &d) == ESP_OK) {
        char seen[32] = "";
        netstore_get_str("ota_bad", seen, sizeof(seen));
        if (strcmp(seen, d.version) != 0) {
            netstore_set_str("ota_bad", d.version);
            ESP_LOGW(TAG, "firmware %s failed to start; back on %s", d.version, FW_VERSION);
            cJSON *e = cJSON_CreateObject();
            cJSON_AddStringToObject(e, "failed", d.version);
            cJSON_AddStringToObject(e, "running", FW_VERSION);
            cloud_event("firmwareRollback", e);
        }
    }
}

void ota_mark_healthy(void) {
    if (!s_pending) return;
    if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
        s_pending = false;
        netstore_set_str("ota_try", "");   /* a new release counts as failed until here */
        ESP_LOGI(TAG, "firmware %s confirmed", FW_VERSION);
    }
}

/* GET the manifest into buf; returns the parsed JSON or NULL. */
static cJSON *get_manifest(void) {
    esp_http_client_config_t cfg = {
        .url = MANIFEST,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 15000,
        .buffer_size = 2048,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    cJSON *j = NULL;
    static char buf[8192];
    if (esp_http_client_open(c, 0) == ESP_OK) {
        int64_t len = esp_http_client_fetch_headers(c);
        int status = esp_http_client_get_status_code(c);
        int n = 0, r;
        while (n < (int)sizeof(buf) - 1 && (r = esp_http_client_read(c, buf + n, sizeof(buf) - 1 - n)) > 0) n += r;
        buf[n] = 0;
        if (status == 200 && (len < 0 || n == len)) j = cJSON_Parse(buf);
        else ESP_LOGW(TAG, "manifest: HTTP %d, %d of %lld bytes", status, n, (long long)len);
    } else {
        ESP_LOGW(TAG, "manifest: can't connect");
    }
    esp_http_client_cleanup(c);
    return j;
}

/* version:count of attempts not yet confirmed by the new image, so a bad
 * release isn't retried forever (cleared by ota_mark_healthy) */
static int tries(const char *version) {
    char v[48] = "";
    netstore_get_str("ota_try", v, sizeof(v));
    char *colon = strrchr(v, ':');
    if (!colon) return 0;
    *colon = 0;
    return strcmp(v, version) == 0 ? atoi(colon + 1) : 0;
}

static void set_tries(const char *version, int n) {
    char v[48];
    snprintf(v, sizeof(v), "%s:%d", version, n);
    netstore_set_str("ota_try", v);
}

void ota_check(bool cold, uint32_t wakes) {
    if (!cold && wakes % OTA_EVERY_WAKES != 0) return;
    if (s_pending) return;   /* not until this firmware has proved itself */
    cJSON *m = get_manifest();
    if (!m) return;
    cJSON *b = cJSON_GetObjectItem(cJSON_GetObjectItem(m, "boards"), OTA_BOARD);
    const char *version = cJSON_GetStringValue(cJSON_GetObjectItem(b, "version"));
    const char *path = cJSON_GetStringValue(cJSON_GetObjectItem(b, "path"));
    char want[32] = "", url[160] = "";
    if (version && path && strlen(version) < sizeof(want) && !strstr(path, "..") && path[0] != '/') {
        strlcpy(want, version, sizeof(want));
        snprintf(url, sizeof(url), SITE "%s", path);
    }
    cJSON_Delete(m);
    if (!want[0]) { ESP_LOGW(TAG, "manifest has no usable entry for %s", OTA_BOARD); return; }
    if (strcmp(want, FW_VERSION) == 0) { ESP_LOGI(TAG, "firmware %s is current", FW_VERSION); return; }

    char bad[32] = "";
    netstore_get_str("ota_bad", bad, sizeof(bad));
    if (strcmp(bad, want) == 0) { ESP_LOGI(TAG, "skipping %s: it failed to start here", want); return; }
    int n = tries(want);
    if (n >= MAX_TRIES) { ESP_LOGI(TAG, "skipping %s: %d failed attempts", want, n); return; }
    set_tries(want, n + 1);

    ESP_LOGI(TAG, "updating %s -> %s", FW_VERSION, want);
    int64_t t0 = esp_timer_get_time();
    esp_http_client_config_t http = {
        .url = url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 30000,
        .buffer_size = 4096,
        .keep_alive_enable = true,
    };
    esp_https_ota_config_t cfg = { .http_config = &http };
    esp_https_ota_handle_t h = NULL;
    app_stage("ota-download", version);   /* cut off mid-download: the partial image is never booted */
    esp_err_t err = esp_https_ota_begin(&cfg, &h);
    int bytes = 0;
    if (err == ESP_OK) {
        while ((err = esp_https_ota_perform(h)) == ESP_ERR_HTTPS_OTA_IN_PROGRESS) {}
        bytes = esp_https_ota_get_image_len_read(h);
        if (err == ESP_OK && !esp_https_ota_is_complete_data_received(h)) err = ESP_ERR_INVALID_SIZE;
        if (err == ESP_OK) err = esp_https_ota_finish(h);   /* verifies the image and its signature */
        else esp_https_ota_abort(h);
    }
    int ms = (int)((esp_timer_get_time() - t0) / 1000);

    cJSON *e = cJSON_CreateObject();
    cJSON_AddStringToObject(e, "from", FW_VERSION);
    cJSON_AddStringToObject(e, "to", want);
    cJSON_AddBoolToObject(e, "ok", err == ESP_OK);
    if (err != ESP_OK) cJSON_AddStringToObject(e, "error", esp_err_to_name(err));
    cJSON_AddNumberToObject(e, "bytes", bytes);
    cJSON_AddNumberToObject(e, "ms", ms);
    cloud_event("firmwareUpdate", e);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "update to %s failed: %s (%d bytes, %d ms)", want, esp_err_to_name(err), bytes, ms);
        return;
    }
    ESP_LOGI(TAG, "installed %s (%d bytes, %d ms); restarting", want, bytes, ms);
    cloud_flush(20000);
    esp_restart();
}
