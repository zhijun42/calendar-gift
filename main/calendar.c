#include <inttypes.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "calendar_assets.h"
#include "photo_server.h"
#include "somewhere_map.h"
#include "wifi_station.h"
#include "wifi_ui.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "jpeg_decoder.h"
#include "nvs.h"
#include "nvs_flash.h"

enum {
    frame_bytes = screen_width * screen_height * sizeof(uint16_t),
    tracks_capacity_bytes = 392 * 640 * sizeof(uint16_t),
    expander_sd_idle = 1 << 4,
    expander_lcd_reset = 1 << 3,
    expander_lcd_backlight = 1 << 2,
    expander_touch_reset = 1 << 1,
    expander_lcd_power = 1 << 6,
    touch_irq_pin = GPIO_NUM_4,
    seconds_per_day = 86400,
    morning_hour = 6,
    evening_hour = 18,
    date_right = 764,
    date_baseline = 94,
    date_spacing = 8,
    menu_area_height = screen_height / 5,
    tap_max_duration_us = 500000,
    tap_slop = 15,
};

typedef struct {
    int start_x;
    int start_y;
    int scroll_start_y;
    bool down;
    bool along_tracks;
    bool scrolling;
    bool moved;
    int64_t started_us;
} touch_gesture_t;

typedef struct {
    char command[256];
    size_t length;
    bool overflow;
} serial_input_t;

static const char *tag = "desk_calendar";
static const uint8_t *artwork;
static bool photo_pinned;
static int64_t menu_deadline;

static esp_lcd_panel_handle_t panel;
static esp_lcd_touch_handle_t touch;
static i2c_master_dev_handle_t expander_output;
static SemaphoreHandle_t vertical_sync;
static uint16_t *frame_buffers[2];
static uint16_t *plate_pixels;
static uint16_t *track_pixels;
static unsigned next_frame = 1;
static const album_asset_t *album_layout;
static nvs_handle_t settings;
static bool have_settings;

typedef enum {
    PAGE_FILM,
    PAGE_ALBUM,
    PAGE_SOMEWHERE,
} calendar_page_t;

static calendar_page_t calendar_page = PAGE_FILM;
static unsigned palette;
static int browse_slots;
static int scroll_y;
static int64_t observed_slot;
static lineup_entry_t active_pair;
static unsigned displayed_frames;

static bool on_vertical_sync(esp_lcd_panel_handle_t handle, const esp_lcd_rgb_panel_event_data_t *event, void *context)
{
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(context, &wake);
    return wake == pdTRUE;
}

static i2c_master_dev_handle_t attach_i2c_device(i2c_master_bus_handle_t bus, uint8_t address)
{
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = 400000,
    };
    i2c_master_dev_handle_t device;
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &config, &device));
    return device;
}

