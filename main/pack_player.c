#include "pack_player.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_random.h"
#include "pack_sd.h"

#ifdef CALENDAR_POOL_SANDBOX
#include <fcntl.h>
#include <unistd.h>
#define HISTORY_PATH "/sd/LCD7P2/" CALENDAR_POOL_SANDBOX ".LOG"
#else
#define HISTORY_PATH "/sd/LCD7P2/PLAY.LOG"
#endif

static const char *tag = "pack_pool";
static pack_pool_t pool;
static pool_item_t *catalog;
static nvs_handle_t mirror;

static void log_record(const char *event, const play_record_t *record)
{
    char id[33];
    for (int i = 0; i < 16; ++i) {
        snprintf(id + i * 2, 3, "%02x", record->pack.id[i]);
    }
    ESP_LOGI(tag, "%s day=%" PRIu32 " id=%s rev=%" PRIu32 " round=%" PRIu32,
             event, record->day, id, record->pack.revision, record->round);
}

bool player_open(nvs_handle_t settings)
{
    pool_item_t *items = calloc(pack_sd_count(), sizeof(*items));
    if (!items) {
        return false;
    }
    pack_pool_close(&pool);
    free(catalog);
    catalog = items;
    pack_sd_catalog(catalog);
    play_record_t last = {0};
#ifndef CALENDAR_POOL_SANDBOX
    mirror = settings;
    size_t size = sizeof(last);
    if (!mirror || nvs_get_blob(mirror, "pack_last", &last, &size) != ESP_OK || size != sizeof(last)) {
        last = (play_record_t){0};
    }
#endif
    if (!pack_pool_open(&pool, HISTORY_PATH, catalog, pack_sd_count(), &last)) {
        ESP_LOGE(tag, "Could not recover history, keeping Flash fallback");
        return false;
    }
    ESP_LOGI(tag, "restored=%u file=%s", (unsigned)pool.length, HISTORY_PATH);
    return true;
}

bool player_prepare_catalog(pool_item_t *items, size_t count)
{
    pack_pool_t candidate = pool;
    return pack_pool_rebind(&candidate, items, count);
}

void player_activate_catalog(pool_item_t *items, size_t count)
{
    free(catalog);
    catalog = items;
    pool.items = items;
    pool.count = count;
}

void player_choose(uint32_t day)
{
    pack_pool_choose(&pool, day, esp_random);
}

uint32_t player_last_day(void)
{
    const play_record_t *last = pack_pool_last(&pool);
    return last ? last->day : 0;
}

bool player_pending(void)
{
    return pool.pending.day != 0;
}

void player_reject(unsigned number)
{
    if (number && number <= pool.count) {
        pool.items[number - 1].available = false;
    }
}

bool player_commit(void)
{
    if (!pack_pool_commit(&pool)) {
        ESP_LOGE(tag, "History commit failed");
        return false;
    }
    const play_record_t *entry = pack_pool_last(&pool);
    if (mirror && (nvs_set_blob(mirror, "pack_last", entry, sizeof(*entry)) != ESP_OK ||
                   nvs_commit(mirror) != ESP_OK)) {
        ESP_LOGW(tag, "SD history verified, NVS mirror unavailable");
    }
    log_record("saved", entry);
    return true;
}

unsigned player_view(int day_offset, uint32_t *day)
{
    return pack_pool_view(&pool, day_offset, day);
}

void player_status(bool history)
{
    if (history) {
        for (size_t i = 0; i < pool.length; ++i) {
            log_record("history", &pool.history[i]);
        }
    }
    const play_record_t *last = pack_pool_last(&pool);
    if (last) {
        log_record("latest", last);
    }
    unsigned total = 0;
    for (size_t i = 0; i < pool.count; ++i) {
        total += pool.items[i].available;
    }
    ESP_LOGI(tag, "count=%u remaining=%u total=%u blocked=%u", (unsigned)pool.length,
             (unsigned)pack_pool_remaining(&pool), total, pool.blocked);
}

#ifdef CALENDAR_POOL_SANDBOX
int64_t player_test_boot_slot(void)
{
    const play_record_t *last = pack_pool_last(&pool);
    return last ? 2LL * last->day : 45000;
}

void player_test_torn_write(void)
{
    const play_record_t *last = pack_pool_last(&pool);
    if (!last) {
        return;
    }
    int fd = open(HISTORY_PATH, O_WRONLY | O_APPEND);
    if (fd >= 0) {
        bool ok = write(fd, last, 13) == 13 && fsync(fd) == 0;
        if (close(fd) == 0 && ok) {
            ESP_LOGI(tag, "sandbox tail=13");
        }
    }
}
#endif
