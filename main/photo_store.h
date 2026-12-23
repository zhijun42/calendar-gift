#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "nvs.h"

enum {
    screen_width = 800,
    screen_height = 480,
    photo_max_bytes = 1024 * 1024 - 16,
};

bool photo_saved(nvs_handle_t settings);
bool photo_is_pinned(nvs_handle_t settings);
bool photo_restore(nvs_handle_t settings, uint16_t *pixels);
esp_err_t photo_replace(nvs_handle_t settings, uint8_t *jpeg, size_t size, uint16_t *pixels);
esp_err_t photo_unpin(nvs_handle_t settings);
