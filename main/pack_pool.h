#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t id[16];
    uint32_t revision;
} pack_identity_t;

typedef struct {
    uint32_t day;
    pack_identity_t pack;
    uint32_t round;
    uint32_t crc;
} play_record_t;

typedef struct {
    pack_identity_t pack;
    bool available;
    bool archived;
    uint32_t last_round;
} pool_item_t;

typedef struct {
    pool_item_t *items;
    size_t count;
    const char *path;
    play_record_t *history;
    size_t length, capacity;
    size_t anchor;
    play_record_t pending;
    bool blocked;
} pack_pool_t;

bool pack_pool_open(pack_pool_t *pool, const char *path, pool_item_t *items, size_t count,
                    const play_record_t *backup);
void pack_pool_close(pack_pool_t *pool);
bool pack_pool_rebind(pack_pool_t *pool, pool_item_t *items, size_t count);
const play_record_t *pack_pool_last(const pack_pool_t *pool);
size_t pack_pool_remaining(const pack_pool_t *pool);
unsigned pack_pool_choose(pack_pool_t *pool, uint32_t day, uint32_t (*random_word)(void));
bool pack_pool_commit(pack_pool_t *pool);
unsigned pack_pool_view(const pack_pool_t *pool, int offset, uint32_t *day);
