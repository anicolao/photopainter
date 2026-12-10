#include "app.h"
#include <stdio.h>
#include <string.h>
#include "gfx.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "cloud.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "screen";

/* Skip the ~20 s refresh when the panel already shows the same content. */
static bool already_shown(const char *sig) {
    char last[768] = "";
    if (netstore_get_str("last_screen", last, sizeof(last)) && strcmp(last, sig) == 0) {
        ESP_LOGI(TAG, "panel already shows this screen; skipping refresh");
        return true;
    }
    return false;
}

bool screen_is(const char *sig) {
    char last[768] = "";
    return netstore_get_str("last_screen", last, sizeof(last)) && strcmp(last, sig) == 0;
}

bool screen_shows_content(void) {
    char last[768] = "";
    return netstore_get_str("last_screen", last, sizeof(last)) && strncmp(last, "png|", 4) == 0;
}

/* Refresh the panel from the framebuffer and record what it now shows. A
 * single displayRefreshed event says so; extra fields and an image ride along. */
static void show_ex(const char *screen, const char *sig, cJSON *extra, const char *image_id,
                    const uint8_t *png, size_t len) {
    static SemaphoreHandle_t lock;   /* one refresh at a time (main and content task) */
    if (!lock) lock = xSemaphoreCreateMutex();
    xSemaphoreTake(lock, portMAX_DELAY);
    int64_t t0 = esp_timer_get_time();
    netstore_set_str("last_screen", "");   /* unknown while the panel changes */
    bool ok = epd_init() == ESP_OK && epd_refresh() == ESP_OK;
    if (ok) netstore_set_str("last_screen", sig);
    else ESP_LOGE(TAG, "display refresh failed");
    epd_sleep();
    xSemaphoreGive(lock);
    cJSON *d = extra ? extra : cJSON_CreateObject();
    cJSON_AddStringToObject(d, "screen", screen);
    cJSON_AddBoolToObject(d, "ok", ok);
    cJSON_AddNumberToObject(d, "durationMs", (double)((esp_timer_get_time() - t0) / 1000));
    if (image_id && png) cloud_event_with_image("displayRefreshed", d, image_id, png, len);
    else cloud_event("displayRefreshed", d);
}

static void show(const char *screen, const char *sig) { show_ex(screen, sig, NULL, NULL, NULL, 0); }

void screen_show_content(const char *sig, cJSON *extra, const char *image_id, const uint8_t *png, size_t len) {
    show_ex("content", sig, extra, image_id, png, len);
}

static void footer(void) {
    char buf[96];
    snprintf(buf, sizeof(buf), "Device %s  -  firmware %s", g_device_id, FW_VERSION);
    int m = EPD_WIDTH < 800 ? 16 : 24;
    gfx_text(&font_sans20, EPD_WIDTH - m - gfx_text_width(&font_sans20, buf), EPD_HEIGHT - m - 8, buf, EPD_BLACK);
}

