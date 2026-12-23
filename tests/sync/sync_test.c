#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "pack_index.h"

static pack_entry_t row(unsigned id, unsigned revision, unsigned file)
{
    return (pack_entry_t){.pack = {.id = {id}, .revision = revision}, .digest = {file}, .bytes = 2048};
}

static uint32_t choose_first(void)
{
    return 100;
}

static void revision(pack_index_t *initial)
{
    char path[] = "/tmp/lcd7-sync-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0 && !close(fd));
    pool_item_t items[4];
    pack_pool_t pool;
    pack_index_items(initial, items);
    assert(pack_pool_open(&pool, path, items, 2, NULL));
    uint32_t day = 20810;
    assert(pack_pool_choose(&pool, day, choose_first) == 1);
    assert(pack_pool_commit(&pool));
    const pack_entry_t delta[] = {row(1, 2, 3), row(3, 1, 4)};
    pack_index_t *next = pack_index_merge(initial, delta, 2);
    assert(next && next->count == 4 && next->generation == 1);
    pack_index_items(next, items);
    assert(pack_pool_rebind(&pool, items, 4));
    assert(pack_pool_remaining(&pool) == 2);
    assert(pack_pool_view(&pool, 0, &day) == 1);
    assert(!items[0].available && items[0].archived && items[2].available);
    pack_pool_close(&pool);
    assert(pack_pool_open(&pool, path, items, 4, NULL));
    assert(pack_pool_choose(&pool, day, choose_first) == 1 && !pool.pending.day);
    assert(pack_pool_remaining(&pool) == 2 && pool.length == 1);
    assert(pack_pool_choose(&pool, day + 1, choose_first) == 2);
    assert(pack_pool_commit(&pool));
    assert(pack_pool_choose(&pool, day + 2, choose_first) == 4);
    assert(pack_pool_commit(&pool));
    assert(pack_pool_remaining(&pool) == 0);
    assert(pack_pool_choose(&pool, day + 3, choose_first) == 2);
    assert(pack_pool_commit(&pool));
    assert(pack_pool_choose(&pool, day + 4, choose_first) == 3);
    assert(pack_pool_commit(&pool));
    assert(pack_pool_last(&pool)->pack.revision == 2);
    assert(pack_pool_view(&pool, -4, &day) == 1 && day == 20810);
    pack_pool_close(&pool);
    assert(!unlink(path));
    free(next);
}

static void journal(pack_index_t *initial)
{
    char path[] = "/tmp/lcd7-catalog-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0 && !close(fd));
    assert(pack_index_save(path, initial));
    pack_index_t *restored = pack_index_load(path, 0);
    assert(restored && restored->count == 2 && !memcmp(restored->rows, initial->rows, 2 * sizeof(pack_entry_t)));
    free(restored);
    assert(!pack_index_load(path, 1));
    fd = open(path, O_WRONLY);
    assert(fd >= 0 && pwrite(fd, "x", 1, 18) == 1 && !close(fd));
    assert(!pack_index_load(path, 0));
    assert(!truncate(path, 8));
    assert(!pack_index_load(path, 0));
    assert(!unlink(path));
}

static void conflicts(pack_index_t *initial)
{
    const pack_entry_t duplicate[] = {row(3, 1, 3), row(3, 2, 4)};
    const pack_entry_t collision = row(4, 1, 1);
    const pack_entry_t conflict = row(1, 1, 6);
    assert(!pack_index_merge(initial, duplicate, 2));
    assert(!pack_index_merge(initial, &collision, 1));
    assert(!pack_index_merge(initial, &conflict, 1));
    assert(!pack_index_merge(initial, NULL, 0));
    assert(!pack_index_alloc(pack_index_limit + 1));
    assert(initial->count == 2 && initial->generation == 0);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    pack_index_t *initial = pack_index_alloc(2);
    assert(initial);
    initial->count = 2;
    initial->rows[0] = row(1, 1, 1);
    initial->rows[1] = row(2, 1, 2);
    if (!strcmp(argv[1], "revision")) revision(initial);
    else if (!strcmp(argv[1], "journal")) journal(initial);
    else if (!strcmp(argv[1], "conflicts")) conflicts(initial);
    else return 1;
    free(initial);
    return 0;
}
