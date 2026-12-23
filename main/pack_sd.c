#include "pack_sd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/sdspi_host.h"
#include "esp_check.h"
#include "esp_crc.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "ff.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#ifdef CALENDAR_PACK_SYNC
#include "esp_jpeg_dec.h"
#include "esp_random.h"
#include "pack_player.h"
#endif

enum { header_bytes = 1024, v1_images = 14, v1_ink = 6, v2_images = 4, chunk = 8192 };

static unsigned images_per_period(uint16_t format)
{
    return format == 1 ? v1_images : format == 2 ? v2_images : 0;
}

typedef struct {
    uint32_t offset, bytes, crc;
    uint16_t width, height, x, y, view_height, reserved;
} pack_image_t;

typedef struct {
    char magic[4];
    uint16_t format, header_size;
    uint32_t bytes;
    uint8_t id[16];
    uint32_t revision;
    int32_t latitude, longitude;
    char label[64];
    uint32_t has_place;
    pack_image_t images[2 * v1_images];
    uint8_t padding[244];
} pack_header_t;

_Static_assert(sizeof(pack_image_t) == 24 && sizeof(pack_header_t) == header_bytes, "LCDP header layout");

typedef struct {
    char file[13];
    uint8_t sha256[32];
    uint32_t offsets[2 * v1_images];
    uint8_t header[header_bytes];
} pack_seed_t;

#include "pack_seeds.h"

static const char *tag = "pack_sd";
static bool mounted;
static SemaphoreHandle_t io_lock;
// Flash and PSRAM addresses can force the SD driver into single-sector transfers.
static DMA_ATTR uint8_t bounce[chunk];
static const unsigned pack_count = sizeof(seeds) / sizeof(seeds[0]);

#ifdef CALENDAR_PACK_SYNC
static pack_index_t *active;
static nvs_handle_t sync_settings;

static const char *index_path(uint32_t generation)
{
    return generation % 2 ? "/sd/LCD7P2/SYNC1.IDX" : "/sd/LCD7P2/SYNC0.IDX";
}

static void entry_path(char path[32], const pack_entry_t *entry)
{
    const uint8_t *d = entry->digest;
    snprintf(path, 32, "0:/LCD7P2/%02X%02X%02X%02X.PAK", d[0], d[1], d[2], d[3]);
}

const pack_index_t *pack_sd_index(void)
{
    return active;
}

static bool restore_index(void)
{
    if (nvs_open("pack_sync", NVS_READWRITE, &sync_settings) != ESP_OK) {
        return false;
    }
    uint32_t generation = 0;
    esp_err_t result = nvs_get_u32(sync_settings, "generation", &generation);
    if (result != ESP_OK && result != ESP_ERR_NVS_NOT_FOUND) {
        return false;
    }
    if (generation) {
        active = pack_index_load(index_path(generation), generation);
        if (!active && generation > 1) {
            ESP_LOGW(tag, "Invalid index, trying previous generation");
            active = pack_index_load(index_path(generation - 1), generation - 1);
        }
        if (active) {
            return true;
        }
        ESP_LOGE(tag, "No valid saved index; using built-in Packs");
    }
    active = pack_index_alloc(pack_count);
    if (!active) {
        return false;
    }
    active->count = pack_count;
    for (unsigned i = 0; i < pack_count; i++) {
        pack_header_t header;
        memcpy(&header, seeds[i].header, sizeof(header));
        pack_entry_t *entry = &active->rows[i];
        memcpy(entry->pack.id, header.id, sizeof(header.id));
        entry->pack.revision = header.revision;
        entry->bytes = header.bytes;
        entry->header_crc = esp_crc32_le(0, seeds[i].header, header_bytes);
        memcpy(entry->digest, seeds[i].sha256, sizeof(entry->digest));
    }
    return true;
}
#endif

