/*
 * Content: show the image at the frame's content URL (set on the admin site).
 *
 * Each step: look up the latest contentUrlSet event, GET the URL (with
 * If-None-Match while the panel still shows that URL's last image), decode the
 * PNG into the framebuffer and refresh. The screen signature
 * ("png|<sha256 prefix>") survives reboots, so unchanged content is never
 * redrawn.
 */
#include "app.h"
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <WiFiClientSecure.h>
#include <bearssl/bearssl_hash.h>
#include "cloud.h"
#include "gfx.h"
#include "png.h"

/* Longest wait between checks. The server's X-Next-Wake-In sets the schedule
 * (the weight chart's slots are three hours apart, pinned to the clock); this
 * is a ceiling a little above that, and the interval for content that sends no
 * schedule. Under the chip's deep-sleep limit (~3.5 h); sleep_for clamps to it. */
#define CHECK_S       (3 * 3600 + 15 * 60)
#define MIN_WAIT_S    60
#define ERROR_WAIT_S  (5 * 60)
#define MAX_IMAGE     (24 * 1024)  /* a 400x300 chart is ~2-3 KB */
#define MAX_URL       1024
#define MAX_STORED_IMAGE (8 * 1024)

static char s_last_failure[160];

/* Collects a response body into a heap buffer that grows as needed. */
class BufStream : public Stream {
public:
    uint8_t *buf = nullptr;
    size_t len = 0, cap = 0;
    bool overflow = false;
    ~BufStream() { free(buf); }
    size_t write(const uint8_t *d, size_t n) override {
        if (len + n > MAX_IMAGE) { overflow = true; return 0; }
        if (len + n > cap) {
            size_t nc = cap ? cap : 4096;
            while (nc < len + n) nc *= 2;
            uint8_t *nb = (uint8_t *)realloc(buf, nc);
            if (!nb) { overflow = true; return 0; }
            buf = nb;
            cap = nc;
        }
        memcpy(buf + len, d, n);
        len += n;
        return n;
    }
    size_t write(uint8_t c) override { return write(&c, 1); }
    /* the core's stream-to-stream copy writes only this much at a time (default 0) */
    int availableForWrite() override { return overflow ? 0 : (int)(MAX_IMAGE - len); }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
};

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
    Serial.printf("content: %s (HTTP %d)\n", error, status);
    if (strcmp(key, s_last_failure) == 0) return;
    strlcpy(s_last_failure, key, sizeof(s_last_failure));
    cJSON *d = cJSON_CreateObject();
    cJSON_AddStringToObject(d, "url", url);
    cJSON_AddNumberToObject(d, "status", status);
    cJSON_AddStringToObject(d, "error", error);
    cloud_event("contentFailed", d);
}

