#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { minutes_per_day = 24 * 60 };

typedef struct {
    uint16_t morning_start;
    uint16_t morning_end;
    uint16_t evening_start;
    uint16_t evening_end;
    uint16_t interval_minutes;
} calendar_schedule_t;

typedef struct {
    int64_t slot;
    bool active;
} calendar_period_t;

typedef enum {
    PAGE_FILM,
    PAGE_ALBUM,
    PAGE_SOMEWHERE,
} calendar_page_t;

typedef struct {
    uint16_t min_minutes;
    uint16_t max_minutes;
} calendar_interval_t;

typedef struct {
    int64_t next_page_us;
    int64_t wake_until_us;
    uint32_t (*random_word)(void);
} calendar_playback_t;

typedef enum {
    PLAYBACK_HOLD,
    PLAYBACK_SLEEP,
    PLAYBACK_LOAD,
    PLAYBACK_ADVANCE,
} playback_action_t;

extern const calendar_schedule_t calendar_schedule_default;
bool calendar_schedule_valid(const calendar_schedule_t *schedule);
calendar_period_t calendar_period_at(const calendar_schedule_t *schedule, int64_t local_seconds);
calendar_interval_t calendar_interval_range(uint16_t base_minutes);
calendar_page_t calendar_next_page(calendar_page_t page, bool has_somewhere);
void calendar_wake(calendar_playback_t *state, int64_t now_us);
playback_action_t calendar_playback_step(calendar_playback_t *state, const calendar_schedule_t *schedule,
                                        int64_t now_us, bool active, bool busy, bool pinned, bool needs_card);
