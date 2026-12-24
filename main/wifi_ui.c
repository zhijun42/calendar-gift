#include "wifi_ui.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "number_wheel.h"
#include "wifi_station.h"

enum { WIDTH = 800, HEIGHT = 480 };
typedef enum { SETTINGS_HOME, SCHEDULE, LIST, NAME, PASSWORD, OPEN_NETWORK, WAIT, SUCCESS, CLOSED } page_t;
enum { AM_START, AM_END, PM_START, PM_END, INTERVAL, FIELD_COUNT };

static struct {
    lv_display_t *display;
    lv_indev_t *pointer;
    lv_indev_data_t input;
    uint16_t *pixels;
    lv_obj_t *field;
    lv_obj_t *hint;
    wifi_entry_t network;
    page_t page;
    unsigned revision;
    uint32_t activity;
    uint32_t success_at;
    bool dirty;
    bool rebuild;
    bool failed;
    calendar_schedule_t schedule;
    schedule_save_fn save;
    uint16_t values[FIELD_COUNT];
    unsigned selected;
    lv_obj_t *hour_wheel;
    lv_obj_t *minute_wheel;
    lv_obj_t *hour_caption;
    lv_obj_t *minute_caption;
    lv_obj_t *colon;
    lv_obj_t *values_ui[FIELD_COUNT];
    lv_obj_t *next_day;
    lv_obj_t *interval_range;
} ui;
static atomic_bool active;
static uint32_t ticks;
static lv_font_t font;
static lv_font_t cjk;

enum {
    PAPER = 0xf6f3ec, INK = 0x172e28, GREEN = 0x17694f, MUTED = 0x546961,
    WHITE = 0xffffff, LIGHT = 0xe1ede5, EDGE = 0xd4dfd9, RED = 0xa3412a
};

static bool glyph_info(const lv_font_t *f, lv_font_glyph_dsc_t *glyph, uint32_t letter, uint32_t next)
{
    if (letter < 0x4e00 || letter >= 0xa000) {
        return false;
    }
    glyph->gid.index = letter - 0x4e00;
    glyph->box_w = glyph->box_h = 20;
    glyph->adv_w = 21;
    glyph->ofs_y = -3;
    glyph->format = LV_FONT_GLYPH_FORMAT_A2;
    return true;
}

static const void *glyph_pixels(lv_font_glyph_dsc_t *glyph, lv_draw_buf_t *buffer)
{
    const uint8_t *src = (const uint8_t *)glyph->resolved_font->dsc + glyph->gid.index * 100;
    for (int y = 0; y < 20; ++y) {
        uint8_t *row = buffer->data + y * buffer->header.stride;
        for (int x = 0; x < 20; ++x) {
            row[x] = ((src[x / 4] >> (6 - (x % 4) * 2)) & 3) * 85;
        }
        src += 5;
    }
    return buffer;
}

static uint32_t clock_ms(void)
{
    return ticks;
}

static void read_pointer(lv_indev_t *device, lv_indev_data_t *data)
{
    *data = ui.input;
}

static void flushed(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    ui.dirty = true;
    lv_display_flush_ready(display);
}

static lv_obj_t *block(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color, int radius)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(obj, radius, 0);
    return obj;
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, uint32_t color)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_label_set_text(obj, text);
    return obj;
}

static lv_obj_t *button(lv_obj_t *parent, int x, int y, int w, int h, const char *text,
                        uint32_t color, lv_event_cb_t handler, void *context)
{
    lv_obj_t *obj = block(parent, x, y, w, h, color, 12);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color == GREEN ? INK : EDGE), LV_STATE_PRESSED);
    lv_obj_add_event_cb(obj, handler, LV_EVENT_CLICKED, context);
    if (text) {
        lv_obj_center(label(obj, text, color == GREEN ? WHITE : GREEN));
    }
    return obj;
}

static void navigate(page_t page)
{
    ui.page = page;
    ui.rebuild = true;
}

static void back(lv_event_t *event)
{
    if (ui.page == SETTINGS_HOME || ui.page == SUCCESS) {
        navigate(CLOSED);
    } else if (ui.page == SCHEDULE || ui.page == LIST) {
        navigate(ui.save ? SETTINGS_HOME : CLOSED);
    } else {
        station_cancel();
        ui.failed = false;
        navigate(LIST);
    }
}