static esp_err_t prepare_board(void)
{
    const i2c_master_bus_config_t config = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = GPIO_NUM_8,
        .scl_io_num = GPIO_NUM_9,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    ESP_ERROR_CHECK(i2c_new_master_bus(&config, &bus));
    i2c_master_dev_handle_t expander_mode = attach_i2c_device(bus, 0x24);
    expander_output = attach_i2c_device(bus, 0x38);
    const uint8_t output_mode = 1;
    const esp_err_t model_probe = i2c_master_transmit(expander_mode, &output_mode, 1, 50);
    if (model_probe != ESP_OK) {
        ESP_LOGE(tag, "LCD7 expander did not respond on GPIO8/9: %s", esp_err_to_name(model_probe));
        return model_probe;
    }
    ESP_ERROR_CHECK(gpio_set_direction(touch_irq_pin, GPIO_MODE_OUTPUT));
    ESP_ERROR_CHECK(gpio_set_level(touch_irq_pin, 0));
    uint8_t lines = expander_sd_idle | expander_lcd_power;
    ESP_ERROR_CHECK(i2c_master_transmit(expander_output, &lines, 1, 50));
    vTaskDelay(pdMS_TO_TICKS(100));
    // USB and CAN share the S3 data pins. Keep the expander's USB_SEL output low.
    lines |= expander_lcd_reset | expander_touch_reset;
    ESP_ERROR_CHECK(i2c_master_transmit(expander_output, &lines, 1, 50));
    vTaskDelay(pdMS_TO_TICKS(200));
    ESP_ERROR_CHECK(gpio_reset_pin(touch_irq_pin));

    esp_lcd_panel_io_i2c_config_t touch_io_config = ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
    touch_io_config.scl_speed_hz = 400000;
    touch_io_config.dev_addr = 0x5D;
    if (i2c_master_probe(bus, touch_io_config.dev_addr, 50) != ESP_OK) {
        touch_io_config.dev_addr = 0x14;
    }
    esp_err_t found = i2c_master_probe(bus, touch_io_config.dev_addr, 50);
    if (found != ESP_OK) {
        ESP_LOGE(tag, "GT911 probe failed: %s", esp_err_to_name(found));
        return ESP_OK;
    }
    esp_lcd_panel_io_handle_t touch_io;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(bus, &touch_io_config, &touch_io));
    const esp_lcd_touch_config_t touch_config = {
        .x_max = screen_width,
        .y_max = screen_height,
        .rst_gpio_num = -1,
        .int_gpio_num = -1,
    };
    ESP_ERROR_CHECK(esp_lcd_touch_new_i2c_gt911(touch_io, &touch_config, &touch));
    ESP_LOGI(tag, "GT911 ready at 0x%02x", touch_io_config.dev_addr);
    return ESP_OK;
}

static void initialize_display(void)
{
    const esp_lcd_rgb_panel_config_t config = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .timings = {
            .pclk_hz = 16000000,
            .h_res = screen_width,
            .v_res = screen_height,
            .hsync_pulse_width = 4,
            .hsync_back_porch = 8,
            .hsync_front_porch = 8,
            .vsync_pulse_width = 4,
            .vsync_back_porch = 8,
            .vsync_front_porch = 8,
            .flags.pclk_active_neg = true,
        },
        .data_width = 16,
        .bits_per_pixel = 16,
        .num_fbs = 2,
        .bounce_buffer_size_px = screen_width * 10,
        .hsync_gpio_num = GPIO_NUM_46,
        .vsync_gpio_num = GPIO_NUM_3,
        .de_gpio_num = GPIO_NUM_5,
        .pclk_gpio_num = GPIO_NUM_7,
        .disp_gpio_num = -1,
        .data_gpio_nums = {14, 38, 18, 17, 10, 39, 0, 45, 48, 47, 21, 1, 2, 42, 41, 40},
        .flags.fb_in_psram = true,
    };
    vertical_sync = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(vertical_sync ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_lcd_new_rgb_panel(&config, &panel));
    const esp_lcd_rgb_panel_event_callbacks_t callbacks = {.on_vsync = on_vertical_sync};
    ESP_ERROR_CHECK(esp_lcd_rgb_panel_register_event_callbacks(panel, &callbacks, vertical_sync));
    ESP_ERROR_CHECK(esp_lcd_rgb_panel_get_frame_buffer(panel, 2, (void **)&frame_buffers[0], (void **)&frame_buffers[1]));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    plate_pixels = heap_caps_malloc(frame_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    track_pixels = heap_caps_malloc(tracks_capacity_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_ERROR_CHECK(plate_pixels && track_pixels ? ESP_OK : ESP_ERR_NO_MEM);
}

static void map_artwork(void)
{
    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "artwork");
    ESP_ERROR_CHECK(part && part->size >= ARTWORK_BYTES ? ESP_OK : ESP_ERR_INVALID_SIZE);
    esp_partition_mmap_handle_t mapping;
    const void *start;
    ESP_ERROR_CHECK(esp_partition_mmap(part, 0, ARTWORK_BYTES, ESP_PARTITION_MMAP_DATA, &start, &mapping));
    artwork = start;
}

