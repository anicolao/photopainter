#include "cloud.h"
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <sys/time.h>
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_netif_sntp.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "mbedtls/base64.h"
#include "cloud_priv.h"

static const char *TAG = "cloud";

/* Public Firebase web configuration (no secrets; access is enforced by rules). */
#define API_KEY    "AIzaSyDNwiD3g0Nah8VMgAiq76GadJAKWvwiVQ4"
#define COMMIT_URL "https://firestore.googleapis.com/v1/" DOCS ":commit"
#define QUERY_URL  "https://firestore.googleapis.com/v1/" DOCS ":runQuery"
#define SIGNUP_URL "https://identitytoolkit.googleapis.com/v1/accounts:signUp?key=" API_KEY
#define REFRESH_URL "https://securetoken.googleapis.com/v1/token?key=" API_KEY

#define QUEUE_LEN     48
#define STATUS_PERIOD_MS (15 * 60 * 1000)
#define LOG_BUDGET_PER_MIN 20

typedef struct {
    char id[33];
    bool telemetry;
    char type[24];
    int64_t uptime_us;
    char *data;            /* unformatted JSON object */
    char *image_id;        /* optional images/<id> written in the same commit */
    char *image_b64;
} item_t;

static QueueHandle_t s_q;
static volatile bool s_in_flight;   /* an item has been taken from the queue but not settled */
static SemaphoreHandle_t s_auth;   /* guards the tokens and their use */
static TaskHandle_t s_task;
static char s_boot_id[33];
static char s_uid[129];
static char *s_refresh;   /* refresh token */
static char *s_id_token;
static int64_t s_token_expiry_us;
static volatile int s_dropped;
static int s_log_budget = LOG_BUDGET_PER_MIN;
static int64_t s_log_window_us;
static vprintf_like_t s_orig_vprintf;
static void load_identity(void);
static bool authenticate(void);

static void rand_hex(char *out, int bytes) {
    for (int i = 0; i < bytes; i++) snprintf(out + 2 * i, 3, "%02x", (unsigned)(esp_random() & 0xff));
}

const char *cloud_frame_id(void) { return s_uid; }

/* ---------------------------------------------------------------- queue */

static void enqueue_item(bool telemetry, const char *type, cJSON *data, char *image_id, char *image_b64) {
    if (!s_q) { cJSON_Delete(data); free(image_id); free(image_b64); return; }
    item_t it = { .telemetry = telemetry, .uptime_us = esp_timer_get_time(),
                  .image_id = image_id, .image_b64 = image_b64 };
    rand_hex(it.id, 16);
    strlcpy(it.type, type, sizeof(it.type));
    it.data = cJSON_PrintUnformatted(data ? data : cJSON_CreateObject());
    cJSON_Delete(data);
    if (!it.data || xQueueSend(s_q, &it, 0) != pdTRUE) {
        free(it.data);
        free(it.image_id);
        free(it.image_b64);
        s_dropped++;
    }
}

static void enqueue(bool telemetry, const char *type, cJSON *data) { enqueue_item(telemetry, type, data, NULL, NULL); }

void cloud_event_with_image(const char *type, cJSON *data, const char *image_id, const uint8_t *png, size_t len) {
    size_t n = 0;
    mbedtls_base64_encode(NULL, 0, &n, png, len);
    char *b64 = malloc(n + 1);
    if (!b64 || mbedtls_base64_encode((unsigned char *)b64, n + 1, &n, png, len) != 0) {
        free(b64);
        enqueue(false, type, data);
        return;
    }
    b64[n] = 0;
    enqueue_item(false, type, data, strdup(image_id), b64);
}

void cloud_event(const char *type, cJSON *data)     { enqueue(false, type, data); }
void cloud_telemetry(const char *type, cJSON *data) { enqueue(true, type, data); }

void cloud_log(char level, const char *tag, const char *message) {
    int64_t now = esp_timer_get_time();
    if (now - s_log_window_us > 60 * 1000000LL) { s_log_window_us = now; s_log_budget = LOG_BUDGET_PER_MIN; }
    if (s_log_budget <= 0) { s_dropped++; return; }
    s_log_budget--;
    /* heap, not stack: this runs on whatever task logged, some have small stacks */
    char *t = strndup(tag, 32), *m = strndup(message, 1024);
    cJSON *d = cJSON_CreateObject();
    char lv[2] = { level, 0 };
    cJSON_AddStringToObject(d, "level", lv);
    cJSON_AddStringToObject(d, "tag", t ? t : "");
    cJSON_AddStringToObject(d, "message", m ? m : "");
    free(t);
    free(m);
    enqueue(true, "log", d);
}

