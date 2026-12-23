#pragma once

#include "pack_pool.h"
#include "nvs.h"

bool player_open(nvs_handle_t settings);
bool player_prepare_catalog(pool_item_t *items, size_t count);
void player_activate_catalog(pool_item_t *items, size_t count);
void player_choose(uint32_t day);
bool player_pending(void);
void player_reject(unsigned number);
bool player_commit(void);
unsigned player_view(int day_offset, uint32_t *day);
uint32_t player_last_day(void);
void player_status(bool history);

#ifdef CALENDAR_POOL_SANDBOX
int64_t player_test_boot_slot(void);
void player_test_torn_write(void);
#endif
