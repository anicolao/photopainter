/*
 * Local web interface: Wi-Fi setup page + JSON API, and (in setup mode) a
 * captive portal: a catch-all DNS server answering every A query with the
 * AP address, and a 404 handler redirecting to the setup page so phones'
 * connectivity checks (hotspot-detect.html, generate_204, ...) open it.
 */
#include "app.h"
#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "lwip/sockets.h"

static const char *TAG = "portal";

extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[]   asm("_binary_index_html_end");

static bool s_setup_mode;
static SemaphoreHandle_t s_lock;
static scan_entry_t s_scan[MAX_SCAN];
static int s_n_scan;

/* connection test state */
typedef enum { TEST_IDLE, TEST_RUNNING, TEST_OK, TEST_FAILED } test_state_t;
static volatile test_state_t s_test;
static char s_test_ssid[33], s_test_pass[65], s_test_msg[96];

void portal_set_scan(const scan_entry_t *list, int n) {
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(s_scan, list, n * sizeof(*list));
    s_n_scan = n;
    xSemaphoreGive(s_lock);
}

/* ------------------------------------------------------------------ DNS */

static void dns_task(void *arg) {
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(53),
                                .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (sock < 0 || bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ESP_LOGE(TAG, "dns bind failed");
        vTaskDelete(NULL);
    }
    uint8_t buf[512];
    for (;;) {
        struct sockaddr_in from; socklen_t fl = sizeof(from);
        int len = recvfrom(sock, buf, sizeof(buf) - 16, 0, (struct sockaddr *)&from, &fl);
        if (len < 12) continue;
        if (buf[2] & 0x80) continue;                   /* not a query */
        int qd = (buf[4] << 8) | buf[5];
        if (qd != 1) continue;
        int p = 12;
        while (p < len && buf[p]) p += buf[p] + 1;     /* skip QNAME */
        if (p + 5 > len) continue;
        int qtype = (buf[p + 1] << 8) | buf[p + 2];
        p += 5;                                        /* zero byte + QTYPE + QCLASS */
        buf[2] = 0x84 | (buf[2] & 0x01);               /* response, authoritative, keep RD */
        buf[3] = 0x80;                                 /* RA, NOERROR */
        buf[6] = buf[7] = buf[8] = buf[9] = buf[10] = buf[11] = 0;
        if (qtype == 1) {                              /* A: point at us */
            buf[7] = 1;
            const uint8_t ans[] = { 0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 168, 4, 1 };
            memcpy(buf + p, ans, sizeof(ans));
            p += sizeof(ans);
        }
        sendto(sock, buf, p, 0, (struct sockaddr *)&from, fl);
    }
}

/* ----------------------------------------------------------- helpers */

static void url_decode(char *s) {
    char *o = s;
    for (; *s; s++) {
        if (*s == '+') *o++ = ' ';
        else if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
            char h[3] = { s[1], s[2], 0 };
            *o++ = (char)strtol(h, NULL, 16);
            s += 2;
        } else *o++ = *s;
    }
    *o = 0;
}

static int read_body(httpd_req_t *req, char *buf, size_t len) {
    if (req->content_len >= len) return -1;
    int got = 0;
    while (got < (int)req->content_len) {
        int r = httpd_req_recv(req, buf + got, req->content_len - got);
        if (r <= 0) return -1;
        got += r;
    }
    buf[got] = 0;
    return got;
}

static bool form_field(const char *body, const char *key, char *out, size_t len) {
    /* httpd_query_key_value truncates silently; values here are short */
    if (httpd_query_key_value(body, key, out, len) != ESP_OK) return false;
    url_decode(out);
    return true;
}

/* append JSON-escaped string */
static void json_str(char *out, size_t cap, const char *s) {
    size_t n = strlen(out);
    if (n + 2 >= cap) return;
    out[n++] = '"';
    for (; *s && n + 8 < cap; s++) {
        unsigned char c = *s;
        if (c == '"' || c == '\\') { out[n++] = '\\'; out[n++] = c; }
        else if (c < 0x20) n += snprintf(out + n, cap - n, "\\u%04x", c);
        else out[n++] = c;
    }
    out[n++] = '"';
    out[n] = 0;
}

#define APPEND(buf, ...) snprintf((buf) + strlen(buf), sizeof(buf) - strlen(buf), __VA_ARGS__)

/* ----------------------------------------------------------- handlers */

static esp_err_t h_index(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, index_html_start, index_html_end - index_html_start - 1);
}

static esp_err_t h_status(httpd_req_t *req) {
    static char out[2048];
    saved_net_t saved[MAX_SAVED];
    int ns = netstore_load(saved, MAX_SAVED);
    char ip[16] = "";
    wifi_mgr_ip(ip, sizeof(ip));
    wifi_ap_record_t cur;
    bool conn = wifi_mgr_is_connected() && esp_wifi_sta_get_ap_info(&cur) == ESP_OK;

    out[0] = 0;
    APPEND(out, "{\"fw\":\"%s\",\"device\":\"%s\",\"setup_mode\":%s,\"ap_ssid\":", FW_VERSION,
           g_device_id, s_setup_mode ? "true" : "false");
    json_str(out, sizeof(out), g_ap_ssid);
    APPEND(out, ",\"hostname\":\"%s.local\",\"connected\":%s,\"ssid\":", g_hostname, conn ? "true" : "false");
    json_str(out, sizeof(out), conn ? (char *)cur.ssid : "");
    APPEND(out, ",\"ip\":\"%s\",\"test\":{\"state\":\"%s\",\"ssid\":", conn ? ip : "",
           (const char *[]){ "idle", "running", "ok", "failed" }[s_test]);
    json_str(out, sizeof(out), s_test_ssid);
    APPEND(out, ",\"message\":");
    json_str(out, sizeof(out), s_test_msg);
    APPEND(out, "},\"saved\":[");
    for (int i = 0; i < ns; i++) {
        if (i) APPEND(out, ",");
        json_str(out, sizeof(out), saved[i].ssid);
    }
    APPEND(out, "]}");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, out);
}

