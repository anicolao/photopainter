/* Screens drawn by the firmware itself, laid out for the 4.2" 400x300 panel. */
#include "app.h"
#include <Arduino.h>
#include <stdio.h>
#include <string.h>
#include "gfx.h"
#include "cloud.h"

static bool already_shown(const char *sig) {
    if (screen_is(sig)) {
        Serial.println("screen: panel already shows this screen; skipping refresh");
        return true;
    }
    return false;
}

bool screen_is(const char *sig) {
    size_t n = strlen(sig) + 2;   /* longer stored values can't match */
    char *last = (char *)malloc(n);
    bool same = last && netstore_get_str("last_screen", last, n) && strcmp(last, sig) == 0;
    free(last);
    return same;
}

bool screen_shows_content(void) {
    char last[8];
    return netstore_get_str("last_screen", last, sizeof(last)) && strncmp(last, "png|", 4) == 0;
}

static void show_ex(const char *screen, const char *sig, cJSON *extra, const char *image_id,
                    const uint8_t *png, size_t len) {
    uint32_t t0 = millis();
    netstore_set_str("last_screen", "");   /* unknown while the panel changes */
    bool ok = epd_show();
    if (ok) netstore_set_str("last_screen", sig);
    else cloud_log('E', "screen", "display refresh failed (controller %s: BUSY never cleared)", epd_controller());
    cJSON *d = extra ? extra : cJSON_CreateObject();
    cJSON_AddStringToObject(d, "screen", screen);
    cJSON_AddBoolToObject(d, "ok", ok);
    cJSON_AddNumberToObject(d, "durationMs", (double)(millis() - t0));
    cJSON_AddStringToObject(d, "controller", epd_controller());
    if (image_id && png) cloud_event_with_image("displayRefreshed", d, image_id, png, len);
    else cloud_event("displayRefreshed", d);
}

void screen_show_content(const char *sig, cJSON *extra, const char *image_id, const uint8_t *png, size_t len) {
    show_ex("content", sig, extra, image_id, png, len);
}

static void footer(void) {
    char buf[64];
    snprintf(buf, sizeof(buf), "Device %s  -  firmware %s", g_device_id, FW_VERSION);
    gfx_text(&font_sans14, EPD_WIDTH - 8 - gfx_text_width(&font_sans14, buf), EPD_HEIGHT - 20, buf, EPD_BLACK);
}

#define DETAILS 400
#define SIG 640

/* When setup is open: shown first, so whoever is fixing the Wi-Fi knows when to come back. */
static void open_times(const setup_info_t *in, char *out, size_t cap) {
    if (in->open_until) {
        struct tm a, b;
        localtime_r(&in->open_until, &a);
        localtime_r(&in->next_open, &b);
        snprintf(out, cap, "Setup open until %02d:%02d; again at %02d:%02d, then hourly. ",
                 a.tm_hour, a.tm_min, b.tm_hour, b.tm_min);
    } else {
        snprintf(out, cap, "Setup open for %d minutes; again in about an hour, then hourly. ", in->open_min);
    }
}