static void refresh(lv_event_t *event)
{
    station_scan();
}

static void select_entry(lv_event_t *event)
{
    const wifi_entry_t *selected = lv_event_get_user_data(event);
    if (!selected) {
        ui.network = (wifi_entry_t){0};
        navigate(NAME);
        return;
    }
    ui.network = *selected;
    navigate(selected->open ? OPEN_NETWORK : PASSWORD);
}

static void row(lv_obj_t *parent, const wifi_entry_t *entry, int y)
{
    bool online = strcmp(entry->ssid, station_view()->connected) == 0;
    lv_obj_t *item = button(parent, 0, y, 752, 52, NULL, online ? LIGHT : WHITE, select_entry, (void *)entry);
    lv_obj_align(label(item, LV_SYMBOL_WIFI, online ? GREEN : MUTED), LV_ALIGN_LEFT_MID, 18, 0);
    lv_obj_t *name = label(item, entry->ssid, INK);
    lv_obj_set_size(name, 505, 28);
    lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(name, LV_ALIGN_LEFT_MID, 62, 1);
    const char *state = online ? LV_SYMBOL_OK " 已连接" : entry->saved ? "已保存" :
                        entry->open ? "开放网络" : entry->rssi >= -60 ? "信号强" : entry->rssi >= -75 ? "信号中" : "信号弱";
    lv_obj_align(label(item, state, online ? GREEN : MUTED), LV_ALIGN_RIGHT_MID, -51, 0);
    lv_obj_align(label(item, LV_SYMBOL_RIGHT, MUTED), LV_ALIGN_RIGHT_MID, -20, 0);
}

static void show_list(lv_obj_t *root)
{
    const station_view_t *view = station_view();
    button(root, 24, 18, 108, 48, LV_SYMBOL_LEFT " 返回", WHITE, back, NULL);
    lv_obj_align(label(root, "Wi-Fi 设置", INK), LV_ALIGN_TOP_MID, 0, 29);
    button(root, 622, 18, 154, 48, LV_SYMBOL_REFRESH " 重新搜索", GREEN, refresh, NULL);
    lv_obj_set_pos(label(root, "附近的网络", MUTED), 27, 86);
    lv_obj_align(label(root, "2.4 GHz", MUTED), LV_ALIGN_TOP_RIGHT, -26, 86);
    lv_obj_t *list = block(root, 24, 124, 752, 286, PAPER, 0);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);
    if (view->scanning || !view->count) {
        const char *message = view->scanning ? "正在搜索附近的网络..." :
                              view->scan_failed ? "搜索失败  请重试" : "没有找到网络  请重新搜索";
        lv_obj_center(label(list, message, MUTED));
    } else {
        for (size_t i = 0; i < view->count; ++i) {
            row(list, &view->entries[i], (int)i * 58);
        }
    }
    button(root, 24, 419, 236, 48, LV_SYMBOL_PLUS " 手动输入网络名称", LIGHT, select_entry, NULL);
    const char *hint = view->scanning ? "" : view->scan_failed ? "搜索失败  请重试" :
                       view->count > 5 ? "上下滑动查看更多" : "";
    lv_obj_align(label(root, hint, MUTED), LV_ALIGN_BOTTOM_RIGHT, -26, -25);
}

static void show_error(const char *message)
{
    lv_label_set_text(ui.hint, message);
    lv_obj_set_style_text_color(ui.hint, lv_color_hex(RED), 0);
}

static void enter_wifi(lv_event_t *event)
{
    station_scan();
    navigate(LIST);
}

static void enter_schedule(lv_event_t *event)
{
    const calendar_schedule_t *s = &ui.schedule;
    ui.values[AM_START] = s->morning_start;
    ui.values[AM_END] = s->morning_end;
    ui.values[PM_START] = s->evening_start;
    ui.values[PM_END] = s->evening_end;
    ui.values[INTERVAL] = s->interval_minutes;
    navigate(SCHEDULE);
}

