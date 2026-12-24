#include "calendar_schedule.h"

const calendar_schedule_t calendar_schedule_default = {
    .morning_start = 8 * 60, .morning_end = 10 * 60,
    .evening_start = 20 * 60, .evening_end = 23 * 60 + 30,
    .interval_minutes = 15,
};

bool calendar_schedule_valid(const calendar_schedule_t *s)
{
    return s->morning_start < s->morning_end && s->morning_end <= s->evening_start &&
           s->evening_start < minutes_per_day && s->evening_end < minutes_per_day &&
           (s->evening_end > s->evening_start || s->evening_end <= s->morning_start) &&
           s->interval_minutes >= 1 && s->interval_minutes <= minutes_per_day;
}

calendar_period_t calendar_period_at(const calendar_schedule_t *s, int64_t local_seconds)
{
    // Anchor both slots to the morning date, so midnight never consumes another Pack.
    int64_t day = local_seconds / 86400;
    int minute = local_seconds % 86400 / 60;
    if (minute < s->morning_start) {
        --day;
        minute += minutes_per_day;
    }
    const bool evening = minute >= s->evening_start;
    int end = evening ? s->evening_end : s->morning_end;
    if (evening && end < s->evening_start) {
        end += minutes_per_day;
    }
    return (calendar_period_t){.slot = day * 2 + evening, .active = minute < end};
}

calendar_interval_t calendar_interval_range(uint16_t base_minutes)
{
    // Round the two endpoints independently, including half minutes (15 -> 11..20).
    return (calendar_interval_t){
        .min_minutes = (base_minutes * 7 + 5) / 10,
        .max_minutes = (base_minutes * 13 + 5) / 10,
    };
}

static unsigned random_interval(uint16_t base_minutes, uint32_t (*random_word)(void))
{
    const calendar_interval_t range = calendar_interval_range(base_minutes);
    const uint32_t count = range.max_minutes - range.min_minutes + 1;
    if (count == 1) {
        return range.min_minutes;
    }
    // Discard the incomplete block so every whole minute is equally likely.
    const uint32_t threshold = (0u - count) % count;
    uint32_t value;
    do {
        value = random_word();
    } while (value < threshold);
    return range.min_minutes + value % count;
}

calendar_page_t calendar_next_page(calendar_page_t page, bool has_somewhere)
{
    if (page == PAGE_FILM) {
        return PAGE_ALBUM;
    }
    return page == PAGE_ALBUM && has_somewhere ? PAGE_SOMEWHERE : PAGE_FILM;
}

void calendar_wake(calendar_playback_t *state, int64_t now_us)
{
    state->wake_until_us = now_us + 5 * INT64_C(60000000);
}

playback_action_t calendar_playback_step(calendar_playback_t *state, const calendar_schedule_t *s,
                                        int64_t now_us, bool active, bool busy, bool pinned, bool needs_card)
{
    if (active) {
        state->wake_until_us = 0;
    } else if (busy) {
        calendar_wake(state, now_us);
    }
    // Grant a full reading interval after an interaction or a change of show.
    if (busy || pinned || !active || needs_card) {
        state->next_page_us = 0;
        if (busy || pinned) {
            return PLAYBACK_HOLD;
        }
        if (!active && now_us >= state->wake_until_us) {
            return PLAYBACK_SLEEP;
        }
        return needs_card ? PLAYBACK_LOAD : PLAYBACK_HOLD;
    }
    // Use monotonic time so a network clock correction cannot skip pages.
    if (!state->next_page_us) {
        unsigned minutes = random_interval(s->interval_minutes, state->random_word);
        state->next_page_us = now_us + minutes * INT64_C(60000000);
    }
    if (now_us < state->next_page_us) {
        return PLAYBACK_HOLD;
    }
    state->next_page_us = 0;
    return PLAYBACK_ADVANCE;
}
