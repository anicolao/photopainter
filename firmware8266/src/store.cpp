#include "store.h"
#include <Arduino.h>
#include <LittleFS.h>
#include <string.h>

#define NETS_FILE "/nets.bin"

bool store_begin(void) {
    /* formats a blank (or foreign) filesystem on first use */
    bool ok = LittleFS.begin();
    if (!ok) Serial.println("store: LittleFS unavailable");
    return ok;
}

static String path(const char *key) { return String("/kv/") + key; }

bool netstore_get_str(const char *key, char *out, size_t len) {
    File f = LittleFS.open(path(key), "r");
    if (!f) return false;
    size_t n = f.read((uint8_t *)out, len - 1);
    out[n] = 0;
    f.close();
    return true;
}

void netstore_set_str(const char *key, const char *val) {
    /* skip identical rewrites: flash wear */
    char cur[96];
    size_t n = strlen(val);
    if (n < sizeof(cur) && netstore_get_str(key, cur, sizeof(cur)) && strcmp(cur, val) == 0) return;
    File f = LittleFS.open(path(key), "w");
    if (!f) return;
    f.write((const uint8_t *)val, n);
    f.close();
}

typedef struct {
    uint8_t count;
    saved_net_t nets[MAX_SAVED];
} store_blob_t;

static void load_blob(store_blob_t *b) {
    memset(b, 0, sizeof(*b));
    File f = LittleFS.open(NETS_FILE, "r");
    if (!f) return;
    if (f.read((uint8_t *)b, sizeof(*b)) != sizeof(*b) || b->count > MAX_SAVED) memset(b, 0, sizeof(*b));
    f.close();
}

static bool save_blob(const store_blob_t *b) {
    File f = LittleFS.open(NETS_FILE, "w");
    if (!f) return false;
    bool ok = f.write((const uint8_t *)b, sizeof(*b)) == sizeof(*b);
    f.close();
    return ok;
}

/* blobs are ~800 bytes: on the heap only while in use (RAM is scarce) */
int netstore_load(saved_net_t *out, int max) {
    store_blob_t *b = (store_blob_t *)malloc(sizeof(store_blob_t));
    if (!b) return 0;
    load_blob(b);
    int n = b->count < max ? b->count : max;
    memcpy(out, b->nets, n * sizeof(saved_net_t));
    free(b);
    return n;
}

/* Rewrite the list keeping entries other than ssid, with (ssid, pass) first if given. */
static bool rewrite(const char *ssid, const char *pass) {
    store_blob_t *b = (store_blob_t *)malloc(sizeof(store_blob_t)), *nb = (store_blob_t *)calloc(1, sizeof(store_blob_t));
    bool ok = false;
    if (b && nb) {
        load_blob(b);
        if (pass) {
            strlcpy(nb->nets[0].ssid, ssid, sizeof(nb->nets[0].ssid));
            strlcpy(nb->nets[0].pass, pass, sizeof(nb->nets[0].pass));
            nb->count = 1;
        }
        for (int i = 0; i < b->count && nb->count < MAX_SAVED; i++)
            if (strcmp(b->nets[i].ssid, ssid) != 0) nb->nets[nb->count++] = b->nets[i];
        ok = save_blob(nb);
    }
    free(b);
    free(nb);
    return ok;
}

bool netstore_add(const char *ssid, const char *pass) { return rewrite(ssid, pass); }
bool netstore_forget(const char *ssid) { return rewrite(ssid, NULL); }

void netstore_ap_password(char *out, size_t len) {
    if (netstore_get_str("ap_pass", out, len) && strlen(out) >= 8) return;
    /* unambiguous characters only: it is typed by hand sometimes */
    static const char alphabet[] = "abcdefghjkmnpqrstuvwxyz23456789";
    size_t n = len - 1 < 10 ? len - 1 : 10;
    for (size_t i = 0; i < n; i++) out[i] = alphabet[RANDOM_REG32 % (sizeof(alphabet) - 1)];
    out[n] = 0;
    netstore_set_str("ap_pass", out);
}