void screen_setup(const setup_info_t *in) {
    char qr[96];
    char *sig = (char *)malloc(SIG), *details = (char *)malloc(DETAILS);
    if (!sig || !details) { free(sig); free(details); return; }
    snprintf(qr, sizeof(qr), "WIFI:T:WPA;S:%s;P:%s;;", g_ap_ssid, g_ap_pass);

    const char *reason =
        in->reason == SETUP_FIRST_BOOT ? "No Wi-Fi network has been set up yet." :
        in->reason == SETUP_NOT_FOUND  ? "None of the saved Wi-Fi networks are in range." :
                                         "Could not connect to the saved Wi-Fi network.";

    open_times(in, details, DETAILS);
    for (int i = 0; i < in->n_failed; i++)
        snprintf(details + strlen(details), DETAILS - strlen(details), "%s: %s. ",
                 in->failed[i], in->failed_why[i]);
    if (in->n_missing) {
        strlcat(details, "Saved, not found: ", DETAILS);
        for (int i = 0; i < in->n_missing; i++)
            snprintf(details + strlen(details), DETAILS - strlen(details), "%s%s", i ? ", " : "", in->missing[i]);
        strlcat(details, ". ", DETAILS);
    }
    if (in->n_nearby) {
        strlcat(details, "Nearby: ", DETAILS);
        for (int i = 0; i < in->n_nearby && i < 4; i++)
            snprintf(details + strlen(details), DETAILS - strlen(details), "%s%s", i ? ", " : "", in->nearby[i].ssid);
        strlcat(details, ".", DETAILS);
    } else {
        strlcat(details, "No Wi-Fi networks were visible.", DETAILS);
    }

    snprintf(sig, SIG, "setup|%s|%s|%s|%s", qr, reason, details, FW_VERSION);
    if (already_shown(sig)) { free(sig); free(details); return; }

    bool drawn = epd_render([&] {
    gfx_rect(0, 0, EPD_WIDTH, 5, EPD_RED);
    gfx_text(&font_bold26, 10, 10, "Set up this frame", EPD_BLACK);
    int y = gfx_text_wrapped(&font_bold18, 10, 44, EPD_WIDTH - 20, reason, EPD_RED) + 4;

    int side = gfx_qr(4, y, 156, qr);
    int x = 166, ry = y + 4;
    gfx_text(&font_bold18, x, ry, "1. Join this Wi-Fi", EPD_BLACK);      ry += 26;
    gfx_text(&font_sans14, x, ry, "Name", EPD_BLACK);                   ry += 17;
    gfx_text(&font_mono18, x, ry, g_ap_ssid, EPD_RED);                  ry += 24;
    gfx_text(&font_sans14, x, ry, "Password", EPD_BLACK);               ry += 17;
    gfx_text(&font_mono18, x, ry, g_ap_pass, EPD_RED);                  ry += 28;
    gfx_text(&font_bold18, x, ry, "2. Open", EPD_BLACK);
    gfx_text(&font_mono18, x + 76, ry + 1, "192.168.4.1", EPD_RED);    ry += 24;
    gfx_text(&font_sans14, x, ry, "(usually opens by itself)", EPD_BLACK);

    int dy = y + (side > 0 ? side : 150) + 2;
    gfx_text_wrapped(&font_sans14, 8, dy, EPD_WIDTH - 16, details, EPD_BLACK);
    footer();
    });
    free(details);
    if (!drawn) { cloud_log('E', "screen", "can't store the frame (flash)"); free(sig); return; }
    Serial.printf("screen: showing setup screen (%s)\n", g_ap_ssid);
    show_ex("setup", sig, NULL, NULL, NULL, 0);
    free(sig);
}

void screen_connected(const char *ssid, const char *ip) {
    char sig[160], url[40];
    snprintf(url, sizeof(url), "http://%s/", ip);
    snprintf(sig, sizeof(sig), "ok|%s|%s|%s", ssid, ip, FW_VERSION);
    if (already_shown(sig)) return;

    bool drawn = epd_render([&] {
    gfx_rect(0, 0, EPD_WIDTH, 5, EPD_BLACK);
    gfx_text(&font_bold26, 10, 10, "Connected", EPD_BLACK);
    int y = 50, w = 236;
    gfx_text(&font_sans14, 10, y, "Wi-Fi network", EPD_BLACK);           y += 17;
    gfx_text(&font_bold18, 10, y, ssid, EPD_BLACK);                      y += 30;
    gfx_text(&font_sans14, 10, y, "Manage this display at", EPD_BLACK);  y += 17;
    gfx_text(&font_mono18, 10, y, url, EPD_RED);                         y += 30;
    gfx_text(&font_sans14, 10, y, "Fleet admin & health:", EPD_BLACK);   y += 17;
    gfx_text(&font_sans14, 10, y, "anicolao.github.io/photopainter", EPD_RED); y += 26;
    gfx_text_wrapped(&font_sans14, 10, y, w, "No content yet: set an image URL for this frame on the admin site.", EPD_BLACK);
    int side = gfx_qr(250, 50, 146, url);
    gfx_text(&font_sans14, 250 + (side - gfx_text_width(&font_sans14, "Scan to manage")) / 2, 50 + side + 2,
             "Scan to manage", EPD_BLACK);
    footer();
    });
    if (!drawn) { cloud_log('E', "screen", "can't store the frame (flash)"); return; }
    show_ex("connected", sig, NULL, NULL, NULL, 0);
}