static void decode_image(image_asset_t image, uint16_t *pixels, size_t capacity)
{
    ESP_ERROR_CHECK(image.offset + image.bytes <= ARTWORK_BYTES ? ESP_OK : ESP_ERR_INVALID_SIZE);
    esp_jpeg_image_cfg_t config = {
        .indata = (uint8_t *)(artwork + image.offset),
        .indata_size = image.bytes,
        .outbuf = (uint8_t *)pixels,
        .outbuf_size = capacity,
        .out_format = JPEG_IMAGE_FORMAT_RGB565,
        .out_scale = JPEG_IMAGE_SCALE_0,
    };
    esp_jpeg_image_output_t output;
    ESP_ERROR_CHECK(esp_jpeg_decode(&config, &output));
    ESP_ERROR_CHECK(output.width == image.width && output.height == image.height ? ESP_OK : ESP_ERR_INVALID_SIZE);
}

static int64_t current_calendar_slot(void)
{
    const int64_t local_seconds = (int64_t)time(NULL) + CALENDAR_UTC_OFFSET_SECONDS;
    const int64_t seconds_since_morning = local_seconds - morning_hour * 3600;
    const bool is_evening = seconds_since_morning % seconds_per_day >= (evening_hour - morning_hour) * 3600;
    return (seconds_since_morning / seconds_per_day) * 2 + is_evening;
}

static void save_setting(const char *key, int64_t value)
{
    if (!have_settings) {
        return;
    }
    esp_err_t result = nvs_set_i64(settings, key, value);
    if (result == ESP_OK) {
        result = nvs_commit(settings);
    }
    if (result != ESP_OK) {
        ESP_LOGW(tag, "Could not save %s: %s", key, esp_err_to_name(result));
    }
}

static void set_calendar_time(int64_t epoch)
{
    struct timeval next_time = {.tv_sec = (time_t)epoch};
    if (settimeofday(&next_time, NULL) != 0) {
        ESP_LOGE(tag, "Could not set calendar time");
    }
}

static void initialize_calendar(void)
{
    int64_t epoch = CALENDAR_BUILD_EPOCH;
    esp_err_t storage = nvs_flash_init();
    if (storage == ESP_OK) {
        storage = nvs_open("lcd7calendar", NVS_READWRITE, &settings);
    }
    have_settings = storage == ESP_OK;
    if (have_settings) {
        int64_t stored_value;
        if (nvs_get_i64(settings, "epoch", &stored_value) == ESP_OK && stored_value > epoch) {
            epoch = stored_value;
        }
        if (nvs_get_i64(settings, "palette", &stored_value) == ESP_OK &&
            stored_value >= 0 && stored_value < calendar_palette_count) {
            palette = (unsigned)stored_value;
        }
    } else {
        ESP_LOGW(tag, "Offline settings unavailable: %s", esp_err_to_name(storage));
    }
    if (time(NULL) < epoch) {
        set_calendar_time(epoch);
    }
    observed_slot = current_calendar_slot();
}

static unsigned cycle_index(int64_t offset, int count)
{
    const int position = offset % count;
    return position < 0 ? position + count : position;
}

static int64_t lineup_start_day(void)
{
    return (CALENDAR_BUILD_EPOCH + CALENDAR_UTC_OFFSET_SECONDS) / seconds_per_day;
}

#if SOMEWHERE_DAY_COUNT
static unsigned somewhere_index(int64_t slot)
{
    // A location spans two slots, independently of the film/album cycle.
    return cycle_index(slot / 2 - lineup_start_day(), SOMEWHERE_DAY_COUNT);
}
#endif

static uint16_t blend_date_ink(uint16_t pixel, uint16_t ink, unsigned opacity)
{
    const unsigned inverse = 255 - opacity;
    const unsigned red = ((pixel >> 11) * inverse + (ink >> 11) * opacity + 127) / 255;
    const unsigned green = (((pixel >> 5) & 63) * inverse + ((ink >> 5) & 63) * opacity + 127) / 255;
    const unsigned blue = ((pixel & 31) * inverse + (ink & 31) * opacity + 127) / 255;
    return (red << 11) | (green << 5) | blue;
}

