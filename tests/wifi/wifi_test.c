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

int main(int argc, char **argv)
{
    assert(argc == 2);
    FILE *assets = fopen(argv[1], "rb");
    assert(assets);
    assert(fseek(assets, WIFI_GLYPH_OFFSET, SEEK_SET) == 0);
    const size_t bytes = (0xa000 - 0x4e00) * 100;
    uint8_t *glyphs = malloc(bytes);
    assert(glyphs && fread(glyphs, 1, bytes, assets) == bytes);
    fclose(assets);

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
