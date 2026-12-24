#include "pack_index.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef ESP_PLATFORM
#include "esp_crc.h"
#else
#include <zlib.h>
#endif

enum { magic = 0x3149434c };
_Static_assert(sizeof(pack_entry_t) == 60, "Pack index v1");

static size_t index_bytes(unsigned count)
{
    return sizeof(pack_index_t) + count * sizeof(pack_entry_t);
}

static uint32_t checksum(pack_index_t *index)
{
    const uint32_t saved = index->crc;
    index->crc = 0;
#ifdef ESP_PLATFORM
    uint32_t crc = esp_crc32_le(0, (uint8_t *)index, index_bytes(index->count));
#else
    uint32_t crc = crc32(0, (uint8_t *)index, index_bytes(index->count));
#endif
    index->crc = saved;
    return crc;
}

pack_index_t *pack_index_alloc(unsigned capacity)
{
    if (!capacity || capacity > pack_index_limit) {
        return NULL;
    }
    pack_index_t *index = calloc(1, index_bytes(capacity));
    if (index) {
        index->magic = magic;
    }
    return index;
}

static bool same_id(const pack_entry_t *lhs, const pack_entry_t *rhs)
{
    return !memcmp(lhs->pack.id, rhs->pack.id, sizeof(lhs->pack.id));
}

pack_index_t *pack_index_merge(const pack_index_t *old, const pack_entry_t *delta, unsigned count)
{
    if (!count || count > pack_index_limit || old->count > pack_index_limit - count ||
        old->generation == UINT32_MAX) {
        return NULL;
    }
    pack_index_t *next = pack_index_alloc(old->count + count);
    if (!next) {
        return NULL;
    }
    memcpy(next, old, index_bytes(old->count));
    next->generation++;
    for (unsigned i = 0; i < count; ++i) {
        const pack_entry_t *entry = &delta[i];
        for (unsigned j = 0; j < next->count; ++j) {
            const pack_entry_t *row = &next->rows[j];
            // Old numbers must keep resolving to the exact revision recorded in PLAY.LOG.
            if ((same_id(row, entry) && (j >= old->count || row->pack.revision >= entry->pack.revision)) ||
                !memcmp(row->digest, entry->digest, 4)) {
                free(next);
                return NULL;
            }
        }
        next->rows[next->count++] = *entry;
    }
    return next;
}

void pack_index_items(const pack_index_t *index, pool_item_t *items)
{
    for (unsigned i = 0; i < index->count; ++i) {
        items[i] = (pool_item_t){.pack = index->rows[i].pack, .available = true};
        for (unsigned j = 0; j < i; ++j) {
            if (same_id(&index->rows[i], &index->rows[j])) {
                items[j].available = false;
                items[j].archived = true;
            }
        }
    }
}

pack_index_t *pack_index_load(const char *path, uint32_t generation)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return NULL;
    }
    pack_index_t head;
    pack_index_t *index = NULL;
    if (read(fd, &head, sizeof(head)) == sizeof(head) && head.magic == magic && head.generation == generation) {
        index = pack_index_alloc(head.count);
    }
    if (index) {
        memcpy(index, &head, sizeof(head));
        size_t len = head.count * sizeof(pack_entry_t);
        uint8_t extra;
        if (read(fd, index->rows, len) != (ssize_t)len || read(fd, &extra, 1) != 0 || index->crc != checksum(index)) {
            free(index);
            index = NULL;
        }
    }
    close(fd);
    return index;
}

bool pack_index_save(const char *path, pack_index_t *index)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        return false;
    }
    size_t bytes = index_bytes(index->count);
    index->crc = checksum(index);
    bool ok = write(fd, index, bytes) == (ssize_t)bytes && fsync(fd) == 0;
    if (close(fd) || !ok) {
        return false;
    }
    pack_index_t *check = pack_index_load(path, index->generation);
    ok = check && !memcmp(index, check, bytes);
    free(check);
    return ok;
}
