/*
 * Content: show the image at the frame's content URL (set on the admin site).
 *
 * Once per wake: look up the latest contentUrlSet event, GET the URL (with
 * If-None-Match when the panel still shows that URL's last image), decode the
 * PNG into the framebuffer, overlay the battery icon and refresh. Returns how
 * long to sleep: the sooner of the server's X-Next-Wake-In and the cap.
 *
 * The panel keeps its image without power, and the screen signature
 * ("png|<sha256 prefix>|<battery colour>") survives deep sleep and reboots,
 * so a wake with unchanged content and battery colour neither redraws nor
 * reports anything new.
 */
#include "app.h"
#include <string.h>
#include <stdio.h>
#include <strings.h>
#include "cloud.h"
#include "gfx.h"
#include "pmic.h"
#include "esp_attr.h"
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

#define HEARTBEAT_S   CONTENT_MAX_SLEEP_S
#define MIN_WAIT_S    60
#define ERROR_WAIT_S  (5 * 60)
/* largest PNG accepted: 512 KB, or a little over an uncompressed 4-bit frame on big panels */
#define FRAME_BYTES   (EPD_WIDTH * EPD_HEIGHT / 2 + 64 * 1024)
#define MAX_IMAGE     (FRAME_BYTES > 512 * 1024 ? FRAME_BYTES : 512 * 1024)
#define MAX_URL       2048
#define MAX_STORED_IMAGE (64 * 1024)   /* larger images are shown but not uploaded */

static char s_ssid[33], s_ip[16];

/* ------------------------------------------------------------ battery icon */

/* Colour bucket for the battery icon, with 3% hysteresis around the 30/60
 * thresholds so a reading hovering at a boundary doesn't redraw every wake.
 * prev: the bucket the panel shows now ("" if none). */
static const char *battery_bucket(const char *prev) {
    int p = pmic_battery_percent();
    if (p < 0) return prev[0] ? prev : "none";   /* no reading: keep what's shown, don't redraw */
    const char *raw = p > 60 ? "green" : p >= 30 ? "yellow" : "red";
    int lo = -1, hi = 101;
    if (!strcmp(prev, "green")) lo = 57;
    else if (!strcmp(prev, "yellow")) { lo = 27; hi = 63; }
    else if (!strcmp(prev, "red")) hi = 33;
    else return raw;
    return p >= lo && p <= hi ? prev : raw;
}

/* Battery icon, lower right: black outline and terminal, solid colour fill. */
static void draw_battery(const char *bucket) {
    epd_color_t fill = !strcmp(bucket, "green") ? EPD_GREEN : !strcmp(bucket, "yellow") ? EPD_YELLOW
                     : !strcmp(bucket, "red") ? EPD_RED : EPD_WHITE;
    if (fill == EPD_WHITE) return;
    const int w = 40, h = 20, x = EPD_WIDTH - 12 - w - 4, y = EPD_HEIGHT - 10 - h;
    gfx_rect(x - 4, y - 4, w + 4 + 8, h + 8, EPD_WHITE);    /* clear margin */
    gfx_rect(x, y, w, h, EPD_BLACK);                        /* outline */
    gfx_rect(x + w, y + 6, 4, h - 12, EPD_BLACK);           /* terminal */
    gfx_rect(x + 3, y + 3, w - 6, h - 6, fill);
}

/* What the panel shows: "png|<id>|<bucket>" -> bucket, else "". */
static void shown_bucket(char *out, size_t n) {
    char last[96] = "";
    out[0] = 0;
    if (netstore_get_str("last_screen", last, sizeof(last)) && !strncmp(last, "png|", 4)) {
        const char *bar = strrchr(last, '|');
        if (bar && bar > last + 3) strlcpy(out, bar + 1, n);
    }
}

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
static RTC_DATA_ATTR char s_last_failure[160];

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

/* Is url private content (CONFIG_PP_PRIVATE_CONTENT_URLS)? */
static bool is_private(const char *url) {
    const char *list = CONFIG_PP_PRIVATE_CONTENT_URLS;
    while (*list) {
        while (*list == ' ') list++;
        size_t n = strcspn(list, " ");
        if (n && strncmp(url, list, n) == 0 && (url[n] == 0 || url[n] == '?' || url[n] == '/')) return true;
        list += n;
    }
    return false;
}

static void set_header(void *c, const char *k, const char *v) { esp_http_client_set_header(c, k, v); }

