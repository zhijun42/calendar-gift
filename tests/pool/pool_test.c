#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "pack_pool.h"

static char path[] = "/tmp/lcd7-pool-XXXXXX";
static pack_pool_t pool;
static pool_item_t items[67];
static uint32_t seed = 2143;

static uint32_t next_word(void)
{
    seed = seed * 1664525u + 1013904223u;
    return seed;
}

static void reopen(size_t count, const play_record_t *backup)
{
    pack_pool_close(&pool);
    assert(pack_pool_open(&pool, path, items, count, backup));
}

static unsigned show(uint32_t day)
{
    unsigned n = pack_pool_choose(&pool, day, next_word);
    assert(n && n <= pool.count);
    if (pool.pending.day) {
        assert(pack_pool_commit(&pool));
    }
    uint32_t actual = day;
    assert(pack_pool_view(&pool, 0, &actual) == n && actual == day);
    return n;
}

static void rounds(void)
{
    unsigned last = 0;
    uint32_t day = 20000;
    reopen(5, NULL);
    for (unsigned round = 1; round <= 100; round++) {
        unsigned seen = 0;
        for (unsigned i = 0; i < 5; ++i, ++day) {
            unsigned n = show(day);
            assert(!(seen & (1u << n)) && n != last);
            seen |= 1u << n;
            last = n;
            if (day % 7 == 0) {
                reopen(5, NULL);
            }
            assert(show(day) == n && pool.length == day - 19999);
            assert(pack_pool_last(&pool)->round == round);
            assert(pack_pool_remaining(&pool) == 4 - i);
        }
        assert(seen == 62);
    }
}

static void browse(void)
{
    reopen(5, NULL);
    unsigned a = show(20000);
    unsigned b = show(20004);
    uint32_t day = 20003;
    assert(pack_pool_view(&pool, -1, &day) == a && day == 20000);
    for (int i = 1; i <= 365; i++) {
        day = 20004 + i;
        assert(pack_pool_view(&pool, i, &day));
    }
    assert(pool.length == 2 && pack_pool_remaining(&pool) == 3);
    assert(!pack_pool_choose(&pool, 20002, next_word) && !pool.pending.day);
    assert(show(20000) == a && show(20004) == b && pool.length == 2);
    assert(pack_pool_choose(&pool, 20005, next_word));
    reopen(5, NULL);
    assert(pool.length == 2);
}

static void catalog(void)
{
    reopen(60, NULL);
    unsigned last = 0;
    for (int i = 1; i <= 20; ++i) {
        last = show(i);
    }
    pool_item_t swap = items[0];
    items[0] = items[last - 1];
    items[last - 1] = swap;
    reopen(67, NULL);
    assert(show(20) == 1 && pack_pool_remaining(&pool) == 47);
    items[0].pack.revision++;
    reopen(67, NULL);
    assert(!pack_pool_choose(&pool, 20, next_word) && !pool.pending.day);
    assert(pack_pool_remaining(&pool) == 47);
    items[0].available = false;
    reopen(67, NULL);
    items[0].available = true;
    for (unsigned i = 21; i <= 67; i++) {
        assert(show(i) != 1 && pack_pool_last(&pool)->round == 1);
    }
    assert(pack_pool_remaining(&pool) == 0);
    items[1].pack = items[0].pack;
    pack_pool_close(&pool);
    assert(!pack_pool_open(&pool, path, items, 67, NULL));
}

static void damage(void)
{
    reopen(5, NULL);
    unsigned original = show(101);
    show(102);
    play_record_t tail = *pack_pool_last(&pool);
    for (size_t bytes = 1; bytes <= sizeof(tail); bytes++) {
        assert(truncate(path, sizeof(tail)) == 0);
        int fd = open(path, O_WRONLY | O_APPEND);
        tail.crc ^= 1;
        assert(write(fd, &tail, bytes) == (ssize_t)bytes);
        tail.crc ^= 1;
        assert(!close(fd));
        reopen(5, NULL);
        assert(pool.length == 1 && show(101) == original);
        assert(show(102) != original);
        reopen(5, NULL);
        assert(pool.length == 2);
    }
    show(103);
    int fd = open(path, O_WRONLY);
    tail.crc ^= 1;
    assert(pwrite(fd, &tail, sizeof(tail), sizeof(tail)) == sizeof(tail));
    assert(!close(fd));
    pack_pool_close(&pool);
    assert(!pack_pool_open(&pool, path, items, 5, NULL));
}

static void backup(void)
{
    reopen(5, NULL);
    show(201);
    play_record_t older = *pack_pool_last(&pool);
    play_record_t damaged = older;
    damaged.crc ^= 1;
    int fd = open(path, O_WRONLY);
    assert(fd >= 0 && write(fd, &damaged, sizeof(damaged)) == sizeof(damaged));
    assert(close(fd) == 0);
    reopen(5, &older);
    assert(pool.length == 1 && !memcmp(&older, pack_pool_last(&pool), sizeof(older)));
    unsigned n = show(202);
    play_record_t backup = *pack_pool_last(&pool);
    assert(!truncate(path, sizeof(backup) + 9));
    reopen(5, &backup);
    assert(pool.length == 2 && show(202) == n);
    reopen(5, &older);
    assert(pool.length == 2 && show(202) == n);
    backup.day = 207;
    reopen(5, &backup);
    assert(pool.length == 2);
}

static void failure(void)
{
    reopen(5, NULL);
    unsigned failed = pack_pool_choose(&pool, 42, next_word);
    items[failed - 1].available = false;
    assert(pack_pool_choose(&pool, 42, next_word) != failed);
    pool.path = "/dev/null/not-a-file";
    assert(!pack_pool_commit(&pool));
    assert(pool.length == 0 && pack_pool_remaining(&pool) == 4);
    reopen(5, NULL);
    assert(show(42) != failed);
}

static void empty(void)
{
    reopen(0, NULL);
    assert(!pack_pool_choose(&pool, 301, next_word));
    reopen(1, NULL);
    assert(show(301) == 1 && show(302) == 1);
    items[0].available = false;
    assert(!pack_pool_choose(&pool, 303, next_word) && !pool.pending.day);
    assert(pool.length == 2 && pack_pool_last(&pool)->round == 2);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    int fd = mkstemp(path);
    assert(fd >= 0 && close(fd) == 0);
    for (size_t i = 0; i < 67; ++i) {
        items[i].pack.id[0] = i + 1;
        items[i].pack.revision = 1;
        items[i].available = true;
    }
    if (!strcmp(argv[1], "rounds")) rounds();
    else if (!strcmp(argv[1], "catalog")) catalog();
    else if (!strcmp(argv[1], "damage")) damage();
    else if (!strcmp(argv[1], "backup")) backup();
    else if (!strcmp(argv[1], "failure")) failure();
    else if (!strcmp(argv[1], "browse")) browse();
    else if (!strcmp(argv[1], "empty")) empty();
    else return 1;
    pack_pool_close(&pool);
    assert(unlink(path) == 0);
}
