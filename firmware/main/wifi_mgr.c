#include "app.h"
#include <string.h>
#include <stdio.h>
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "lwip/ip4_addr.h"

static const char *TAG = "wifi";

#define BIT_GOT_IP BIT0
#define BIT_FAIL   BIT1

char g_device_id[5];
char g_ap_ssid[33];
char g_ap_pass[17];
char g_hostname[32];

static EventGroupHandle_t s_ev;
static esp_netif_t *s_sta, *s_ap;
static volatile bool s_connecting;
static volatile int s_retries;
static volatile uint8_t s_last_reason;
static volatile bool s_connected;
static bool s_ap_on;

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = data;
        s_connected = false;
        s_last_reason = d->reason;
        ESP_LOGW(TAG, "STA disconnected, reason %d (%s)", d->reason, wifi_mgr_reason_str(d->reason));
        if (s_connecting) {
            if (s_retries-- > 0) esp_wifi_connect();
            else xEventGroupSetBits(s_ev, BIT_FAIL);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "got IP " IPSTR, IP2STR(&e->ip_info.ip));
        s_connected = true;
        xEventGroupSetBits(s_ev, BIT_GOT_IP);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) {
        ESP_LOGI(TAG, "client joined setup AP");
    }
}

void wifi_mgr_init(void) {
    s_ev = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_sta = esp_netif_create_default_wifi_sta();
    s_ap = esp_netif_create_default_wifi_ap();

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(g_device_id, sizeof(g_device_id), "%02X%02X", mac[4], mac[5]);
    snprintf(g_ap_ssid, sizeof(g_ap_ssid), "PhotoPainter-%s", g_device_id);
    snprintf(g_hostname, sizeof(g_hostname), "photopainter-%02x%02x", mac[4], mac[5]);
    esp_netif_set_hostname(s_sta, g_hostname);
    netstore_ap_password(g_ap_pass, sizeof(g_ap_pass));

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));  /* we keep our own list */
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
}

int wifi_mgr_scan(scan_entry_t *out, int max) {
    wifi_scan_config_t sc = { .show_hidden = false };
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) return 0;
    uint16_t n = MAX_SCAN * 2;
    wifi_ap_record_t *recs = calloc(n, sizeof(*recs));
    if (!recs) return 0;
    esp_wifi_scan_get_ap_records(&n, recs);   /* sorted by RSSI already */
    int count = 0;
    for (int i = 0; i < n && count < max; i++) {
        if (!recs[i].ssid[0]) continue;
        bool dup = false;
        for (int j = 0; j < count; j++)
            if (strcmp(out[j].ssid, (char *)recs[i].ssid) == 0) { dup = true; break; }
        if (dup) continue;
        strlcpy(out[count].ssid, (char *)recs[i].ssid, sizeof(out[count].ssid));
        out[count].rssi = recs[i].rssi;
        out[count].auth = recs[i].authmode;
        count++;
    }
    free(recs);
    ESP_LOGI(TAG, "scan: %d networks", count);
    return count;
}

bool wifi_mgr_connect(const char *ssid, const char *pass, int timeout_ms, uint8_t *reason) {
    wifi_config_t c = {0};
    strlcpy((char *)c.sta.ssid, ssid, sizeof(c.sta.ssid));
    strlcpy((char *)c.sta.password, pass, sizeof(c.sta.password));
    c.sta.threshold.authmode = WIFI_AUTH_OPEN;
    c.sta.pmf_cfg.capable = true;
    c.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    c.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;

    s_connecting = false;
    esp_wifi_disconnect();
    xEventGroupClearBits(s_ev, BIT_GOT_IP | BIT_FAIL);
    s_last_reason = 0;
    s_retries = 2;
    esp_wifi_set_config(WIFI_IF_STA, &c);
    s_connecting = true;
    ESP_LOGI(TAG, "connecting to '%s'", ssid);
    esp_wifi_connect();
    EventBits_t b = xEventGroupWaitBits(s_ev, BIT_GOT_IP | BIT_FAIL, pdFALSE, pdFALSE,
                                        pdMS_TO_TICKS(timeout_ms));
    s_connecting = false;
    if (b & BIT_GOT_IP) return true;
    if (reason) *reason = s_last_reason;
    esp_wifi_disconnect();
    return false;
}

void wifi_mgr_start_ap(void) {
    if (s_ap_on) return;
    wifi_config_t ap = {
        .ap = { .channel = 6, .max_connection = 4, .authmode = WIFI_AUTH_WPA2_PSK,
                .pmf_cfg = { .required = false } },
    };
    strlcpy((char *)ap.ap.ssid, g_ap_ssid, sizeof(ap.ap.ssid));
    ap.ap.ssid_len = strlen(g_ap_ssid);
    strlcpy((char *)ap.ap.password, g_ap_pass, sizeof(ap.ap.password));

    /* Hand out our own address as DNS server so the captive DNS works. */
    esp_netif_ip_info_t ip;
    esp_netif_get_ip_info(s_ap, &ip);
    esp_netif_dns_info_t dns = { .ip.u_addr.ip4.addr = ip.ip.addr, .ip.type = ESP_IPADDR_TYPE_V4 };
    uint8_t offer = 0x02; /* OFFER_DNS */
    esp_netif_dhcps_stop(s_ap);
    esp_netif_dhcps_option(s_ap, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offer, sizeof(offer));
    esp_netif_set_dns_info(s_ap, ESP_NETIF_DNS_MAIN, &dns);
#ifdef ESP_NETIF_CAPTIVEPORTAL_URI
    static char uri[] = "http://192.168.4.1/";
    esp_netif_dhcps_option(s_ap, ESP_NETIF_OP_SET, ESP_NETIF_CAPTIVEPORTAL_URI, uri, strlen(uri));
#endif
    esp_netif_dhcps_start(s_ap);

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    s_ap_on = true;
    ESP_LOGI(TAG, "setup AP '%s' up at " IPSTR, g_ap_ssid, IP2STR(&ip.ip));
}

bool wifi_mgr_is_connected(void) { return s_connected; }

void wifi_mgr_ip(char *out, size_t len) {
    esp_netif_ip_info_t ip = {0};
    esp_netif_get_ip_info(s_sta, &ip);
    snprintf(out, len, IPSTR, IP2STR(&ip.ip));
}

const char *wifi_mgr_reason_str(uint8_t r) {
    switch (r) {
    case 0: return "timed out";
    case WIFI_REASON_NO_AP_FOUND: return "network not found";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE: return "authentication failed (wrong password?)";
    case WIFI_REASON_ASSOC_FAIL:
    case WIFI_REASON_ASSOC_EXPIRE: return "association failed";
    case WIFI_REASON_BEACON_TIMEOUT: return "lost signal";
    case WIFI_REASON_CONNECTION_FAIL: return "connection failed";
    default: return "connection failed";
    }
}

int wifi_mgr_ap_clients(void) {
    wifi_sta_list_t l;
    return s_ap_on && esp_wifi_ap_get_sta_list(&l) == ESP_OK ? l.num : 0;
}
