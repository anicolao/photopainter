/*
 * Frame ownership (docs/FRAME_OWNERSHIP_DESIGN.md): claim offers, the frame's
 * encryption key, secrets from its owner, and factory reset.
 *
 *  - Until it has an owner, the frame keeps an offer at claimOffers/<frameId>
 *    holding sha256("<frameId>:<code>") of a 6-letter code shown on its panel.
 *    Once owners/<frameId> exists the offer is deleted and the frame stops
 *    asking (remembered in NVS).
 *  - A P-256 key pair is made once (NVS); the public key goes out with the
 *    wifiConnected event. Owners encrypt secrets to it: ECDH with the event's
 *    ephemeral key, HKDF-SHA256 (salt = ephemeral public key, info =
 *    "pp-secret-v1|<frameId>|<origin>|<name>") and AES-256-GCM.
 *  - Owner events (secretSet, secretDeleted, factoryReset) newer than the
 *    last one applied are read once per content check.
 */
#include "cloud.h"
#include "cloud_priv.h"
#include <string.h>
#include <stdio.h>
#include <sys/time.h>
#include <time.h>
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "mbedtls/base64.h"
#include "mbedtls/ecdh.h"
#include "mbedtls/ecp.h"
#include "mbedtls/gcm.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "mbedtls/sha256.h"

static const char *TAG = "owner";

#define OFFER_S      (24 * 3600)
#define RENEW_LEFT_S (3600)        /* make a new code when less than this is left */
#define MAX_SECRETS  8
#define MAX_VALUE    1024

/* ------------------------------------------------------------------ NVS */

static bool nvs_get_s(const char *ns, const char *k, char *out, size_t cap) {
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READONLY, &h) != ESP_OK) return false;
    size_t len = cap;
    bool ok = nvs_get_str(h, k, out, &len) == ESP_OK;
    nvs_close(h);
    return ok;
}

static void nvs_set_s(const char *ns, const char *k, const char *v) {
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, k, v);
    nvs_commit(h);
    nvs_close(h);
}

static time_t now_s(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec > 1735689600 ? tv.tv_sec : 0;   /* 0: clock not set */
}

static void doc_url(char *out, size_t cap, const char *collection) {
    snprintf(out, cap, FS_BASE DOCS "/%s/%s", collection, cloud_frame_id());
}

/* ------------------------------------------------------------------ claim */

bool cloud_claim_code(char code[7]) {
    code[0] = 0;
    const char *uid = cloud_frame_id();
    char flag[4] = "";
    if (!uid[0] || (nvs_get_s("cloud", "claimed", flag, sizeof(flag)) && flag[0] == '1')) return false;

    static char resp[2048];
    char url[256];
    doc_url(url, sizeof(url), "owners");
    int st = cloud_rest("GET", url, NULL, resp, sizeof(resp));
    if (st == 200) {
        ESP_LOGI(TAG, "claimed by its owner");
        nvs_set_s("cloud", "claimed", "1");
        doc_url(url, sizeof(url), "claimOffers");
        cloud_rest("DELETE", url, NULL, resp, sizeof(resp));
        return false;
    }
    if (st != 404) {   /* offline, or the rules don't know about owners yet */
        if (st != 403) ESP_LOGW(TAG, "owner check failed (HTTP %d)", st);
        return false;
    }

    /* unclaimed: keep a live offer */
    char saved[24] = "";
    time_t now = now_s();
    if (!now) return false;
    if (nvs_get_s("cloud", "claim", saved, sizeof(saved)) && strlen(saved) > 7 &&
        atoll(saved + 7) - now > RENEW_LEFT_S) {
        memcpy(code, saved, 6);
        code[6] = 0;
        return true;
    }
    char fresh[7];
    for (int i = 0; i < 6; i++) fresh[i] = 'A' + esp_random() % 26;
    fresh[6] = 0;
    char pre[160];
    snprintf(pre, sizeof(pre), "%s:%s", uid, fresh);
    uint8_t hash[32];
    mbedtls_sha256((const uint8_t *)pre, strlen(pre), hash, 0);
    char b64[48];
    size_t n;
    mbedtls_base64_encode((uint8_t *)b64, sizeof(b64), &n, hash, sizeof(hash));
    b64[n] = 0;
    time_t expires = now + OFFER_S;
    char when[32];
    strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%SZ", gmtime(&expires));
    char body[256];
    snprintf(body, sizeof(body),
             "{\"fields\":{\"codeHash\":{\"bytesValue\":\"%s\"},\"expiresAt\":{\"timestampValue\":\"%s\"}}}", b64, when);
    doc_url(url, sizeof(url), "claimOffers");
    st = cloud_rest("PATCH", url, body, resp, sizeof(resp));
    if (st != 200) {
        ESP_LOGW(TAG, "claim offer not accepted (HTTP %d): %.160s", st, resp);
        return false;
    }
    snprintf(saved, sizeof(saved), "%s|%lld", fresh, (long long)expires);
    nvs_set_s("cloud", "claim", saved);
    ESP_LOGI(TAG, "offered for claiming until %s", when);
    memcpy(code, fresh, 7);
    return true;
}

