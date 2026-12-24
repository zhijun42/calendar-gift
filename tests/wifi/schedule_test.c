#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>
#include "calendar_schedule.h"

static void expect_period(calendar_schedule_t plan, int minute, int slot, bool active)
{
    int64_t day = 20777;
    for (int second = 0; second <= 59; second += 59) {
        calendar_period_t p = calendar_period_at(&plan, day * 86400 + minute * 60 + second);
        assert(p.slot == 2 * day + slot);
        assert(p.active == active);
    }
}

static void windows(void)
{
    calendar_schedule_t s = calendar_schedule_default;
    expect_period(s, 0, -1, false);
    expect_period(s, 479, -1, false);
    expect_period(s, 480, 0, true);
    expect_period(s, 599, 0, true);
    expect_period(s, 600, 0, false);
    expect_period(s, 1199, 0, false);
    expect_period(s, 1200, 1, true);
    expect_period(s, 1409, 1, true);
    expect_period(s, 1410, 1, false);
    expect_period(s, 1439, 1, false);
    expect_period(s, 1440, 1, false);
    expect_period(s, 1440 + 480, 2, true);

    s.evening_end = 60;
    expect_period(s, 0, -1, true);
    expect_period(s, 59, -1, true);
    expect_period(s, 60, -1, false);
    expect_period(s, 1440, 1, true);

    s = (calendar_schedule_t){382, 585, 1076, 1395, 7};
    assert(calendar_schedule_valid(&s));
    for (int m = 0; m < 1440; ++m) {
        expect_period(s, m, m < 382 ? -1 : m >= 1076, (m >= 382 && m < 585) || (m >= 1076 && m < 1395));
    }
    s = (calendar_schedule_t){360, 1080, 1080, 360, 10};
    assert(calendar_schedule_valid(&s));
    for (int m = 0; m < 1440; ++m) {
        expect_period(s, m, m < 360 ? -1 : m >= 1080, true);
    }
    s.evening_end = 0;
    expect_period(s, 0, -1, false);
    expect_period(s, 1439, 1, true);
}

static void validation(void)
{
    assert(calendar_schedule_valid(&calendar_schedule_default));
    assert(calendar_schedule_valid(&(calendar_schedule_t){0, 1, 1439, 0, 1}));
    assert(calendar_schedule_valid(&(calendar_schedule_t){420, 750, 770, 420, 1440}));
    const calendar_schedule_t invalid[] = {
        {420, 420, 1200, 60, 15}, {600, 420, 1200, 60, 15},
        {420, 600, 599, 60, 15}, {420, 600, 1200, 1200, 15},
        {420, 600, 1200, 421, 15}, {420, 600, 1200, 1440, 15},
        {420, 600, 1440, 60, 15}, {420, 600, 1200, 60, 0},
        {420, 600, 1200, 60, 1441}, {0},
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        assert(!calendar_schedule_valid(&invalid[i]));
    }
}

static uint32_t next_word;

static uint32_t sample(void)
{
    return next_word++;
}

static void intervals(void)
{
    calendar_interval_t range = calendar_interval_range(15);
    assert(range.min_minutes == 11 && range.max_minutes == 20);
    range = calendar_interval_range(20);
    assert(range.min_minutes == 14 && range.max_minutes == 26);
    range = calendar_interval_range(1);
    assert(range.min_minutes == 1 && range.max_minutes == 1);
    range = calendar_interval_range(1440);
    assert(range.min_minutes == 1008 && range.max_minutes == 1872);
    calendar_schedule_t plan = calendar_schedule_default;
    calendar_playback_t state = {.random_word = sample};
    int64_t now = 0;
    next_word = 10;
    for (int m = 11; m <= 20; ++m) {
        assert(calendar_playback_step(&state, &plan, now, true, false, false, false) == PLAYBACK_HOLD);
        assert(state.next_page_us == now + m * INT64_C(60000000));
        now = state.next_page_us;
        assert(calendar_playback_step(&state, &plan, now, true, false, false, false) == PLAYBACK_ADVANCE);
    }
    assert(next_word == 20);
    plan.interval_minutes = 20;
    next_word = 25;
    assert(calendar_playback_step(&state, &plan, now, true, false, false, false) == PLAYBACK_HOLD);
    assert(state.next_page_us == now + 26 * INT64_C(60000000));
}

