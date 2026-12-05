/* Persistent settings on LittleFS: saved Wi-Fi networks and small strings. */
#pragma once
#include <stddef.h>
#include <stdbool.h>

#define MAX_SAVED 8

typedef struct {
    char ssid[33];
    char pass[65];
} saved_net_t;

bool store_begin(void);
int  netstore_load(saved_net_t *out, int max);          /* most recent first */
bool netstore_add(const char *ssid, const char *pass);
bool netstore_forget(const char *ssid);
/* Setup-AP password: generated once, stable across boots. */
void netstore_ap_password(char *out, size_t len);
bool netstore_get_str(const char *key, char *out, size_t len);
void netstore_set_str(const char *key, const char *val);