/* -------------------------------------------------------- encryption key */

static int rng(void *ctx, unsigned char *buf, size_t len) {
    (void)ctx;
    esp_fill_random(buf, len);
    return 0;
}

/* Load (or, if create, make and store) the frame's key pair. */
static bool load_key(mbedtls_ecp_group *grp, mbedtls_mpi *d, mbedtls_ecp_point *q, bool create) {
    uint8_t priv[32];
    size_t len = sizeof(priv);
    nvs_handle_t h;
    bool have = nvs_open("cloud", NVS_READONLY, &h) == ESP_OK;
    if (have) {
        have = nvs_get_blob(h, "enc_d", priv, &len) == ESP_OK && len == sizeof(priv);
        nvs_close(h);
    }
    if (mbedtls_ecp_group_load(grp, MBEDTLS_ECP_DP_SECP256R1) != 0) return false;
    if (have) {
        return mbedtls_mpi_read_binary(d, priv, sizeof(priv)) == 0 &&
               mbedtls_ecp_mul(grp, q, d, &grp->G, rng, NULL) == 0;
    }
    if (!create || mbedtls_ecp_gen_keypair(grp, d, q, rng, NULL) != 0 ||
        mbedtls_mpi_write_binary(d, priv, sizeof(priv)) != 0)
        return false;
    if (nvs_open("cloud", NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_blob(h, "enc_d", priv, sizeof(priv)) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    if (ok) ESP_LOGI(TAG, "made the frame's encryption key");
    return ok;
}

const char *cloud_enc_key(void) {
    static char pub64[100];
    if (pub64[0]) return pub64;
    mbedtls_ecp_group grp;
    mbedtls_mpi d;
    mbedtls_ecp_point q;
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_ecp_point_init(&q);
    uint8_t pub[65];
    size_t n = 0;
    if (load_key(&grp, &d, &q, true) &&
        mbedtls_ecp_point_write_binary(&grp, &q, MBEDTLS_ECP_PF_UNCOMPRESSED, &n, pub, sizeof(pub)) == 0 &&
        mbedtls_base64_encode((uint8_t *)pub64, sizeof(pub64), &n, pub, n) == 0)
        pub64[n] = 0;
    else
        pub64[0] = 0;
    mbedtls_ecp_point_free(&q);
    mbedtls_mpi_free(&d);
    mbedtls_ecp_group_free(&grp);
    return pub64;
}

static bool b64dec(const char *in, uint8_t *out, size_t cap, size_t *len) {
    return in && mbedtls_base64_decode(out, cap, len, (const uint8_t *)in, strlen(in)) == 0;
}

/* Decrypt a secretSet event's value into out (NUL-terminated). */
static bool decrypt(const char *origin, const char *name, const char *epk64, const char *iv64,
                    const char *ct64, char *out, size_t cap, const char **why) {
    uint8_t epk[65], iv[12], ct[MAX_VALUE + 16], z[32], key[32];
    size_t epk_len, iv_len, ct_len;
    *why = "bad encoding";
    if (!b64dec(epk64, epk, sizeof(epk), &epk_len) || epk_len != 65 ||
        !b64dec(iv64, iv, sizeof(iv), &iv_len) || iv_len != 12 ||
        !b64dec(ct64, ct, sizeof(ct), &ct_len) || ct_len < 16 || ct_len - 16 >= cap)
        return false;

    mbedtls_ecp_group grp;
    mbedtls_mpi d, zm;
    mbedtls_ecp_point q, peer;
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_mpi_init(&zm);
    mbedtls_ecp_point_init(&q);
    mbedtls_ecp_point_init(&peer);
    bool ok = false;
    *why = "no frame key";
    if (!load_key(&grp, &d, &q, false)) goto out;
    *why = "bad ephemeral key";
    if (mbedtls_ecp_point_read_binary(&grp, &peer, epk, epk_len) != 0 || mbedtls_ecp_check_pubkey(&grp, &peer) != 0)
        goto out;
    *why = "key agreement failed";
    if (mbedtls_ecdh_compute_shared(&grp, &zm, &peer, &d, rng, NULL) != 0 ||
        mbedtls_mpi_write_binary(&zm, z, sizeof(z)) != 0)
        goto out;
    char info[400];
    snprintf(info, sizeof(info), "pp-secret-v1|%s|%s|%s", cloud_frame_id(), origin, name);
    if (mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), epk, epk_len, z, sizeof(z),
                     (const uint8_t *)info, strlen(info), key, sizeof(key)) != 0)
        goto out;
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    size_t n = ct_len - 16;
    *why = "decryption failed (written for another key?)";
    ok = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) == 0 &&
         mbedtls_gcm_auth_decrypt(&gcm, n, iv, iv_len, NULL, 0, ct + n, 16, ct, (uint8_t *)out) == 0;
    mbedtls_gcm_free(&gcm);
    if (ok) out[n] = 0;
