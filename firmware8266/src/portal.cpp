/*
 * Local web interface: the Wi-Fi setup page (shared with the ESP32 firmware)
 * and its JSON API, and in setup mode a captive portal: DNS answers every
 * query with the AP address and unknown URLs redirect to the setup page.
 */
#include "app.h"
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>
#include "vendor/cJSON.h"
#include "index_html.h"

static ESP8266WebServer s_server(80);
static DNSServer s_dns;
static bool s_setup_mode, s_started;
static scan_entry_t s_scan[MAX_SCAN];
static int s_n_scan;

/* connection test, driven from portal_loop() */
typedef enum { TEST_IDLE, TEST_RUNNING, TEST_OK, TEST_FAILED } test_state_t;
static test_state_t s_test;
static char s_test_ssid[33], s_test_pass[65], s_test_msg[96];
static uint32_t s_test_t0, s_restart_at;

void portal_set_scan(const scan_entry_t *list, int n) {
    memcpy(s_scan, list, n * sizeof(*list));
    s_n_scan = n;
}

static void send_json(cJSON *j) {
    char *s = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    s_server.sendHeader("Cache-Control", "no-store");
    s_server.send(200, "application/json", s ? s : "{}");
    free(s);
}

static void h_index(void) {
    s_server.sendHeader("Cache-Control", "no-store");
    s_server.send_P(200, "text/html; charset=utf-8", INDEX_HTML);
}

static void h_status(void) {
    saved_net_t *saved = (saved_net_t *)malloc(MAX_SAVED * sizeof(saved_net_t));
    int ns = saved ? netstore_load(saved, MAX_SAVED) : 0;
    bool conn = WiFi.status() == WL_CONNECTED;
    static const char *states[] = { "idle", "running", "ok", "failed" };
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "fw", FW_VERSION);
    cJSON_AddStringToObject(j, "device", g_device_id);
    cJSON_AddBoolToObject(j, "setup_mode", s_setup_mode);
    cJSON_AddStringToObject(j, "ap_ssid", g_ap_ssid);
    cJSON_AddStringToObject(j, "hostname", (String(g_hostname) + ".local").c_str());
    cJSON_AddBoolToObject(j, "connected", conn);
    cJSON_AddStringToObject(j, "ssid", conn ? WiFi.SSID().c_str() : "");
    cJSON_AddStringToObject(j, "ip", conn ? WiFi.localIP().toString().c_str() : "");
    cJSON *t = cJSON_AddObjectToObject(j, "test");
    cJSON_AddStringToObject(t, "state", states[s_test]);
    cJSON_AddStringToObject(t, "ssid", s_test_ssid);
    cJSON_AddStringToObject(t, "message", s_test_msg);
    cJSON *a = cJSON_AddArrayToObject(j, "saved");
    for (int i = 0; i < ns; i++) cJSON_AddItemToArray(a, cJSON_CreateString(saved[i].ssid));
    free(saved);
    send_json(j);
}

static void h_scan(void) {
    if (s_server.hasArg("refresh") && s_test != TEST_RUNNING) {
        scan_entry_t *tmp = (scan_entry_t *)malloc(MAX_SCAN * sizeof(scan_entry_t));
        if (tmp) portal_set_scan(tmp, wifi_scan(tmp, MAX_SCAN));
        free(tmp);
    }
    cJSON *a = cJSON_CreateArray();
    for (int i = 0; i < s_n_scan; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "ssid", s_scan[i].ssid);
        cJSON_AddNumberToObject(o, "rssi", s_scan[i].rssi);
        cJSON_AddBoolToObject(o, "secure", s_scan[i].secure);
        cJSON_AddItemToArray(a, o);
    }
    send_json(a);
}

