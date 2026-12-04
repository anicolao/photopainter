#include "app.h"
#include <string.h>
#include "nvs.h"
#include "esp_random.h"
#include "esp_log.h"

#define NS "netcfg"
static const char *TAG = "netstore";

typedef struct {
    uint8_t count;
    saved_net_t nets[MAX_SAVED];
} store_blob_t;

static void load_blob(store_blob_t *b) {
    memset(b, 0, sizeof(*b));
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return;
    size_t len = sizeof(*b);
    if (nvs_get_blob(h, "nets", b, &len) != ESP_OK || len != sizeof(*b) || b->count > MAX_SAVED)
        memset(b, 0, sizeof(*b));
    nvs_close(h);
}

static bool save_blob(const store_blob_t *b) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err = nvs_set_blob(h, "nets", b, sizeof(*b));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) ESP_LOGE(TAG, "save failed: %s", esp_err_to_name(err));
    return err == ESP_OK;
}

int netstore_load(saved_net_t *out, int max) {
    store_blob_t b;
    load_blob(&b);
    int n = b.count < max ? b.count : max;
    memcpy(out, b.nets, n * sizeof(saved_net_t));
    return n;
}

bool netstore_add(const char *ssid, const char *pass) {
    store_blob_t b, nb = {0};
    load_blob(&b);
    strlcpy(nb.nets[0].ssid, ssid, sizeof(nb.nets[0].ssid));
    strlcpy(nb.nets[0].pass, pass, sizeof(nb.nets[0].pass));
    nb.count = 1;
    for (int i = 0; i < b.count && nb.count < MAX_SAVED; i++)
        if (strcmp(b.nets[i].ssid, ssid) != 0) nb.nets[nb.count++] = b.nets[i];
    return save_blob(&nb);
}

bool netstore_forget(const char *ssid) {
    store_blob_t b, nb = {0};
    load_blob(&b);
    for (int i = 0; i < b.count; i++)
        if (strcmp(b.nets[i].ssid, ssid) != 0) nb.nets[nb.count++] = b.nets[i];
    return save_blob(&nb);
}

bool netstore_get_str(const char *key, char *out, size_t len) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    bool ok = nvs_get_str(h, key, out, &len) == ESP_OK;
    nvs_close(h);
    return ok;
}

void netstore_set_str(const char *key, const char *val) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, key, val);
    nvs_commit(h);
    nvs_close(h);
}

void netstore_ap_password(char *out, size_t len) {
    if (netstore_get_str("ap_pass", out, len) && strlen(out) >= 8) return;
    /* unambiguous characters only: it is typed by hand sometimes */
    static const char alphabet[] = "abcdefghjkmnpqrstuvwxyz23456789";
    size_t n = len - 1 < 10 ? len - 1 : 10;
    for (size_t i = 0; i < n; i++) out[i] = alphabet[esp_random() % (sizeof(alphabet) - 1)];
    out[n] = 0;
    netstore_set_str("ap_pass", out);
}