out:
    memset(z, 0, sizeof(z));
    memset(key, 0, sizeof(key));
    mbedtls_ecp_point_free(&peer);
    mbedtls_ecp_point_free(&q);
    mbedtls_mpi_free(&zm);
    mbedtls_mpi_free(&d);
    mbedtls_ecp_group_free(&grp);
    return ok;
}

/* ---------------------------------------------------------------- secrets */

typedef struct { char origin[257]; char name[33]; char *value; } secret_t;
static secret_t s_sec[MAX_SECRETS];
static int s_nsec = -1;   /* -1: not loaded */

static void secrets_load(void) {
    if (s_nsec >= 0) return;
    s_nsec = 0;
    nvs_handle_t h;
    if (nvs_open("secrets", NVS_READONLY, &h) != ESP_OK) return;
    size_t len = 0;
    char *buf = NULL;
    if (nvs_get_blob(h, "all", NULL, &len) == ESP_OK && len && (buf = calloc(1, len + 1)))
        nvs_get_blob(h, "all", buf, &len);
    nvs_close(h);
    cJSON *j = buf ? cJSON_Parse(buf) : NULL;
    free(buf);
    const cJSON *e;
    cJSON_ArrayForEach(e, j) {
        const char *o = cJSON_GetStringValue(cJSON_GetObjectItem(e, "o"));
        const char *n = cJSON_GetStringValue(cJSON_GetObjectItem(e, "n"));
        const char *v = cJSON_GetStringValue(cJSON_GetObjectItem(e, "v"));
        if (!o || !n || !v || s_nsec >= MAX_SECRETS) continue;
        strlcpy(s_sec[s_nsec].origin, o, sizeof(s_sec[0].origin));
        strlcpy(s_sec[s_nsec].name, n, sizeof(s_sec[0].name));
        s_sec[s_nsec++].value = strdup(v);
    }
    cJSON_Delete(j);
}

static void secrets_save(void) {
    cJSON *j = cJSON_CreateArray();
    for (int i = 0; i < s_nsec; i++) {
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "o", s_sec[i].origin);
        cJSON_AddStringToObject(e, "n", s_sec[i].name);
        cJSON_AddStringToObject(e, "v", s_sec[i].value);
        cJSON_AddItemToArray(j, e);
    }
    char *buf = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    nvs_handle_t h;
    if (buf && nvs_open("secrets", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "all", buf, strlen(buf));
        nvs_commit(h);
        nvs_close(h);
    }
    free(buf);
}

