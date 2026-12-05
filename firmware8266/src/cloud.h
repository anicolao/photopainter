/*
 * Event reporting to the PhotoPainter admin site (Firestore, anonymous auth);
 * the same documents the ESP32 firmware writes.
 *
 * The frame's identity is a Firebase anonymous user whose UID is the frame ID;
 * its refresh token persists on flash. Events are queued in RAM and delivered
 * by cloud_pump() from the main loop once online. Each is created with a
 * client-chosen ID and `exists: false`, so a retry cannot duplicate it.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "vendor/cJSON.h"

void cloud_init(void);
/* Online: start SNTP (TLS certificate checks need the time). */
void cloud_start(void);
bool cloud_clock_valid(void);

/* Queue an event (events collection). Takes ownership of data. */
void cloud_event(const char *type, cJSON *data);
/* Plus an immutable image at images/<image_id> in the same commit. Copies png. */
void cloud_event_with_image(const char *type, cJSON *data, const char *image_id, const uint8_t *png, size_t len);
/* Queue a telemetry record (status, log). Takes ownership of data. */
void cloud_telemetry(const char *type, cJSON *data);
/* Serial log line; W and E lines are also queued as telemetry (rate limited). */
void cloud_log(char level, const char *tag, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
/* Queue a status record now (plus fields in extra). */
void cloud_status_now(cJSON *extra);

/* Deliver queued items for up to budget_ms (blocking; each is one HTTPS
 * request). Returns true when the queue is empty. */
bool cloud_pump(uint32_t budget_ms);
int  cloud_queued(void);

/* Latest contentUrlSet for this frame: 1 (out filled, "" if cleared), 0 if
 * never set, -1 if the query failed. Blocks. */
int cloud_content_url(char *out, size_t cap);
const char *cloud_frame_id(void);

/* HTTPS helper shared with content.cpp: the TLS trust anchors. */
namespace BearSSL { class X509List; }
BearSSL::X509List *cloud_trust_anchors(void);

/* Supplied by the application: fills a status record. */
void cloud_fill_status(cJSON *data);
