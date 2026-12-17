#include "cloud.h"
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <WiFiClientSecure.h>
#include <base64.h>
#include <time.h>
#include <stdarg.h>
#include "store.h"
#include "app.h"
#include "certs.h"
#include <umm_malloc/umm_heap_select.h>
#include <StackThunk.h>

/* Public Firebase web configuration (no secrets; access is enforced by rules). */
#define PROJECT_ID "photopainter-anicolao"
#define API_KEY    "AIzaSyDNwiD3g0Nah8VMgAiq76GadJAKWvwiVQ4"
#define DOCS       "projects/" PROJECT_ID "/databases/(default)/documents"
#define COMMIT_URL "https://firestore.googleapis.com/v1/" DOCS ":commit"
#define QUERY_URL  "https://firestore.googleapis.com/v1/" DOCS ":runQuery"
#define SIGNUP_URL "https://identitytoolkit.googleapis.com/v1/accounts:signUp?key=" API_KEY
#define REFRESH_URL "https://securetoken.googleapis.com/v1/token?key=" API_KEY

#define QUEUE_LEN 12
#define LOG_BUDGET_PER_MIN 10

typedef struct {
    char id[33];
    bool telemetry;
    char type[24];
    uint64_t uptime_ms;
    char *data;        /* unformatted JSON object */
    char *image_id;
    char *image_b64;
} item_t;

static item_t s_q[QUEUE_LEN];
static int s_head, s_count;
static char s_boot_id[33];
static char s_uid[129];
static char *s_refresh, *s_id_token;
static uint64_t s_token_expiry_ms;
static int s_dropped;
static int s_log_budget = LOG_BUDGET_PER_MIN;
static uint64_t s_log_window_ms;
static uint64_t s_next_try_ms;
static uint32_t s_backoff_ms = 2000;
static BearSSL::X509List *s_anchors;

static uint64_t now_ms(void) { return micros64() / 1000; }

static void rand_hex(char *out, int bytes) {
    for (int i = 0; i < bytes; i++) snprintf(out + 2 * i, 3, "%02x", (unsigned)(RANDOM_REG32 & 0xff));
}

const char *cloud_frame_id(void) { return s_uid; }
int cloud_queued(void) { return s_count; }

/*
 * TLS needs ~17 KB contiguous plus ~8 KB of context from the main (DRAM)
 * heap, which is all there is. Long-lived data (trust anchors, tokens,
 * queued reports) goes to the second heap in IRAM instead (mmu=4816H): byte
 * access there is slow (trapped), which is fine for data touched once per
 * request. free() finds the right heap by address.
 */