static int secret_find(const char *origin, const char *name) {
    for (int i = 0; i < s_nsec; i++)
        if (!strcmp(s_sec[i].origin, origin) && !strcmp(s_sec[i].name, name)) return i;
    return -1;
}

static void secret_put(const char *origin, const char *name, const char *value) {
    int i = secret_find(origin, name);
    if (i < 0) {
        if (s_nsec >= MAX_SECRETS) { ESP_LOGW(TAG, "too many secrets; ignoring %s", name); return; }
        i = s_nsec++;
        strlcpy(s_sec[i].origin, origin, sizeof(s_sec[0].origin));
        strlcpy(s_sec[i].name, name, sizeof(s_sec[0].name));
    } else {
        free(s_sec[i].value);
    }
    s_sec[i].value = strdup(value);
}

static void secret_drop(const char *origin, const char *name) {
    int i = secret_find(origin, name);
    if (i < 0) return;
    free(s_sec[i].value);
    s_sec[i] = s_sec[--s_nsec];
}

/* scheme://host[:port] of url, or false */
static bool origin_of(const char *url, char *out, size_t cap) {
    const char *p = strstr(url, "://");
    if (!p) return false;
    size_t n = (p + 3 - url) + strcspn(p + 3, "/?#");
    if (n >= cap) return false;
    memcpy(out, url, n);
    out[n] = 0;
    return true;
}

bool cloud_has_secrets(const char *url) {
    secrets_load();
    char o[257];
    if (!origin_of(url, o, sizeof(o))) return false;
    for (int i = 0; i < s_nsec; i++)
        if (!strcmp(s_sec[i].origin, o)) return true;
    return false;
}

int cloud_secret_headers(const char *url, void (*set)(void *ctx, const char *header, const char *value), void *ctx) {
    secrets_load();
    char o[257], hdr[64];
    if (!origin_of(url, o, sizeof(o))) return 0;
    int n = 0;
    for (int i = 0; i < s_nsec; i++) {
        if (strcmp(s_sec[i].origin, o)) continue;
        snprintf(hdr, sizeof(hdr), "X-Frame-Secret-%s", s_sec[i].name);
        set(ctx, hdr, s_sec[i].value);
        n++;
    }
    return n;
}

/* --------------------------------------------------------- owner events */

static const char *field_str(cJSON *fields, const char *k) {
    return cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(fields, k), "stringValue"));
}

