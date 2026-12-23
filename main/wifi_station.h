#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { wifi_scan_limit = 64, wifi_profile_limit = 4 };

typedef struct {
    char ssid[33];
    bool open;
    bool saved;
    int8_t rssi;
} wifi_entry_t;

typedef enum {
    JOIN_NONE, JOIN_BUSY, JOIN_SUCCESS, JOIN_FAILED, JOIN_SAVE_FAILED
} join_result_t;

typedef struct {
    wifi_entry_t entries[wifi_scan_limit + wifi_profile_limit];
    size_t count;
    char connected[33];
    bool scanning;
    bool scan_failed;
    bool configured;
    join_result_t result;
    unsigned revision;
} station_view_t;

const station_view_t *station_view(void);
void station_scan(void);
bool station_join(const char *ssid, const char *password);
void station_cancel(void);

#ifdef ESP_PLATFORM
#include "nvs.h"
esp_err_t station_start(nvs_handle_t settings);
esp_err_t station_usb_setup(char *args);
void station_poll(void);
#endif