static void draw_date_mask(image_asset_t glyph, unsigned x, unsigned y, uint16_t ink, unsigned strength)
{
    const uint8_t *mask = artwork + glyph.offset;
    ESP_ERROR_CHECK(x + glyph.width <= screen_width && y + glyph.height <= screen_height ? ESP_OK : ESP_ERR_INVALID_SIZE);
    for (unsigned row = 0; row < glyph.height; ++row) {
        uint16_t *line = plate_pixels + (y + row) * screen_width + x;
        for (unsigned column = 0; column < glyph.width; ++column) {
            const uint8_t opacity = *mask++;
            if (opacity) {
                line[column] = blend_date_ink(line[column], ink, opacity * strength / 255);
            }
        }
    }
}

static void draw_date_glyph(image_asset_t glyph, unsigned x, unsigned baseline)
{
    const unsigned y = baseline - glyph.height;
    draw_date_mask(glyph, x + 1, y + 2, 0x1081, 170);
    draw_date_mask(glyph, x, y, 0xffde, 255);
}

static void draw_calendar_date(int64_t day)
{
    const time_t date_in_timezone = day * seconds_per_day;
    struct tm date;
    gmtime_r(&date_in_timezone, &date);
    const image_asset_t day_digits = calendar_date_digits[date.tm_mday - 1];
    const image_asset_t month = calendar_date_months[date.tm_mon];
    const unsigned month_x = date_right - month.width;
    draw_date_glyph(day_digits, month_x - date_spacing - day_digits.width, date_baseline);
    draw_date_glyph(month, month_x, date_baseline);
}

static void open_wifi_settings(void)
{
    menu_deadline = 0;
    wifi_ui_open(artwork + WIFI_GLYPH_OFFSET, esp_timer_get_time() / 1000);
    ESP_LOGI(tag, "Wi-Fi settings %s", wifi_ui_active() ? "open" : "unavailable");
}

static void draw_controls(uint16_t *frame)
{
    if (menu_deadline) {
        image_asset_t menu = photo_pinned ? ui_photo : (have_settings && photo_saved(settings) ? ui_calendar : ui_empty);
        decode_image(menu, frame + screen_width * (screen_height - menu.height),
                     menu.height * screen_width * sizeof(*frame));
    }
}

static void present_frame(void)
{
    uint16_t *frame = frame_buffers[next_frame];
    const uint16_t *wifi = wifi_ui_pixels();
    memcpy(frame, wifi ? wifi : plate_pixels, frame_bytes);
    if (!wifi && album_layout) {
        const unsigned width = album_layout->tracks.width;
        for (unsigned y = 0; y < album_layout->view_height; ++y) {
            uint16_t *target = frame + (album_layout->y + y) * screen_width + album_layout->x;
            memcpy(target, track_pixels + (scroll_y + y) * width, width * sizeof(uint16_t));
        }
    }
    draw_controls(frame);
    xSemaphoreTake(vertical_sync, 0);
    ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(panel, 0, 0, screen_width, screen_height, frame));
    if (xSemaphoreTake(vertical_sync, pdMS_TO_TICKS(80)) != pdTRUE) {
        ESP_LOGW(tag, "Screen refresh timed out");
    }
    next_frame ^= 1;
    ++displayed_frames;
}

static void log_screen(void)
{
    if (photo_pinned) {
        ESP_LOGI(tag, "screen=photo frames=%u", displayed_frames);
        return;
    }
    const int64_t slot = observed_slot + browse_slots;
    static const char *const names[] = {[PAGE_FILM] = "film", [PAGE_ALBUM] = "album", [PAGE_SOMEWHERE] = "somewhere"};
    unsigned card = calendar_page == PAGE_ALBUM ? active_pair.album : active_pair.film;
#if SOMEWHERE_DAY_COUNT
    if (calendar_page == PAGE_SOMEWHERE) {
        card = somewhere_index(slot);
    }
#endif
    ESP_LOGI(tag, "screen=%s card=%u palette=%u day=%" PRId64 " scroll=%d frames=%u touch=%s period=%s film=%u album=%u",
             names[calendar_page], card,
             palette, slot / 2, scroll_y, displayed_frames, touch ? "ready" : "absent",
             slot % 2 ? "evening" : "morning", active_pair.film, active_pair.album);
}