/* Forward ESP_LOGW/ESP_LOGE lines (not our own or the HTTP/TLS stack's, to avoid loops). */
static int log_hook(const char *fmt, va_list ap) {
    va_list copy;
    va_copy(copy, ap);
    int r = s_orig_vprintf(fmt, ap);
    const char *f = fmt;
    if (f[0] == '\033') { const char *m = strchr(f, 'm'); f = m ? m + 1 : f; }  /* colour prefix */
    if ((f[0] == 'E' || f[0] == 'W') && f[1] == ' ' && f[2] == '(' &&
        xTaskGetCurrentTaskHandle() != s_task && !xPortInIsrContext()) {
        char *line = malloc(320);
        if (line) {
            vsnprintf(line, 320, fmt, copy);
            char *start = line;
            if (*start == '\033') { char *m = strchr(start, 'm'); start = m ? m + 1 : start; }
            /* "E (1234) tag: message\n" */
            char *close = strstr(start, ") ");
            char *colon = close ? strstr(close + 2, ": ") : NULL;
            if (close && colon) {
                *colon = 0;
                const char *tag = close + 2;
                char *msg = colon + 2;
                char *esc = strchr(msg, '\033');
                if (esc) *esc = 0;
                size_t n = strlen(msg);
                while (n && (msg[n - 1] == '\n' || msg[n - 1] == '\r')) msg[--n] = 0;
                static const char *skip[] = { "cloud", "esp-tls", "esp-tls-mbedtls", "HTTP_CLIENT",
                                              "transport_base", "esp-x509-crt-bundle", "httpd", "httpd_txrx",
                                              "httpd_uri", "httpd_parse" };
                bool skipped = false;
                for (size_t i = 0; i < sizeof(skip) / sizeof(skip[0]); i++) skipped |= strcmp(tag, skip[i]) == 0;
                if (!skipped) cloud_log(f[0], tag, msg);
            }
            free(line);
        }
    }
    va_end(copy);
    return r;
}

void cloud_init(void) {
    if (s_q) return;
    s_q = xQueueCreate(QUEUE_LEN, sizeof(item_t));
    s_auth = xSemaphoreCreateMutex();
    load_identity();   /* before anything can authenticate, or a new identity would be registered */
    rand_hex(s_boot_id, 16);
    s_orig_vprintf = esp_log_set_vprintf(log_hook);
}

/* ----------------------------------------------------------------- HTTP */

typedef struct { char *buf; size_t len, cap; } body_t;

static esp_err_t on_http(esp_http_client_event_t *e) {
    body_t *b = e->user_data;
    if (e->event_id == HTTP_EVENT_ON_DATA && b) {
        size_t n = e->data_len;
        if (b->len + n >= b->cap) n = b->cap - b->len - 1;
        memcpy(b->buf + b->len, e->data, n);
        b->len += n;
        b->buf[b->len] = 0;
    }
    return ESP_OK;
}

