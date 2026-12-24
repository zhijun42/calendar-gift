#include "calendar_assets.h"
#include "lvgl.h"
#include "wifi_station.h"
#include "wifi_ui.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t now_ms = 100;
static unsigned joins;
static char selected[33];
static char entered[65];
static station_view_t model = {
    .entries = {
        {"Home", false, true, -32},
        {"客厅 Wi-Fi", false, false, -45},
        {"Guest", true, false, -70},
    },
    .count = 3,
    .configured = true,
    .connected = "Home",
};

const station_view_t *station_view(void)
{
    return &model;
}

void station_scan(void)
{
    ++model.revision;
}

void station_cancel(void)
{
    model.result = JOIN_NONE;
}

bool station_join(const char *ssid, const char *password)
{
    ++joins;
    strcpy(selected, ssid);
    strcpy(entered, password ? password : "<saved>");
    model.result = JOIN_BUSY;
    return true;
}

static void advance(void)
{
    now_ms += 40;
    wifi_ui_refresh(now_ms);
}

static void tap(int x, int y)
{
    assert(wifi_ui_active());
    wifi_ui_touch(true, x, y);
    advance();
    wifi_ui_touch(false, x, y);
    advance();
    advance();
}

static void check_visible_input(const char *expected)
{
    lv_obj_t *field = lv_obj_get_child_by_type(lv_screen_active(), 0, &lv_textarea_class);
    assert(field && !lv_textarea_get_password_mode(field));
    assert(strcmp(lv_textarea_get_text(field), expected) == 0);
}

static calendar_schedule_t saved_plan;
static unsigned save_requests;
static bool reject_save;

static bool persist(const calendar_schedule_t *plan)
{
    ++save_requests;
    if (reject_save) {
        return false;
    }
    saved_plan = *plan;
    return true;
}

static bool has_label(lv_obj_t *parent, const char *text)
{
    if (lv_obj_check_type(parent, &lv_label_class) && strstr(lv_label_get_text(parent), text)) {
        return true;
    }
    for (unsigned i = 0; i < lv_obj_get_child_count(parent); ++i) {
        if (has_label(lv_obj_get_child(parent, i), text)) {
            return true;
        }
    }
    return false;
}

enum { hour_x = 570, minute_x = 686, interval_x = 628, middle_y = 257, row_height = 44 };

static void settle(void)
{
    for (int i = 0; i < 16; ++i) {
        advance();
    }
}

static void roll(int x, int steps)
{
    int distance = steps * row_height;
    int start = middle_y + distance / 2;
    for (int i = 0; i <= 5; ++i) {
        wifi_ui_touch(true, x, start - distance * i / 5);
        advance();
    }
    advance();
    advance();
    wifi_ui_touch(false, x, 0);
    settle();
}

static void nudge(int x, int direction)
{
    tap(x, middle_y + row_height * direction);
    settle();
}

static void capture(const char *name)
{
    const char *directory = getenv("CALENDAR_TEST_PREVIEWS");
    if (!directory) {
        return;
    }
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s.ppm", directory, name);
    FILE *image = fopen(path, "wb");
    assert(image);
    fprintf(image, "P6\n800 480\n255\n");
    const uint16_t *frame = wifi_ui_pixels();
    for (unsigned i = 0; i < 800 * 480; ++i) {
        uint16_t pixel = frame[i];
        fputc((pixel >> 11) * 255 / 31, image);
        fputc((pixel >> 5 & 63) * 255 / 63, image);
        fputc((pixel & 31) * 255 / 31, image);
    }
    assert(fclose(image) == 0);
}

static void check_settings(const uint8_t *glyphs)
{
    saved_plan = calendar_schedule_default;
    settings_ui_open(glyphs, now_ms, &saved_plan, persist);
    advance();
    assert(has_label(lv_screen_active(), "时段与轮播"));
    assert(has_label(lv_screen_active(), "08:00-10:00"));
    assert(has_label(lv_screen_active(), "20:00-23:30"));
    assert(has_label(lv_screen_active(), "随机 11-20 分钟"));
    capture("settings");
    tap(310, 162);
    assert(has_label(lv_screen_active(), "附近的网络"));
    tap(64, 44);
    tap(380, 298);
    assert(!has_label(lv_screen_active(), "次日"));
    assert(has_label(lv_screen_active(), "随机 11-20 分钟"));
    assert(!has_label(lv_screen_active(), "下一项"));
    capture("schedule");
    roll(minute_x, -1);
    assert(has_label(lv_screen_active(), "08:59"));
    nudge(minute_x, 1);
    assert(has_label(lv_screen_active(), "08:00"));
    roll(hour_x, 2);
    tap(705, 44);
    assert(!save_requests && has_label(lv_screen_active(), "重叠"));
    capture("overlap");
    nudge(hour_x, 1);
    assert(has_label(lv_screen_active(), "11:00"));
    tap(170, 250);
    roll(hour_x, -1);
    assert(has_label(lv_screen_active(), "19:00"));
    tap(362, 250);
    nudge(hour_x, 1);
    nudge(minute_x, 1);
    assert(has_label(lv_screen_active(), "00:31"));
    assert(has_label(lv_screen_active(), "次日"));
    capture("midnight");
    tap(270, 350);
    assert(!has_label(lv_screen_active(), "可输入"));
    roll(interval_x, 5);
    assert(has_label(lv_screen_active(), "随机 14-26 分钟"));
    capture("interval");
    reject_save = true;
    tap(705, 44);
    assert(save_requests == 1 && has_label(lv_screen_active(), "保存失败"));
    assert(saved_plan.interval_minutes == 15);
    reject_save = false;
    tap(705, 44);
    assert(save_requests == 2 && has_label(lv_screen_active(), "随机 14-26 分钟"));
    assert(saved_plan.morning_start == 600 && saved_plan.morning_end == 660);
    assert(saved_plan.evening_start == 1140 && saved_plan.evening_end == 31);
    assert(saved_plan.interval_minutes == 20);
    tap(380, 298);
    tap(270, 350);
    for (int i = 0; i < 4; ++i) {
        roll(interval_x, -5);
    }
    assert(has_label(lv_screen_active(), "每 1 分钟"));
    tap(75, 40);
    assert(save_requests == 2 && has_label(lv_screen_active(), "随机 14-26 分钟"));
    tap(75, 40);
    assert(!wifi_ui_active());
    settings_ui_open(glyphs, now_ms, &saved_plan, persist);
    advance();
    assert(has_label(lv_screen_active(), "次日 00:31"));
    tap(380, 298);
    roll(minute_x, 2);
    now_ms += 300000;
    advance();
    assert(!wifi_ui_active() && save_requests == 2);
}