bool cloud_sync_commands(void) {
    const char *uid = cloud_frame_id();
    if (!uid[0]) return false;
    char since[40] = "1970-01-01T00:00:00Z";
    nvs_get_s("cloud", "cmd_t", since, sizeof(since));

    /* owner events newer than the last applied (index: frameId, type, receivedAt desc) */
    cJSON *root = cJSON_CreateObject();
    cJSON *q = cJSON_AddObjectToObject(root, "structuredQuery");
    cJSON *c = cJSON_CreateObject();
    cJSON_AddStringToObject(c, "collectionId", "events");
    cJSON_AddItemToArray(cJSON_AddArrayToObject(q, "from"), c);
    cJSON *cf = cJSON_AddObjectToObject(cJSON_AddObjectToObject(q, "where"), "compositeFilter");
    cJSON_AddStringToObject(cf, "op", "AND");
    cJSON *filters = cJSON_AddArrayToObject(cf, "filters");
    cJSON_AddItemToArray(filters, cloud_field_filter("frameId", uid));
    cJSON *types = cJSON_CreateArray();
    cJSON_AddItemToArray(types, cJSON_CreateString("secretSet"));
    cJSON_AddItemToArray(types, cJSON_CreateString("secretDeleted"));
    cJSON_AddItemToArray(types, cJSON_CreateString("factoryReset"));
    cJSON *in = cJSON_CreateObject(), *ff = cJSON_AddObjectToObject(in, "fieldFilter");
    cJSON_AddStringToObject(cJSON_AddObjectToObject(ff, "field"), "fieldPath", "type");
    cJSON_AddStringToObject(ff, "op", "IN");
    cJSON_AddItemToObject(ff, "value", cloud_fs_value(types));
    cJSON_Delete(types);
    cJSON_AddItemToArray(filters, in);
    cJSON *gt = cJSON_CreateObject(), *gf = cJSON_AddObjectToObject(gt, "fieldFilter");
    cJSON_AddStringToObject(cJSON_AddObjectToObject(gf, "field"), "fieldPath", "receivedAt");
    cJSON_AddStringToObject(gf, "op", "GREATER_THAN");
    cJSON_AddStringToObject(cJSON_AddObjectToObject(gf, "value"), "timestampValue", since);
    cJSON_AddItemToArray(filters, gt);
    cJSON *ob = cJSON_CreateObject();
    cJSON_AddStringToObject(cJSON_AddObjectToObject(ob, "field"), "fieldPath", "receivedAt");
    cJSON_AddStringToObject(ob, "direction", "DESCENDING");
    cJSON_AddItemToArray(cJSON_AddArrayToObject(q, "orderBy"), ob);
    cJSON_AddNumberToObject(q, "limit", 20);
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    static char resp[16384];
    int st = body ? cloud_rest("POST", FS_BASE DOCS ":runQuery", body, resp, sizeof(resp)) : -1;
    free(body);
    if (st != 200) {
        if (st != 403) ESP_LOGW(TAG, "owner events query failed (HTTP %d): %.160s", st, resp);
        return false;
    }
    cJSON *j = cJSON_Parse(resp);
    if (!cJSON_IsArray(j)) { cJSON_Delete(j); return false; }

    bool reset = false, changed = false;
    char latest[40] = "";
    secrets_load();
    /* newest first: apply oldest first */
    for (int i = cJSON_GetArraySize(j) - 1; i >= 0; i--) {
        cJSON *doc = cJSON_GetObjectItem(cJSON_GetArrayItem(j, i), "document");
        cJSON *f = cJSON_GetObjectItem(doc, "fields");
        const char *type = field_str(f, "type");
        const char *at = cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(f, "receivedAt"), "timestampValue"));
        cJSON *d = cJSON_GetObjectItem(cJSON_GetObjectItem(cJSON_GetObjectItem(f, "data"), "mapValue"), "fields");
        if (!type || !at) continue;
        strlcpy(latest, at, sizeof(latest));
        if (!strcmp(type, "factoryReset")) {
            reset = true;
            break;
        }
        const char *origin = field_str(d, "origin"), *name = field_str(d, "name");
        if (!origin || !name) continue;
        if (!strcmp(type, "secretDeleted")) {
            secret_drop(origin, name);
            changed = true;
            ESP_LOGI(TAG, "secret %s for %s removed", name, origin);
            continue;
        }
        char *value = malloc(MAX_VALUE + 1);
        const char *why = "out of memory";
        if (value && decrypt(origin, name, field_str(d, "epk"), field_str(d, "iv"), field_str(d, "ct"),
                             value, MAX_VALUE + 1, &why)) {
            secret_put(origin, name, value);
            changed = true;
            ESP_LOGI(TAG, "secret %s for %s set", name, origin);
        } else {
            ESP_LOGW(TAG, "secret %s for %s: %s", name, origin, why);
            cJSON *e = cJSON_CreateObject();
            cJSON_AddStringToObject(e, "origin", origin);
            cJSON_AddStringToObject(e, "name", name);
            cJSON_AddStringToObject(e, "error", why);
            cloud_event("secretFailed", e);
        }
        if (value) memset(value, 0, MAX_VALUE + 1);
        free(value);
    }
    cJSON_Delete(j);
    if (changed) secrets_save();
    if (latest[0] && !reset) nvs_set_s("cloud", "cmd_t", latest);
    return reset;
}

void cloud_factory_reset(void) {
    ESP_LOGW(TAG, "factory reset requested by the owner: erasing settings and identity");
    cloud_event("factoryResetDone", cJSON_CreateObject());
    cloud_flush(15000);
    nvs_flash_deinit();
    nvs_flash_erase();   /* Wi-Fi, identity, key, secrets, content and screen records */
    esp_restart();
}