static esp_err_t pin_photo(uint8_t *jpeg, size_t size)
{
    if (wifi_ui_active()) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t result = photo_replace(settings, jpeg, size, plate_pixels);
    if (result == ESP_OK) {
        menu_deadline = 0;
        photo_pinned = true;
        album_layout = NULL;
        present_frame();
        log_screen();
    }
    return result;
}

static void open_calendar_card(void)
{
    if (photo_pinned) {
        return;
    }
    const int64_t slot = observed_slot + browse_slots;
    active_pair = calendar_lineup[cycle_index(slot - lineup_start_day() * 2, calendar_lineup_count)];
    scroll_y = 0;
    album_layout = NULL;
    switch (calendar_page) {
    case PAGE_ALBUM:
        album_layout = &calendar_albums[active_pair.album * calendar_palette_count + palette];
        decode_image(album_layout->plate, plate_pixels, frame_bytes);
        decode_image(album_layout->tracks, track_pixels, tracks_capacity_bytes);
        break;
    case PAGE_FILM:
        decode_image(calendar_films[active_pair.film], plate_pixels, frame_bytes);
        draw_calendar_date(slot / 2);
        break;
    case PAGE_SOMEWHERE: {
#if SOMEWHERE_DAY_COUNT
        const unsigned index = somewhere_index(slot);
        const somewhere_day_t *day = &somewhere_days[index];
        decode_image(slot % 2 ? day->evening : day->morning, plate_pixels, frame_bytes);
        draw_calendar_date(slot / 2);
        if (day->place) {
            const int inset = SOMEWHERE_MAP_SIDE + SOMEWHERE_MAP_MARGIN;
            const esp_err_t result = somewhere_map_draw_qr(*day->place, plate_pixels, screen_width, screen_height,
                                                          screen_width - inset, screen_height - inset, SOMEWHERE_MAP_SIDE);
            if (result != ESP_OK) {
                ESP_LOGW(tag, "Somewhere QR unavailable for pair %u: %s", index, esp_err_to_name(result));
            }
        }
#endif
        break;
    }
    }
    present_frame();
    log_screen();
}

static void switch_display(bool photo)
{
    menu_deadline = 0;
    if (!have_settings || photo == photo_pinned) {
        present_frame();
        return;
    }
    if (photo) {
        photo_pinned = photo_restore(settings, plate_pixels);
        if (!photo_pinned) {
            open_calendar_card();
            return;
        }
        album_layout = NULL;
        present_frame();
        log_screen();
    } else if (photo_unpin(settings) == ESP_OK) {
        photo_pinned = false;
        browse_slots = 0;
        open_calendar_card();
    } else {
        present_frame();
    }
}

static void show_menu(void)
{
    menu_deadline = esp_timer_get_time() + 6000000;
    present_frame();
}

static void browse_slot(int difference)
{
    if (browse_slots + difference >= -7300 && browse_slots + difference <= 7300) {
        browse_slots += difference;
        open_calendar_card();
    }
}

static void change_page(calendar_page_t page)
{
    if (calendar_page != page) {
        calendar_page = page;
        open_calendar_card();
    }
}

static void cycle_palette(void)
{
    if (calendar_page == PAGE_ALBUM) {
        palette = (palette + 1) % calendar_palette_count;
        save_setting("palette", palette);
        open_calendar_card();
    }
}

static void scroll_tracks(int target)
{
    if (!album_layout) {
        return;
    }
    const int max_scroll = album_layout->tracks.height - album_layout->view_height;
    const int clamped = target < 0 ? 0 : target > max_scroll ? max_scroll : target;
    if (clamped != scroll_y) {
        scroll_y = clamped;
        present_frame();
    }
}

static bool contains_point(touch_region_t region, int x, int y)
{
    return x >= region.left && x < region.right && y >= region.top && y < region.bottom;
}