static char *istrdup(const char *s) {
    if (!s) return NULL;
    HeapSelectIram iram;
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

/* Move a malloc'd string to the IRAM heap (keeps it if that's full). */
static char *to_iram(char *s) {
    char *i = istrdup(s);
    if (!i) return s;
    free(s);
    return i;
}

BearSSL::X509List *cloud_trust_anchors(void) {
    if (!s_anchors) { HeapSelectIram iram; s_anchors = new BearSSL::X509List(TRUST_ANCHORS); }
    return s_anchors;
}

/* ---------------------------------------------------------------- queue */

static void free_item(item_t *it) {
    free(it->data); free(it->image_id); free(it->image_b64);
    it->data = it->image_id = it->image_b64 = NULL;
}

static void enqueue_item(bool telemetry, const char *type, cJSON *data, char *image_id, char *image_b64) {
    char *json = cJSON_PrintUnformatted(data ? data : cJSON_CreateObject());
    cJSON_Delete(data);
    if (!json || s_count == QUEUE_LEN) {
        free(json); free(image_id); free(image_b64);
        s_dropped++;
        return;
    }
    item_t *it = &s_q[(s_head + s_count++) % QUEUE_LEN];
    memset(it, 0, sizeof(*it));
    rand_hex(it->id, 16);
    it->telemetry = telemetry;
    strlcpy(it->type, type, sizeof(it->type));
    it->uptime_ms = now_ms();
    it->data = istrdup(json);
    free(json);
    if (!it->data) { s_count--; free(image_id); free(image_b64); s_dropped++; return; }
    it->image_id = image_id;
    it->image_b64 = image_b64;
}

void cloud_event(const char *type, cJSON *data) { enqueue_item(false, type, data, NULL, NULL); }
void cloud_telemetry(const char *type, cJSON *data) { enqueue_item(true, type, data, NULL, NULL); }

void cloud_event_with_image(const char *type, cJSON *data, const char *image_id, const uint8_t *png, size_t len) {
    String b64 = base64::encode(png, len, false);
    char *copy = b64.length() ? istrdup(b64.c_str()) : NULL;
    b64 = String();
    if (!copy) { cloud_event(type, data); return; }
    enqueue_item(false, type, data, istrdup(image_id), copy);
}

void cloud_log(char level, const char *tag, const char *fmt, ...) {
    char msg[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    Serial.printf("%c %s: %s\n", level, tag, msg);
    if (level != 'W' && level != 'E') return;
    uint64_t now = now_ms();
    if (now - s_log_window_ms > 60000) { s_log_window_ms = now; s_log_budget = LOG_BUDGET_PER_MIN; }
    if (s_log_budget <= 0) { s_dropped++; return; }
    s_log_budget--;
    cJSON *d = cJSON_CreateObject();
    char lv[2] = { level, 0 };
    cJSON_AddStringToObject(d, "level", lv);
    cJSON_AddStringToObject(d, "tag", tag);
    cJSON_AddStringToObject(d, "message", msg);
    cloud_telemetry("log", d);
}

void cloud_status_now(cJSON *extra) {
    cJSON *d = extra ? extra : cJSON_CreateObject();
    cloud_fill_status(d);
    if (s_dropped) cJSON_AddNumberToObject(d, "droppedLogs", s_dropped);
    s_dropped = 0;
    cloud_telemetry("status", d);
}

/* ----------------------------------------------------------------- HTTP */

/* POST over TLS; returns HTTP status or a negative HTTPClient error. */
/* TLS receive buffer for these small requests. BearSSL's default (16 KB, the
 * largest record a server may send) plus its X.509 context is ~24 KB of the
 * ~28 KB free, and a fragmented heap then can't fit the context: an OOM abort
 * that crash-looped cold boots. Google's servers size records to the data
 * (these responses are 1-2 KB), so 8 KB is enough; a connection that fails
 * with it is retried once with the full buffer. */
#define SMALL_RX 8192

static int post_with(int rx, const char *url, const char *ctype, const char *bearer, const char *body, String &resp) {
    resp = "";
    Serial.printf("cloud: POST %.60s (rx %d, heap %u, largest block %u)\n", url, rx, ESP.getFreeHeap(), ESP.getMaxFreeBlockSize());
    BearSSL::WiFiClientSecure tls;
    tls.setBufferSizes(rx, 1024);
    tls.setTrustAnchors(cloud_trust_anchors());
    HTTPClient http;
    http.setTimeout(20000);
    if (!http.begin(tls, url)) return -1;
    http.addHeader("Content-Type", ctype);
    if (bearer) http.addHeader("Authorization", String("Bearer ") + bearer);
    uint32_t t0 = millis();
    int st = http.POST((const uint8_t *)body, strlen(body));
    if (st > 0) resp = http.getString();
    Serial.printf("cloud:   HTTP %d, %u bytes in %lu ms\n", st, resp.length(), millis() - t0);
    if (st <= 0) Serial.printf("cloud: POST %.40s failed: %s (TLS error %d)\n", url, HTTPClient::errorToString(st).c_str(),
                       tls.getLastSSLError());
    http.end();
    return st;
}

static int post(const char *url, const char *ctype, const char *bearer, const char *body, String &resp) {
    static bool s_small = true;   /* until a server needs more */
    int st = post_with(s_small ? SMALL_RX : 16384, url, ctype, bearer, body, resp);
    if (st <= 0 && s_small) {
        s_small = false;
        st = post_with(16384, url, ctype, bearer, body, resp);
        if (st > 0) cloud_log('W', "cloud", "TLS needed the full 16 KB receive buffer");
        else s_small = true;
    }
    return st;
}

/* ----------------------------------------------------------------- auth */

static void set_tokens(const char *id_token, const char *refresh, const char *uid, const char *expires_in) {
    free(s_id_token);
    s_id_token = istrdup(id_token);
    if (refresh && (!s_refresh || strcmp(refresh, s_refresh) != 0)) {
        free(s_refresh);
        s_refresh = istrdup(refresh);
        netstore_set_str("uid", uid);
        netstore_set_str("refresh", refresh);
    }
    strlcpy(s_uid, uid, sizeof(s_uid));
    int secs = expires_in ? atoi(expires_in) : 3600;
    s_token_expiry_ms = now_ms() + (uint64_t)(secs - 300) * 1000;
}

static const char *jstr(cJSON *o, const char *k) {
    cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static bool authenticate(void) {
    if (s_id_token && now_ms() < s_token_expiry_ms) return true;
    String resp;
    if (s_refresh) {
        String body = String("grant_type=refresh_token&refresh_token=") + s_refresh;
        int st = post(REFRESH_URL, "application/x-www-form-urlencoded", NULL, body.c_str(), resp);
        cJSON *j = cJSON_Parse(resp.c_str());
        if (st == 200 && j && jstr(j, "id_token") && jstr(j, "user_id")) {
            set_tokens(jstr(j, "id_token"), jstr(j, "refresh_token"), jstr(j, "user_id"), jstr(j, "expires_in"));
            cJSON_Delete(j);
            return true;
        }
        cJSON_Delete(j);
        bool revoked = st == 400 && (resp.indexOf("INVALID_REFRESH_TOKEN") >= 0 || resp.indexOf("USER_NOT_FOUND") >= 0 ||
                                     resp.indexOf("USER_DISABLED") >= 0 || resp.indexOf("TOKEN_EXPIRED") >= 0);
        if (!revoked) {
            Serial.printf("cloud: token refresh failed (HTTP %d); will retry\n", st);
            return false;
        }
        cloud_log('W', "cloud", "identity %s no longer valid; registering a new one", s_uid);
        free(s_refresh);
        s_refresh = NULL;
    }
    int st = post(SIGNUP_URL, "application/json", NULL, "{\"returnSecureToken\":true}", resp);
    cJSON *j = cJSON_Parse(resp.c_str());
    bool ok = st == 200 && j && jstr(j, "idToken") && jstr(j, "refreshToken") && jstr(j, "localId");
    if (ok) {
        set_tokens(jstr(j, "idToken"), jstr(j, "refreshToken"), jstr(j, "localId"), jstr(j, "expiresIn"));
        Serial.printf("cloud: registered as frame %s\n", s_uid);
    } else {
        Serial.printf("cloud: anonymous sign-up failed (HTTP %d)\n", st);
    }
    cJSON_Delete(j);
    return ok;
}

/* ----------------------------------------------------- Firestore encoding */

static cJSON *fs_value(const cJSON *v) {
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
        cJSON_ArrayForEach(e, v) cJSON_AddItemToArray(vals, fs_value(e));
        cJSON *arr = cJSON_AddObjectToObject(o, "arrayValue");
        cJSON_AddItemToObject(arr, "values", vals);
    } else if (cJSON_IsObject(v)) {
        cJSON *fields = cJSON_CreateObject();
        const cJSON *e;
        cJSON_ArrayForEach(e, v) cJSON_AddItemToObject(fields, e->string, fs_value(e));
        cJSON *m = cJSON_AddObjectToObject(o, "mapValue");
        cJSON_AddItemToObject(m, "fields", fields);
    } else cJSON_AddNullToObject(o, "nullValue");
    return o;
}

static void add_fs(cJSON *fields, const char *k, cJSON *plain) {
    cJSON_AddItemToObject(fields, k, fs_value(plain));
    cJSON_Delete(plain);
}

bool cloud_clock_valid(void) { return time(nullptr) > 1735689600; /* after 2025-01-01 */ }

static char *commit_body(const item_t *it) {
    cJSON *fields = cJSON_CreateObject();
    add_fs(fields, "schema", cJSON_CreateNumber(1));
    add_fs(fields, "frameId", cJSON_CreateString(s_uid));
    add_fs(fields, "type", cJSON_CreateString(it->type));
    add_fs(fields, "source", cJSON_CreateString("frame"));
    add_fs(fields, "actor", cJSON_CreateString(s_uid));
    add_fs(fields, "bootId", cJSON_CreateString(s_boot_id));
    add_fs(fields, "uptimeMs", cJSON_CreateNumber((double)it->uptime_ms));
    if (cloud_clock_valid()) {
        /* event time = now - (time since it was queued) */
        int64_t ms = (int64_t)time(nullptr) * 1000 - (int64_t)(now_ms() - it->uptime_ms);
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
    /* keep it out of the heap TLS needs: a cold boot's DRAM is fragmented
     * enough that even a small body here made the TLS setup run out (OOM) */
    return to_iram(out);
}

typedef enum { SEND_OK, SEND_RETRY, SEND_DROP, SEND_REAUTH } send_result_t;

static send_result_t send_item(const item_t *it) {
    char *body = commit_body(it);
    if (!body) return SEND_RETRY;
    String resp;
    int st = post(COMMIT_URL, "application/json", s_id_token, body, resp);
    free(body);
    if (st == 200) return SEND_OK;
    if (st == 409 || resp.indexOf("ALREADY_EXISTS") >= 0) return SEND_OK;   /* earlier attempt landed */
    if (st == 401) return SEND_REAUTH;
    if (st == 400 || st == 403) {
        Serial.printf("cloud: %s/%s rejected (HTTP %d): %.200s\n", it->telemetry ? "telemetry" : "events",
                      it->type, st, resp.c_str());
        return SEND_DROP;
    }
    return SEND_RETRY;
}

bool cloud_pump(uint32_t budget_ms) {
    uint64_t end = now_ms() + budget_ms;
    while (s_count && now_ms() < end) {
        if (WiFi.status() != WL_CONNECTED || !cloud_clock_valid() || now_ms() < s_next_try_ms) return false;
        send_result_t res = authenticate() ? send_item(&s_q[s_head]) : SEND_RETRY;
        switch (res) {
        case SEND_OK:
        case SEND_DROP:
            free_item(&s_q[s_head]);
            s_head = (s_head + 1) % QUEUE_LEN;
            s_count--;
            s_backoff_ms = 2000;
            break;
        case SEND_REAUTH:
            s_token_expiry_ms = 0;
            break;
        case SEND_RETRY:
            s_next_try_ms = now_ms() + s_backoff_ms;
            s_backoff_ms = s_backoff_ms < 60000 ? s_backoff_ms * 2 : 60000;
            return false;
        }
    }
    return s_count == 0;
}

/* ------------------------------------------------------------ queries */

static cJSON *field_filter(const char *field, const char *value) {
    cJSON *f = cJSON_CreateObject();
    cJSON *ff = cJSON_AddObjectToObject(f, "fieldFilter");
    cJSON_AddStringToObject(cJSON_AddObjectToObject(ff, "field"), "fieldPath", field);
    cJSON_AddStringToObject(ff, "op", "EQUAL");
    cJSON_AddStringToObject(cJSON_AddObjectToObject(ff, "value"), "stringValue", value);
    return f;
}

int cloud_content_url(char *out, size_t cap) {
    out[0] = 0;
    if (!cloud_clock_valid() || !authenticate()) return -1;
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
    cJSON_AddItemToArray(filters, field_filter("frameId", s_uid));
    cJSON_AddItemToArray(filters, field_filter("type", "contentUrlSet"));
    cJSON *ob = cJSON_CreateObject();
    cJSON_AddStringToObject(cJSON_AddObjectToObject(ob, "field"), "fieldPath", "receivedAt");
    cJSON_AddStringToObject(ob, "direction", "DESCENDING");
    cJSON_AddItemToArray(cJSON_AddArrayToObject(q, "orderBy"), ob);
    cJSON_AddNumberToObject(q, "limit", 1);
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    String resp;
    int st = body ? post(QUERY_URL, "application/json", s_id_token, body, resp) : -1;
    free(body);
    if (st == 401) s_token_expiry_ms = 0;
    if (st != 200) {
        cloud_log('W', "cloud", "content URL query failed (HTTP %d): %.120s", st, resp.c_str());
        return -1;
    }
    cJSON *j = cJSON_Parse(resp.c_str());
    resp = "";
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

/* ----------------------------------------------------------------- init */

void cloud_init(void) {
    netstore_get_str("uid", s_uid, sizeof(s_uid));
    char *refresh = (char *)malloc(1024);
    if (refresh && netstore_get_str("refresh", refresh, 1024) && refresh[0]) s_refresh = istrdup(refresh);
    free(refresh);
    rand_hex(s_boot_id, 16);
    /* BearSSL's 6 KB stack: allocate it once, early, instead of per
     * connection, so it doesn't split the heap's largest block */
    stack_thunk_add_ref();
    cloud_trust_anchors();
}

void cloud_start(void) {
    /* with our zone: configTime(0, 0, ...) would reset TZ to UTC (timestamps use gmtime either way) */
    configTime(FRAME_TZ, "time.google.com", "pool.ntp.org", "time.cloudflare.com");
}
