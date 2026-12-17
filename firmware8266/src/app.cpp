/*
 * PhotoPainter firmware for a 4.2" black/white/red e-paper panel on Waveshare's
 * e-Paper ESP8266 Driver Board: join a known Wi-Fi network and show the
 * frame's content URL (content.cpp), or fall back to a setup access point with
 * a QR code on the panel and a captive-portal page for Wi-Fi configuration.
 *
 * It runs from a battery and deep-sleeps between content checks (GPIO16 is
 * wired to RST, so the RTC timer resets the chip to wake it): every three
 * hours on the hour, or sooner when the content server asks (app.h). A timer
 * wake goes straight to the saved network, checks the content (refreshing the
 * panel only if it changed), reports one status record with the supply
 * voltage and sleeps again; boot and Wi-Fi events are reported only after a
 * real reset. Without Wi-Fi it shows the setup screen, saying until when
 * setup is open and when it opens next, keeps setup open for a while
 * (SETUP_OPEN_S, longer after a reset) and sleeps until the next whole hour,
 * when it tries the saved networks again.
 *
 * Press the board's reset button to bring up setup mode at any time.
 */
#include "app.h"
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <user_interface.h>
#include <sys/time.h>
#include <time.h>
#include "cloud.h"
#include "epd.h"
#include <Ticker.h>

char g_device_id[5];
char g_ap_ssid[33];
char g_ap_pass[17];
char g_hostname[32];

/* The battery, through a divider on header A0: 120k from the cell to A0,
 * then the board's own 220k (R13) and 100k (R17) to ground, so the ADC
 * (0-1.0 V) sees the cell / 4.4. The internal VCC channel can't be used as
 * well: it needs TOUT left unconnected. */
ADC_MODE(ADC_TOUT);
#define BATT_DIVIDER_X1000 4400

/* Resting Li-ion voltage -> state of charge, roughly (as on the ESP32 boards). */
static const struct { int mv, pct; } CURVE[] = {
    { 4150, 100 }, { 4050, 90 }, { 3970, 80 }, { 3900, 70 }, { 3840, 60 }, { 3790, 50 },
    { 3750, 40 }, { 3710, 30 }, { 3670, 20 }, { 3610, 10 }, { 3500, 5 }, { 3300, 0 },
};


static bool s_online, s_setup, s_woke;
static char s_ssid[33], s_ip[16];
static uint32_t s_setup_close_ms, s_setup_open_ms;
static int s_batt_mv = -1, s_batt_raw;   /* -1: no cell on A0 */

/* Survives deep sleep and software restarts (RTC user memory). The first
 * 128 bytes (32 blocks) belong to the core: its bootloader reads the "copy
 * the new image" command there after an update, so writing them between
 * Update.end() and the restart silently cancels the update. */
#define RTC_OFFSET 32
#define RTC_MAGIC 0x50503835u   /* layout changed in 0.3.12 */
static struct {
    uint32_t magic;
    uint32_t epoch;            /* expected wall-clock time (s) at the next start, 0 = unknown */
    uint32_t wakes;            /* timer wakes since the last reset */
    uint32_t missed;           /* timer wakes that couldn't report */
    uint32_t setup_restarts;   /* setup-mode retries without a visitor */
    char missed_why[48];
    /* set when a wake overran its deadline; reported by the next wake */
    uint32_t dl_ms, dl_heap;
    char dl_stage[24], dl_detail[64];
} s_rtc;

static void rtc_load(void) {
    ESP.rtcUserMemoryRead(RTC_OFFSET, (uint32_t *)&s_rtc, sizeof(s_rtc));
    if (s_rtc.magic != RTC_MAGIC) { memset(&s_rtc, 0, sizeof(s_rtc)); s_rtc.magic = RTC_MAGIC; }
    s_rtc.missed_why[sizeof(s_rtc.missed_why) - 1] = 0;
    s_rtc.dl_stage[sizeof(s_rtc.dl_stage) - 1] = 0;
    s_rtc.dl_detail[sizeof(s_rtc.dl_detail) - 1] = 0;
}