static void h_connect(void) {
    String ssid = s_server.arg("ssid"), pass = s_server.arg("password");
    if (!ssid.length() || ssid.length() > 32) return s_server.send(400, "text/plain", "ssid required");
    if (pass.length() && (pass.length() < 8 || pass.length() > 64))
        return s_server.send(400, "text/plain", "WPA passwords are 8 to 64 characters");
    if (s_test == TEST_RUNNING) return s_server.send(400, "text/plain", "a test is already running");
    strlcpy(s_test_ssid, ssid.c_str(), sizeof(s_test_ssid));
    strlcpy(s_test_pass, pass.c_str(), sizeof(s_test_pass));
    snprintf(s_test_msg, sizeof(s_test_msg), "Trying to connect...");
    s_test = TEST_RUNNING;
    s_test_t0 = millis();
    WiFi.begin(s_test_ssid, s_test_pass);
    s_server.send(200, "application/json", "{\"ok\":true}");
}

static void h_forget(void) {
    if (!s_server.hasArg("ssid")) return s_server.send(400, "text/plain", "ssid required");
    netstore_forget(s_server.arg("ssid").c_str());
    s_server.send(200, "application/json", "{\"ok\":true}");
}

static void h_reboot(void) {
    s_server.send(200, "application/json", "{\"ok\":true}");
    s_restart_at = millis() + 1000;
}

static void h_not_found(void) {
    if (!s_setup_mode) return s_server.send(404, "text/plain", "Not found");
    /* captive portal: OS connectivity probes land on the setup page */
    s_server.sendHeader("Location", "http://192.168.4.1/");
    s_server.sendHeader("Cache-Control", "no-store");
    s_server.send(302, "text/plain", "Redirecting to setup");
}

void portal_start(bool setup_mode) {
    s_setup_mode = setup_mode;
    s_server.on("/", HTTP_GET, h_index);
    s_server.on("/index.html", HTTP_GET, h_index);
    s_server.on("/api/status", HTTP_GET, h_status);
    s_server.on("/api/scan", HTTP_GET, h_scan);
    s_server.on("/api/connect", HTTP_POST, h_connect);
    s_server.on("/api/forget", HTTP_POST, h_forget);
    s_server.on("/api/reboot", HTTP_POST, h_reboot);
    s_server.onNotFound(h_not_found);
    s_server.begin();
    if (setup_mode) s_dns.start(53, "*", WiFi.softAPIP());
    s_started = true;
    Serial.printf("portal: web interface up (%s mode)\n", setup_mode ? "setup" : "normal");
}

void portal_loop(void) {
    if (!s_started) return;
    if (s_setup_mode) s_dns.processNextRequest();
    s_server.handleClient();
    if (s_restart_at && (int32_t)(millis() - s_restart_at) >= 0) ESP.restart();
    if (s_test != TEST_RUNNING) return;
    wl_status_t st = WiFi.status();
    uint32_t el = millis() - s_test_t0;
    const char *why = NULL;
    if (st == WL_CONNECTED) {
        netstore_add(s_test_ssid, s_test_pass);
        char note[100];
        snprintf(note, sizeof(note), "Wi-Fi '%s' configured via the setup portal", s_test_ssid);
        netstore_set_str("note", note);
        snprintf(s_test_msg, sizeof(s_test_msg), "Connected, got %s. Saved; restarting.", WiFi.localIP().toString().c_str());
        s_test = TEST_OK;
        Serial.printf("portal: credentials for '%s' verified and saved\n", s_test_ssid);
        s_restart_at = millis() + 6000;   /* let the page show the result */
    } else if (st == WL_WRONG_PASSWORD) why = "authentication failed (wrong password?)";
    else if (st == WL_NO_SSID_AVAIL && el > 10000) why = "network not found";
    else if (st == WL_CONNECT_FAILED) why = "connection failed";
    else if (el > 20000) why = "timed out";
    if (why) {
        WiFi.disconnect(false);
        snprintf(s_test_msg, sizeof(s_test_msg), "Could not connect: %s. Nothing was saved.", why);
        s_test = TEST_FAILED;
    }
    if (s_test != TEST_RUNNING) memset(s_test_pass, 0, sizeof(s_test_pass));
}
