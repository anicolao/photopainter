/*
 * Content: show the image at the frame's content URL (set on the admin site).
 *
 * Loop: look up the latest contentUrlSet event, GET the URL (with
 * If-None-Match when the panel still shows that URL's last image), decode the
 * PNG into the framebuffer and refresh. Then wait for the sooner of the
 * server's X-Next-Wake-In and the heartbeat. The frame stays awake for now;
 * deep sleep between fetches comes later.
 *
 * The panel keeps its image without power, and the screen signature
 * ("png|<sha256 prefix>") survives reboots, so a reboot with unchanged content
 * neither redraws nor reports anything new.
 */
#include "app.h"
#include <string.h>
#include <stdio.h>
#include <strings.h>
#include "cloud.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "mbedtls/sha256.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "content";

#define HEARTBEAT_S   (15 * 60)   /* matches the status heartbeat */
#define MIN_WAIT_S    60
#define ERROR_WAIT_S  (5 * 60)
#define MAX_IMAGE     (512 * 1024)
#define MAX_URL       2048
#define MAX_STORED_IMAGE (64 * 1024)   /* larger images are shown but not uploaded */

static char s_ssid[33], s_ip[16];

typedef struct {
    uint8_t *buf;
    size_t len;
    bool overflow;
    char etag[96];
    char ctype[64];
    int wake_in;   /* seconds, -1 if absent */
} download_t;

static esp_err_t on_http(esp_http_client_event_t *e) {
    download_t *d = e->user_data;
    if (e->event_id == HTTP_EVENT_ON_HEADER) {
        if (!strcasecmp(e->header_key, "ETag")) strlcpy(d->etag, e->header_value, sizeof(d->etag));
        else if (!strcasecmp(e->header_key, "Content-Type")) strlcpy(d->ctype, e->header_value, sizeof(d->ctype));
        else if (!strcasecmp(e->header_key, "X-Next-Wake-In")) d->wake_in = atoi(e->header_value);
    } else if (e->event_id == HTTP_EVENT_ON_DATA) {
        if (d->len + e->data_len > MAX_IMAGE) d->overflow = true;
        else { memcpy(d->buf + d->len, e->data, e->data_len); d->len += e->data_len; }
    }
    return ESP_OK;
}

/* One failure report per distinct problem, not one per retry, and one
 * recovery report when content works again. */
static char s_last_failure[160];

static void report_ok(const char *url) {
    if (!s_last_failure[0]) return;
    s_last_failure[0] = 0;
    cJSON *d = cJSON_CreateObject();
    cJSON_AddStringToObject(d, "url", url);
    cloud_event("contentRecovered", d);
}

static void report_failure(const char *url, int status, const char *error) {
    char key[sizeof(s_last_failure)];
    snprintf(key, sizeof(key), "%d|%s", status, error);
    ESP_LOGW(TAG, "%s (HTTP %d)", error, status);
    if (strcmp(key, s_last_failure) == 0) return;
    strlcpy(s_last_failure, key, sizeof(s_last_failure));
    cJSON *d = cJSON_CreateObject();
    cJSON_AddStringToObject(d, "url", url);
    cJSON_AddNumberToObject(d, "status", status);
    cJSON_AddStringToObject(d, "error", error);
    cloud_event("contentFailed", d);
}