static void rtc_save(void) { ESP.rtcUserMemoryWrite(RTC_OFFSET, (uint32_t *)&s_rtc, sizeof(s_rtc)); }

/* NTP sometimes takes longer than a wake can wait, and without the time TLS
 * can't check certificates, so nothing gets sent. Carry the clock across
 * deep sleep (and our own restarts) instead: good to a few seconds, which is
 * plenty for certificates; NTP corrects it when it answers. */
void app_remember_clock(uint32_t secs_ahead) {
    time_t now = time(nullptr);
    s_rtc.epoch = cloud_clock_valid() ? (uint32_t)now + secs_ahead : 0;
    rtc_save();
}

static void restore_clock(void) {
    bool ours = s_woke || ESP.getResetInfoPtr()->reason == REASON_SOFT_RESTART;
    if (!ours || s_rtc.epoch < 1735689600) return;
    struct timeval tv = { (time_t)s_rtc.epoch + (time_t)(millis() / 1000), 0 };
    settimeofday(&tv, nullptr);
    s_rtc.epoch = 0;   /* used once: set again before the next sleep or restart */
    Serial.printf("app: clock restored from before the restart (%lu)\n", (unsigned long)tv.tv_sec);
}

static void __attribute__((noreturn)) sleep_for(int secs, const char *why) {
    /* the RTC timer's limit depends on this chip's clock calibration (~3.5 h);
     * clamp before saving the clock, which assumes we sleep exactly secs */
    uint64_t max_s = ESP.deepSleepMax() / 1000000ULL;
    if ((uint64_t)secs > max_s) secs = (int)max_s;
    Serial.printf("app: deep sleep %d s (%s), awake %lu ms\n", secs, why, millis());
    app_remember_clock(secs);
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    delay(10);
    ESP.deepSleep((uint64_t)secs * 1000000ULL, WAKE_RF_DEFAULT);
    for (;;) delay(1000);
}

/* ------------------------------------------------------- wake schedule */

static bool clock_now(time_t *now) {
    *now = time(nullptr);
    return cloud_clock_valid();   /* NTP, or carried across deep sleep */
}

/* Seconds until the whole hour nearest to approx_s from now (at most
 * SLEEP_LIMIT_S away), so the frame's own wakes fall on the hour. Without
 * the clock, approx_s. */
static int to_whole_hour(int approx_s) {
    time_t now;
    if (!clock_now(&now)) return approx_s;
    time_t t = (now + approx_s + 1800) / 3600 * 3600;
    if (t - now > SLEEP_LIMIT_S) t -= 3600;
    return (int)(t - now);
}

/* Seconds until the first whole hour at least margin_s from now; without the
 * clock, fallback_s. */
static int to_next_hour(int margin_s, int fallback_s) {
    time_t now;
    if (!clock_now(&now)) return fallback_s;
    return (int)((now + margin_s + 3599) / 3600 * 3600 - now);
}

static void read_battery(void) {
    uint32_t sum = 0;
    for (int i = 0; i < 16; i++) sum += analogRead(A0);   /* 0-1023 for 0-1.0 V */
    s_batt_raw = (int)(sum / 16);
    int mv = (int)((uint64_t)sum * 1000 * BATT_DIVIDER_X1000 / 1000 / 1024 / 16);
    /* nothing wired: the board's 100k holds A0 near 0 */
    s_batt_mv = mv > 2500 && mv < 4500 ? mv : -1;
}

static int battery_percent(void) {
    if (s_batt_mv < 0) return -1;
    int n = sizeof(CURVE) / sizeof(CURVE[0]);
    if (s_batt_mv >= CURVE[0].mv) return 100;
    for (int i = 1; i < n; i++)
        if (s_batt_mv >= CURVE[i].mv)
            return CURVE[i].pct + (CURVE[i - 1].pct - CURVE[i].pct) * (s_batt_mv - CURVE[i].mv) / (CURVE[i - 1].mv - CURVE[i].mv);
    return 0;
}

