#pragma once

#include "pack_pool.h"

enum { pack_index_limit = 4096, pack_batch_limit = 64, pack_size_limit = 8 * 1024 * 1024 };

typedef struct {
    pack_identity_t pack;
    uint32_t bytes;
    uint32_t header_crc;
    uint8_t digest[32];
} pack_entry_t;

typedef struct {
    uint32_t magic, generation, count, crc;
    pack_entry_t rows[];
} pack_index_t;

pack_index_t *pack_index_alloc(unsigned capacity);
pack_index_t *pack_index_merge(const pack_index_t *old, const pack_entry_t *delta, unsigned count);
void pack_index_items(const pack_index_t *index, pool_item_t *items);
bool pack_index_save(const char *path, pack_index_t *index);
pack_index_t *pack_index_load(const char *path, uint32_t generation);