void screen_setup(const setup_info_t *in) {
    char sig[768], qr[128], buf[256];
    snprintf(qr, sizeof(qr), "WIFI:T:WPA;S:%s;P:%s;;", g_ap_ssid, g_ap_pass);

    const char *reason =
        in->reason == SETUP_FIRST_BOOT     ? "No Wi-Fi network has been set up yet." :
        in->reason == SETUP_NOT_FOUND      ? "None of the saved Wi-Fi networks are in range." :
                                             "Could not connect to the saved Wi-Fi network.";

    /* details: what went wrong, and what is nearby */
    char details[400] = "";
    for (int i = 0; i < in->n_failed; i++)
        snprintf(details + strlen(details), sizeof(details) - strlen(details), "%s: %s.\n",
                 in->failed[i], in->failed_why[i]);
    if (in->n_missing) {
        snprintf(details + strlen(details), sizeof(details) - strlen(details), "Saved, not found: ");
        for (int i = 0; i < in->n_missing; i++)
            snprintf(details + strlen(details), sizeof(details) - strlen(details), "%s%s",
                     i ? ", " : "", in->missing[i]);
        strlcat(details, ".\n", sizeof(details));
    }
    if (in->n_nearby) {
        strlcat(details, "Nearby: ", sizeof(details));
        for (int i = 0; i < in->n_nearby && i < 6; i++)
            snprintf(details + strlen(details), sizeof(details) - strlen(details), "%s%s",
                     i ? ", " : "", in->nearby[i].ssid);
        strlcat(details, ".", sizeof(details));
    } else {
        strlcat(details, "No Wi-Fi networks were visible.", sizeof(details));
    }

    snprintf(sig, sizeof(sig), "setup|%s|%s|%s|%s", qr, reason, details, FW_VERSION);
    if (already_shown(sig)) return;

    epd_fill(EPD_WHITE);
    if (EPD_WIDTH < 800) {   /* 5.65": 600x448 */
        gfx_rect(0, 0, EPD_WIDTH, 6, EPD_BLUE);
        gfx_text(&font_bold40, 16, 12, "Set up this PhotoPainter", EPD_BLACK);
        int top = gfx_text_wrapped(&font_sans20, 16, 62, EPD_WIDTH - 32, reason, EPD_RED) + 6;
        int side = gfx_qr(8, top, 200, qr);
        gfx_text(&font_sans20, 8 + (side - gfx_text_width(&font_sans20, "Scan to join")) / 2,
                 top + side, "Scan to join", EPD_BLACK);
        int x = 8 + side + 16, y = top + 8;
        gfx_text(&font_bold28, x, y, "1. Join Wi-Fi", EPD_BLACK);              y += 36;
        gfx_text(&font_mono28, x, y, g_ap_ssid, EPD_BLUE);                     y += 34;
        gfx_text(&font_sans20, x, y + 4, "Password", EPD_BLACK);
        gfx_text(&font_mono28, x + 100, y, g_ap_pass, EPD_BLUE);               y += 46;
        gfx_text(&font_bold28, x, y, "2. Open this page", EPD_BLACK);          y += 36;
        gfx_text(&font_mono28, x, y, "http://192.168.4.1/", EPD_BLUE);         y += 36;
        y = y > top + side + 24 ? y : top + side + 24;
        gfx_rect(16, y + 4, EPD_WIDTH - 32, 2, EPD_BLACK);
        gfx_text_wrapped(&font_sans20, 16, y + 10, EPD_WIDTH - 32, details, EPD_BLACK);
        footer();
        ESP_LOGI(TAG, "showing setup screen (%s)", g_ap_ssid);
        show("setup", sig);
        return;
    }
    gfx_rect(0, 0, EPD_WIDTH, 8, EPD_BLUE);
    gfx_text(&font_bold40, 24, 22, "Set up this PhotoPainter", EPD_BLACK);
    gfx_text(&font_bold28, 24, 74, reason, EPD_RED);

    int side = gfx_qr(16, 112, 320, qr);
    gfx_text(&font_sans20, 16 + (side - gfx_text_width(&font_sans20, "Scan with your phone camera")) / 2,
             112 + side + 2, "Scan with your phone camera", EPD_BLACK);

    int x = 360, y = 124;
    gfx_text(&font_bold28, x, y, "1. Join this Wi-Fi network", EPD_BLACK);      y += 38;
    gfx_text(&font_sans20, x, y + 4, "Name", EPD_BLACK);
    gfx_text(&font_mono28, x + 110, y, g_ap_ssid, EPD_BLUE);                  y += 34;
    gfx_text(&font_sans20, x, y + 4, "Password", EPD_BLACK);
    gfx_text(&font_mono28, x + 110, y, g_ap_pass, EPD_BLUE);                  y += 48;
    gfx_text(&font_bold28, x, y, "2. Open the setup page", EPD_BLACK);         y += 38;
    gfx_text(&font_mono28, x, y, "http://192.168.4.1/", EPD_BLUE);             y += 36;
    gfx_text(&font_sans20, x, y, "It usually opens by itself after joining.", EPD_BLACK); y += 34;

    gfx_rect(x, y, EPD_WIDTH - x - 24, 2, EPD_BLACK);                          y += 8;
    gfx_text_wrapped(&font_sans20, x, y, EPD_WIDTH - x - 24, details, EPD_BLACK);
    footer();

    snprintf(buf, sizeof(buf), "showing setup screen (%s)", g_ap_ssid);
    ESP_LOGI(TAG, "%s", buf);
    show("setup", sig);
}

/* QR (top-left x,y, at most max_side) with a caption and, when claiming, the
 * code under it; returns the bottom. */