static void add_battery(cJSON *d) {
    cJSON_AddNumberToObject(d, "batteryRaw", s_batt_raw);   /* for calibrating BATT_DIVIDER_X1000 */
    if (s_batt_mv < 0) return;
    cJSON_AddNumberToObject(d, "batteryMv", s_batt_mv);
    cJSON_AddNumberToObject(d, "batteryPercent", battery_percent());
}

/* ------------------------------------------------------- wake deadline */

/* A wake normally takes ~20 s (~40 s with a refresh, ~35 s more for an
 * update). If one runs past this, something is stuck in a loop that keeps
 * yielding (a loop that doesn't yield trips the soft watchdog instead, and
 * the next boot reports the crash): record where, and sleep. */
#define WAKE_DEADLINE_S 180
#define DEADLINE_SLEEP_S 60

static Ticker s_deadline;
static const char *s_stage = "boot";
static char s_stage_detail[64];

void app_stage(const char *stage, const char *detail) {
    s_stage = stage;
    strlcpy(s_stage_detail, detail ? detail : "", sizeof(s_stage_detail));
    Serial.printf_P(PSTR("app: [%s] %s (%lu ms)\n"), stage, s_stage_detail, millis());
}

/* SDK timer context: no yielding, so no WiFi calls or delay(); the SDK's own
 * deep sleep is asynchronous and fine from here. */
static void on_deadline(void) {
    strlcpy(s_rtc.dl_stage, s_stage, sizeof(s_rtc.dl_stage));
    strlcpy(s_rtc.dl_detail, s_stage_detail, sizeof(s_rtc.dl_detail));
    s_rtc.dl_ms = millis();
    s_rtc.dl_heap = ESP.getFreeHeap();
    Serial.printf_P(PSTR("app: wake deadline: stuck at [%s] %s after %lu ms; sleeping %d s\n"),
                  s_rtc.dl_stage, s_rtc.dl_detail, (unsigned long)s_rtc.dl_ms, DEADLINE_SLEEP_S);
    app_remember_clock(DEADLINE_SLEEP_S);   /* saves s_rtc too */
    system_deep_sleep_set_option(0);        /* WAKE_RF_DEFAULT */
    system_deep_sleep((uint64_t)DEADLINE_SLEEP_S * 1000000ULL);
}

/* the previous wake's overrun, if any, as an event (cleared once delivered) */
static bool report_deadline(void) {
    if (!s_rtc.dl_stage[0]) return false;
    cJSON *d = cJSON_CreateObject();
    cJSON_AddStringToObject(d, "stage", s_rtc.dl_stage);
    if (s_rtc.dl_detail[0]) cJSON_AddStringToObject(d, "detail", s_rtc.dl_detail);
    cJSON_AddNumberToObject(d, "awakeMs", s_rtc.dl_ms);
    cJSON_AddNumberToObject(d, "freeHeap", s_rtc.dl_heap);
    cJSON_AddNumberToObject(d, "deadlineS", WAKE_DEADLINE_S);
    cJSON_AddStringToObject(d, "fw", FW_VERSION);
    cloud_event("wakeDeadline", d);
    return true;
}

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
    add_battery(d);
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
    add_battery(d);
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

/* Open for a while, then sleep until the next whole hour and try the saved
 * networks again (app_loop): someone who has to fix the Wi-Fi knows when to
 * come back. A visitor keeps it open until they have been gone a while. */
static void enter_setup(setup_info_t *info, const scan_entry_t *scan, int n_scan) {
    int open_s = s_woke ? SETUP_OPEN_S : SETUP_OPEN_COLD_S;
    time_t now;
    info->open_min = open_s / 60;
    if (clock_now(&now)) {
        info->open_until = now + open_s;
        info->next_open = (info->open_until + 5 * 60 + 3599) / 3600 * 3600;   /* as to_next_hour, then */
    }
    WiFi.mode(WIFI_AP_STA);
    WiFi.softAP(g_ap_ssid, g_ap_pass);
    portal_set_scan(scan, n_scan);
    portal_start(true);
    Serial.printf("app: setup mode for %d min: join '%s' (password '%s'), open http://192.168.4.1/\n",
                  info->open_min, g_ap_ssid, g_ap_pass);
    s_deadline.detach();   /* setup mode stays awake on purpose */
    app_stage("setup", g_ap_ssid);
    screen_setup(info);
    s_setup = true;
    s_setup_open_ms = (uint32_t)open_s * 1000;
    s_setup_close_ms = millis() + s_setup_open_ms;
}

