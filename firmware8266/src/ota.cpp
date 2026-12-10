/*
 * Over-the-air updates (docs/OTA_DESIGN.md).
 *
 * On a cold boot and every OTA_EVERY_WAKES timer wakes, read the admin
 * site's firmware manifest; if this board's published version differs from
 * ours, download it into the free flash above the sketch and restart. The
 * core then copies it over the running sketch (no rollback on the ESP8266).
 * Update.end() refuses an image unless its appended RSA-3072 signature
 * verifies against OTA_PUBLIC_KEY, so only images signed with the release key
 * (tools/sign-fw.sh) are ever installed.
 */
#include "app.h"
#include <Arduino.h>
#include <ESP8266HTTPClient.h>
#include <ESP8266httpUpdate.h>
#include <Updater.h>
#include <WiFiClientSecure.h>
#include "cloud.h"
#include "vendor/cJSON.h"

#define SITE      "https://anicolao.github.io/photopainter/firmware/"
#define BOARD     "esp8266-bwr42"
#define MAX_TRIES 3
/* below this supply reading a flash write may fail half way (see README) */
#define MIN_SUPPLY_MV 3600   /* battery: about 10% left */

/* public half of ~/.config/photopainter/ota-signing-key.pem (tools/sign-fw.sh pubkey) */
static const char OTA_PUBLIC_KEY[] PROGMEM = R"(-----BEGIN PUBLIC KEY-----
MIIBojANBgkqhkiG9w0BAQEFAAOCAY8AMIIBigKCAYEAuUl+Zk+2kj/LaUYR5xJf
THl0MAHjKYcF8/z9ZiJYR51ZSiwtjWtPag+aWnf60/VsTKwmMqN0NjrX2bPpYnIc
207LZqyV/AFRR0FzOJqXIo+x7DLG53dK0SlfnvwrOFLnHNft+JjH5sR6mBaDSP/W
SiiPJ+4mDuQbdKPnc5Ik7Tjr6zEHMymRd1+ZhF2CU77ldJD+YSxgL3aNI7p6bgdk
WUcNm0n9jlU3y6fJd3VrYNs6aoxUl00yVvKBXoWTx6SSNcTObslnoMg6yM+xIZcB
GvSaYxmnMStgYnCG1JljCBpi8upEcx/Y6zJCjUuIHQhc6Tcws1gWdY3tOj8cqVL+
U6u7OVhMbinWc+574h/8CHT+fOI6jUE3nWKS1LlzAsJ+X7K1HPpRzt/18IakAMzQ
kq1AUqt+QIypsxKMJGam3EAEsFlYRtxyqYMzW/RFPkidDGImAfFaCu1+6FxvpyIB
z5GVgTYTjQCyFlKF1j7fXLW5B9U1aSD0k32uN9FEEJETAgMBAAE=
-----END PUBLIC KEY-----
)";

static bool get_manifest(char *version, size_t vcap, char *url, size_t ucap) {
    BearSSL::WiFiClientSecure tls;
    tls.setTrustAnchors(cloud_trust_anchors());
    HTTPClient http;
    http.setTimeout(15000);
    if (!http.begin(tls, SITE "manifest.json")) return false;
    int status = http.GET();
    String body = status == 200 ? http.getString() : String();
    http.end();
    if (status != 200) {
        Serial.printf("ota: manifest HTTP %d (TLS error %d)\n", status, tls.getLastSSLError());
        return false;
    }
    cJSON *m = cJSON_Parse(body.c_str());
    cJSON *b = cJSON_GetObjectItem(cJSON_GetObjectItem(m, "boards"), BOARD);
    const char *v = cJSON_GetStringValue(cJSON_GetObjectItem(b, "version"));
    const char *p = cJSON_GetStringValue(cJSON_GetObjectItem(b, "path"));
    bool ok = v && p && strlen(v) < vcap && !strstr(p, "..") && p[0] != '/';
    if (ok) {
        strlcpy(version, v, vcap);
        snprintf(url, ucap, SITE "%s", p);
    }
    cJSON_Delete(m);
    return ok;
}

/* "version:count" of failed attempts, so a bad release isn't retried forever */
static int tries(const char *version) {
    char v[48] = "";
    netstore_get_str("ota_try", v, sizeof(v));
    char *colon = strrchr(v, ':');
    if (!colon) return 0;
    *colon = 0;
    return strcmp(v, version) == 0 ? atoi(colon + 1) : 0;
}

static void set_tries(const char *version, int n) {
    char v[48];
    snprintf(v, sizeof(v), "%s:%d", version, n);
    netstore_set_str("ota_try", v);
}

void ota_check(bool cold, uint32_t wakes, uint32_t supply_mv) {
    if (!cold && wakes % OTA_EVERY_WAKES != 0) return;
    char want[32], url[128];
    if (!get_manifest(want, sizeof(want), url, sizeof(url))) return;
    if (strcmp(want, FW_VERSION) == 0) {
        /* the attempt count is only cleared once the new version is running:
         * an install that doesn't take still counts against MAX_TRIES */
        if (tries(want)) set_tries(want, 0);
        Serial.printf("ota: firmware %s is current\n", FW_VERSION);
        return;
    }
    if (supply_mv && supply_mv < MIN_SUPPLY_MV) {
        Serial.printf("ota: %s available; waiting for a healthy supply (%u mV)\n", want, supply_mv);
        return;
    }
    int n = tries(want);
    if (n >= MAX_TRIES) { Serial.printf("ota: skipping %s after %d failed attempts\n", want, n); return; }
    set_tries(want, n + 1);

    Serial.printf("ota: updating %s -> %s (heap %u, largest %u)\n", FW_VERSION, want, ESP.getFreeHeap(), ESP.getMaxFreeBlockSize());
    static BearSSL::PublicKey key(OTA_PUBLIC_KEY);
    static BearSSL::HashSHA256 hash;
    static BearSSL::SigningVerifier verifier(&key);
    Update.installSignature(&hash, &verifier);

    uint32_t t0 = millis();
    t_httpUpdate_return r;
    {   /* the download's TLS buffers (~24 KB) must be gone before reporting */
        BearSSL::WiFiClientSecure tls;
        tls.setTrustAnchors(cloud_trust_anchors());
        ESPhttpUpdate.rebootOnUpdate(false);
        ESPhttpUpdate.closeConnectionsOnUpdate(false);
        app_stage("ota-download", want);   /* cut off mid-download: the partial image is never used */
        r = ESPhttpUpdate.update(tls, url);
    }
    uint32_t ms = millis() - t0;

    cJSON *e = cJSON_CreateObject();
    cJSON_AddStringToObject(e, "from", FW_VERSION);
    cJSON_AddStringToObject(e, "to", want);
    cJSON_AddBoolToObject(e, "ok", r == HTTP_UPDATE_OK);
    if (r != HTTP_UPDATE_OK) cJSON_AddStringToObject(e, "error", ESPhttpUpdate.getLastErrorString().c_str());
    cJSON_AddNumberToObject(e, "ms", ms);
    cloud_event("firmwareUpdate", e);
    if (r != HTTP_UPDATE_OK) {
        Serial.printf("ota: update to %s failed: %s\n", want, ESPhttpUpdate.getLastErrorString().c_str());
        cloud_pump(20000);   /* the queue doesn't survive deep sleep */
        return;
    }
    Serial.printf("ota: installed %s in %u ms; restarting\n", want, ms);
    cloud_pump(20000);
    app_remember_clock(2);
    ESP.restart();
}