esp_err_t pack_sd_mount(void)
{
    io_lock = xSemaphoreCreateMutex();
    if (!io_lock) {
        return ESP_ERR_NO_MEM;
    }
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    spi_bus_config_t bus = {
        .mosi_io_num = GPIO_NUM_11, .miso_io_num = GPIO_NUM_13, .sclk_io_num = GPIO_NUM_12,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = chunk,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(host.slot, &bus, SDSPI_DEFAULT_DMA), tag, "SPI");
    sdspi_device_config_t device = SDSPI_DEVICE_CONFIG_DEFAULT();
    // The CH422G holds EXIO4 low on this dedicated SPI bus.
    device.gpio_cs = SDSPI_SLOT_NO_CS;
    device.host_id = host.slot;
    const esp_vfs_fat_mount_config_t config = {.format_if_mount_failed = false, .max_files = 3};
    sdmmc_card_t *card;
    esp_err_t err = esp_vfs_fat_sdspi_mount("/sd", &host, &device, &config, &card);
    if (err != ESP_OK) {
        spi_bus_free(host.slot);
        return err;
    }
#ifdef CALENDAR_PACK_SYNC
    ESP_RETURN_ON_FALSE(restore_index(), ESP_FAIL, tag, "Pack index");
#endif
    mounted = true;
    ESP_LOGI(tag, "mounted sectors=%d clock_khz=%d packs=%u", card->csd.capacity, card->real_freq_khz,
             (unsigned)pack_sd_count());
    return ESP_OK;
}

static bool read_exact(FIL *file, void *data, unsigned size)
{
    uint8_t *dst = data;
    while (size) {
        UINT n = size > chunk ? chunk : size;
        UINT count;
        if (f_read(file, bounce, n, &count) != FR_OK || count != n) {
            return false;
        }
        memcpy(dst, bounce, n);
        dst += n;
        size -= n;
    }
    return true;
}

static bool write_exact(FIL *file, const uint8_t *data, unsigned size)
{
    while (size) {
        UINT n = size > chunk ? chunk : size;
        UINT written;
        memcpy(bounce, data, n);
        if (f_write(file, bounce, n, &written) != FR_OK || written != n) {
            ESP_LOGE(tag, "write failed at offset %u", (unsigned)f_tell(file));
            return false;
        }
        data += n;
        size -= n;
        vTaskDelay(1);
    }
    return true;
}

static bool verify_file(FIL *file, const char *path, const pack_seed_t *seed, uint8_t *buffer)
{
    if (f_open(file, path, FA_READ) != FR_OK) {
        return false;
    }
    mbedtls_sha256_context context;
    mbedtls_sha256_init(&context);
    bool ok = mbedtls_sha256_starts(&context, 0) == 0;
    while (ok && !f_eof(file)) {
        size_t left = f_size(file) - f_tell(file);
        size_t n = left < chunk ? left : chunk;
        ok = read_exact(file, buffer, n) && mbedtls_sha256_update(&context, buffer, n) == 0;
        vTaskDelay(1);
    }
    uint8_t digest[32];
    ok = ok && mbedtls_sha256_finish(&context, digest) == 0 && !memcmp(digest, seed->sha256, sizeof(digest));
    mbedtls_sha256_free(&context);
    return f_close(file) == FR_OK && ok;
}

static bool install_one(FIL *file, const pack_seed_t *seed, const uint8_t *artwork, size_t capacity,
                        uint8_t *buffer, bool create)
{
    char path[32], temp[32];
    snprintf(path, sizeof(path), "0:/LCD7P2/%s", seed->file);
    snprintf(temp, sizeof(temp), "0:/LCD7P2/%.8s.TMP", seed->file);
    if (!create || f_stat(path, NULL) != FR_NO_FILE) {
        return verify_file(file, path, seed, buffer);
    }
    // Only the test installer needs the Flash offsets. Pages use the on-card index after installation.
    pack_header_t header;
    memcpy(&header, seed->header, sizeof(header));
    if (f_open(file, temp, FA_CREATE_NEW | FA_WRITE) != FR_OK) {
        return false;
    }
    bool ok = write_exact(file, seed->header, header_bytes);
    unsigned count = 2 * images_per_period(header.format);
    for (unsigned i = 0; ok && i < count; i++) {
        unsigned offset = seed->offsets[i], bytes = header.images[i].bytes;
        ok = offset <= capacity && bytes <= capacity - offset &&
             write_exact(file, artwork + offset, bytes);
    }
    ok = f_close(file) == FR_OK && ok;
    if (!ok || !verify_file(file, temp, seed, buffer) || f_rename(temp, path) != FR_OK) {
        if (f_unlink(temp) != FR_OK) {
            ESP_LOGW(tag, "Incomplete file remains at %s", temp);
        }
        return false;
    }
    return true;
}