/* ------------------------------------------------------------ setup/loop */

/* Online: check the content, report, deep-sleep. Doesn't return. */
static void __attribute__((noreturn)) run_online(uint32_t connect_ms) {
    s_rtc.setup_restarts = 0;
    strlcpy(s_ip, WiFi.localIP().toString().c_str(), sizeof(s_ip));
    Serial.printf("app: online: '%s' %s in %lu ms\n", s_ssid, s_ip, connect_ms);
    cloud_start();
    app_stage("clock", NULL);
    for (uint32_t t0 = millis(); !cloud_clock_valid() && millis() - t0 < 15000;) delay(100);
    bool overran = report_deadline();
    /* updates first: whatever goes wrong later in a wake, a fix can still arrive */
    app_stage("ota", NULL);
    ota_check(!s_woke, s_rtc.wakes, s_batt_mv > 0 ? s_batt_mv : 0);
    int sleep_s = content_step(s_ssid, s_ip);   /* content, or the Connected screen */
    /* the server's time if sooner, else our own heartbeat, on the hour */
    int beat = to_whole_hour(HEARTBEAT_S);
    if (sleep_s > beat) sleep_s = beat;
    app_stage("report", NULL);
    cJSON *st = cJSON_CreateObject();
    cJSON_AddStringToObject(st, "wake", s_woke ? "timer" : reset_reason());
    cJSON_AddNumberToObject(st, "wakes", s_rtc.wakes);
    cJSON_AddNumberToObject(st, "connectMs", connect_ms);
    cJSON_AddNumberToObject(st, "awakeMs", millis());
    cJSON_AddNumberToObject(st, "sleepS", sleep_s);
    if (s_rtc.missed) {
        cJSON_AddNumberToObject(st, "missedWakes", s_rtc.missed);
        cJSON_AddStringToObject(st, "missedWhy", s_rtc.missed_why);
    }
    cloud_status_now(st);
    if (cloud_pump(30000)) {
        s_rtc.missed = 0; s_rtc.missed_why[0] = 0;
        if (overran) s_rtc.dl_stage[0] = 0;
        rtc_save();
    }
    app_stage("sleep", NULL);
    sleep_for(sleep_s, "next content check");
}

