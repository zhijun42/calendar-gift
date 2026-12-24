#include <inttypes.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "calendar_assets.h"
#include "calendar_schedule.h"
#ifdef CALENDAR_PACK_PULL
#ifdef CALENDAR_MAC_IPV6_TEST
#include "esp_netif.h"
#endif
#include "pack_cloud.h"
#endif
#ifdef CALENDAR_PACK_SYNC
#include "pack_sync.h"
#endif
#ifdef CALENDAR_PACK_TEST
#include "pack_sd.h"
#include "esp_crc.h"
#endif
#ifdef CALENDAR_PACK_POOL
#include "pack_player.h"
#include "esp_netif_sntp.h"
#endif
#include "photo_server.h"
#include "somewhere_map.h"
#include "swipe.h"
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
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "jpeg_decoder.h"
#include "esp_jpeg_dec.h"
#include "nvs.h"
#include "nvs_flash.h"

enum {
    frame_bytes = screen_width * screen_height * sizeof(uint16_t),
    strip_rows = 10,
    pixel_clock_hz = 16000000,
    strip_budget_us = (screen_width + 4 + 8 + 8) * strip_rows / (pixel_clock_hz / 1000000),
    expander_sd_idle = 1 << 4,
    expander_lcd_reset = 1 << 3,
    expander_lcd_backlight = 1 << 2,
    expander_touch_reset = 1 << 1,
    expander_lcd_power = 1 << 6,
    touch_irq_pin = GPIO_NUM_4,
    seconds_per_day = 86400,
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
_Static_assert((int)swipe_width == (int)screen_width, "Swipe rows must match the RGB panel");
static const uint8_t *artwork;
static bool photo_pinned;
static int64_t menu_deadline;

static esp_lcd_panel_handle_t panel;
static esp_lcd_touch_handle_t touch;
static i2c_master_dev_handle_t expander_output;
static SemaphoreHandle_t frame_latched;
static uint16_t *frame_buffers[2];
static const uint16_t *center_pixels;
static size_t tracks_capacity_bytes;
static unsigned next_frame = 1;
static nvs_handle_t settings;
static bool have_settings;

static calendar_schedule_t schedule;
static calendar_playback_t playback = {.random_word = esp_random};
static uint8_t display_lines;

typedef struct {
    int64_t slot;
    calendar_page_t page;
#ifdef CALENDAR_PACK_TEST
    unsigned number;
#endif
} card_key_t;

typedef struct {
    card_key_t key;
    uint16_t *pixels;
    uint16_t *tracks;
    album_asset_t album;
#ifdef CALENDAR_PACK_TEST
    unsigned pack;
#endif
    bool valid;
} card_t;

static card_t current;
static card_t adjacent[2];
static card_t *preparing;
static QueueHandle_t decode_queue;
static SemaphoreHandle_t decoded;
static swipe_t swipe;
static touch_gesture_t gesture;
static int shown_offset;
static int preferred_step = 1;
static bool cache_unavailable;

static calendar_page_t calendar_page = PAGE_FILM;
static int browse_slots;
static int scroll_y;
static int64_t observed_slot;
#ifdef CALENDAR_POOL_SANDBOX
static int64_t test_slot;
#endif
static lineup_entry_t active_pair;
static unsigned displayed_frames;

// Latch only at row zero. Moving a finger mid-scan must not move the bottom half of a frame.
static portMUX_TYPE frame_lock = portMUX_INITIALIZER_UNLOCKED;
static swipe_frame_t pending_frame;
static swipe_frame_t scanning_frame;
static bool wait_for_latch;
static volatile unsigned scans;
static volatile unsigned slide_frames;
static volatile unsigned late_strips;
static unsigned queued_revision;
static unsigned visible_revision;

static bool IRAM_ATTR fill_display(esp_lcd_panel_handle_t handle, void *buffer, int pixel, int bytes, void *context)
{
    int64_t start = esp_timer_get_time();
    BaseType_t wake = pdFALSE;
    if (pixel == 0) {
        portENTER_CRITICAL_ISR(&frame_lock);
        scanning_frame = pending_frame;
        bool notify = wait_for_latch;
        wait_for_latch = false;
        if (visible_revision != queued_revision) {
            visible_revision = queued_revision;
            ++slide_frames;
        }
        ++scans;
        portEXIT_CRITICAL_ISR(&frame_lock);
        if (notify) {
            xSemaphoreGiveFromISR(frame_latched, &wake);
        }
    }
    swipe_copy_rows(&scanning_frame, buffer, pixel, bytes / sizeof(uint16_t));
    if (esp_timer_get_time() - start > strip_budget_us) {
        ++late_strips;
    }
    return wake == pdTRUE;
}

static void submit_frame(swipe_frame_t frame, bool wait)
{
    portENTER_CRITICAL(&frame_lock);
    pending_frame = frame;
    ++queued_revision;
    wait_for_latch = wait;
    portEXIT_CRITICAL(&frame_lock);
    // The UI task may reuse the old buffer only once the LCD has stopped reading it.
    if (wait) {
        while (xSemaphoreTake(frame_latched, pdMS_TO_TICKS(120)) != pdTRUE) {
            ESP_LOGW(tag, "Waiting for LCD scanout");
        }
    }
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
            .pclk_hz = pixel_clock_hz,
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
        .flags.no_fb = true,
        .bounce_buffer_size_px = screen_width * strip_rows,
        .hsync_gpio_num = GPIO_NUM_46,
        .vsync_gpio_num = GPIO_NUM_3,
        .de_gpio_num = GPIO_NUM_5,
        .pclk_gpio_num = GPIO_NUM_7,
        .disp_gpio_num = -1,
        .data_gpio_nums = {14, 38, 18, 17, 10, 39, 0, 45, 48, 47, 21, 1, 2, 42, 41, 40},
    };
    frame_latched = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(frame_latched ? ESP_OK : ESP_ERR_NO_MEM);
    for (unsigned i = 0; i < 2; ++i) {
        frame_buffers[i] = heap_caps_aligned_calloc(64, 1, frame_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        ESP_ERROR_CHECK(frame_buffers[i] ? ESP_OK : ESP_ERR_NO_MEM);
    }
    center_pixels = frame_buffers[0];
    pending_frame = swipe_frame(center_pixels, NULL, 0);
    ESP_ERROR_CHECK(esp_lcd_new_rgb_panel(&config, &panel));
    const esp_lcd_rgb_panel_event_callbacks_t callbacks = {.on_bounce_empty = fill_display};
    ESP_ERROR_CHECK(esp_lcd_rgb_panel_register_event_callbacks(panel, &callbacks, NULL));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    for (unsigned i = 0; i < sizeof(calendar_albums) / sizeof(calendar_albums[0]); ++i) {
        const image_asset_t strip = calendar_albums[i].tracks;
        size_t bytes = (size_t)strip.width * strip.height * sizeof(uint16_t);
        if (bytes > tracks_capacity_bytes) {
            tracks_capacity_bytes = bytes;
        }
    }
#ifdef CALENDAR_PACK_SYNC
    if (tracks_capacity_bytes < 304 * 494 * sizeof(uint16_t)) {
        tracks_capacity_bytes = 304 * 494 * sizeof(uint16_t);
    }
#endif
    current.pixels = heap_caps_aligned_alloc(16, frame_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    current.tracks = heap_caps_aligned_alloc(16, tracks_capacity_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_ERROR_CHECK(current.pixels && current.tracks ? ESP_OK : ESP_ERR_NO_MEM);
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

static bool decode_jpeg(const uint8_t *jpeg, image_asset_t image, uint16_t *pixels, size_t capacity)
{
    if ((size_t)image.width * image.height * 2 > capacity) {
        return false;
    }
    jpeg_dec_config_t fast = DEFAULT_JPEG_DEC_CONFIG();
    fast.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_dec_handle_t decoder;
    if (jpeg_dec_open(&fast, &decoder) == JPEG_ERR_OK) {
        jpeg_dec_io_t io = {
            .inbuf = (uint8_t *)jpeg, .inbuf_len = image.bytes, .outbuf = (uint8_t *)pixels,
        };
        jpeg_dec_header_info_t info;
        int bytes;
        bool ok = jpeg_dec_parse_header(decoder, &io, &info) == JPEG_ERR_OK &&
                  info.width == image.width && info.height == image.height &&
                  jpeg_dec_get_outbuf_len(decoder, &bytes) == JPEG_ERR_OK && bytes > 0 && bytes <= capacity &&
                  jpeg_dec_process(decoder, &io) == JPEG_ERR_OK;
        jpeg_dec_close(decoder);
        if (ok) {
            return true;
        }
    }
    ESP_LOGW(tag, "Using fallback decoder for %ux%u", image.width, image.height);
    esp_jpeg_image_cfg_t config = {
        .indata = (uint8_t *)jpeg,
        .indata_size = image.bytes,
        .outbuf = (uint8_t *)pixels,
        .outbuf_size = capacity,
        .out_format = JPEG_IMAGE_FORMAT_RGB565,
        .out_scale = JPEG_IMAGE_SCALE_0,
    };
    esp_jpeg_image_output_t output;
    return esp_jpeg_decode(&config, &output) == ESP_OK && output.width == image.width && output.height == image.height;
}

static void decode_image(image_asset_t image, uint16_t *pixels, size_t capacity)
{
    ESP_ERROR_CHECK(image.offset <= ARTWORK_BYTES && image.bytes <= ARTWORK_BYTES - image.offset ?
                    ESP_OK : ESP_ERR_INVALID_SIZE);
    ESP_ERROR_CHECK(decode_jpeg(artwork + image.offset, image, pixels, capacity) ? ESP_OK : ESP_FAIL);
}

static calendar_period_t current_period(void)
{
#ifdef CALENDAR_POOL_SANDBOX
    if (test_slot) {
        return (calendar_period_t){.slot = test_slot, .active = true};
    }
#endif
    return calendar_period_at(&schedule, (int64_t)time(NULL) + CALENDAR_UTC_OFFSET_SECONDS);
}

static bool save_schedule(const calendar_schedule_t *draft)
{
    if (!have_settings || !calendar_schedule_valid(draft)) {
        return false;
    }
    // Both windows must survive a reboot together, including changes to the day boundary.
    esp_err_t result = nvs_set_blob(settings, "schedule_v1", draft, sizeof(*draft));
    if (result == ESP_OK) {
        result = nvs_commit(settings);
    }
    if (result != ESP_OK) {
        ESP_LOGW(tag, "Could not save schedule: %s", esp_err_to_name(result));
        return false;
    }
    schedule = *draft;
    playback.next_page_us = 0;
    return true;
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
    schedule = calendar_schedule_default;
    int64_t epoch = CALENDAR_BUILD_EPOCH;
    esp_err_t storage = nvs_flash_init();
    if (storage == ESP_OK) {
        storage = nvs_open("lcd7calendar", NVS_READWRITE, &settings);
    }
    have_settings = storage == ESP_OK;
    if (have_settings) {
        calendar_schedule_t stored;
        size_t size = sizeof(stored);
        if (nvs_get_blob(settings, "schedule_v1", &stored, &size) == ESP_OK &&
            size == sizeof(stored) && calendar_schedule_valid(&stored)) {
            schedule = stored;
        }
        int64_t stored_value;
        if (nvs_get_i64(settings, "epoch", &stored_value) == ESP_OK && stored_value > epoch) {
            epoch = stored_value;
        }
    } else {
        ESP_LOGW(tag, "Offline settings unavailable: %s", esp_err_to_name(storage));
    }
    if (time(NULL) < epoch) {
        set_calendar_time(epoch);
    }
    observed_slot = current_period().slot;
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
static unsigned somewhere_index(card_key_t key)
{
#ifdef CALENDAR_PACK_POOL
    if (key.number) {
        return (key.number - 1) % SOMEWHERE_DAY_COUNT;
    }
#endif
    return cycle_index(key.slot / 2 - lineup_start_day(), SOMEWHERE_DAY_COUNT);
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

static void draw_date_mask(uint16_t *pixels, image_asset_t glyph, unsigned x, unsigned y, uint16_t ink, unsigned strength)
{
    const uint8_t *mask = artwork + glyph.offset;
    ESP_ERROR_CHECK(x + glyph.width <= screen_width && y + glyph.height <= screen_height ? ESP_OK : ESP_ERR_INVALID_SIZE);
    for (unsigned row = 0; row < glyph.height; ++row) {
        uint16_t *line = pixels + (y + row) * screen_width + x;
        for (unsigned column = 0; column < glyph.width; ++column) {
            const uint8_t opacity = *mask++;
            if (opacity) {
                line[column] = blend_date_ink(line[column], ink, opacity * strength / 255);
            }
        }
    }
}

static void draw_date_glyph(uint16_t *pixels, image_asset_t glyph, unsigned x, unsigned baseline)
{
    const unsigned y = baseline - glyph.height;
    draw_date_mask(pixels, glyph, x + 1, y + 2, 0x1081, 170);
    draw_date_mask(pixels, glyph, x, y, 0xffde, 255);
}

static void draw_calendar_date(uint16_t *pixels, int64_t day)
{
    const time_t date_in_timezone = day * seconds_per_day;
    struct tm date;
    gmtime_r(&date_in_timezone, &date);
    const image_asset_t day_digits = calendar_date_digits[date.tm_mday - 1];
    const image_asset_t month = calendar_date_months[date.tm_mon];
    const unsigned month_x = date_right - month.width;
    draw_date_glyph(pixels, day_digits, month_x - date_spacing - day_digits.width, date_baseline);
    draw_date_glyph(pixels, month, month_x, date_baseline);
}

static void release_neighbors(void);

static void open_settings(bool wifi_only)
{
    release_neighbors();
    menu_deadline = 0;
    uint32_t now_ms = esp_timer_get_time() / 1000;
    if (wifi_only) {
        wifi_ui_open(artwork + WIFI_GLYPH_OFFSET, now_ms);
    } else {
        settings_ui_open(artwork + WIFI_GLYPH_OFFSET, now_ms, &schedule, save_schedule);
    }
    ESP_LOGI(tag, "Settings %s", wifi_ui_active() ? "open" : "unavailable");
}

static void draw_controls(uint16_t *frame)
{
    if (menu_deadline) {
        image_asset_t menu = photo_pinned ? ui_photo : (have_settings && photo_saved(settings) ? ui_calendar : ui_empty);
        decode_image(menu, frame + screen_width * (screen_height - menu.height),
                     menu.height * screen_width * sizeof(*frame));
    }
}

static void draw_tracks(const card_t *card, uint16_t *frame, unsigned scroll)
{
    const album_asset_t *album = &card->album;
    const unsigned width = album->tracks.width;
    for (unsigned y = 0; y < album->view_height; ++y) {
        uint16_t *target = frame + (album->y + y) * screen_width + album->x;
        memcpy(target, card->tracks + (scroll + y) * width, width * sizeof(uint16_t));
    }
}

static void present_frame(void)
{
    uint16_t *frame = frame_buffers[next_frame];
    const uint16_t *wifi = wifi_ui_pixels();
    memcpy(frame, wifi ? wifi : current.pixels, frame_bytes);
    if (!wifi && current.album.view_height && scroll_y) {
        draw_tracks(&current, frame, scroll_y);
    }
    draw_controls(frame);
    center_pixels = frame;
    submit_frame(swipe_frame(center_pixels, NULL, 0), true);
    next_frame ^= 1;
    ++displayed_frames;
}

static void log_screen(void)
{
    if (photo_pinned) {
        ESP_LOGI(tag, "screen=photo frames=%u", displayed_frames);
        return;
    }
    const int64_t slot = current.key.slot;
    static const char *const names[] = {[PAGE_FILM] = "film", [PAGE_ALBUM] = "album", [PAGE_SOMEWHERE] = "somewhere"};
#ifdef CALENDAR_PACK_SYNC
    if (current.pack) {
        ESP_LOGI(tag, "screen=%s pack=%u day=%" PRId64 " scroll=%d frames=%u touch=%s period=%s",
                 names[calendar_page], current.pack, slot / 2, scroll_y, displayed_frames,
                 touch ? "ready" : "absent", slot % 2 ? "evening" : "morning");
        return;
    }
#endif
    unsigned card = calendar_page == PAGE_ALBUM ? active_pair.album : active_pair.film;
#if SOMEWHERE_DAY_COUNT
    if (calendar_page == PAGE_SOMEWHERE) {
        card = somewhere_index(current.key);
    }
#endif
    ESP_LOGI(tag, "screen=%s card=%u day=%" PRId64 " scroll=%d frames=%u touch=%s period=%s film=%u album=%u",
             names[calendar_page], card, slot / 2, scroll_y, displayed_frames, touch ? "ready" : "absent",
             slot % 2 ? "evening" : "morning", active_pair.film, active_pair.album);
}

static esp_err_t pin_photo(uint8_t *jpeg, size_t size)
{
    if (wifi_ui_active()) {
        return ESP_ERR_INVALID_STATE;
    }
    release_neighbors();
    esp_err_t result = photo_replace(settings, jpeg, size, current.pixels);
    if (result == ESP_OK) {
        menu_deadline = 0;
        photo_pinned = true;
        current.album = (album_asset_t){0};
        current.valid = false;
        present_frame();
        log_screen();
    }
    return result;
}

#ifdef CALENDAR_PACK_TEST
static bool use_packs;
static bool packs_mounted;

static bool decode_pack(card_t *card, somewhere_place_t *place, char *label)
{
    const card_key_t key = card->key;
    unsigned image = key.page == PAGE_FILM ? 0 : key.page == PAGE_SOMEWHERE ? 1 : 2;
    int64_t start = esp_timer_get_time();
    pack_page_t page = {0};
    if (!pack_sd_read(key.number, key.slot % 2, image, &page)) {
        return false;
    }
    unsigned read_ms = (esp_timer_get_time() - start) / 1000;
    bool ok = decode_jpeg(page.jpeg, page.plate, card->pixels, frame_bytes);
    if (ok && key.page == PAGE_ALBUM) {
        if (page.legacy_nav) {
            // V1 cards have four buttons baked in. Borrow the track buffer before loading the songs.
            decode_image(ui_album_nav, card->tracks, tracks_capacity_bytes);
            for (unsigned y = 0; y < ui_album_nav.height; y++) {
                uint16_t *row = card->pixels + (album_nav.top + y) * screen_width + album_nav.left;
                memcpy(row, card->tracks + y * ui_album_nav.width, ui_album_nav.width * sizeof(*row));
            }
        }
        ok = decode_jpeg(page.jpeg + page.plate.bytes, page.album.tracks, card->tracks, tracks_capacity_bytes);
    }
    free(page.jpeg);
    if (!ok) {
        return false;
    }
    if (page.place.name) {
        memcpy(label, page.label, sizeof(page.label));
        *place = page.place;
        place->name = label;
    }
    card->album = page.album;
    card->pack = page.number;
    ESP_LOGI(tag, "SD pack=%u page=%u evening=%u read_ms=%u decoded_ms=%u", card->pack, key.page,
             (unsigned)(key.slot % 2), read_ms, (unsigned)((esp_timer_get_time() - start) / 1000));
    return true;
}
#endif

static int64_t content_offset(card_key_t key)
{
#ifdef CALENDAR_PACK_POOL
    if (key.number) {
        return 2LL * (key.number - 1) + key.slot % 2;
    }
#endif
    return key.slot - lineup_start_day() * 2;
}

static void render_card(card_t *card)
{
    const int64_t slot = card->key.slot;
    const lineup_entry_t pair = calendar_lineup[cycle_index(content_offset(card->key), calendar_lineup_count)];
    card->album = (album_asset_t){0};
    somewhere_place_t place = {0};
    bool from_sd = false;
#ifdef CALENDAR_PACK_TEST
    char label[64];
    card->pack = 0;
    from_sd = use_packs && decode_pack(card, &place, label);
    if (use_packs && !from_sd) {
        ESP_LOGW(tag, "Pack unavailable, falling back to Flash");
    }
#endif
    if (!from_sd) {
        switch (card->key.page) {
        case PAGE_ALBUM:
            card->album = calendar_albums[pair.album];
            decode_image(card->album.plate, card->pixels, frame_bytes);
            decode_image(card->album.tracks, card->tracks, tracks_capacity_bytes);
            break;
        case PAGE_FILM:
            decode_image(calendar_films[pair.film], card->pixels, frame_bytes);
            break;
        case PAGE_SOMEWHERE: {
#if SOMEWHERE_DAY_COUNT
            unsigned index = somewhere_index(card->key);
            const somewhere_day_t *day = &somewhere_days[index];
            decode_image(slot % 2 ? day->evening : day->morning, card->pixels, frame_bytes);
            if (day->place) {
                place = *day->place;
            }
#endif
            break;
        }
        }
    }
    if (card->key.page == PAGE_ALBUM) {
        draw_tracks(card, card->pixels, 0);
    } else {
        draw_calendar_date(card->pixels, slot / 2);
        if (card->key.page == PAGE_SOMEWHERE && place.name) {
            const int inset = SOMEWHERE_MAP_SIDE + SOMEWHERE_MAP_MARGIN;
            const esp_err_t result = somewhere_map_draw_qr(place, card->pixels, screen_width, screen_height,
                                                          screen_width - inset, screen_height - inset, SOMEWHERE_MAP_SIDE);
            if (result != ESP_OK) {
                ESP_LOGW(tag, "Somewhere QR unavailable: %s", esp_err_to_name(result));
            }
        }
    }
}

static void decode_neighbors(void *arg)
{
    card_t *card;
    for (;;) {
        if (xQueueReceive(decode_queue, &card, portMAX_DELAY) == pdTRUE) {
            int64_t started = esp_timer_get_time();
            render_card(card);
            ESP_LOGI(tag, "Prepared page=%u in %u ms", card->key.page,
                     (unsigned)((esp_timer_get_time() - started) / 1000));
            xSemaphoreGive(decoded);
        }
    }
}

static card_key_t key_for(int step)
{
    card_key_t key = {.slot = observed_slot + browse_slots + step, .page = calendar_page};
#ifdef CALENDAR_PACK_POOL
    uint32_t day = key.slot / 2;
    key.number = player_view((int64_t)day - observed_slot / 2, &day);
    key.slot = 2LL * day + key.slot % 2;
#elif defined(CALENDAR_PACK_TEST)
    key.number = 1 + cycle_index(key.slot / 2 - lineup_start_day(), pack_sd_count());
#endif
    return key;
}

static bool matches(const card_t *card, int step)
{
    card_key_t key = key_for(step);
#ifdef CALENDAR_PACK_TEST
    if (card->key.number != key.number) {
        return false;
    }
#endif
    return card->valid && card->key.slot == key.slot && card->key.page == key.page;
}

static card_t *cached(int step)
{
    for (int i = 0; i < 2; ++i) {
        if (matches(&adjacent[i], step)) {
            return &adjacent[i];
        }
    }
    return NULL;
}

static void collect_decoded(TickType_t wait)
{
    if (preparing && xSemaphoreTake(decoded, wait) == pdTRUE) {
        preparing->valid = true;
        preparing = NULL;
    }
}

static void cancel_swipe(void)
{
    if (shown_offset) {
        submit_frame(swipe_frame(center_pixels, NULL, 0), true);
    }
    shown_offset = 0;
    swipe = (swipe_t){0};
    gesture.down = false;
}

static void release_neighbors(void)
{
    // Photo uploads and the Wi-Fi keyboard need the same PSRAM as the page cache.
    cancel_swipe();
    // A zero-offset frame may still be pending after a drag returns to its origin.
    if (center_pixels == current.pixels) {
        present_frame();
    } else if (adjacent[0].pixels || adjacent[1].pixels) {
        submit_frame(swipe_frame(center_pixels, NULL, 0), true);
    }
    collect_decoded(portMAX_DELAY);
    for (int i = 0; i < 2; ++i) {
        free(adjacent[i].pixels);
        free(adjacent[i].tracks);
        adjacent[i] = (card_t){0};
    }
    cache_unavailable = false;
}

static bool in_range(int step)
{
    return browse_slots + step >= -7300 && browse_slots + step <= 7300;
}

static void prefetch(void)
{
    collect_decoded(0);
    if (!(display_lines & expander_lcd_backlight) || !decode_queue || preparing || cache_unavailable ||
        photo_pinned || wifi_ui_active() || menu_deadline) {
        return;
    }
    int step = swipe.offset ? (swipe.offset < 0 ? 1 : -1) : preferred_step;
    if (!in_range(step) || cached(step)) {
        step = -step;
    }
    if (!in_range(step) || cached(step)) {
        return;
    }
    card_t *card = matches(&adjacent[0], -step) ? &adjacent[1] : &adjacent[0];
    if (!card->pixels) {
        card->pixels = heap_caps_aligned_alloc(16, frame_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        card->tracks = heap_caps_aligned_alloc(16, tracks_capacity_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!card->pixels || !card->tracks) {
            ESP_LOGW(tag, "Page cache unavailable, using direct navigation");
            release_neighbors();
            cache_unavailable = true;
            return;
        }
    }
    card->valid = false;
    card->key = key_for(step);
    preparing = card;
    xQueueSend(decode_queue, &card, portMAX_DELAY);
}

static void load_current(void)
{
    card_key_t key = key_for(0);
    active_pair = calendar_lineup[cycle_index(content_offset(key), calendar_lineup_count)];
    scroll_y = 0;
    card_t *hit = cached(0);
    if (hit) {
        card_t old = current;
        current = *hit;
        *hit = old;
    } else {
        // Keep the displayed pixels immutable until a new page has been fully decoded.
        if (center_pixels == current.pixels) {
            uint16_t *spare = frame_buffers[next_frame];
            frame_buffers[next_frame] = current.pixels;
            current.pixels = spare;
            next_frame ^= 1;
        }
        current.key = key;
        render_card(&current);
        current.valid = true;
    }
}

static void open_calendar_card(void)
{
    if (photo_pinned) {
        return;
    }
    playback.next_page_us = 0;
    cancel_swipe();
#ifdef CALENDAR_PACK_POOL
    // A decoded neighbor or manual preview must never consume a Pack.
    if (use_packs && !browse_slots && !wifi_ui_active() && !menu_deadline) {
        for (;;) {
            player_choose(observed_slot / 2);
            load_current();
            if (!player_pending()) {
                break;
            }
            if (!current.pack) {
                player_reject(current.key.number);
                continue;
            }
            if (!player_commit()) {
                release_neighbors();
                use_packs = false;
                load_current();
            }
#ifndef CALENDAR_POOL_SANDBOX
            else {
                save_setting("epoch", time(NULL));
            }
#endif
            break;
        }
    } else
#endif
    {
        load_current();
    }
    if (!wifi_ui_active() && !menu_deadline) {
        center_pixels = current.pixels;
        submit_frame(swipe_frame(center_pixels, NULL, 0), true);
        ++displayed_frames;
    } else {
        present_frame();
    }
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
        release_neighbors();
        photo_pinned = photo_restore(settings, current.pixels);
        if (!photo_pinned) {
            open_calendar_card();
            return;
        }
        current.album = (album_asset_t){0};
        current.valid = false;
        present_frame();
        log_screen();
    } else if (photo_unpin(settings) == ESP_OK) {
        photo_pinned = false;
        observed_slot = current_period().slot;
        browse_slots = 0;
        open_calendar_card();
    } else {
        present_frame();
    }
}

static void show_menu(void)
{
    cancel_swipe();
    menu_deadline = esp_timer_get_time() + 6000000;
    present_frame();
}

static void browse_slot(int difference)
{
    if (in_range(difference)) {
        preferred_step = difference;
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

static void backlight(bool on)
{
    static int64_t retry_us;
    // The same expander also holds the LCD reset, touch reset and SD select lines.
    const uint8_t next = on ? display_lines | expander_lcd_backlight : display_lines & ~expander_lcd_backlight;
    if (next == display_lines || esp_timer_get_time() < retry_us) {
        return;
    }
    if (i2c_master_transmit(expander_output, &next, 1, 50) == ESP_OK) {
        display_lines = next;
        ESP_LOGI(tag, "Backlight %s", on ? "on" : "off");
    } else {
        retry_us = esp_timer_get_time() + 1000000;
        ESP_LOGW(tag, "Backlight change failed");
    }
}

static void update_playback(int64_t now)
{
    const calendar_period_t period = current_period();
    const bool busy = wifi_ui_active() || menu_deadline || gesture.down || swipe.dragging || swipe.settling;
    const bool needs_card = period.slot != observed_slot || !current.valid;
    playback_action_t action = calendar_playback_step(&playback, &schedule, now, period.active,
                                                      busy, photo_pinned, needs_card);
    if (action == PLAYBACK_SLEEP) {
        if (display_lines & expander_lcd_backlight) {
            backlight(false);
#ifndef CALENDAR_POOL_SANDBOX
            if (!(display_lines & expander_lcd_backlight)) {
                save_setting("epoch", time(NULL));
            }
#endif
        }
        return;
    }
    if (action == PLAYBACK_LOAD) {
        observed_slot = period.slot;
        browse_slots = 0;
        calendar_page = PAGE_FILM;
#ifndef CALENDAR_POOL_SANDBOX
        save_setting("epoch", time(NULL));
#endif
        open_calendar_card();
    } else if (action == PLAYBACK_ADVANCE) {
        change_page(calendar_next_page(calendar_page, SOMEWHERE_DAY_COUNT > 0));
    }
    backlight(true);
}

static void scroll_tracks(int target)
{
    if (!current.album.view_height) {
        return;
    }
    const int max_scroll = current.album.tracks.height - current.album.view_height;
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
            open_settings(false);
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
    }
}

static void update_swipe(int64_t now)
{
    if (!swipe.dragging && !swipe.settling) {
        return;
    }
    int step = swipe.offset < 0 ? 1 : -1;
    card_t *neighbor = cached(step);
    bool available = in_range(step) && !cache_unavailable;
    if (swipe.offset && available && !neighbor) {
        // A second quick turn can reach a page still being decoded. Never expose unfinished pixels.
        swipe.animation_us = now;
        return;
    }
    bool done = swipe_animate(&swipe, now);
    int offset = available ? swipe.offset : 0;
    if (offset != shown_offset) {
        submit_frame(swipe_frame(center_pixels, neighbor ? neighbor->pixels : NULL, offset), false);
        shown_offset = offset;
    }
    if (done) {
        bool advance = swipe.target && in_range(step);
        shown_offset = 0;
        swipe = (swipe_t){0};
        if (advance) {
            browse_slot(step);
        }
    }
}

static void handle_touch(bool down, int x, int y, int64_t now)
{
    if (down) {
        if (!gesture.down) {
            gesture = (touch_gesture_t){
                .start_x = x, .start_y = y,
                .scroll_start_y = scroll_y,
                .down = true,
                .started_us = now,
                .along_tracks = !menu_deadline && current.album.view_height && x >= current.album.x - 10 &&
                               y >= current.album.y && y < current.album.y + current.album.view_height,
            };
            if (swipe.settling) {
                swipe_begin(&swipe, now);
            }
        }
        int dx = x - gesture.start_x;
        int dy = y - gesture.start_y;
        if (abs(dx) >= tap_slop || abs(dy) >= tap_slop) {
            gesture.moved = true;
        }
        if (!swipe.dragging && !gesture.scrolling && !photo_pinned && !menu_deadline) {
            if (abs(dx) >= swipe_slop && abs(dx) > abs(dy)) {
                swipe_begin(&swipe, gesture.started_us);
            } else if (gesture.along_tracks && abs(dy) >= 8 && abs(dy) > abs(dx)) {
                gesture.scrolling = true;
            }
        }
        if (swipe.dragging) {
            swipe_drag(&swipe, dx, now);
        } else if (gesture.scrolling) {
            scroll_tracks(gesture.scroll_start_y - dy);
        }
    } else if (gesture.down) {
        gesture.down = false;
        if (swipe.dragging) {
            swipe_release(&swipe, now);
        } else if (!gesture.scrolling && !gesture.moved && now - gesture.started_us < tap_max_duration_us) {
            tap_calendar(gesture.start_x, gesture.start_y);
        }
    }
}

static void poll_touch(void)
{
    static int64_t touch_error_at_ms;
    static bool waking;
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
    // A wake-up tap must not turn the page or select a hidden control.
    if (waking || !(display_lines & expander_lcd_backlight)) {
        waking = count != 0;
        if (waking) {
            calendar_wake(&playback, esp_timer_get_time());
        }
        return;
    }
    if (wifi_ui_active()) {
        gesture.down = false;
        wifi_ui_touch(count != 0, count ? point.x : 0, count ? point.y : 0);
        return;
    }
    handle_touch(count > 0, count ? point.x : 0, count ? point.y : 0, esp_timer_get_time());
}

static void benchmark_drag(int step)
{
    if (photo_pinned || menu_deadline || wifi_ui_active() || gesture.down || swipe.settling || !cached(step ? step : 1)) {
        ESP_LOGW(tag, "Wait for an idle calendar with the next page ready");
        return;
    }
    const int64_t start = esp_timer_get_time();
    const unsigned first = scans;
    const unsigned updates = slide_frames;
    const unsigned late = late_strips;
    int origin = step < 0 ? 80 : 720;
    handle_touch(true, origin, 200, start);
    int64_t now;
    do {
        vTaskDelay(pdMS_TO_TICKS(6));
        now = esp_timer_get_time();
        int elapsed_ms = (now - start) / 1000;
        int distance = step ? step * elapsed_ms * 3 / 10 :
                       elapsed_ms < 1000 ? elapsed_ms * 3 / 5 : 600 - (elapsed_ms - 1000) / 2;
        handle_touch(true, origin - distance, 200, now);
        update_swipe(now);
    } while (now - start < 2000000);
    ESP_LOGI(tag, "drag duration_us=%lld scans=%u updates=%u late=%u end=%d",
             (long long)(now - start), scans - first, slide_frames - updates, late_strips - late, shown_offset);
    handle_touch(false, 0, 0, esp_timer_get_time());
}

#ifdef CALENDAR_PACK_TEST
static void pack_test_command(const char *command)
{
    if (photo_pinned || menu_deadline || wifi_ui_active() || gesture.down || swipe.settling) {
        ESP_LOGW(tag, "Pack test requires an idle calendar");
        return;
    }
    if (!strcmp(command, "packinstall") || !strcmp(command, "packcheck")) {
        release_neighbors();
        const bool ok = pack_sd_install(artwork, ARTWORK_BYTES, !strcmp(command, "packinstall"));
        use_packs = ok;
#ifdef CALENDAR_PACK_POOL
        if (ok && !strcmp(command, "packinstall")) {
            use_packs = player_open(have_settings ? settings : 0);
            browse_slots = 0;
        }
#endif
        open_calendar_card();
        ESP_LOGI(tag, "%s result=%s", command, use_packs ? "OK" : "FAIL");
    } else if (!strcmp(command, "packflash") || !strcmp(command, "packsd")) {
        release_neighbors();
        use_packs = packs_mounted && !strcmp(command, "packsd");
        open_calendar_card();
    } else if (!strcmp(command, "packscroll") && current.album.view_height) {
        const int x = current.album.x + 40;
        const int y = current.album.y + (scroll_y ? 15 : 110);
        const int dy = scroll_y ? 5 : -5;
        handle_touch(true, x, y, esp_timer_get_time());
        for (int i = 1; i <= 16; ++i) {
            handle_touch(true, x, y + dy * i, esp_timer_get_time());
        }
        handle_touch(false, 0, 0, esp_timer_get_time());
        log_screen();
    } else if (!strcmp(command, "packtap")) {
        int x = calendar_page == PAGE_ALBUM ? 750 : 300;
        int y = calendar_page == PAGE_ALBUM ? 440 : 200;
        handle_touch(true, x, y, esp_timer_get_time());
        handle_touch(false, 0, 0, esp_timer_get_time());
    } else if (!strcmp(command, "packinfo") || !strcmp(command, "packframe")) {
        const uint8_t *data = (const uint8_t *)center_pixels;
        uint32_t crc = esp_crc32_le(0, data, frame_bytes);
        ESP_LOGI(tag, "packinfo source=%s pack=%u page=%u slot=%lld scroll=%d crc=%08" PRIx32,
                 current.pack ? "sd" : "flash", current.pack, current.key.page,
                 (long long)current.key.slot, scroll_y, crc);
        if (!strcmp(command, "packframe") && current.pack && !preparing) {
            // Only expose an SD test frame on the wired console, never a pinned photo or the Wi-Fi UI.
            printf("RGB565 %u %08" PRIx32 "\n", frame_bytes, crc);
            fflush(stdout);
            uart_wait_tx_done(UART_NUM_0, pdMS_TO_TICKS(500));
            uart_set_baudrate(UART_NUM_0, 921600);
            vTaskDelay(pdMS_TO_TICKS(250));
            for (int offset = 0; offset < frame_bytes; offset += 3200) {
                uart_write_bytes(UART_NUM_0, data + offset, 3200);
                vTaskDelay(1);
            }
            uart_wait_tx_done(UART_NUM_0, pdMS_TO_TICKS(500));
            uart_set_baudrate(UART_NUM_0, 115200);
        }
    }
}
#endif

static void handle_serial_command(char *command)
{
#ifdef CALENDAR_PACK_PULL
#ifdef CALENDAR_MAC_IPV6_TEST
    if (!strcmp(command, "macip")) {
        esp_ip6_addr_t address;
        esp_netif_t *station = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        if (esp_netif_get_ip6_global(station, &address) == ESP_OK) {
            ESP_LOGI(tag, "Station IPv6 " IPV6STR, IPV62STR(address));
        } else {
            ESP_LOGW(tag, "Station IPv6 pending");
        }
        return;
    }
#endif
    if (!strcmp(command, "maccheck")) {
        pack_cloud_check();
        return;
    }
#endif
#ifdef CALENDAR_PACK_POOL
    if (!strcmp(command, "poolinfo") || !strcmp(command, "history")) {
        player_status(!strcmp(command, "history"));
        return;
    }
#ifdef CALENDAR_POOL_SANDBOX
    if (!strncmp(command, "poolslot ", 9)) {
        char *end;
        int64_t slot = strtoll(command + 9, &end, 10);
        if (!*end && slot >= 40000 && slot < 60000) {
            test_slot = slot;
            observed_slot = slot;
            browse_slots = 0;
            open_calendar_card();
        }
        return;
    }
    if (!strcmp(command, "pooltorn")) {
        release_neighbors();
        player_test_torn_write();
        return;
    }
#endif
#endif
#ifdef CALENDAR_PACK_TEST
    if (!strncmp(command, "pack", 4)) {
        pack_test_command(command);
        return;
    }
#endif
    if (strcmp(command, "status") == 0) {
        log_screen();
        ESP_LOGI(tag, "scans=%u updates=%u late=%u adjacent=%d/%d free_psram=%u",
                 scans, slide_frames, late_strips, cached(-1) != NULL, cached(1) != NULL,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    } else if (strcmp(command, "dragtest") == 0) {
        benchmark_drag(0);
    } else if (strcmp(command, "dragtest next") == 0) {
        benchmark_drag(1);
    } else if (strcmp(command, "dragtest previous") == 0) {
        benchmark_drag(-1);
    } else if (strncmp(command, "wifi ", 5) == 0 && have_settings) {
        esp_err_t result = station_usb_setup(command + 5);
        if (result != ESP_OK) {
            ESP_LOGE(tag, "Wi-Fi setup failed: %s", esp_err_to_name(result));
        }
    } else if (strcmp(command, "cancel") == 0) {
        wifi_ui_close();
        present_frame();
    } else if (strcmp(command, "setup") == 0) {
        open_settings(true);
    } else if (strcmp(command, "settings") == 0) {
        open_settings(false);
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
    } else if (strncmp(command, "time ", 5) == 0) {
        char *end;
        const int64_t epoch = strtoll(command + 5, &end, 10);
        if (*end == '\0' && epoch >= INT64_C(1577836800) && epoch < INT64_C(4102444800)) {
            set_calendar_time(epoch);
            save_setting("epoch", epoch);
            if (!photo_pinned) {
                current.valid = false;
            }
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
    uint8_t lines = expander_lcd_power | expander_lcd_reset | expander_touch_reset;
#ifdef CALENDAR_PACK_TEST
    if (i2c_master_transmit(expander_output, &lines, 1, 50) == ESP_OK) {
        packs_mounted = pack_sd_mount() == ESP_OK;
        use_packs = packs_mounted;
#ifdef CALENDAR_PACK_POOL
        use_packs = packs_mounted && player_open(have_settings ? settings : 0);
#ifdef CALENDAR_POOL_SANDBOX
        test_slot = player_test_boot_slot();
        observed_slot = test_slot;
#else
        // Power may have failed between the SD commit and the clock checkpoint.
        uint32_t last = player_last_day();
        if (last && observed_slot / 2 < last) {
            set_calendar_time((int64_t)last * seconds_per_day + schedule.morning_start * 60 - CALENDAR_UTC_OFFSET_SECONDS);
            observed_slot = current_period().slot;
        }
#endif
#endif
    }
    if (!packs_mounted) {
        lines |= expander_sd_idle;
    }
#else
    lines |= expander_sd_idle;
#endif
    display_lines = lines;
    photo_pinned = have_settings && photo_is_pinned(settings) && photo_restore(settings, current.pixels);
    if (photo_pinned) {
        present_frame();
        log_screen();
    } else if (current_period().active) {
        open_calendar_card();
    } else {
        // The first real display, including a manual wake, should consume the Pack.
        memset(current.pixels, 0, frame_bytes);
    }
    if (photo_pinned || current.valid) {
        backlight(true);
    } else {
        ESP_ERROR_CHECK(i2c_master_transmit(expander_output, &display_lines, 1, 50));
    }
    ESP_LOGI(tag, "LCD7 calendar ready, %ux%u", screen_width, screen_height);
    if (have_settings) {
        esp_err_t err = station_start(settings);
        if (err == ESP_OK) {
#ifndef CALENDAR_MAC_IPV6_TEST
            ESP_ERROR_CHECK_WITHOUT_ABORT(photo_server_start());
#endif
#ifdef CALENDAR_PACK_SYNC
            if (use_packs) {
                esp_err_t sync = pack_sync_start();
                ESP_ERROR_CHECK_WITHOUT_ABORT(sync);
#ifdef CALENDAR_PACK_PULL
                if (sync == ESP_OK) {
                    ESP_ERROR_CHECK_WITHOUT_ABORT(pack_cloud_start());
                }
#endif
            }
#endif
            if (!station_view()->configured) {
                open_settings(true);
            }
        } else {
            ESP_LOGE(tag, "Wi-Fi unavailable: %s", esp_err_to_name(err));
        }
    }

    decode_queue = xQueueCreate(1, sizeof(card_t *));
    decoded = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(decode_queue && decoded ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(decode_neighbors, "card_decode", 8192, NULL, 2, NULL, 1) ==
                    pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    for (;;) {
        photo_server_poll(pin_photo);
#ifdef CALENDAR_PACK_SYNC
        pack_sync_poll(gesture.down || swipe.settling || wifi_ui_active() || menu_deadline, release_neighbors);
#endif
        poll_serial();
        poll_touch();
        prefetch();
        update_swipe(esp_timer_get_time());
        station_poll();
#if defined(CALENDAR_PACK_PULL) && !defined(CALENDAR_MAC_IPV6_TEST)
        pack_cloud_online(station_view()->connected[0] != 0);
#endif
#if defined(CALENDAR_PACK_POOL) && !defined(CALENDAR_POOL_SANDBOX)
        static bool clock_started;
        if (!clock_started && station_view()->connected[0]) {
            esp_sntp_config_t clock_config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            clock_config.wait_for_sync = false;
            ESP_ERROR_CHECK_WITHOUT_ABORT(esp_netif_sntp_init(&clock_config));
            clock_started = true;
        }
#endif
        if (wifi_ui_refresh(esp_timer_get_time() / 1000)) {
            present_frame();
        } else if (menu_deadline && esp_timer_get_time() >= menu_deadline) {
            menu_deadline = 0;
            present_frame();
        }
        update_playback(esp_timer_get_time());
        vTaskDelay(pdMS_TO_TICKS(swipe.dragging || swipe.settling || gesture.down ? 6 : 12));
    }
}