bool pack_sd_install(const uint8_t *artwork, size_t capacity, bool create)
{
    if (!mounted) {
        return false;
    }
    if (create) {
        FRESULT result = f_mkdir("0:/LCD7P2");
        if (result != FR_OK && result != FR_EXIST) {
            return false;
        }
    }
    xSemaphoreTake(io_lock, portMAX_DELAY);
    FIL *file = calloc(1, sizeof(*file));
    uint8_t *buffer = heap_caps_malloc(chunk, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool ok = file && buffer;
    for (unsigned i = 0; ok && i < pack_count; ++i) {
        int64_t start = esp_timer_get_time();
        ok = install_one(file, &seeds[i], artwork, capacity, buffer, create);
        ESP_LOGI(tag, "pack=%u name=%s sha256=%s elapsed_ms=%u", i + 1, seeds[i].file,
                 ok ? "match" : "failed", (unsigned)((esp_timer_get_time() - start) / 1000));
    }
    free(file);
    free(buffer);
    xSemaphoreGive(io_lock);
    return ok;
}

static image_asset_t descriptor(pack_image_t image)
{
    return (image_asset_t){image.offset, image.bytes, image.width, image.height};
}

static bool valid_header(const pack_header_t *h, uint32_t length)
{
    const unsigned stride = images_per_period(h->format);
    if (memcmp(h->magic, "LCDP", 4) || !stride || h->header_size != sizeof(*h) ||
        h->bytes != length || length < header_bytes || !h->revision || h->has_place > 1 ||
        !memchr(h->label, 0, sizeof(h->label)) || h->latitude < -90000000 || h->latitude > 90000000 ||
        h->longitude < -180000000 || h->longitude > 180000000) {
        return false;
    }
    size_t offset = header_bytes;
    for (unsigned i = 0; i < 2 * stride; i++) {
        const pack_image_t *image = &h->images[i];
        if (image->offset != offset || image->bytes < 4 || image->bytes > 512 * 1024 ||
            image->bytes > length - offset || image->reserved) {
            return false;
        }
        if (i % stride >= 3 && (i & 1)) {
            if (!image->width || !image->view_height || image->height < image->view_height ||
                image->x + image->width > 800 || image->y + image->view_height > 480 ||
                (size_t)image->width * image->height > 304 * 494) {
                return false;
            }
        } else if (image->width != 800 || image->height != 480 || image->x || image->y || image->view_height) {
            return false;
        }
        offset += image->bytes;
    }
    return offset == length;
}

static bool read_page(FIL *file, unsigned record, bool evening, unsigned image, pack_page_t *page)
{
    pack_header_t header;
    if (!read_exact(file, &header, sizeof(header)) || !valid_header(&header, f_size(file))) {
        return false;
    }
#ifdef CALENDAR_PACK_SYNC
    const pack_entry_t *entry = &active->rows[record];
    if (esp_crc32_le(0, (uint8_t *)&header, sizeof(header)) != entry->header_crc ||
        memcmp(header.id, entry->pack.id, 16) || header.revision != entry->pack.revision) {
        return false;
    }
#else
    if (memcmp(&header, seeds[record].header, sizeof(header))) {
        return false;
    }
#endif
    const bool album = image == 2;
    page->legacy_nav = album && header.format == 1;
    unsigned index = page->legacy_nav ? v1_ink : image;
    if (evening) {
        index += images_per_period(header.format);
    }
    const pack_image_t plate = header.images[index];
    const pack_image_t tracks = album ? header.images[index + 1] : (pack_image_t){0};
    if (plate.offset > header.bytes || plate.bytes > header.bytes - plate.offset ||
        tracks.bytes > header.bytes - plate.offset - plate.bytes ||
        (album && tracks.offset != plate.offset + plate.bytes) || f_lseek(file, plate.offset) != FR_OK) {
        return false;
    }
    const size_t bytes = plate.bytes + tracks.bytes;
    uint8_t *jpeg = heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!jpeg || !read_exact(file, jpeg, bytes) || esp_crc32_le(0, jpeg, plate.bytes) != plate.crc ||
        (album && esp_crc32_le(0, jpeg + plate.bytes, tracks.bytes) != tracks.crc)) {
        free(jpeg);
        return false;
    }
    page->jpeg = jpeg;
    page->plate = descriptor(plate);
    if (album) {
        page->album = (album_asset_t){page->plate, descriptor(tracks), tracks.x, tracks.y, tracks.view_height};
    }
    if (header.has_place) {
        memcpy(page->label, header.label, sizeof(page->label));
        page->place = (somewhere_place_t){header.latitude / 1e6, header.longitude / 1e6, page->label};
    }
    return true;
}