static void check_momentum(const uint8_t *glyphs)
{
    saved_plan = calendar_schedule_default;
    saved_plan.interval_minutes = minutes_per_day;
    settings_ui_open(glyphs, now_ms, &saved_plan, persist);
    advance();
    tap(380, 298);
    tap(270, 350);
    roll(interval_x, 2);
    assert(has_label(lv_screen_active(), "随机 1008-1872 分钟"));
    tap(170, 166);
    wifi_ui_touch(true, minute_x, middle_y);
    advance();
    wifi_ui_touch(true, minute_x, middle_y - row_height);
    advance();
    assert(has_label(lv_screen_active(), "08:01"));
    wifi_ui_touch(false, minute_x, 0);
    settle();
    assert(!has_label(lv_screen_active(), "08:01"));
    wifi_ui_touch(true, minute_x, middle_y);
    advance();
    wifi_ui_touch(true, minute_x, middle_y - 90);
    advance();
    wifi_ui_touch(false, minute_x, 0);
    tap(362, 166);
    settle();
    assert(has_label(lv_screen_active(), "10:00"));
    nudge(minute_x, 1);
    assert(has_label(lv_screen_active(), "10:01"));
    tap(minute_x, middle_y + row_height);
    tap(705, 44);
    assert(save_requests == 1 && saved_plan.morning_end == 602);
    settle();
    assert(has_label(lv_screen_active(), "10:02"));
    wifi_ui_close();
}

int main(int argc, char **argv)
{
    assert(argc == 2 || argc == 3);
    FILE *assets = fopen(argv[1], "rb");
    assert(assets);
    assert(fseek(assets, WIFI_GLYPH_OFFSET, SEEK_SET) == 0);
    const size_t bytes = (0xa000 - 0x4e00) * 100;
    uint8_t *glyphs = malloc(bytes);
    assert(glyphs && fread(glyphs, 1, bytes, assets) == bytes);
    fclose(assets);

    if (argc == 3) {
        if (!strcmp(argv[2], "wheel")) {
            check_momentum(glyphs);
        } else {
            assert(!strcmp(argv[2], "settings"));
            check_settings(glyphs);
        }
        free(glyphs);
        return 0;
    }

    wifi_ui_open(glyphs, now_ms);
    advance();
    tap(270, 210);
    tap(670, 100);
    assert(joins == 0);
    for (int i = 0; i < 8; ++i) {
        tap(45 + i * 78, 210);
    }
    tap(40, 446);
    tap(202, 266);
    tap(60, 451);
    tap(52, 380);
    tap(39, 272);
    tap(40, 215);
    tap(730, 385);
    check_visible_input("12345678#Q");
    tap(669, 107);
    assert(joins == 1 && !strcmp(entered, "12345678#Q") && !strcmp(selected, "客厅 Wi-Fi"));
    model.result = JOIN_FAILED;
    advance();
    check_visible_input("");
    tap(675, 110);
    assert(joins == 1);

    tap(65, 44);
    tap(90, 441);
    tap(46, 270);
    tap(123, 265);
    tap(673, 96);
    for (int i = 0; i < 8; ++i) {
        tap(45 + i * 78, 210);
    }
    tap(736, 444);
    assert(joins == 2 && !strcmp(selected, "qw") && !strcmp(entered, "12345678"));
    model.result = JOIN_SUCCESS;
    advance();
    now_ms += 1900;
    advance();
    assert(!wifi_ui_active());

    wifi_ui_open(glyphs, now_ms);
    advance();
    tap(228, 152);
    check_visible_input("");
    tap(698, 104);
    assert(joins == 3 && !strcmp(entered, "<saved>"));
    tap(400, 323);
    tap(130, 265);
    tap(679, 113);
    assert(joins == 4 && !strcmp(entered, ""));
    wifi_ui_close();
    free(glyphs);
    return 0;
}
