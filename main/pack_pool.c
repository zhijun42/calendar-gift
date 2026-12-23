#include "pack_pool.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef ESP_PLATFORM
#include "esp_crc.h"
#else
#include <zlib.h>
#endif

_Static_assert(sizeof(play_record_t) == 32, "History v1 uses 32-byte records");

static uint32_t checksum(const play_record_t *record)
{
#ifdef ESP_PLATFORM
    return esp_crc32_le(0, (const uint8_t *)record, offsetof(play_record_t, crc));
#else
    return crc32(0, (const uint8_t *)record, offsetof(play_record_t, crc));
#endif
}

static bool valid(const play_record_t *record)
{
    return record->day && record->round && record->pack.revision && record->crc == checksum(record);
}

static bool same_id(const pack_identity_t *a, const pack_identity_t *b)
{
    return !memcmp(a->id, b->id, sizeof(a->id));
}

static unsigned number_for(const pack_pool_t *pool, const pack_identity_t *pack)
{
    for (size_t i = 0; i < pool->count; ++i) {
        const pool_item_t *item = &pool->items[i];
        if ((item->available || item->archived) && same_id(&item->pack, pack) && item->pack.revision == pack->revision) {
            return i + 1;
        }
    }
    return 0;
}

const play_record_t *pack_pool_last(const pack_pool_t *pool)
{
    return pool->length ? &pool->history[pool->length - 1] : NULL;
}

static void remember(pack_pool_t *pool, const play_record_t *record)
{
    for (size_t i = 0; i < pool->count; ++i) {
        if (same_id(&pool->items[i].pack, &record->pack)) {
            pool->items[i].last_round = record->round;
        }
    }
}

void pack_pool_close(pack_pool_t *pool)
{
    free(pool->history);
    *pool = (pack_pool_t){0};
}

static bool replay(pack_pool_t *pool)
{
    int fd = open(pool->path, O_RDONLY);
    if (fd < 0) {
        return errno == ENOENT;
    }
    struct stat statbuf;
    if (fstat(fd, &statbuf) != 0 || statbuf.st_size < 0 || statbuf.st_size > 65536 * (off_t)sizeof(play_record_t)) {
        close(fd);
        return false;
    }
    size_t bytes = statbuf.st_size;
    pool->capacity = bytes / sizeof(play_record_t) + 1;
    pool->history = calloc(pool->capacity, sizeof(play_record_t));
    bool ok = pool->history && read(fd, pool->history, bytes) == (ssize_t)bytes;
    if (close(fd) || !ok) {
        return false;
    }
    for (size_t i = 0; i < bytes / sizeof(play_record_t); ++i) {
        const play_record_t *entry = &pool->history[i];
        const play_record_t *last = pack_pool_last(pool);
        if (!valid(entry)) {
            // A broken final write is recoverable. Never discard valid history behind a damaged record.
            return (i + 1) * sizeof(*entry) == bytes;
        }
        if (last && (entry->day <= last->day || entry->round < last->round ||
                     entry->round - last->round > 1)) {
            return false;
        }
        pool->length++;
        remember(pool, entry);
    }
    return true;
}

bool pack_pool_rebind(pack_pool_t *pool, pool_item_t *items, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        items[i].last_round = 0;
        for (size_t j = 0; j < i; ++j) {
            if (same_id(&items[i].pack, &items[j].pack) &&
                (!items[j].archived || items[j].pack.revision >= items[i].pack.revision)) {
                return false;
            }
        }
    }
    pool->items = items;
    pool->count = count;
    for (size_t i = 0; i < pool->length; ++i) {
        remember(pool, &pool->history[i]);
    }
    return true;
}

bool pack_pool_open(pack_pool_t *pool, const char *path, pool_item_t *items, size_t count,
                    const play_record_t *backup)
{
    *pool = (pack_pool_t){.path = path};
    if (!pack_pool_rebind(pool, items, count)) {
        return false;
    }
    if (!replay(pool)) {
        pack_pool_close(pool);
        return false;
    }
    const play_record_t *last = pack_pool_last(pool);
    if (backup && valid(backup) && (!last || (backup->day > last->day && backup->round >= last->round &&
                                             backup->round - last->round <= 1))) {
        pool->pending = *backup;
        if (!pack_pool_commit(pool)) {
            pack_pool_close(pool);
            return false;
        }
    }
    return true;
}

size_t pack_pool_remaining(const pack_pool_t *pool)
{
    const play_record_t *last = pack_pool_last(pool);
    size_t remaining = 0;
    for (size_t i = 0; i < pool->count; ++i) {
        if (pool->items[i].available && (!last || pool->items[i].last_round != last->round)) {
            ++remaining;
        }
    }
    return remaining;
}