void app_setup(void) {
    Serial.begin(115200);
    setenv("TZ", FRAME_TZ, 1);   /* local time, for the setup screen */
    tzset();
    s_woke = ESP.getResetInfoPtr()->reason == REASON_DEEP_SLEEP_AWAKE;
    read_battery();   /* before Wi-Fi: no radio load */
    rtc_load();
    s_deadline.once(WAKE_DEADLINE_S, on_deadline);
    restore_clock();
    if (s_woke) s_rtc.wakes++;
    else s_rtc.wakes = 0;
    Serial.printf("\n\nPhotoPainter firmware %s (ESP8266, reset: %s, battery %d mV (%d%%, raw %d), wake %lu)\n",
                  FW_VERSION, reset_reason(), s_batt_mv, battery_percent(), s_batt_raw, s_rtc.wakes);
    WiFi.persistent(false);   /* our own store; don't let the SDK write credentials to flash */
    WiFi.mode(WIFI_STA);
    store_begin();
    identity();
    WiFi.hostname(g_hostname);
    cloud_init();
    if (!s_woke) report_boot();

    /* heap, not static: freed before going online (setup mode keeps them) */
    saved_net_t *saved = (saved_net_t *)calloc(MAX_SAVED, sizeof(saved_net_t));
    scan_entry_t *scan = (scan_entry_t *)calloc(MAX_SCAN, sizeof(scan_entry_t));
    if (!saved || !scan) ESP.restart();
    int n_saved = netstore_load(saved, MAX_SAVED);
    Serial.printf("app: %d saved network(s)%s%s; heap %u\n", n_saved, n_saved ? ", first " : "", n_saved ? saved[0].ssid : "", ESP.getFreeHeap());
    uint32_t t_connect = 0;
    const char *why_failed[MAX_SAVED] = {};
    if (s_woke) {
        /* timer wake: no scan, straight to the saved networks */
        for (int i = 0; i < n_saved && !s_online; i++) {
            const char *why;
            uint32_t t0 = millis();
            app_stage("wifi", saved[i].ssid);
            if (wifi_connect(saved[i].ssid, saved[i].pass, 15000, &why)) {
                s_online = true;
                t_connect = millis() - t0;
                strlcpy(s_ssid, saved[i].ssid, sizeof(s_ssid));
            } else {
                why_failed[i] = why;
                snprintf(s_rtc.missed_why, sizeof(s_rtc.missed_why), "%.20s: %s", saved[i].ssid, why);
            }
        }
        if (s_online) { free(saved); free(scan); run_online(t_connect); }
        /* no Wi-Fi: on to the setup screen (with when it is open), below */
        if (n_saved > 0) { s_rtc.missed++; rtc_save(); }
    }
    int n_scan = wifi_scan(scan, MAX_SCAN);
    static setup_info_t info;   /* small; setup mode keeps pointing into it */
    memset(&info, 0, sizeof(info));
    info.reason = SETUP_FIRST_BOOT;

    if (s_woke && n_saved > 0) {
        /* just tried them all, above: report what happened */
        for (int i = 0; i < n_saved; i++) {
            bool seen = false;
            for (int s = 0; s < n_scan; s++) seen |= !strcmp(scan[s].ssid, saved[i].ssid);
            if (seen && why_failed[i]) {
                info.failed[info.n_failed] = saved[i].ssid;
                info.failed_why[info.n_failed++] = why_failed[i];
            } else if (!seen) {
                info.missing[info.n_missing++] = saved[i].ssid;
            }
        }
        info.reason = info.n_failed ? SETUP_CONNECT_FAILED : SETUP_NOT_FOUND;
    } else if (n_saved > 0) {
        /* try visible saved networks, strongest first */
        for (int s = 0; s < n_scan && !s_online; s++)
            for (int i = 0; i < n_saved && !s_online; i++) {
                if (strcmp(scan[s].ssid, saved[i].ssid) != 0) continue;
                const char *why;
                uint32_t t0 = millis();
                app_stage("wifi", saved[i].ssid);
                if (wifi_connect(saved[i].ssid, saved[i].pass, 20000, &why)) {
                    s_online = true;
                    t_connect = millis() - t0;
                    strlcpy(s_ssid, saved[i].ssid, sizeof(s_ssid));
                    strlcpy(s_ip, WiFi.localIP().toString().c_str(), sizeof(s_ip));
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
        char note[100];
        if (netstore_get_str("note", note, sizeof(note)) && note[0]) {
            cloud_log('I', "setup", "%s", note);
            netstore_set_str("note", "");
        }
        free(saved); free(scan);   /* leave DRAM to TLS (see cloud.cpp) */
        run_online(t_connect);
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
    /* only setup mode gets here; online runs end in deep sleep */
    portal_loop();
    uint32_t now = millis();
    /* a visitor keeps setup open until they have been gone a while */
    if (WiFi.softAPgetStationNum() > 0 && (int32_t)(now + SETUP_OPEN_S * 1000UL - s_setup_close_ms) > 0)
        s_setup_close_ms = now + SETUP_OPEN_S * 1000UL;
    if ((int32_t)(now - s_setup_close_ms) > 0)
        sleep_for(to_next_hour(5 * 60, 3600 - (int)(s_setup_open_ms / 1000)), "setup unused");
}
