/*
 * PhotoPainter firmware for a 4.2" black/white/red e-paper panel on Waveshare's
 * e-Paper ESP8266 Driver Board: join a known Wi-Fi network and show the
 * frame's content URL (content.cpp), or fall back to a setup access point with
 * a QR code on the panel and a captive-portal page for Wi-Fi configuration.
 *
 * The board runs from USB with no wake wiring for deep sleep, so it stays
 * awake: the main loop serves the local web page, delivers reports and checks
 * the content on schedule.
 */
#include "app.h"
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266mDNS.h>
#include <user_interface.h>
#include "cloud.h"
#include "epd.h"

char g_device_id[5];
char g_ap_ssid[33];
char g_ap_pass[17];
char g_hostname[32];

#define STATUS_PERIOD_MS (15UL * 60 * 1000)
/* In setup mode with saved networks, look for them again this often (a router
 * that boots slower than the frame after a power cut). */
#define SETUP_RETRY_MS (5UL * 60 * 1000)

static bool s_online, s_setup;
static char s_ssid[33], s_ip[16];
static uint32_t s_next_content, s_next_status, s_setup_since;
static bool s_reported_first_status;
static int s_last_wait;

/* ------------------------------------------------------------- reporting */

static const char *reset_reason(void) {
    switch (ESP.getResetInfoPtr()->reason) {
    case REASON_DEFAULT_RST: return "power-on";
    case REASON_WDT_RST: return "watchdog";
    case REASON_EXCEPTION_RST: return "panic";
    case REASON_SOFT_WDT_RST: return "task watchdog";
    case REASON_SOFT_RESTART: return "software";
    case REASON_DEEP_SLEEP_AWAKE: return "deep-sleep wake";
    case REASON_EXT_SYS_RST: return "external";
    default: return "unknown";
    }
}

void cloud_fill_status(cJSON *d) {
    if (WiFi.status() == WL_CONNECTED) cJSON_AddNumberToObject(d, "rssi", WiFi.RSSI());
    cJSON_AddNumberToObject(d, "freeHeap", ESP.getFreeHeap());
    cJSON_AddNumberToObject(d, "maxFreeBlock", ESP.getMaxFreeBlockSize());
    cJSON_AddNumberToObject(d, "uptimeS", millis() / 1000);
    cJSON_AddBoolToObject(d, "vbus", true);   /* USB powered; no battery on this board */
}

static void report_boot(void) {
    cJSON *d = cJSON_CreateObject();
    cJSON_AddStringToObject(d, "deviceId", g_device_id);
    cJSON_AddStringToObject(d, "fw", FW_VERSION);
    cJSON_AddStringToObject(d, "idf", (String("esp8266 core ") + ESP.getCoreVersion() + ", sdk " + ESP.getSdkVersion()).c_str());
    cJSON_AddStringToObject(d, "resetReason", reset_reason());
    rst_info *ri = ESP.getResetInfoPtr();
    if (ri->reason == REASON_EXCEPTION_RST || ri->reason == REASON_WDT_RST || ri->reason == REASON_SOFT_WDT_RST) {
        /* decode with: xtensa-lx106-elf-addr2line -pfiaC -e build/firmware8266.ino.elf <pc> */
        cJSON *c = cJSON_AddObjectToObject(d, "crash");
        char buf[16];
        cJSON_AddStringToObject(c, "task", "loop");
        snprintf(buf, sizeof(buf), "0x%08x", ri->epc1);
        cJSON_AddStringToObject(c, "pc", buf);
        snprintf(buf, sizeof(buf), "0x%08x", ri->epc2);
        String bt = String(buf);
        snprintf(buf, sizeof(buf), " 0x%08x", ri->epc3);
        cJSON_AddStringToObject(c, "backtrace", (bt + buf).c_str());
        cJSON_AddNumberToObject(c, "cause", ri->exccause);
        snprintf(buf, sizeof(buf), "0x%08x", ri->excvaddr);
        cJSON_AddStringToObject(c, "vaddr", buf);
    }
    cJSON_AddBoolToObject(d, "vbus", true);
    cJSON *disp = cJSON_AddObjectToObject(d, "display");
    cJSON_AddNumberToObject(disp, "width", EPD_WIDTH);
    cJSON_AddNumberToObject(disp, "height", EPD_HEIGHT);
    cJSON_AddStringToObject(disp, "palette", "bwr");
    cJSON_AddStringToObject(d, "board", "Waveshare e-Paper ESP8266 Driver Board");
    cloud_event("boot", d);
}