/* Fetch and show; returns seconds until the next fetch is due. */
static int fetch_and_show(const char *url) {
    download_t d = { .wake_in = -1 };
    d.buf = heap_caps_malloc(MAX_IMAGE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!d.buf) return ERROR_WAIT_S;

    /* conditional GET only if the panel still shows this URL's image */
    char *stored_url = calloc(1, MAX_URL + 1), etag[96] = "";
    bool cond = stored_url && screen_shows_content() && netstore_get_str("c_url", stored_url, MAX_URL + 1) &&
                strcmp(stored_url, url) == 0 && netstore_get_str("c_etag", etag, sizeof(etag)) && etag[0];
    free(stored_url);

    esp_http_client_config_t cfg = {
        .url = url, .timeout_ms = 30000, .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = on_http, .user_data = &d, .buffer_size = 2048, .max_redirection_count = 5,
        .user_agent = "PhotoPainter/" FW_VERSION,
    };
    int64_t t0 = esp_timer_get_time();
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) { heap_caps_free(d.buf); return ERROR_WAIT_S; }
    if (cond) esp_http_client_set_header(c, "If-None-Match", etag);
    esp_err_t err = esp_http_client_perform(c);
    int status = err == ESP_OK ? esp_http_client_get_status_code(c) : -1;
    esp_http_client_cleanup(c);
    int fetch_ms = (int)((esp_timer_get_time() - t0) / 1000);
    int wait = d.wake_in > 0 ? d.wake_in : HEARTBEAT_S;

    if (status == 304) {
        ESP_LOGI(TAG, "unchanged (304); next check in %d s", wait);
        report_ok(url);
    } else if (status != 200) {
        char msg[96];
        if (status < 0) snprintf(msg, sizeof(msg), "fetch failed: %s", esp_err_to_name(err));
        else snprintf(msg, sizeof(msg), "server returned HTTP %d", status);
        report_failure(url, status, msg);
        if (d.wake_in <= 0) wait = ERROR_WAIT_S;
    } else if (d.overflow) {
        report_failure(url, status, "image larger than 512 KB");
    } else {
        /* content-addressed image ID: first 128 bits of SHA-256, hex */
        uint8_t hash[32];
        mbedtls_sha256(d.buf, d.len, hash, 0);
        char id[33], sig[40];
        for (int i = 0; i < 16; i++) sprintf(id + 2 * i, "%02x", hash[i]);
        snprintf(sig, sizeof(sig), "png|%s", id);
        if (screen_is(sig)) {
            ESP_LOGI(TAG, "panel already shows image %s; next check in %d s", id, wait);
            netstore_set_str("c_url", url);
            netstore_set_str("c_etag", d.etag);
            report_ok(url);
        } else {
            char perr[96];
            if (!png_to_framebuffer(d.buf, d.len, perr, sizeof(perr))) {
                report_failure(url, status, perr);
            } else {
                ESP_LOGI(TAG, "showing image %s (%u bytes, fetched in %d ms); next check in %d s",
                         id, (unsigned)d.len, fetch_ms, wait);
                cJSON *x = cJSON_CreateObject();
                cJSON_AddStringToObject(x, "url", url);
                cJSON_AddStringToObject(x, "image", id);
                cJSON_AddNumberToObject(x, "bytes", (double)d.len);
                cJSON_AddNumberToObject(x, "fetchMs", fetch_ms);
                if (d.wake_in > 0) cJSON_AddNumberToObject(x, "nextWakeInS", d.wake_in);
                bool store = d.len <= MAX_STORED_IMAGE;
                screen_show_content(sig, x, store ? id : NULL, store ? d.buf : NULL, d.len);
                if (screen_is(sig)) {
                    netstore_set_str("c_url", url);
                    netstore_set_str("c_etag", d.etag);
                }
                s_last_failure[0] = 0;   /* the displayRefreshed event itself says it worked */
            }
        }
    }
    heap_caps_free(d.buf);
    return wait;
}

static void content_task(void *arg) {
    char *url = malloc(MAX_URL + 1);
    bool first = true;
    for (;;) {
        int wait = HEARTBEAT_S;
        int r = cloud_content_url(url, MAX_URL + 1);
        if (r > 0 && url[0]) {
            wait = fetch_and_show(url);
            if (first && !screen_shows_content()) screen_connected(s_ssid, s_ip);
        } else if (r >= 0) {
            ESP_LOGI(TAG, "no content URL set");
            screen_connected(s_ssid, s_ip);   /* no-op if already showing */
        } else {
            wait = MIN_WAIT_S;   /* couldn't ask; keep whatever is on the panel */
            if (first && !screen_shows_content()) screen_connected(s_ssid, s_ip);
        }
        first = false;
        if (wait < MIN_WAIT_S) wait = MIN_WAIT_S;
        if (wait > HEARTBEAT_S) wait = HEARTBEAT_S;
        vTaskDelay(pdMS_TO_TICKS((uint32_t)wait * 1000));
    }
}

void content_start(const char *ssid, const char *ip) {
    strlcpy(s_ssid, ssid, sizeof(s_ssid));
    strlcpy(s_ip, ip, sizeof(s_ip));
    /* TLS with certificate-bundle verification runs on this stack */
    xTaskCreate(content_task, "content", 20480, NULL, 3, NULL);
}