static esp_err_t h_scan(httpd_req_t *req) {
    static char out[2048];
    char q[16];
    bool fresh = httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK && strstr(q, "refresh");
    if (fresh && s_test != TEST_RUNNING) {
        scan_entry_t tmp[MAX_SCAN];
        int n = wifi_mgr_scan(tmp, MAX_SCAN);
        portal_set_scan(tmp, n);
    }
    out[0] = 0;
    APPEND(out, "[");
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_n_scan; i++) {
        if (i) APPEND(out, ",");
        APPEND(out, "{\"ssid\":");
        json_str(out, sizeof(out), s_scan[i].ssid);
        APPEND(out, ",\"rssi\":%d,\"secure\":%s}", s_scan[i].rssi,
               s_scan[i].auth == WIFI_AUTH_OPEN ? "false" : "true");
    }
    xSemaphoreGive(s_lock);
    APPEND(out, "]");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, out);
}

static void reboot_task(void *arg) {
    vTaskDelay(pdMS_TO_TICKS((int)(intptr_t)arg));
    esp_restart();
}

static void test_task(void *arg) {
    uint8_t reason = 0;
    bool ok = wifi_mgr_connect(s_test_ssid, s_test_pass, 20000, &reason);
    if (ok) {
        char ip[16];
        wifi_mgr_ip(ip, sizeof(ip));
        netstore_add(s_test_ssid, s_test_pass);
        char note[160];
        snprintf(note, sizeof(note), "Wi-Fi '%s' configured via the setup portal", s_test_ssid);
        netstore_set_str("note", note);
        snprintf(s_test_msg, sizeof(s_test_msg), "Connected, got %s. Saved; restarting.", ip);
        s_test = TEST_OK;
        ESP_LOGI(TAG, "credentials for '%s' verified and saved", s_test_ssid);
        vTaskDelay(pdMS_TO_TICKS(6000));   /* let the page show the result */
        esp_restart();
    } else {
        snprintf(s_test_msg, sizeof(s_test_msg), "Could not connect: %s. Nothing was saved.",
                 wifi_mgr_reason_str(reason));
        s_test = TEST_FAILED;
    }
    memset(s_test_pass, 0, sizeof(s_test_pass));
    vTaskDelete(NULL);
}

static esp_err_t h_connect(httpd_req_t *req) {
    char body[256], ssid[33] = "", pass[65] = "";
    if (read_body(req, body, sizeof(body)) < 0 || !form_field(body, "ssid", ssid, sizeof(ssid)) || !ssid[0])
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "ssid required");
    form_field(body, "password", pass, sizeof(pass));
    if (pass[0] && strlen(pass) < 8)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "WPA passwords are at least 8 characters");
    if (s_test == TEST_RUNNING)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "a test is already running");
    strlcpy(s_test_ssid, ssid, sizeof(s_test_ssid));
    strlcpy(s_test_pass, pass, sizeof(s_test_pass));
    snprintf(s_test_msg, sizeof(s_test_msg), "Trying to connect...");
    s_test = TEST_RUNNING;
    xTaskCreate(test_task, "wifi_test", 4096, NULL, 5, NULL);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t h_forget(httpd_req_t *req) {
    char body[128], ssid[33] = "";
    if (read_body(req, body, sizeof(body)) < 0 || !form_field(body, "ssid", ssid, sizeof(ssid)))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "ssid required");
    netstore_forget(ssid);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t h_reboot(httpd_req_t *req) {
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true}");
    xTaskCreate(reboot_task, "reboot", 2048, (void *)1000, 5, NULL);
    return ESP_OK;
}

static esp_err_t h_not_found(httpd_req_t *req, httpd_err_code_t err) {
    if (!s_setup_mode) return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
    /* Captive portal: send every unknown URL (OS connectivity probes) to the setup page */
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, "Redirecting to setup", HTTPD_RESP_USE_STRLEN);
}

void portal_start(bool setup_mode) {
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    s_setup_mode = setup_mode;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers = 12;
    cfg.lru_purge_enable = true;
    cfg.max_open_sockets = 7;
    cfg.stack_size = 8192;
    httpd_handle_t srv;
    ESP_ERROR_CHECK(httpd_start(&srv, &cfg));
    const httpd_uri_t uris[] = {
        { .uri = "/",            .method = HTTP_GET,  .handler = h_index },
        { .uri = "/index.html",  .method = HTTP_GET,  .handler = h_index },
        { .uri = "/api/status",  .method = HTTP_GET,  .handler = h_status },
        { .uri = "/api/scan",    .method = HTTP_GET,  .handler = h_scan },
        { .uri = "/api/connect", .method = HTTP_POST, .handler = h_connect },
        { .uri = "/api/forget",  .method = HTTP_POST, .handler = h_forget },
        { .uri = "/api/reboot",  .method = HTTP_POST, .handler = h_reboot },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) httpd_register_uri_handler(srv, &uris[i]);
    httpd_register_err_handler(srv, HTTPD_404_NOT_FOUND, h_not_found);
    if (setup_mode) xTaskCreate(dns_task, "dns", 4096, NULL, 5, NULL);
    ESP_LOGI(TAG, "web interface up (%s mode)", setup_mode ? "setup" : "normal");
}