static void report_wifi(uint32_t connect_ms) {
    cJSON *d = cJSON_CreateObject();
    cJSON_AddStringToObject(d, "ssid", s_ssid);
    cJSON_AddNumberToObject(d, "rssi", WiFi.RSSI());
    cJSON_AddNumberToObject(d, "channel", WiFi.channel());
    cJSON_AddStringToObject(d, "ip", s_ip);
    cJSON_AddNumberToObject(d, "connectMs", connect_ms);
    cloud_event("wifiConnected", d);
}

/* ------------------------------------------------------------------ Wi-Fi */

int wifi_scan(scan_entry_t *out, int max) {
    int n = WiFi.scanNetworks(false, false), m = 0;
    for (int i = 0; i < n && m < max; i++) {
        String ssid = WiFi.SSID(i);
        if (!ssid.length()) continue;
        int j = 0;
        while (j < m && strcmp(out[j].ssid, ssid.c_str()) != 0) j++;
        if (j < m) {   /* same network, another access point: keep the strongest */
            if (WiFi.RSSI(i) > out[j].rssi) out[j].rssi = WiFi.RSSI(i);
            continue;
        }
        strlcpy(out[m].ssid, ssid.c_str(), sizeof(out[m].ssid));
        out[m].rssi = WiFi.RSSI(i);
        out[m].secure = WiFi.encryptionType(i) != ENC_TYPE_NONE;
        m++;
    }
    WiFi.scanDelete();
    for (int a = 1; a < m; a++)   /* strongest first */
        for (int b = a; b > 0 && out[b].rssi > out[b - 1].rssi; b--) {
            scan_entry_t t = out[b]; out[b] = out[b - 1]; out[b - 1] = t;
        }
    return m;
}

static bool wifi_connect(const char *ssid, const char *pass, uint32_t timeout_ms, const char **why) {
    WiFi.begin(ssid, pass);
    uint32_t t0 = millis();
    *why = NULL;
    while (millis() - t0 < timeout_ms) {
        wl_status_t st = WiFi.status();
        if (st == WL_CONNECTED) return true;
        if (st == WL_WRONG_PASSWORD) { *why = "authentication failed (wrong password?)"; break; }
        if (st == WL_CONNECT_FAILED) { *why = "connection failed"; break; }
        if (st == WL_NO_SSID_AVAIL && millis() - t0 > 10000) { *why = "network not found"; break; }
        delay(100);
    }
    if (!*why) *why = "timed out";
    WiFi.disconnect(false);
    return false;
}

static void identity(void) {
    uint8_t mac[6];
    WiFi.macAddress(mac);
    snprintf(g_device_id, sizeof(g_device_id), "%02X%02X", mac[4], mac[5]);
    snprintf(g_ap_ssid, sizeof(g_ap_ssid), "PhotoPainter-%s", g_device_id);
    snprintf(g_hostname, sizeof(g_hostname), "photopainter-%02x%02x", mac[4], mac[5]);
    netstore_ap_password(g_ap_pass, sizeof(g_ap_pass));
}

static void enter_setup(setup_info_t *info, const scan_entry_t *scan, int n_scan) {
    WiFi.mode(WIFI_AP_STA);
    WiFi.softAP(g_ap_ssid, g_ap_pass);
    portal_set_scan(scan, n_scan);
    portal_start(true);
    Serial.printf("app: setup mode: join '%s' (password '%s'), open http://192.168.4.1/\n", g_ap_ssid, g_ap_pass);
    screen_setup(info);
    s_setup = true;
    s_setup_since = millis();
}

/* ------------------------------------------------------------ setup/loop */