static void setting_row(lv_obj_t *root, int y, const char *icon, const char *title,
                        const char *detail, lv_event_cb_t handler)
{
    lv_obj_t *item = button(root, 32, y, 736, 116, NULL, WHITE, handler, NULL);
    lv_obj_t *tile = block(item, 22, 28, 60, 60, LIGHT, 16);
    lv_obj_t *symbol = label(tile, icon, GREEN);
    lv_obj_set_style_text_font(symbol, &lv_font_montserrat_24, 0);
    lv_obj_center(symbol);
    lv_obj_set_pos(label(item, title, INK), 104, 23);
    lv_obj_t *subtitle = label(item, detail, MUTED);
    lv_obj_set_size(subtitle, 574, 28);
    lv_label_set_long_mode(subtitle, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_pos(subtitle, 104, 64);
    lv_obj_align(label(item, LV_SYMBOL_RIGHT, GREEN), LV_ALIGN_RIGHT_MID, -24, 0);
}

static void interval_description(char *text, size_t size, unsigned minutes)
{
    if (minutes < 1 || minutes > minutes_per_day) {
        text[0] = 0;
        return;
    }
    calendar_interval_t range = calendar_interval_range(minutes);
    if (range.min_minutes == range.max_minutes) {
        snprintf(text, size, "每 %d 分钟", range.min_minutes);
    } else {
        snprintf(text, size, "随机 %d-%d 分钟", range.min_minutes, range.max_minutes);
    }
}

static void show_settings(lv_obj_t *root)
{
    button(root, 24, 18, 108, 48, LV_SYMBOL_LEFT " 返回", WHITE, back, NULL);
    lv_obj_align(label(root, "设置", INK), LV_ALIGN_TOP_MID, 0, 29);
    const char *ssid = station_view()->connected;
    setting_row(root, 112, LV_SYMBOL_WIFI, "Wi-Fi 设置", *ssid ? ssid : "未连接", enter_wifi);
    const calendar_schedule_t *s = &ui.schedule;
    char interval[40], summary[112];
    interval_description(interval, sizeof(interval), s->interval_minutes);
    snprintf(summary, sizeof(summary), "%02d:%02d-%02d:%02d    %02d:%02d-%s%02d:%02d    %s",
             s->morning_start / 60, s->morning_start % 60, s->morning_end / 60, s->morning_end % 60,
             s->evening_start / 60, s->evening_start % 60, s->evening_end < s->evening_start ? "次日 " : "",
             s->evening_end / 60, s->evening_end % 60, interval);
    setting_row(root, 248, LV_SYMBOL_LOOP, "时段与轮播", summary, enter_schedule);
    lv_obj_align(label(root, "日历在时段外自动息屏   轻触可唤醒 5 分钟", MUTED), LV_ALIGN_TOP_MID, 0, 406);
}

static void show_value(unsigned field)
{
    lv_obj_t *text = lv_obj_get_child(ui.values_ui[field], 0);
    int value = ui.values[field];
    if (field == INTERVAL) {
        lv_label_set_text_fmt(text, "%d", value);
        char interval[40];
        interval_description(interval, sizeof(interval), value);
        lv_label_set_text(ui.interval_range, interval);
    } else {
        lv_label_set_text_fmt(text, "%02d:%02d", value / 60, value % 60);
        lv_label_set_text(ui.next_day, ui.values[PM_END] < ui.values[PM_START] ? "次日" : "");
    }
}

static void wheel_changed(lv_event_t *event)
{
    int value = number_wheel_value(ui.minute_wheel);
    if (ui.selected != INTERVAL) {
        value += number_wheel_value(ui.hour_wheel) * 60;
    }
    ui.values[ui.selected] = value;
    lv_label_set_text(ui.hint, "");
    show_value(ui.selected);
}

static void edit_value(unsigned field)
{
    ui.selected = field;
    for (unsigned i = 0; i < FIELD_COUNT; ++i) {
        lv_obj_t *box = ui.values_ui[i];
        lv_obj_t *text = lv_obj_get_child(box, 0);
        lv_obj_set_style_bg_color(box, lv_color_hex(i == ui.selected ? GREEN : LIGHT), 0);
        lv_obj_set_style_text_color(text, lv_color_hex(i == ui.selected ? WHITE : INK), 0);
    }
    lv_label_set_text(ui.hint, "");
    const bool interval = field == INTERVAL;
    int value = ui.values[field];
    lv_obj_set_flag(ui.hour_wheel, LV_OBJ_FLAG_HIDDEN, interval);
    lv_obj_set_flag(ui.hour_caption, LV_OBJ_FLAG_HIDDEN, interval);
    lv_obj_set_flag(ui.colon, LV_OBJ_FLAG_HIDDEN, interval);
    lv_obj_align(ui.minute_caption, LV_ALIGN_TOP_MID, interval ? 228 : 286, 90);
    lv_obj_set_size(ui.minute_wheel, interval ? 280 : 116, 262);
    lv_obj_align(ui.minute_wheel, LV_ALIGN_CENTER, interval ? 0 : 58, 0);
    // Cancel both animations so an old gesture cannot change a newly selected field.
    number_wheel_set(ui.hour_wheel, 0, 23, interval ? 0 : value / 60, true);
    number_wheel_set(ui.minute_wheel, interval ? 1 : 0, interval ? minutes_per_day : 59,
                     interval ? value : value % 60, !interval);
}

static void select_value(lv_event_t *event)
{
    edit_value((uintptr_t)lv_event_get_user_data(event));
}

static void save_schedule(lv_event_t *event)
{
    calendar_schedule_t draft = {
        .morning_start = ui.values[AM_START], .morning_end = ui.values[AM_END],
        .evening_start = ui.values[PM_START], .evening_end = ui.values[PM_END],
        .interval_minutes = ui.values[INTERVAL],
    };
    if (!calendar_schedule_valid(&draft)) {
        edit_value(draft.morning_end <= draft.morning_start ? AM_END :
                   draft.evening_start < draft.morning_end ? PM_START : PM_END);
        show_error("早上须在晚上之前   时段不可重叠或为空");
    } else if (!ui.save(&draft)) {
        edit_value(ui.selected);
        show_error("保存失败   请重试");
    } else {
        ui.schedule = draft;
        navigate(SETTINGS_HOME);
    }
}

static void value_box(lv_obj_t *parent, unsigned field, int x)
{
    lv_obj_t *box = button(parent, x, 12, 116, 58, "", LIGHT, select_value, (void *)(uintptr_t)field);
    lv_obj_set_style_text_font(lv_obj_get_child(box, 0), &lv_font_montserrat_24, 0);
    ui.values_ui[field] = box;
}

static void show_schedule(lv_obj_t *root)
{
    button(root, 24, 18, 108, 48, LV_SYMBOL_LEFT " 取消", WHITE, back, NULL);
    lv_obj_align(label(root, "时段与轮播", INK), LV_ALIGN_TOP_MID, 0, 29);
    button(root, 662, 18, 114, 48, "保存", GREEN, save_schedule, NULL);
    lv_obj_set_pos(label(root, "开始", MUTED), 156, 90);
    lv_obj_set_pos(label(root, "结束", MUTED), 345, 90);
    for (int n = 0; n < 2; ++n) {
        lv_obj_t *row = block(root, 24, 126 + 90 * n, 440, 82, WHITE, 14);
        lv_obj_align(label(row, n ? "晚上" : "早上", INK), LV_ALIGN_LEFT_MID, 20, 0);
        value_box(row, n * 2, 96);
        value_box(row, n * 2 + 1, 284);
        if (n) {
            ui.next_day = label(row, "", GREEN);
            lv_obj_set_pos(ui.next_day, 227, 29);
        }
    }
    lv_obj_t *row = block(root, 24, 306, 440, 82, WHITE, 14);
    lv_obj_align(label(row, "基准间隔", INK), LV_ALIGN_LEFT_MID, 20, 0);
    value_box(row, INTERVAL, 189);
    lv_obj_align(label(row, "分钟", MUTED), LV_ALIGN_LEFT_MID, 327, 0);
    ui.interval_range = label(root, "", GREEN);
    lv_obj_set_pos(ui.interval_range, 28, 400);
    ui.hint = label(root, "", MUTED);
    lv_obj_set_pos(ui.hint, 28, 436);
    ui.hour_caption = label(root, "小时", MUTED);
    ui.minute_caption = label(root, "分钟", MUTED);
    lv_obj_align(ui.hour_caption, LV_ALIGN_TOP_MID, 170, 90);
    lv_obj_t *picker = block(root, 480, 126, 296, 262, WHITE, 14);
    lv_obj_set_style_text_color(picker, lv_color_hex(INK), 0);
    block(picker, 12, 108, 272, 46, LIGHT, 13);
    ui.colon = label(picker, ":", INK);
    lv_obj_center(ui.colon);
    ui.hour_wheel = number_wheel_create(picker);
    ui.minute_wheel = number_wheel_create(picker);
    lv_obj_set_size(ui.hour_wheel, 116, 262);
    lv_obj_align(ui.hour_wheel, LV_ALIGN_CENTER, -58, 0);
    lv_obj_add_event_cb(ui.hour_wheel, wheel_changed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(ui.minute_wheel, wheel_changed, LV_EVENT_VALUE_CHANGED, NULL);
    for (unsigned i = 0; i < FIELD_COUNT; ++i) {
        show_value(i);
    }
    edit_value(AM_START);
}

static void submit(lv_event_t *event)
{
    if (ui.rebuild) {
        return;
    }
    if (ui.page == NAME) {
        const char *name = lv_textarea_get_text(ui.field);
        if (!name[0] || strlen(name) > 32) {
            show_error("请输入网络名称");
            return;
        }
        strcpy(ui.network.ssid, name);
        navigate(PASSWORD);
        return;
    }
    const char *password = ui.page == OPEN_NETWORK ? "" : lv_textarea_get_text(ui.field);
    if (ui.network.saved && !password[0]) {
        password = NULL;
    } else if (ui.page != OPEN_NETWORK && strlen(password) < 8) {
        show_error("密码至少需要 8 个字符");
        return;
    }
    if (!station_join(ui.network.ssid, password)) {
        show_error("请检查网络名称和密码后重试");
        return;
    }
    ui.failed = false;
    navigate(WAIT);
}

#define NUMBERS "1","2","3","4","5","6","7","8","9","0","\n",
#define FOOTER(key) key, "-", "_", "@", " ", LV_SYMBOL_LEFT, LV_SYMBOL_RIGHT, LV_SYMBOL_OK, ""
static const char *const lower[] = {
    NUMBERS
    "q","w","e","r","t","y","u","i","o","p","\n",
    "a","s","d","f","g","h","j","k","l",":","\n",
    "ABC","z","x","c","v","b","n","m",".",LV_SYMBOL_BACKSPACE,"\n",
    FOOTER("1#")
};
static const char *const upper[] = {
    NUMBERS
    "Q","W","E","R","T","Y","U","I","O","P","\n",
    "A","S","D","F","G","H","J","K","L",":","\n",
    "abc","Z","X","C","V","B","N","M",".",LV_SYMBOL_BACKSPACE,"\n",
    FOOTER("1#")
};
static const char *const symbols[] = {
    NUMBERS
    "!","@","#","$","%","^","&","*","(",")","\n",
    "[","]","{","}","<",">","+","=","\\","/","\n",
    "~","|","\x60",";",":","\"","'",",","?",LV_SYMBOL_BACKSPACE,"\n",
    FOOTER("abc")
};
#undef FOOTER
#undef NUMBERS

static void keyboard(lv_obj_t *root)
{
    static lv_buttonmatrix_ctrl_t controls[48];
    for (unsigned i = 0; i < 48; ++i) {
        controls[i] = LV_BUTTONMATRIX_CTRL_NO_REPEAT | LV_BUTTONMATRIX_CTRL_CLICK_TRIG | 2;
    }
    controls[30] = controls[40] = LV_KEYBOARD_CTRL_BUTTON_FLAGS | 3;
    controls[39] = LV_BUTTONMATRIX_CTRL_CHECKED | 3;
    controls[44] = LV_BUTTONMATRIX_CTRL_NO_REPEAT | LV_BUTTONMATRIX_CTRL_CLICK_TRIG | 6;
    controls[47] = LV_KEYBOARD_CTRL_BUTTON_FLAGS | 3;
    lv_obj_t *kb = lv_keyboard_create(root);
    lv_obj_set_size(kb, WIDTH, 300);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_map(kb, LV_KEYBOARD_MODE_TEXT_LOWER, lower, controls);
    lv_keyboard_set_map(kb, LV_KEYBOARD_MODE_TEXT_UPPER, upper, controls);
    lv_keyboard_set_map(kb, LV_KEYBOARD_MODE_SPECIAL, symbols, controls);
    lv_keyboard_set_textarea(kb, ui.field);
    lv_obj_add_event_cb(kb, submit, LV_EVENT_READY, NULL);
    lv_obj_set_style_pad_all(kb, 9, 0);
    lv_obj_set_style_pad_gap(kb, 6, 0);
    lv_obj_set_style_border_width(kb, 0, 0);
    lv_obj_set_style_bg_color(kb, lv_color_hex(EDGE), 0);
    lv_obj_set_style_text_font(kb, &lv_font_montserrat_24, LV_PART_ITEMS);
    lv_obj_set_style_radius(kb, 8, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(kb, 0, LV_PART_ITEMS);
    lv_obj_set_style_text_color(kb, lv_color_hex(INK), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(kb, lv_color_hex(WHITE), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(kb, lv_color_hex(GREEN), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(kb, lv_color_hex(WHITE), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(kb, lv_color_hex(MUTED), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_text_color(kb, lv_color_hex(WHITE), LV_PART_ITEMS | LV_STATE_PRESSED);
}

static void show_form(lv_obj_t *root)
{
    bool ssid = ui.page == NAME;
    bool open_network = ui.page == OPEN_NETWORK;
    button(root, 24, 16, 110, 48, LV_SYMBOL_LEFT " 返回", WHITE, back, NULL);
    lv_obj_t *title = label(root, ssid ? "手动输入网络名称" : ui.network.ssid, INK);
    lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(title, 450, 30);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 27);
    const char *hint = ssid ? "请输入网络名称" : open_network ? "开放网络无需密码  请确认可以信任此网络" :
                       ui.network.saved ? "留空使用已保存的密码  输入新密码可更新" : "请输入 Wi-Fi 密码";
    ui.hint = label(root, hint, MUTED);
    lv_obj_set_pos(ui.hint, 26, 138);
    if (ui.failed) {
        show_error("连接失败  请检查网络和密码后重试");
    }
    button(root, 592, 78, 184, 54, ssid ? "下一步" : "连接并保存", GREEN, submit, NULL);
    if (open_network) {
        lv_obj_set_pos(label(root, "此网络没有加密", INK), 26, 91);
        return;
    }
    ui.field = lv_textarea_create(root);
    lv_textarea_set_one_line(ui.field, true);
    lv_textarea_set_max_length(ui.field, ssid ? 32 : 64);
    lv_obj_set_pos(ui.field, 24, 78);
    lv_obj_set_size(ui.field, 550, 54);
    lv_textarea_set_placeholder_text(ui.field, ssid ? "网络名称" : "Wi-Fi 密码");
    lv_obj_set_style_border_color(ui.field, lv_color_hex(GREEN), 0);
    lv_obj_set_style_border_color(ui.field, lv_color_hex(GREEN), LV_STATE_FOCUSED);
    lv_obj_set_style_outline_width(ui.field, 0, LV_STATE_FOCUSED);
    lv_obj_set_style_pad_all(ui.field, 12, 0);
    lv_obj_set_style_text_color(ui.field, lv_color_hex(INK), 0);
    keyboard(root);
}

static void rebuild(void)
{
    lv_obj_t *root = lv_display_get_screen_active(ui.display);
    lv_obj_clean(root);
    ui.rebuild = false;
    ui.revision = station_view()->revision;
    switch (ui.page) {
    case SETTINGS_HOME:
        show_settings(root);
        break;
    case SCHEDULE:
        show_schedule(root);
        break;
    case LIST:
        show_list(root);
        break;
    case NAME:
    case PASSWORD:
    case OPEN_NETWORK:
        show_form(root);
        break;
    case WAIT:
    case SUCCESS:
        lv_obj_align(label(root, ui.page == WAIT ? LV_SYMBOL_WIFI " 正在连接..." : LV_SYMBOL_OK " 已连接", GREEN),
                     LV_ALIGN_CENTER, 0, -70);
        lv_obj_align(label(root, ui.network.ssid, INK), LV_ALIGN_CENTER, 0, -12);
        button(root, 300, 300, 200, 56, ui.page == WAIT ? "取消" : "完成", GREEN, back, NULL);
        break;
    case CLOSED:
        break;
    }
    lv_refr_now(ui.display);
}

bool wifi_ui_active(void)
{
    return active;
}

const uint16_t *wifi_ui_pixels(void)
{
    return ui.pixels;
}

void settings_ui_open(const uint8_t *glyphs, uint32_t now_ms,
                      const calendar_schedule_t *schedule, schedule_save_fn save)
{
    if (active) {
        return;
    }
    ui.pixels = malloc(WIDTH * HEIGHT * sizeof(*ui.pixels));
    if (!ui.pixels) {
        return;
    }
    if (!lv_is_initialized()) {
        lv_init();
        lv_tick_set_cb(clock_ms);
    }
    ticks = ui.activity = now_ms;
    cjk = (lv_font_t){.get_glyph_dsc = glyph_info, .get_glyph_bitmap = glyph_pixels,
                      .line_height = 24, .base_line = 5, .dsc = glyphs};
    font = lv_font_montserrat_20;
    font.fallback = &cjk;
    ui.display = lv_display_create(WIDTH, HEIGHT);
    lv_display_set_color_format(ui.display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(ui.display, ui.pixels, NULL, WIDTH * HEIGHT * 2, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(ui.display, flushed);
    lv_obj_t *root = lv_display_get_screen_active(ui.display);
    lv_obj_set_style_bg_color(root, lv_color_hex(PAPER), 0);
    lv_obj_set_style_text_font(root, &font, 0);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    ui.pointer = lv_indev_create();
    lv_indev_set_type(ui.pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(ui.pointer, ui.display);
    lv_indev_set_mode(ui.pointer, LV_INDEV_MODE_EVENT);
    lv_indev_set_read_cb(ui.pointer, read_pointer);
    active = true;
    if (schedule && save) {
        ui.schedule = *schedule;
        ui.save = save;
        navigate(SETTINGS_HOME);
    } else {
        station_scan();
        navigate(LIST);
    }
}

void wifi_ui_open(const uint8_t *glyphs, uint32_t now_ms)
{
    settings_ui_open(glyphs, now_ms, NULL, NULL);
}

void wifi_ui_close(void)
{
    if (!active) {
        return;
    }
    station_cancel();
    lv_indev_delete(ui.pointer);
    lv_display_delete(ui.display);
    free(ui.pixels);
    memset(&ui, 0, sizeof(ui));
    active = false;
}

void wifi_ui_touch(bool down, int x, int y)
{
    if (down) {
        ui.activity = ticks;
        ui.input.point = (lv_point_t){x, y};
    }
    ui.input.state = down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    lv_indev_read(ui.pointer);
}

bool wifi_ui_refresh(uint32_t now_ms)
{
    if (!active) {
        return false;
    }
    ticks = now_ms;
    const station_view_t *station = station_view();
    if (ui.page == WAIT) {
        if (station->result == JOIN_SUCCESS) {
            ui.success_at = ticks;
            navigate(SUCCESS);
        } else if (station->result == JOIN_FAILED || station->result == JOIN_SAVE_FAILED) {
            ui.failed = true;
            navigate(ui.network.open ? OPEN_NETWORK : PASSWORD);
        }
    }
    if (ui.page == CLOSED || (ui.page == SUCCESS && ticks - ui.success_at >= 1800) ||
        ticks - ui.activity >= 300000) {
        wifi_ui_close();
        return true;
    }
    if (ui.rebuild || ((ui.page == LIST || ui.page == SETTINGS_HOME) && station->revision != ui.revision)) {
        rebuild();
    }
    lv_timer_handler();
    bool dirty = ui.dirty;
    ui.dirty = false;
    return dirty;
}