/* Send a request and collect the response; returns HTTP status or -1 on transport error. */
static int http(esp_http_client_method_t method, const char *url, const char *ctype, const char *bearer,
                const char *body, char *resp, size_t cap) {
    body_t b = { resp, 0, cap };
    resp[0] = 0;
    esp_http_client_config_t cfg = {
        .url = url, .method = method, .timeout_ms = 20000,
        .crt_bundle_attach = esp_crt_bundle_attach, .event_handler = on_http, .user_data = &b,
        .buffer_size_tx = 2048,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return -1;
    if (ctype) esp_http_client_set_header(c, "Content-Type", ctype);
    char auth[1200];
    if (bearer) {
        snprintf(auth, sizeof(auth), "Bearer %s", bearer);
        esp_http_client_set_header(c, "Authorization", auth);
    }
    if (body) esp_http_client_set_post_field(c, body, strlen(body));
    esp_err_t err = esp_http_client_perform(c);
    int status = err == ESP_OK ? esp_http_client_get_status_code(c) : -1;
    if (err != ESP_OK) ESP_LOGD(TAG, "request failed: %s", esp_err_to_name(err));
    esp_http_client_cleanup(c);
    return status;
}

static int post(const char *url, const char *ctype, const char *bearer, const char *body, char *resp, size_t cap) {
    return http(HTTP_METHOD_POST, url, ctype, bearer, body, resp, cap);
}

int cloud_rest(const char *method, const char *url, const char *body, char *resp, size_t cap) {
    resp[0] = 0;
    if (!s_auth) return -1;
    esp_http_client_method_t m = !strcmp(method, "GET") ? HTTP_METHOD_GET
                               : !strcmp(method, "PATCH") ? HTTP_METHOD_PATCH
                               : !strcmp(method, "DELETE") ? HTTP_METHOD_DELETE : HTTP_METHOD_POST;
    xSemaphoreTake(s_auth, portMAX_DELAY);
    int st = -1;
    if (authenticate()) {
        st = http(m, url, body ? "application/json" : NULL, s_id_token, body, resp, cap);
        if (st == 401) s_token_expiry_us = 0;
    }
    xSemaphoreGive(s_auth);
    return st;
}

/* ----------------------------------------------------------------- auth */

static void save_identity(void) {
    nvs_handle_t h;
    if (nvs_open("cloud", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, "uid", s_uid);
    nvs_set_str(h, "refresh", s_refresh);
    nvs_commit(h);
    nvs_close(h);
}

static void load_identity(void) {
    nvs_handle_t h;
    if (nvs_open("cloud", NVS_READONLY, &h) != ESP_OK) return;
    size_t len = sizeof(s_uid);
    if (nvs_get_str(h, "uid", s_uid, &len) != ESP_OK) s_uid[0] = 0;
    len = 0;
    if (nvs_get_str(h, "refresh", NULL, &len) == ESP_OK && len > 1) {
        s_refresh = malloc(len);
        nvs_get_str(h, "refresh", s_refresh, &len);
    }
    nvs_close(h);
}

static void set_tokens(const char *id_token, const char *refresh, const char *uid, const char *expires_in) {
    free(s_id_token);
    s_id_token = strdup(id_token);
    if (refresh && (!s_refresh || strcmp(refresh, s_refresh) != 0)) {
        free(s_refresh);
        s_refresh = strdup(refresh);
        strlcpy(s_uid, uid, sizeof(s_uid));
        save_identity();
    }
    strlcpy(s_uid, uid, sizeof(s_uid));
    int secs = expires_in ? atoi(expires_in) : 3600;
    s_token_expiry_us = esp_timer_get_time() + (int64_t)(secs - 300) * 1000000;
}

static const char *jstr(cJSON *o, const char *k) {
    cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

/* Returns true when a valid ID token is available. */
static bool authenticate(void) {
    if (s_id_token && esp_timer_get_time() < s_token_expiry_us) return true;
    static char resp[4096];
    if (s_refresh) {
        char *body = malloc(strlen(s_refresh) + 64);
        sprintf(body, "grant_type=refresh_token&refresh_token=%s", s_refresh);
        int st = post(REFRESH_URL, "application/x-www-form-urlencoded", NULL, body, resp, sizeof(resp));
        free(body);
        cJSON *j = cJSON_Parse(resp);
        if (st == 200 && j && jstr(j, "id_token") && jstr(j, "user_id")) {
            set_tokens(jstr(j, "id_token"), jstr(j, "refresh_token"), jstr(j, "user_id"), jstr(j, "expires_in"));
            cJSON_Delete(j);
            return true;
        }
        bool revoked = st == 400 && (strstr(resp, "INVALID_REFRESH_TOKEN") || strstr(resp, "USER_NOT_FOUND") ||
                                     strstr(resp, "USER_DISABLED") || strstr(resp, "TOKEN_EXPIRED"));
        cJSON_Delete(j);
        if (!revoked) {
            ESP_LOGW(TAG, "token refresh failed (HTTP %d); will retry", st);
            return false;
        }
        ESP_LOGW(TAG, "identity %s no longer valid; registering a new one", s_uid);
        free(s_refresh);
        s_refresh = NULL;
    }
    int st = post(SIGNUP_URL, "application/json", NULL, "{\"returnSecureToken\":true}", resp, sizeof(resp));
    cJSON *j = cJSON_Parse(resp);
    bool ok = st == 200 && j && jstr(j, "idToken") && jstr(j, "refreshToken") && jstr(j, "localId");
    if (ok) {
        set_tokens(jstr(j, "idToken"), jstr(j, "refreshToken"), jstr(j, "localId"), jstr(j, "expiresIn"));
        ESP_LOGI(TAG, "registered as frame %s", s_uid);
    } else {
        ESP_LOGW(TAG, "anonymous sign-up failed (HTTP %d)", st);
    }
    cJSON_Delete(j);
    return ok;
}

bool cloud_id_token(char *out, size_t cap) {
    if (!s_auth) return false;
    xSemaphoreTake(s_auth, portMAX_DELAY);
    bool ok = authenticate() && strlen(s_id_token) < cap;
    if (ok) strcpy(out, s_id_token);
    xSemaphoreGive(s_auth);
    return ok;
}

/* ----------------------------------------------------- Firestore encoding */

cJSON *cloud_fs_value(const cJSON *v) {
    cJSON *o = cJSON_CreateObject();
    if (cJSON_IsBool(v)) cJSON_AddBoolToObject(o, "booleanValue", cJSON_IsTrue(v));
    else if (cJSON_IsNumber(v)) {
        double d = v->valuedouble;
        if (d == (double)(int64_t)d && d > -9e15 && d < 9e15) {
            char n[24]; snprintf(n, sizeof(n), "%lld", (long long)d);
            cJSON_AddStringToObject(o, "integerValue", n);
        } else cJSON_AddNumberToObject(o, "doubleValue", d);
    } else if (cJSON_IsString(v)) cJSON_AddStringToObject(o, "stringValue", v->valuestring);
    else if (cJSON_IsArray(v)) {
        cJSON *vals = cJSON_CreateArray();
        const cJSON *e;
        cJSON_ArrayForEach(e, v) cJSON_AddItemToArray(vals, cloud_fs_value(e));
        cJSON *arr = cJSON_AddObjectToObject(o, "arrayValue");
        cJSON_AddItemToObject(arr, "values", vals);
    } else if (cJSON_IsObject(v)) {
        cJSON *fields = cJSON_CreateObject();
        const cJSON *e;
        cJSON_ArrayForEach(e, v) cJSON_AddItemToObject(fields, e->string, cloud_fs_value(e));
        cJSON *m = cJSON_AddObjectToObject(o, "mapValue");
        cJSON_AddItemToObject(m, "fields", fields);
    } else cJSON_AddNullToObject(o, "nullValue");
    return o;
}

static void add_fs(cJSON *fields, const char *k, cJSON *plain) {
    cJSON_AddItemToObject(fields, k, cloud_fs_value(plain));
    cJSON_Delete(plain);
}

static bool clock_valid(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec > 1735689600;   /* after 2025-01-01 */
}

/* Build the commit request for one item. */
static char *commit_body(const item_t *it) {
    cJSON *fields = cJSON_CreateObject();
    add_fs(fields, "schema", cJSON_CreateNumber(1));
    add_fs(fields, "frameId", cJSON_CreateString(s_uid));
    add_fs(fields, "type", cJSON_CreateString(it->type));
    add_fs(fields, "source", cJSON_CreateString("frame"));
    add_fs(fields, "actor", cJSON_CreateString(s_uid));
    add_fs(fields, "bootId", cJSON_CreateString(s_boot_id));
    add_fs(fields, "uptimeMs", cJSON_CreateNumber((double)(it->uptime_us / 1000)));
    if (clock_valid()) {
        /* event time = now - (time since it was queued) */
        struct timeval tv;
        gettimeofday(&tv, NULL);
        int64_t ms = (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000 - (esp_timer_get_time() - it->uptime_us) / 1000;
        time_t secs = ms / 1000;
        struct tm tm;
        gmtime_r(&secs, &tm);
        char ts[40];
        strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", &tm);
        snprintf(ts + strlen(ts), sizeof(ts) - strlen(ts), ".%03dZ", (int)(ms % 1000));
        cJSON *t = cJSON_CreateObject();
        cJSON_AddStringToObject(t, "timestampValue", ts);
        cJSON_AddItemToObject(fields, "clientTime", t);
    }
    cJSON *data = cJSON_Parse(it->data);
    add_fs(fields, "data", data ? data : cJSON_CreateObject());

    char name[200];
    snprintf(name, sizeof(name), DOCS "/%s/%s", it->telemetry ? "telemetry" : "events", it->id);
    cJSON *root = cJSON_CreateObject();
    cJSON *writes = cJSON_AddArrayToObject(root, "writes");
    if (it->image_id && it->image_b64) {
        /* upsert: content-addressed, so rewriting identical bytes is a no-op the rules allow */
        char iname[160];
        snprintf(iname, sizeof(iname), DOCS "/images/%s", it->image_id);
        cJSON *iw = cJSON_CreateObject();
        cJSON *iu = cJSON_AddObjectToObject(iw, "update");
        cJSON_AddStringToObject(iu, "name", iname);
        cJSON *ifields = cJSON_AddObjectToObject(iu, "fields");
        cJSON_AddStringToObject(cJSON_AddObjectToObject(ifields, "png"), "bytesValue", it->image_b64);
        cJSON_AddItemToArray(writes, iw);
    }
    cJSON *w = cJSON_CreateObject();
    cJSON *upd = cJSON_AddObjectToObject(w, "update");
    cJSON_AddStringToObject(upd, "name", name);
    cJSON_AddItemToObject(upd, "fields", fields);
    cJSON_AddBoolToObject(cJSON_AddObjectToObject(w, "currentDocument"), "exists", false);
    cJSON *tr = cJSON_AddArrayToObject(w, "updateTransforms");
    cJSON *t0 = cJSON_CreateObject();
    cJSON_AddStringToObject(t0, "fieldPath", "receivedAt");
    cJSON_AddStringToObject(t0, "setToServerValue", "REQUEST_TIME");
    cJSON_AddItemToArray(tr, t0);
    cJSON_AddItemToArray(writes, w);
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

typedef enum { SEND_OK, SEND_RETRY, SEND_DROP, SEND_REAUTH } send_result_t;

static send_result_t send_item(const item_t *it) {
    static char resp[2048];
    char *body = commit_body(it);
    if (!body) return SEND_RETRY;
    int st = post(COMMIT_URL, "application/json", s_id_token, body, resp, sizeof(resp));
    free(body);
    if (st == 200) return SEND_OK;
    if (st == 409 || strstr(resp, "ALREADY_EXISTS")) return SEND_OK;   /* earlier attempt landed */
    if (st == 401) return SEND_REAUTH;
    if (st == 400 || st == 403) {
        ESP_LOGW(TAG, "event %s/%s rejected (HTTP %d): %.200s", it->telemetry ? "telemetry" : "events",
                 it->type, st, resp);
        return SEND_DROP;
    }
    return SEND_RETRY;
}

/* ------------------------------------------------------------ queries */

cJSON *cloud_field_filter(const char *field, const char *value) {
    cJSON *f = cJSON_CreateObject();
    cJSON *ff = cJSON_AddObjectToObject(f, "fieldFilter");
    cJSON_AddStringToObject(cJSON_AddObjectToObject(ff, "field"), "fieldPath", field);
    cJSON_AddStringToObject(ff, "op", "EQUAL");
    cJSON_AddStringToObject(cJSON_AddObjectToObject(ff, "value"), "stringValue", value);
    return f;
}

int cloud_content_url(char *out, size_t cap) {
    out[0] = 0;
    if (!s_auth) return -1;
    xSemaphoreTake(s_auth, portMAX_DELAY);
    if (!authenticate()) { xSemaphoreGive(s_auth); return -1; }

    /* latest contentUrlSet event for this frame (index: frameId, type, receivedAt desc) */
    cJSON *root = cJSON_CreateObject();
    cJSON *q = cJSON_AddObjectToObject(root, "structuredQuery");
    cJSON *from = cJSON_AddArrayToObject(q, "from");
    cJSON *c = cJSON_CreateObject();
    cJSON_AddStringToObject(c, "collectionId", "events");
    cJSON_AddItemToArray(from, c);
    cJSON *cf = cJSON_AddObjectToObject(cJSON_AddObjectToObject(q, "where"), "compositeFilter");
    cJSON_AddStringToObject(cf, "op", "AND");
    cJSON *filters = cJSON_AddArrayToObject(cf, "filters");
    cJSON_AddItemToArray(filters, cloud_field_filter("frameId", s_uid));
    cJSON_AddItemToArray(filters, cloud_field_filter("type", "contentUrlSet"));
    cJSON *ob = cJSON_CreateObject();
    cJSON_AddStringToObject(cJSON_AddObjectToObject(ob, "field"), "fieldPath", "receivedAt");
    cJSON_AddStringToObject(ob, "direction", "DESCENDING");
    cJSON_AddItemToArray(cJSON_AddArrayToObject(q, "orderBy"), ob);
    cJSON_AddNumberToObject(q, "limit", 1);
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    static char resp[8192];
    int st = body ? post(QUERY_URL, "application/json", s_id_token, body, resp, sizeof(resp)) : -1;
    free(body);
    if (st == 401) s_token_expiry_us = 0;
    xSemaphoreGive(s_auth);
    if (st != 200) {
        ESP_LOGW(TAG, "content URL query failed (HTTP %d): %.200s", st, resp);
        return -1;
    }
    /* [{"document": {"fields": {"data": {"mapValue": {"fields": {"url": {"stringValue": ...}}}}}}}] */
    cJSON *j = cJSON_Parse(resp);
    int result = 0;
    cJSON *doc = cJSON_GetObjectItem(cJSON_GetArrayItem(j, 0), "document");
    if (doc) {
        cJSON *url = cJSON_GetObjectItem(cJSON_GetObjectItem(cJSON_GetObjectItem(cJSON_GetObjectItem(
            cJSON_GetObjectItem(cJSON_GetObjectItem(doc, "fields"), "data"), "mapValue"), "fields"), "url"),
            "stringValue");
        if (cJSON_IsString(url)) {
            strlcpy(out, url->valuestring, cap);
            result = 1;
        }
    } else if (!cJSON_IsArray(j)) {
        result = -1;
    }
    cJSON_Delete(j);
    return result;
}

/* ----------------------------------------------------------------- task */

static void cloud_task(void *arg) {
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    esp_netif_sntp_init(&sntp);
    esp_netif_sntp_sync_wait(pdMS_TO_TICKS(5000));   /* best effort; clientTime is optional */

    int64_t next_status = esp_timer_get_time() + 60 * 1000000LL;   /* first heartbeat after a minute */
    int backoff_ms = 2000;
    item_t it;
    bool have = false;
    for (;;) {
        if (esp_timer_get_time() >= next_status) {
            next_status = esp_timer_get_time() + (int64_t)STATUS_PERIOD_MS * 1000;
            cJSON *d = cJSON_CreateObject();
            cloud_fill_status(d);
            if (s_dropped) cJSON_AddNumberToObject(d, "droppedLogs", s_dropped);
            s_dropped = 0;
            cloud_telemetry("status", d);
        }
        if (!have) have = s_in_flight = xQueueReceive(s_q, &it, pdMS_TO_TICKS(500)) == pdTRUE;
        if (!have) continue;
        xSemaphoreTake(s_auth, portMAX_DELAY);
        if (!authenticate()) {
            xSemaphoreGive(s_auth);
            vTaskDelay(pdMS_TO_TICKS(backoff_ms));
            backoff_ms = backoff_ms < 60000 ? backoff_ms * 2 : 60000;
            continue;
        }
        send_result_t res = send_item(&it);
        xSemaphoreGive(s_auth);
        switch (res) {
        case SEND_OK:
        case SEND_DROP:
            free(it.data);
            free(it.image_id);
            free(it.image_b64);
            have = s_in_flight = false;
            backoff_ms = 2000;
            break;
        case SEND_REAUTH:
            s_token_expiry_us = 0;
            break;
        case SEND_RETRY:
            vTaskDelay(pdMS_TO_TICKS(backoff_ms));
            backoff_ms = backoff_ms < 60000 ? backoff_ms * 2 : 60000;
            break;
        }
    }
}

void cloud_status_now(cJSON *extra) {
    cJSON *d = extra ? extra : cJSON_CreateObject();
    cloud_fill_status(d);
    if (s_dropped) cJSON_AddNumberToObject(d, "droppedLogs", s_dropped);
    s_dropped = 0;
    cloud_telemetry("status", d);
}

bool cloud_flush(int timeout_ms) {
    if (!s_task) return false;   /* never went online: nothing can be delivered */
    int64_t end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    /* idle twice in a row: the task sets s_in_flight just after taking an item */
    for (int idle = 0; idle < 2;) {
        bool busy = s_q && (uxQueueMessagesWaiting(s_q) > 0 || s_in_flight);
        idle = busy ? 0 : idle + 1;
        if (busy && esp_timer_get_time() > end) return false;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return true;
}

void cloud_start(void) {
    cloud_init();
    if (s_task) return;
    xTaskCreate(cloud_task, "cloud", 10240, NULL, 4, &s_task);
}