static void tap_calendar(int x, int y)
{
    if (menu_deadline) {
        menu_deadline = 0;
        if (contains_point(ui_wifi_region, x, y)) {
            open_wifi_settings();
        } else if (contains_point(ui_photo_region, x, y)) {
            switch_display(true);
        } else if (contains_point(ui_calendar_region, x, y)) {
            switch_display(false);
        } else {
            present_frame();
        }
    } else if (y < menu_area_height) {
        show_menu();
    } else if (photo_pinned) {
        return;
    } else if (calendar_page == PAGE_FILM) {
        change_page(PAGE_ALBUM);
    } else if (calendar_page == PAGE_SOMEWHERE || contains_point(album_cover, x, y) || contains_point(film_button, x, y)) {
        change_page(PAGE_FILM);
#if SOMEWHERE_DAY_COUNT
    } else if (contains_point(somewhere_button, x, y)) {
        change_page(PAGE_SOMEWHERE);
#endif
    } else if (contains_point(palette_button, x, y)) {
        cycle_palette();
    }
}

static void poll_touch(void)
{
    static touch_gesture_t gesture;
    static int last_x;
    static int last_y;
    static int64_t touch_error_at_ms;
    if (!touch) {
        return;
    }
    esp_err_t result = esp_lcd_touch_read_data(touch);
    if (result != ESP_OK) {
        const int64_t now_ms = esp_timer_get_time() / 1000;
        if (now_ms - touch_error_at_ms >= 5000) {
            ESP_LOGW(tag, "Touch read failed: %s", esp_err_to_name(result));
            touch_error_at_ms = now_ms;
        }
        return;
    }
    esp_lcd_touch_point_data_t point;
    uint8_t count = 0;
    result = esp_lcd_touch_get_data(touch, &point, &count, 1);
    if (result != ESP_OK) {
        return;
    }
    if (wifi_ui_active()) {
        gesture.down = false;
        wifi_ui_touch(count != 0, count ? point.x : 0, count ? point.y : 0);
        return;
    }
    if (count) {
        last_x = point.x;
        last_y = point.y;
        if (!gesture.down) {
            gesture = (touch_gesture_t){
                .start_x = last_x,
                .start_y = last_y,
                .scroll_start_y = scroll_y,
                .down = true,
                .started_us = esp_timer_get_time(),
                .along_tracks = !menu_deadline && album_layout && last_x >= album_layout->x - 10 &&
                               last_y >= album_layout->y && last_y < album_layout->y + album_layout->view_height,
            };
        }
        const int dy = last_y - gesture.start_y;
        const int dx = last_x - gesture.start_x;
        if (abs(dx) >= tap_slop || abs(dy) >= tap_slop) {
            gesture.moved = true;
        }
        if (gesture.along_tracks && (gesture.scrolling || (abs(dy) >= 5 && abs(dy) > abs(dx)))) {
            gesture.scrolling = true;
            scroll_tracks(gesture.scroll_start_y - dy);
        }
        return;
    }
    if (gesture.down) {
        gesture.down = false;
        if (gesture.scrolling) {
            return;
        }
        const int dx = last_x - gesture.start_x;
        const int dy = last_y - gesture.start_y;
        if (!photo_pinned && !menu_deadline && abs(dx) > 85 && abs(dx) > abs(dy)) {
            browse_slot(dx < 0 ? 1 : -1);
        } else if (!gesture.moved && esp_timer_get_time() - gesture.started_us < tap_max_duration_us) {
            tap_calendar(gesture.start_x, gesture.start_y);
        }
    }
}

