/* Shared between cloud.c and owner.c; not part of the component's API. */
#pragma once
#include <stddef.h>
#include "cJSON.h"

#define PROJECT_ID "photopainter-anicolao"
#define DOCS       "projects/" PROJECT_ID "/databases/(default)/documents"
#define FS_BASE    "https://firestore.googleapis.com/v1/"

/* An authenticated Firestore REST request as this frame ("GET", "PATCH",
 * "DELETE", "POST"; body JSON or NULL). Returns the HTTP status, -1 if there
 * was no identity or no connection. */
int cloud_rest(const char *method, const char *url, const char *body, char *resp, size_t cap);
/* Plain JSON -> Firestore typed value. */
cJSON *cloud_fs_value(const cJSON *v);
/* { fieldFilter: field == value (string) } */
cJSON *cloud_field_filter(const char *field, const char *value);
