#pragma once

#include <stdbool.h>
#include "calendar_assets.h"
#include "esp_err.h"
#include "pack_pool.h"
#ifdef CALENDAR_PACK_SYNC
#include "pack_index.h"
typedef int (*pack_receive_t)(void *ctx, void *buffer, size_t length);
const pack_index_t *pack_sd_index(void);
bool pack_sd_probe(const pack_entry_t *entry, bool *ready);
bool pack_sd_upload(const pack_entry_t *entry, pack_receive_t receive, void *context);
bool pack_sd_activate(pack_index_t *next);
#endif

typedef struct {
    unsigned number;
    uint8_t *jpeg;
    image_asset_t plate;
    album_asset_t album;
    bool legacy_nav;
    somewhere_place_t place;
    char label[64];
} pack_page_t;

esp_err_t pack_sd_mount(void);
bool pack_sd_install(const uint8_t *artwork, size_t capacity, bool create);
size_t pack_sd_count(void);
void pack_sd_catalog(pool_item_t *items);
bool pack_sd_read(unsigned number, bool evening, unsigned image, pack_page_t *page);