static int fetch_and_show(const char *url) {
    /* conditional GET only if the panel still shows this URL's image */
    /* (heap, not stack: the loop's stack is only 4 KB) */
    char etag[96] = "", *stored_url = (char *)malloc(MAX_URL + 1);
    bool cond = stored_url && screen_shows_content() && netstore_get_str("c_url", stored_url, MAX_URL + 1) &&
                strcmp(stored_url, url) == 0 && netstore_get_str("c_etag", etag, sizeof(etag)) && etag[0];
    free(stored_url);
    Serial.printf("content: GET %.80s%s (heap %u, largest %u, stack free %u)\n", url, cond ? " if changed" : "",
                  ESP.getFreeHeap(), ESP.getMaxFreeBlockSize(), ESP.getFreeContStack());

    BufStream body;
    String got_etag;
    int wake_in = -1, status;
    uint32_t t0 = millis();
    {
        BearSSL::WiFiClientSecure tls;
        WiFiClient plain;
        bool https = strncmp(url, "https:", 6) == 0;
        if (https) tls.setTrustAnchors(cloud_trust_anchors());
        HTTPClient http;
        http.setTimeout(30000);
        http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
        http.setUserAgent("PhotoPainter/" FW_VERSION);
        static const char *keep[] = { "ETag", "X-Next-Wake-In" };
        if (!(https ? http.begin(tls, url) : http.begin(plain, url))) {
            report_failure(url, -1, "bad URL");
            return ERROR_WAIT_S;
        }
        http.collectHeaders(keep, 2);
        if (cond) http.addHeader("If-None-Match", etag);
        char host[64] = "";
        sscanf(url, "%*[a-z]://%63[^/?#]", host);
        app_stage("fetch", host);
        status = http.GET();
        Serial.printf("content: HTTP %d after %lu ms\n", status, millis() - t0);
        if (status > 0) {
            got_etag = http.header("ETag");
            if (http.hasHeader("X-Next-Wake-In")) wake_in = http.header("X-Next-Wake-In").toInt();
            if (status == 200) {
                app_stage("download", host);
                int n = http.writeToStream(&body);
                Serial.printf("content: read %u bytes (%d) after %lu ms\n", (unsigned)body.len, n, millis() - t0);
            }
        } else {
            char msg[96];
            snprintf(msg, sizeof(msg), "fetch failed: %s (TLS error %d)", HTTPClient::errorToString(status).c_str(),
                     https ? tls.getLastSSLError() : 0);
            http.end();
            report_failure(url, -1, msg);
            return ERROR_WAIT_S;
        }
        http.end();
    }   /* TLS buffers freed here, before the framebuffer is allocated */
    int fetch_ms = millis() - t0;
    int wait = wake_in > 0 ? wake_in : CHECK_S;

    if (status == 304) {
        Serial.printf("content: unchanged (304); next check in %d s\n", wait);
        report_ok(url);
    } else if (status != 200) {
        char msg[48];
        snprintf(msg, sizeof(msg), "server returned HTTP %d", status);
        report_failure(url, status, msg);
        if (wake_in <= 0) wait = ERROR_WAIT_S;
    } else if (body.overflow) {
        report_failure(url, status, body.cap >= MAX_IMAGE ? "image larger than 24 KB" : "out of memory for the image");
    } else {
        /* content-addressed image ID: first 128 bits of SHA-256, hex */
        uint8_t hash[32];
        br_sha256_context sc;
        br_sha256_init(&sc);
        br_sha256_update(&sc, body.buf, body.len);
        br_sha256_out(&sc, hash);
        char id[33], sig[40];
        for (int i = 0; i < 16; i++) sprintf(id + 2 * i, "%02x", hash[i]);
        snprintf(sig, sizeof(sig), "png|%s", id);
        app_stage("decode", id);
        if (screen_is(sig)) {
            Serial.printf("content: panel already shows image %s\n", id);
            netstore_set_str("c_url", url);
            netstore_set_str("c_etag", got_etag.c_str());
            report_ok(url);
        } else {
            char perr[120];
            if (!png_to_frame(body.buf, body.len, perr, sizeof(perr))) {
                report_failure(url, status, perr);
            } else {
                Serial.printf("content: showing image %s (%u bytes, fetched in %d ms)\n", id, (unsigned)body.len, fetch_ms);
                cJSON *x = cJSON_CreateObject();
                cJSON_AddStringToObject(x, "url", url);
                cJSON_AddStringToObject(x, "image", id);
                cJSON_AddNumberToObject(x, "bytes", (double)body.len);
                cJSON_AddNumberToObject(x, "fetchMs", fetch_ms);
                if (wake_in > 0) cJSON_AddNumberToObject(x, "nextWakeInS", wake_in);
                app_stage("refresh", id);
                bool store = body.len <= MAX_STORED_IMAGE;
                screen_show_content(sig, x, store ? id : NULL, store ? body.buf : NULL, body.len);
                if (screen_is(sig)) {
                    netstore_set_str("c_url", url);
                    netstore_set_str("c_etag", got_etag.c_str());
                }
                s_last_failure[0] = 0;   /* the displayRefreshed event itself says it worked */
            }
        }
    }
    return wait;
}

int content_step(const char *ssid, const char *ip) {
    char *url = (char *)malloc(MAX_URL + 1);
    int wait = CHECK_S;
    app_stage("content-url", NULL);
    int r = url ? cloud_content_url(url, MAX_URL + 1) : -1;
    if (r > 0 && url[0]) {
        wait = fetch_and_show(url);
        if (!screen_shows_content()) screen_connected(ssid, ip);
    } else if (r >= 0) {
        Serial.println("content: no content URL set");
        screen_connected(ssid, ip);   /* no-op if already showing */
    } else {
        wait = MIN_WAIT_S;   /* couldn't ask; keep whatever is on the panel */
        if (!screen_shows_content()) screen_connected(ssid, ip);
    }
    free(url);
    if (wait < MIN_WAIT_S) wait = MIN_WAIT_S;
    if (wait > CHECK_S) wait = CHECK_S;
    return wait;
}