static void rotation(void)
{
    calendar_schedule_t s = calendar_schedule_default;
    assert(s.interval_minutes == 15);
    calendar_playback_t state = {.random_word = sample};
    next_word = 14;
    int64_t start = INT64_C(900000000000);
    int64_t span = INT64_C(15) * 60 * 1000000;
    assert(calendar_playback_step(&state, &s, start, true, false, false, false) == PLAYBACK_HOLD);
    assert(calendar_playback_step(&state, &s, start + span - 1, true, false, false, false) == PLAYBACK_HOLD);
    assert(next_word == 15);
    assert(calendar_playback_step(&state, &s, start + span, true, false, false, false) == PLAYBACK_ADVANCE);
    assert(calendar_playback_step(&state, &s, start + span, true, false, false, false) == PLAYBACK_HOLD);
    assert(calendar_playback_step(&state, &s, start + 2 * span, true, true, false, false) == PLAYBACK_HOLD);
    assert(next_word == 16 && state.next_page_us == 0);
    assert(calendar_playback_step(&state, &s, start + 9 * span, true, false, false, false) == PLAYBACK_HOLD);
    assert(state.next_page_us == start + 9 * span + 17 * INT64_C(60000000));
    assert(calendar_playback_step(&state, &s, start + 12 * span, true, false, false, false) == PLAYBACK_ADVANCE);
    assert(calendar_playback_step(&state, &s, start + 12 * span, true, false, false, false) == PLAYBACK_HOLD);
    assert(calendar_next_page(PAGE_FILM, true) == PAGE_ALBUM);
    assert(calendar_next_page(PAGE_ALBUM, true) == PAGE_SOMEWHERE);
    assert(calendar_next_page(PAGE_SOMEWHERE, true) == PAGE_FILM);
    assert(calendar_next_page(PAGE_ALBUM, false) == PAGE_FILM);
}

static void wake(void)
{
    calendar_schedule_t s = calendar_schedule_default;
    calendar_playback_t state = {0};
    s.interval_minutes = 1;
    int64_t m = INT64_C(60000000);
    assert(calendar_playback_step(&state, &s, 0, false, false, false, true) == PLAYBACK_SLEEP);
    calendar_wake(&state, m);
    assert(calendar_playback_step(&state, &s, m, false, false, false, true) == PLAYBACK_LOAD);
    assert(calendar_playback_step(&state, &s, 2*m, false, false, false, false) == PLAYBACK_HOLD);
    assert(calendar_playback_step(&state, &s, 6*m, false, false, false, false) == PLAYBACK_SLEEP);
    assert(calendar_playback_step(&state, &s, 7*m, true, false, false, true) == PLAYBACK_LOAD);
    assert(calendar_playback_step(&state, &s, 7*m, true, false, false, false) == PLAYBACK_HOLD);
    assert(calendar_playback_step(&state, &s, 8*m, true, false, false, false) == PLAYBACK_ADVANCE);
    assert(calendar_playback_step(&state, &s, 9*m, true, false, false, true) == PLAYBACK_LOAD);
    assert(calendar_playback_step(&state, &s, 10*m, true, false, true, true) == PLAYBACK_HOLD);
    assert(calendar_playback_step(&state, &s, 11*m, false, false, true, true) == PLAYBACK_HOLD);
    assert(calendar_playback_step(&state, &s, 12*m, false, true, false, true) == PLAYBACK_HOLD);
    assert(calendar_playback_step(&state, &s, 13*m, false, false, false, true) == PLAYBACK_LOAD);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    if (!strcmp(argv[1], "windows")) windows();
    else if (!strcmp(argv[1], "validation")) validation();
    else if (!strcmp(argv[1], "intervals")) intervals();
    else if (!strcmp(argv[1], "rotation")) rotation();
    else if (!strcmp(argv[1], "wake")) wake();
    else return 1;
    return 0;
}
