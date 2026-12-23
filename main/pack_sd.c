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

enum { header_bytes = 1024, images_per_period = 14, image_count = 28, chunk = 8192 };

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
    pack_image_t images[image_count];
    uint8_t padding[244];
} pack_header_t;

_Static_assert(sizeof(pack_image_t) == 24 && sizeof(pack_header_t) == header_bytes, "LCDP v1 layout");

typedef struct {
    char file[13];
    uint8_t sha256[32];
    uint32_t offsets[image_count];
    uint8_t header[header_bytes];
} pack_seed_t;

#include "pack_seeds.h"

static const char *tag = "pack_sd";
static bool mounted;
static SemaphoreHandle_t io_lock;
// Flash and PSRAM addresses can force the SD driver into single-sector transfers.
static DMA_ATTR uint8_t bounce[chunk];
static const unsigned pack_count = sizeof(seeds) / sizeof(seeds[0]);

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
    mounted = true;
    ESP_LOGI(tag, "mounted sectors=%d clock_khz=%d packs=%u", card->csd.capacity, card->real_freq_khz, pack_count);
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
    for (unsigned i = 0; ok && i < image_count; i++) {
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

static bool read_page(FIL *file, const pack_seed_t *seed, unsigned index, bool album, pack_page_t *page)
{
    pack_header_t header;
    // The local test catalog pins the complete index, including the per-image checksums.
    if (!read_exact(file, &header, sizeof(header)) || memcmp(&header, seed->header, sizeof(header)) ||
        memcmp(header.magic, "LCDP", 4) || header.format != 1 || header.header_size != sizeof(header) ||
        f_size(file) != header.bytes) {
        return false;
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
    return pack_count;
}

void pack_sd_catalog(pool_item_t *items)
{
    xSemaphoreTake(io_lock, portMAX_DELAY);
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
    xSemaphoreGive(io_lock);
}

bool pack_sd_read(unsigned number, bool evening, unsigned image, pack_page_t *page)
{
    if (!mounted || !number || number > pack_count || image >= images_per_period || (image >= 2 && image % 2)) {
        return false;
    }
    const unsigned index = number - 1;
    const pack_seed_t *seed = &seeds[index];
    char path[32];
    snprintf(path, sizeof(path), "0:/LCD7P2/%s", seed->file);
    xSemaphoreTake(io_lock, portMAX_DELAY);
    FIL *file = calloc(1, sizeof(*file));
    if (!file || f_open(file, path, FA_READ) != FR_OK) {
        free(file);
        xSemaphoreGive(io_lock);
        return false;
    }
    unsigned entry = (evening ? images_per_period : 0) + image;
    bool ok = read_page(file, seed, entry, image >= 2, page);
    if (f_close(file) != FR_OK && ok) {
        free(page->jpeg);
        ok = false;
    }
    free(file);
    xSemaphoreGive(io_lock);
    page->number = index + 1;
    return ok;
}
