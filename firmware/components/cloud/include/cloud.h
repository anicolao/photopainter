/*
 * Event reporting to the PhotoPainter admin site (Firestore, anonymous auth).
 *
 * The frame's identity is a Firebase anonymous user whose UID is the frame ID;
 * its refresh token persists in NVS. Events are queued in RAM from boot and
 * delivered once cloud_start() is called with network access. Each event is
 * created with a client-chosen ID and `exists: false`, so a retry after a lost
 * acknowledgement cannot duplicate it.
 *
 * Only facts go here: observations and log lines, never derived state.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"

#define CLOUD_ADMIN_URL "https://anicolao.github.io/photopainter/"

/* Create the queue and capture ESP_LOG warnings/errors. Call early in boot. */
void cloud_init(void);
/* Begin delivering (after Wi-Fi is up). Also starts SNTP and a status heartbeat. */
void cloud_start(void);

/* Queue an event for the `events` collection (boot, wifiConnected, displayRefreshed).
 * Takes ownership of data. */
void cloud_event(const char *type, cJSON *data);
/* Like cloud_event, plus an immutable image stored at images/<image_id> in the
 * same commit (content-addressed: same bytes, same ID). Copies png. */
void cloud_event_with_image(const char *type, cJSON *data, const char *image_id,
                            const uint8_t *png, size_t len);
/* Queue a `telemetry` record (status). Takes ownership of data. */
void cloud_telemetry(const char *type, cJSON *data);
/* Queue a log line (level 'E','W','I'). */
void cloud_log(char level, const char *tag, const char *message);

/* The content URL most recently set for this frame by a user (contentUrlSet
 * event). Blocks for the request. Returns 1 and fills out (possibly "" if it
 * was cleared), 0 if none was ever set, -1 if the query failed. */
int cloud_content_url(char *out, size_t cap);

/* Queue a status record now (battery, RSSI, ...), plus any fields in extra. */
void cloud_status_now(cJSON *extra);
/* Wait until everything queued so far has been delivered (or given up on).
 * Returns false on timeout. Call before deep sleep. */
bool cloud_flush(int timeout_ms);

/* The frame's current Firebase ID token (refreshed if it has expired), for
 * private content requests. Returns false if there is none. */
bool cloud_id_token(char *out, size_t cap);

/* Frame ID (anonymous UID) once known, else "". */
const char *cloud_frame_id(void);

/* ---- ownership (owner.c, docs/FRAME_OWNERSHIP_DESIGN.md) ---- */

/* The frame's encryption public key (uncompressed P-256, base64), made on
 * first use; "" if it can't be. Call once the network (and RNG) is up. */
const char *cloud_enc_key(void);
/* While the frame has no owner: keep a claim offer live and fill code (six
 * capital letters) for the panel; returns true. Returns false once claimed,
 * or if it can't tell (offline). Blocks for requests. */
bool cloud_claim_code(char code[7]);
/* Apply the owner's new secretSet/secretDeleted events; returns true if the
 * owner asked for a factory reset. Blocks for the request. */
bool cloud_sync_commands(void);
/* Report, then erase NVS (Wi-Fi, identity, keys, secrets) and restart. */
void cloud_factory_reset(void);
/* Does url's origin have secrets? Content from it is private. */
bool cloud_has_secrets(const char *url);
/* Call set(ctx, "X-Frame-Secret-<name>", value) for each secret of url's
 * origin; returns how many. */
int cloud_secret_headers(const char *url, void (*set)(void *ctx, const char *header, const char *value), void *ctx);

/* Supplied by the application: fills a status heartbeat. */
void cloud_fill_status(cJSON *data);