/* Fetch and show; returns seconds until the next fetch is due. */
static int fetch_and_show(const char *url) {
    download_t d = { .wake_in = -1 };
    d.buf = heap_caps_malloc(MAX_IMAGE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!d.buf) return ERROR_WAIT_S;

    /* conditional GET only if the panel still shows this URL's image */
    char *stored_url = calloc(1, MAX_URL + 1), etag[96] = "";
    char prev_bucket[12];
    shown_bucket(prev_bucket, sizeof(prev_bucket));
    const char *bucket = battery_bucket(prev_bucket);
    bool cond = stored_url && screen_shows_content() && !strcmp(prev_bucket, bucket) &&
                netstore_get_str("c_url", stored_url, MAX_URL + 1) &&
                strcmp(stored_url, url) == 0 && netstore_get_str("c_etag", etag, sizeof(etag)) && etag[0];
    free(stored_url);

    /* private content (listed, or from a site the owner gave secrets to): the
     * frame proves who it is, sends its secrets, and nothing is passed on */
    bool priv = is_private(url) || cloud_has_secrets(url);
    char *auth = NULL;
    if (priv) {
        auth = malloc(2048 + 8);
        if (!auth || !cloud_id_token(auth + 7, 2048)) {
            free(auth);
            heap_caps_free(d.buf);
            report_failure(url, -1, "no frame identity for private content");
            return ERROR_WAIT_S;
        }
        memcpy(auth, "Bearer ", 7);
    }

    esp_http_client_config_t cfg = {
        .url = url, .timeout_ms = 30000, .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = on_http, .user_data = &d, .buffer_size = 2048, .buffer_size_tx = 2048,
        .max_redirection_count = priv ? 0 : 5, .disable_auto_redirect = priv,
        .user_agent = "PhotoPainter/" FW_VERSION,
    };
    int64_t t0 = esp_timer_get_time();
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) { free(auth); heap_caps_free(d.buf); return ERROR_WAIT_S; }
    if (cond) esp_http_client_set_header(c, "If-None-Match", etag);
    if (auth) esp_http_client_set_header(c, "Authorization", auth);
    if (priv) cloud_secret_headers(url, set_header, c);
    esp_err_t err = esp_http_client_perform(c);
    int status = err == ESP_OK ? esp_http_client_get_status_code(c) : -1;
    esp_http_client_cleanup(c);
    free(auth);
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
        report_failure(url, status, "image larger than the download buffer");
    } else {
        /* content-addressed image ID: first 128 bits of SHA-256, hex */
        uint8_t hash[32];
        mbedtls_sha256(d.buf, d.len, hash, 0);
        char id[33], sig[56];
        for (int i = 0; i < 16; i++) sprintf(id + 2 * i, "%02x", hash[i]);
        snprintf(sig, sizeof(sig), "png|%s|%s", id, bucket);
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
                draw_battery(bucket);
                ESP_LOGI(TAG, "showing image %s (%u bytes, fetched in %d ms); next check in %d s",
                         id, (unsigned)d.len, fetch_ms, wait);
                cJSON *x = cJSON_CreateObject();
                cJSON_AddStringToObject(x, "url", url);
                cJSON_AddStringToObject(x, "image", id);
                cJSON_AddNumberToObject(x, "bytes", (double)d.len);
                cJSON_AddNumberToObject(x, "fetchMs", fetch_ms);
                cJSON_AddStringToObject(x, "battery", bucket);   /* icon drawn over the image */
                if (d.wake_in > 0) cJSON_AddNumberToObject(x, "nextWakeInS", d.wake_in);
                bool store = d.len <= MAX_STORED_IMAGE && !priv;   /* private photos stay off the admin site */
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

/* One content step; returns seconds until the next one is due. */
/* The Connected screen, with the claim code while the frame has no owner. */
static void connected(void) {
    char code[7];
    screen_connected(s_ssid, s_ip, cloud_claim_code(code) ? code : NULL);
}

static int step(void) {
    /* the owner's secrets and requests first: a reset ends here */
    if (cloud_sync_commands()) cloud_factory_reset();
    char *url = malloc(MAX_URL + 1);
    int wait = HEARTBEAT_S;
    int r = url ? cloud_content_url(url, MAX_URL + 1) : -1;
    if (r < 0 && url && netstore_get_str("c_url", url, MAX_URL + 1) && url[0]) {
        /* Firestore unreachable (or over quota): keep following the URL we
         * last showed; a change made meanwhile is picked up once it answers */
        ESP_LOGW(TAG, "content URL lookup failed; using the last one shown");
        r = 1;
    }
    if (r > 0 && url[0]) {
        wait = fetch_and_show(url);
        if (!screen_shows_content()) connected();
    } else if (r >= 0) {
        ESP_LOGI(TAG, "no content URL set");
        connected();   /* no-op if already showing */
    } else {
        wait = MIN_WAIT_S;   /* couldn't ask; keep whatever is on the panel */
        if (!screen_shows_content()) connected();
    }
    free(url);
    if (wait < MIN_WAIT_S) wait = MIN_WAIT_S;
    if (wait > HEARTBEAT_S) wait = HEARTBEAT_S;
    return wait;
}

typedef struct { TaskHandle_t waiter; int wait; } run_t;

static void run_task(void *arg) {
    run_t *r = arg;
    r->wait = step();
    xTaskNotifyGive(r->waiter);
    vTaskDelete(NULL);
}

int content_run(const char *ssid, const char *ip) {
    strlcpy(s_ssid, ssid, sizeof(s_ssid));
    strlcpy(s_ip, ip, sizeof(s_ip));
    run_t r = { .waiter = xTaskGetCurrentTaskHandle(), .wait = HEARTBEAT_S };
    /* own task: TLS with certificate-bundle verification needs the stack */
    if (xTaskCreate(run_task, "content", 20480, &r, 3, NULL) != pdPASS) return MIN_WAIT_S;
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    return r.wait;
}