size_t pack_sd_count(void)
{
#ifdef CALENDAR_PACK_SYNC
    if (active) {
        return active->count;
    }
#endif
    return pack_count;
}

void pack_sd_catalog(pool_item_t *items)
{
    xSemaphoreTake(io_lock, portMAX_DELAY);
#ifdef CALENDAR_PACK_SYNC
    pack_index_items(active, items);
    for (unsigned i = 0; i < active->count; ++i) {
        char path[32];
        entry_path(path, &active->rows[i]);
        FILINFO info;
        if (f_stat(path, &info) != FR_OK || info.fsize != active->rows[i].bytes || (info.fattrib & AM_DIR)) {
            items[i].available = false;
        }
    }
#else
    for (unsigned i = 0; i < pack_count; ++i) {
        pack_header_t header;
        memcpy(&header, seeds[i].header, sizeof(header));
        memcpy(items[i].pack.id, header.id, sizeof(header.id));
        items[i].pack.revision = header.revision;
        char path[32];
        snprintf(path, sizeof(path), "0:/LCD7P2/%s", seeds[i].file);
        FILINFO info;
        items[i].available = f_stat(path, &info) == FR_OK && info.fsize == header.bytes &&
                             !(info.fattrib & AM_DIR);
    }
#endif
    xSemaphoreGive(io_lock);
}

bool pack_sd_read(unsigned number, bool evening, unsigned image, pack_page_t *page)
{
    if (!mounted || !number || number > pack_sd_count() || image > 2) {
        return false;
    }
    const unsigned index = number - 1;
    char path[32];
#ifdef CALENDAR_PACK_SYNC
    entry_path(path, &active->rows[index]);
#else
    snprintf(path, sizeof(path), "0:/LCD7P2/%s", seeds[index].file);
#endif
    xSemaphoreTake(io_lock, portMAX_DELAY);
    FIL *file = calloc(1, sizeof(*file));
    if (!file || f_open(file, path, FA_READ) != FR_OK) {
        free(file);
        xSemaphoreGive(io_lock);
        return false;
    }
    bool ok = read_page(file, index, evening, image, page);
    if (f_close(file) != FR_OK && ok) {
        free(page->jpeg);
        ok = false;
    }
    free(file);
    xSemaphoreGive(io_lock);
    page->number = index + 1;
    return ok;
}

#ifdef CALENDAR_PACK_SYNC
static bool validate_image(const pack_image_t *image, uint8_t *jpeg, uint8_t *pixels)
{
    if (esp_crc32_le(0, jpeg, image->bytes) != image->crc || jpeg[0] != 0xff || jpeg[1] != 0xd8 ||
        jpeg[image->bytes - 2] != 0xff || jpeg[image->bytes - 1] != 0xd9) {
        return false;
    }
    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_dec_handle_t decoder;
    if (jpeg_dec_open(&config, &decoder) != JPEG_ERR_OK) {
        return false;
    }
    jpeg_dec_io_t io = {.inbuf = jpeg, .inbuf_len = image->bytes, .outbuf = pixels};
    jpeg_dec_header_info_t info;
    int bytes;
    bool ok = jpeg_dec_parse_header(decoder, &io, &info) == JPEG_ERR_OK &&
              info.width == image->width && info.height == image->height &&
              jpeg_dec_get_outbuf_len(decoder, &bytes) == JPEG_ERR_OK && bytes > 0 && bytes <= 800 * 480 * 2 &&
              jpeg_dec_process(decoder, &io) == JPEG_ERR_OK;
    jpeg_dec_close(decoder);
    return ok;
}