static int qr_block(int x, int y, int max_side, const char *qr, const char *caption, const char *code) {
    int side = gfx_qr(x, y, max_side, qr);
    if (side < 0) side = max_side;
    y += side + 2;
    gfx_text(&font_sans20, x + (side - gfx_text_width(&font_sans20, caption)) / 2, y, caption, EPD_BLACK);
    y += 26;
    if (code && code[0]) {
        gfx_text(&font_bold40, x + (side - gfx_text_width(&font_bold40, code)) / 2, y, code, EPD_RED);
        y += 48;
    }
    return y;
}

void screen_connected(const char *ssid, const char *ip, const char *claim) {
    char sig[256], url[64], host[64], claim_url[256] = "";
    bool claiming = claim && claim[0];
    snprintf(url, sizeof(url), "http://%s/", ip);
    snprintf(host, sizeof(host), "http://%s.local/", g_hostname);
    if (claiming) snprintf(claim_url, sizeof(claim_url), CLOUD_ADMIN_URL "claim#f=%s&c=%s", cloud_frame_id(), claim);
    snprintf(sig, sizeof(sig), "ok|%s|%s|%s|%s", ssid, ip, FW_VERSION, claiming ? claim : "");
    if (already_shown(sig)) return;
    /* while unclaimed the QR claims the frame; afterwards it opens the local page */
    const char *qr = claiming ? claim_url : url;
    const char *caption = claiming ? "Scan to claim this frame" : "Scan to manage";
    const char *todo = claiming ? "Claim this frame with the code below the QR code, then set an image URL for it on the admin site."
                                : "No content yet: set an image URL for this frame on the admin site.";

    epd_fill(EPD_WHITE);
    if (EPD_WIDTH < 800) {   /* 5.65": 600x448 */
        gfx_rect(0, 0, EPD_WIDTH, 6, EPD_GREEN);
        gfx_text(&font_bold40, 16, 12, "Connected", EPD_GREEN);
        int y = 70;
        gfx_text(&font_sans20, 16, y, "Wi-Fi network", EPD_BLACK);           y += 24;
        gfx_text(&font_bold28, 16, y, ssid, EPD_BLACK);                      y += 44;
        gfx_text(&font_sans20, 16, y, "Manage this display at", EPD_BLACK);  y += 24;
        gfx_text(&font_mono28, 16, y, url, EPD_BLUE);
        int qx = EPD_WIDTH - 8 - 180, bottom = qr_block(qx, 64, 180, qr, claiming ? "Scan to claim" : caption, claim);
        y = bottom + 8;
        gfx_text(&font_mono28, 16, y, host, EPD_BLUE);                       y += 40;
        int x = gfx_text(&font_sans20, 16, y, "Fleet admin & health: ", EPD_BLACK);
        gfx_text(&font_sans20, x, y, "anicolao.github.io/photopainter", EPD_BLUE); y += 30;
        if (!claiming) gfx_text_wrapped(&font_sans20, 16, y, EPD_WIDTH - 32, todo, EPD_BLACK);
        footer();
        show("connected", sig);
        return;
    }
    gfx_rect(0, 0, EPD_WIDTH, 8, EPD_GREEN);
    gfx_text(&font_bold40, 24, 22, "Connected", EPD_GREEN);
    int y = 100;
    gfx_text(&font_sans20, 24, y, "Wi-Fi network", EPD_BLACK);       y += 26;
    gfx_text(&font_bold28, 24, y, ssid, EPD_BLACK);                  y += 52;
    gfx_text(&font_sans20, 24, y, "Manage this display at", EPD_BLACK); y += 26;
    gfx_text(&font_mono28, 24, y, url, EPD_BLUE);                    y += 36;
    gfx_text(&font_mono28, 24, y, host, EPD_BLUE);                   y += 52;
    gfx_text(&font_sans20, 24, y, "Fleet admin & health:", EPD_BLACK); y += 26;
    gfx_text(&font_sans20, 24, y, "anicolao.github.io/photopainter", EPD_BLUE); y += 40;
    gfx_text_wrapped(&font_sans20, 24, y, 440, todo, EPD_BLACK);
    qr_block(EPD_WIDTH - 24 - 220, 90, 220, qr, caption, claim);   /* clear of the .local address */
    footer();
    show("connected", sig);
}