static uint32_t random_index(uint32_t count, uint32_t (*random_word)(void))
{
    // Rejection keeps every eligible Pack equally likely even when count does not divide 2^32.
    const uint32_t threshold = -count % count;
    uint32_t value;
    do {
        value = random_word();
    } while (value < threshold);
    return value % count;
}

unsigned pack_pool_choose(pack_pool_t *pool, uint32_t day, uint32_t (*random_word)(void))
{
    pool->pending = (play_record_t){0};
    pool->anchor = pool->length;
    const play_record_t *last = pack_pool_last(pool);
    if (!day || pool->blocked) {
        return 0;
    }
    if (last && day <= last->day) {
        while (pool->anchor && pool->history[pool->anchor - 1].day >= day) {
            --pool->anchor;
        }
        const play_record_t *record = &pool->history[pool->anchor];
        return record->day == day ? number_for(pool, &record->pack) : 0;
    }
    uint32_t round = last ? last->round : 1;
    uint32_t candidates = pack_pool_remaining(pool);
    bool skip_last = false;
    if (!candidates) {
        if (!last || round == UINT32_MAX) {
            return 0;
        }
        ++round;
        for (size_t i = 0; i < pool->count; ++i) {
            if (pool->items[i].available) {
                ++candidates;
                skip_last |= same_id(&pool->items[i].pack, &last->pack);
            }
        }
        if (!candidates) {
            return 0;
        }
        skip_last &= candidates > 1;
        candidates -= skip_last;
    }
    uint32_t pick = random_index(candidates, random_word);
    for (size_t i = 0; i < pool->count; ++i) {
        const pool_item_t *item = &pool->items[i];
        if (!item->available || item->last_round == round || (skip_last && same_id(&item->pack, &last->pack))) {
            continue;
        }
        if (!pick) {
            pool->pending = (play_record_t){.day = day, .pack = item->pack, .round = round};
            pool->pending.crc = checksum(&pool->pending);
            return i + 1;
        }
        --pick;
    }
    return 0;
}

bool pack_pool_commit(pack_pool_t *pool)
{
    if (pool->blocked || !pool->pending.day) {
        return false;
    }
    if (pool->length == pool->capacity) {
        size_t capacity = pool->capacity + 32;
        play_record_t *records = realloc(pool->history, capacity * sizeof(*records));
        if (!records) {
            return false;
        }
        pool->history = records;
        pool->capacity = capacity;
    }
    const play_record_t *entry = &pool->pending;
    const off_t offset = pool->length * sizeof(*entry);
    int fd = open(pool->path, O_RDWR | O_CREAT, 0600);
    if (fd < 0) {
        return false;
    }
    // Overwrite only an incomplete final record. An ambiguous write must be replayed before another draw.
    off_t end = lseek(fd, 0, SEEK_END);
    bool ok = end >= offset && end <= offset + (off_t)sizeof(*entry) &&
              lseek(fd, offset, SEEK_SET) == offset && write(fd, entry, sizeof(*entry)) == sizeof(*entry) &&
              fsync(fd) == 0;
    ok = close(fd) == 0 && ok;
    play_record_t check;
    if (ok) {
        fd = open(pool->path, O_RDONLY);
        ok = fd >= 0 && lseek(fd, offset, SEEK_SET) == offset && read(fd, &check, sizeof(check)) == sizeof(check) &&
             !memcmp(entry, &check, sizeof(check));
        if (fd >= 0 && close(fd)) {
            ok = false;
        }
    }
    if (!ok) {
        pool->blocked = true;
        return false;
    }
    pool->anchor = pool->length;
    pool->history[pool->length++] = *entry;
    remember(pool, entry);
    pool->pending = (play_record_t){0};
    return true;
}

unsigned pack_pool_view(const pack_pool_t *pool, int offset, uint32_t *day)
{
    const int64_t pos = (int64_t)pool->anchor + offset;
    if (pos >= 0 && (size_t)pos < pool->length) {
        const play_record_t *entry = &pool->history[pos];
        if (!offset && entry->day != *day) {
            return 0;
        }
        *day = entry->day;
        return number_for(pool, &entry->pack);
    }
    if (!offset && pool->pending.day) {
        return number_for(pool, &pool->pending.pack);
    }
    // A preview must never reserve tomorrow's draw or mutate the current round.
    if (offset && pool->length && pool->count) {
        const play_record_t *edge = &pool->history[pos < 0 ? 0 : pool->length - 1];
        int first = number_for(pool, &edge->pack);
        int step = pos < 0 ? -1 : 1;
        int64_t delta = pos < 0 ? pos : pos - (int64_t)pool->length + 1;
        *day = edge->day + delta;
        int64_t n = pool->count;
        for (int64_t i = 0; i < n; ++i) {
            size_t idx = ((first - 1 + delta + i * step) % n + n) % n;
            if (pool->items[idx].available) {
                return idx + 1;
            }
        }
    }
    return 0;
}