static bool verify_upload(const char *path, const pack_entry_t *entry)
{
    FIL *file = calloc(1, sizeof(*file));
    if (!file || f_open(file, path, FA_READ) != FR_OK) {
        free(file);
        return false;
    }
    pack_header_t header;
    xSemaphoreTake(io_lock, portMAX_DELAY);
    bool ok = read_exact(file, &header, sizeof(header)) && f_size(file) == entry->bytes &&
              valid_header(&header, entry->bytes) && !memcmp(entry->pack.id, header.id, 16) &&
              entry->pack.revision == header.revision &&
              esp_crc32_le(0, (uint8_t *)&header, sizeof(header)) == entry->header_crc;
    xSemaphoreGive(io_lock);
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    ok = ok && mbedtls_sha256_starts(&sha, 0) == 0 &&
         mbedtls_sha256_update(&sha, (uint8_t *)&header, sizeof(header)) == 0;
    // Never borrow a live LCD or neighbor buffer while the user can still turn pages.
    uint8_t *pixels = ok ? heap_caps_aligned_alloc(16, 800 * 480 * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    ok = ok && pixels;
    for (unsigned i = 0; ok && i < 2 * images_per_period(header.format); ++i) {
        const pack_image_t *image = &header.images[i];
        uint8_t *jpeg = heap_caps_aligned_alloc(16, image->bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        for (size_t pos = 0; jpeg && ok && pos < image->bytes; pos += chunk) {
            unsigned n = image->bytes - pos > chunk ? chunk : image->bytes - pos;
            xSemaphoreTake(io_lock, portMAX_DELAY);
            ok = read_exact(file, jpeg + pos, n);
            xSemaphoreGive(io_lock);
        }
        ok = ok && jpeg && mbedtls_sha256_update(&sha, jpeg, image->bytes) == 0 && validate_image(image, jpeg, pixels);
        free(jpeg);
        if (!ok) {
            ESP_LOGE(tag, "Upload validation failed at image %u", i);
        }
        vTaskDelay(1);
    }
    uint8_t digest[32];
    ok = ok && mbedtls_sha256_finish(&sha, digest) == 0 && !memcmp(entry->digest, digest, sizeof(digest));
    mbedtls_sha256_free(&sha);
    free(pixels);
    ok = f_close(file) == FR_OK && ok;
    free(file);
    return ok;
}

bool pack_sd_probe(const pack_entry_t *entry, bool *ready)
{
    char path[32];
    entry_path(path, entry);
    FRESULT status = f_stat(path, NULL);
    *ready = status == FR_OK && verify_upload(path, entry);
    return status == FR_NO_FILE || *ready;
}

bool pack_sd_upload(const pack_entry_t *entry, pack_receive_t receive, void *context)
{
    char path[32], temp[32];
    entry_path(path, entry);
    snprintf(temp, sizeof(temp), "0:/LCD7P2/%08X.TMP", (unsigned)esp_random());
    FIL *file = calloc(1, sizeof(*file));
    uint8_t *buffer = heap_caps_malloc(chunk, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!file || !buffer || f_open(file, temp, FA_CREATE_NEW | FA_WRITE) != FR_OK) {
        free(file);
        free(buffer);
        return false;
    }
    bool ok = true;
    for (size_t pos = 0; ok && pos < entry->bytes; pos += chunk) {
        size_t n = entry->bytes - pos > chunk ? chunk : entry->bytes - pos;
        size_t used = 0;
        while (used < n) {
            int got = receive(context, buffer + used, n - used);
            if (got <= 0) {
                ok = false;
                break;
            }
            used += got;
        }
        if (ok) {
            xSemaphoreTake(io_lock, portMAX_DELAY);
            ok = write_exact(file, buffer, n);
            xSemaphoreGive(io_lock);
        }
    }
    ok = f_close(file) == FR_OK && ok;
    free(file);
    free(buffer);
    if (!ok || !verify_upload(temp, entry) || f_rename(temp, path) != FR_OK) {
        if (f_unlink(temp) != FR_OK) {
            ESP_LOGW(tag, "Incomplete transfer remains at %s", temp);
        }
        return false;
    }
    return true;
}

bool pack_sd_activate(pack_index_t *next)
{
    // The display task has drained the prefetch worker. Only swap tables at this boundary.
    if (next->generation != active->generation + 1) {
        return false;
    }
    pool_item_t *items = calloc(next->count, sizeof(*items));
    if (!items) {
        return false;
    }
    pack_index_items(next, items);
    // After committing the selector there must be no allocation or validation left that could fail.
    if (!player_prepare_catalog(items, next->count) || !pack_index_save(index_path(next->generation), next) ||
        nvs_set_u32(sync_settings, "generation", next->generation) != ESP_OK || nvs_commit(sync_settings) != ESP_OK) {
        free(items);
        return false;
    }
    player_activate_catalog(items, next->count);
    free(active);
    active = next;
    ESP_LOGI(tag, "Activated generation=%u records=%u", (unsigned)active->generation, (unsigned)active->count);
    return true;
}
#endif