void app_setup(void) {
    Serial.begin(115200);
    Serial.printf("\n\nPhotoPainter firmware %s (ESP8266, reset: %s)\n", FW_VERSION, reset_reason());
    WiFi.persistent(false);   /* our own store; don't let the SDK write credentials to flash */
    WiFi.mode(WIFI_STA);
    store_begin();
    identity();
    WiFi.hostname(g_hostname);
    cloud_init();
    report_boot();

    /* heap, not static: freed once online (setup mode keeps them) */
    saved_net_t *saved = (saved_net_t *)calloc(MAX_SAVED, sizeof(saved_net_t));
    scan_entry_t *scan = (scan_entry_t *)calloc(MAX_SCAN, sizeof(scan_entry_t));
    if (!saved || !scan) ESP.restart();
    int n_saved = netstore_load(saved, MAX_SAVED);
    int n_scan = wifi_scan(scan, MAX_SCAN);
    static setup_info_t info;   /* small; setup mode keeps pointing into it */
    memset(&info, 0, sizeof(info));
    info.reason = SETUP_FIRST_BOOT;

    if (n_saved > 0) {
        /* try visible saved networks, strongest first */
        for (int s = 0; s < n_scan && !s_online; s++)
            for (int i = 0; i < n_saved && !s_online; i++) {
                if (strcmp(scan[s].ssid, saved[i].ssid) != 0) continue;
                const char *why;
                uint32_t t0 = millis();
                if (wifi_connect(saved[i].ssid, saved[i].pass, 20000, &why)) {
                    s_online = true;
                    strlcpy(s_ssid, saved[i].ssid, sizeof(s_ssid));
                    strlcpy(s_ip, WiFi.localIP().toString().c_str(), sizeof(s_ip));
                    Serial.printf("app: online: '%s' %s\n", s_ssid, s_ip);
                    report_wifi(millis() - t0);
                } else if (info.n_failed < MAX_SAVED) {
                    info.failed[info.n_failed] = saved[i].ssid;
                    info.failed_why[info.n_failed++] = why;
                }
            }
        if (!s_online) {
            auto visible = [&](const char *ssid) {
                for (int s = 0; s < n_scan; s++) if (!strcmp(scan[s].ssid, ssid)) return true;
                return false;
            };
            for (int i = 0; i < n_saved; i++)
                if (!visible(saved[i].ssid)) info.missing[info.n_missing++] = saved[i].ssid;
            info.reason = info.n_failed ? SETUP_CONNECT_FAILED : SETUP_NOT_FOUND;
        }
    }

    if (s_online) {
        WiFi.setAutoReconnect(true);
        char note[100];
        if (netstore_get_str("note", note, sizeof(note)) && note[0]) {
            cloud_log('I', "setup", "%s", note);
            netstore_set_str("note", "");
        }
        cloud_start();
        if (MDNS.begin(g_hostname)) MDNS.addService("http", "tcp", 80);
        portal_set_scan(scan, n_scan);
        portal_start(false);
        free(saved);
        free(scan);
        s_next_content = millis();
        s_next_status = millis() + STATUS_PERIOD_MS;
        return;
    }

    scan_entry_t *nearby = (scan_entry_t *)calloc(MAX_SCAN, sizeof(scan_entry_t));
    for (int s = 0; s < n_scan; s++) {
        bool is_saved = false;
        for (int i = 0; i < n_saved; i++) is_saved |= strcmp(scan[s].ssid, saved[i].ssid) == 0;
        if (!is_saved) nearby[info.n_nearby++] = scan[s];
    }
    info.nearby = nearby;
    enter_setup(&info, scan, n_scan);
}

void app_loop(void) {
    portal_loop();
    if (s_setup) {
        /* saved networks may come back (router slower to boot than us);
         * restart to try them, unless someone is using the setup page */
        saved_net_t one;
        if (millis() - s_setup_since > SETUP_RETRY_MS && WiFi.softAPgetStationNum() == 0 && netstore_load(&one, 1) > 0) {
            Serial.println("app: retrying saved networks");
            ESP.restart();
        }
        return;
    }
    MDNS.update();
    if (WiFi.status() != WL_CONNECTED) return;   /* auto-reconnect is on */
    uint32_t now = millis();
    if (cloud_clock_valid() && (int32_t)(now - s_next_content) >= 0) {
        s_last_wait = content_step(s_ssid, s_ip);
        s_next_content = millis() + s_last_wait * 1000UL;
        if (!s_reported_first_status) {
            s_reported_first_status = true;
            cJSON *st = cJSON_CreateObject();
            cJSON_AddStringToObject(st, "wake", reset_reason());
            cJSON_AddNumberToObject(st, "awakeMs", millis());
            cloud_status_now(st);
        }
    }
    if ((int32_t)(now - s_next_status) >= 0) {
        s_next_status = now + STATUS_PERIOD_MS;
        cloud_status_now(NULL);
    }
    cloud_pump(5000);
}
