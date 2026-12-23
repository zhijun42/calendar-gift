#pragma once

#include <stdbool.h>
#include "calendar_assets.h"
#include "esp_err.h"

typedef struct {
    unsigned number;
    uint8_t *jpeg;
    image_asset_t plate;
    album_asset_t album;
    somewhere_place_t place;
    char label[64];
} pack_page_t;

esp_err_t pack_sd_mount(void);
bool pack_sd_install(const uint8_t *artwork, size_t capacity, bool create);
bool pack_sd_read(int64_t day, bool evening, unsigned image, pack_page_t *page);