static void handle_serial_command(char *command)
{
    if (strcmp(command, "status") == 0) {
        log_screen();
    } else if (strncmp(command, "wifi ", 5) == 0 && have_settings) {
        esp_err_t result = station_usb_setup(command + 5);
        if (result != ESP_OK) {
            ESP_LOGE(tag, "Wi-Fi setup failed: %s", esp_err_to_name(result));
        }
    } else if (strcmp(command, "cancel") == 0) {
        wifi_ui_close();
        present_frame();
    } else if (strcmp(command, "setup") == 0) {
        open_wifi_settings();
    } else if (strcmp(command, "menu") == 0) {
        show_menu();
    } else if (strcmp(command, "calendar") == 0 || strcmp(command, "photo") == 0) {
        switch_display(strcmp(command, "photo") == 0);
    } else if (photo_pinned && strncmp(command, "time ", 5) != 0) {
        log_screen();
    } else if (strcmp(command, "film") == 0) {
        change_page(PAGE_FILM);
    } else if (strcmp(command, "album") == 0) {
        change_page(PAGE_ALBUM);
#if SOMEWHERE_DAY_COUNT
    } else if (strcmp(command, "somewhere") == 0) {
        change_page(PAGE_SOMEWHERE);
#endif
    } else if (strcmp(command, "next") == 0) {
        browse_slot(1);
    } else if (strcmp(command, "previous") == 0) {
        browse_slot(-1);
    } else if (strcmp(command, "palette") == 0) {
        cycle_palette();
    } else if (strncmp(command, "time ", 5) == 0) {
        char *end;
        const int64_t epoch = strtoll(command + 5, &end, 10);
        if (*end == '\0' && epoch >= INT64_C(1577836800) && epoch < INT64_C(4102444800)) {
            set_calendar_time(epoch);
            save_setting("epoch", epoch);
            observed_slot = current_calendar_slot();
            browse_slots = 0;
            open_calendar_card();
        }
    }
}

static void dispatch_serial_bytes(serial_input_t *input, const uint8_t *data, int bytes)
{
    for (int index = 0; index < bytes; ++index) {
        if (data[index] == '\r' || data[index] == '\n') {
            if (input->length && !input->overflow) {
                input->command[input->length] = '\0';
                handle_serial_command(input->command);
                memset(input->command, 0, input->length);
            }
            input->length = 0;
            input->overflow = false;
        } else if (input->length < sizeof(input->command) - 1) {
            input->command[input->length++] = data[index];
        } else {
            input->overflow = true;
        }
    }
}

static void poll_serial(void)
{
    static serial_input_t usb_input;
    static serial_input_t uart_input;
    uint8_t data[256];
    int bytes = usb_serial_jtag_read_bytes(data, sizeof(data), 0);
    dispatch_serial_bytes(&usb_input, data, bytes);
    bytes = uart_read_bytes(UART_NUM_0, data, sizeof(data), 0);
    dispatch_serial_bytes(&uart_input, data, bytes);
}

void app_main(void)
{
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 256, 0, 0, NULL, 0));
    uart_vfs_dev_use_driver(UART_NUM_0);
    usb_serial_jtag_driver_config_t console = {.tx_buffer_size = 512, .rx_buffer_size = 128};
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&console));
    usb_serial_jtag_vfs_use_driver();
    if (prepare_board() != ESP_OK) {
        return;
    }
    initialize_calendar();
    map_artwork();
    initialize_display();
    photo_pinned = have_settings && photo_is_pinned(settings) && photo_restore(settings, plate_pixels);
    if (photo_pinned) {
        present_frame();
        log_screen();
    } else {
        open_calendar_card();
    }
    const uint8_t lines = expander_sd_idle | expander_lcd_power | expander_lcd_reset |
                          expander_touch_reset | expander_lcd_backlight;
    ESP_ERROR_CHECK(i2c_master_transmit(expander_output, &lines, 1, 50));
    ESP_LOGI(tag, "LCD7 calendar ready, %ux%u", screen_width, screen_height);
    if (have_settings) {
        esp_err_t err = station_start(settings);
        if (err == ESP_OK) {
            ESP_ERROR_CHECK_WITHOUT_ABORT(photo_server_start());
            if (!station_view()->configured) {
                open_wifi_settings();
            }
        } else {
            ESP_LOGE(tag, "Wi-Fi unavailable: %s", esp_err_to_name(err));
        }
    }

    for (;;) {
        photo_server_poll(pin_photo);
        poll_serial();
        poll_touch();
        station_poll();
        if (wifi_ui_refresh(esp_timer_get_time() / 1000)) {
            present_frame();
        } else if (menu_deadline && esp_timer_get_time() >= menu_deadline) {
            menu_deadline = 0;
            present_frame();
        }
        const int64_t latest_slot = current_calendar_slot();
        if (latest_slot != observed_slot) {
            observed_slot = latest_slot;
            browse_slots = 0;
            save_setting("epoch", time(NULL));
            open_calendar_card();
        }
        vTaskDelay(pdMS_TO_TICKS(14));
    }
}
