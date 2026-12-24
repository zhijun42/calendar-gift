#include "wifi_station.h"

#include <stdlib.h>
#include <string.h>
#include "esp_check.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "mdns.h"

typedef struct {
    char ssid[33];
    char password[65];
} profile_t;

enum { GOT_IP = BIT0, LOST_WIFI = BIT1, SCANNED = BIT2 };
static const char *tag = "station";
static nvs_handle_t settings;
static EventGroupHandle_t events;
static profile_t profiles[wifi_profile_limit];
static profile_t target;
static station_view_t view;
static bool manual;
static bool scan_requested;
static bool scan_running;
static unsigned next_saved;
static int64_t join_deadline;
static int64_t scan_deadline;
static int64_t retry_at;

const station_view_t *station_view(void)
{
    return &view;
}

static int saved_index(const char *ssid)
{
    for (int i = 0; i < wifi_profile_limit && profiles[i].ssid[0]; ++i) {
        if (strcmp(profiles[i].ssid, ssid) == 0) {
            return i;
        }
    }
    return -1;
}

static esp_err_t remember(const profile_t *profile)
{
    int index = saved_index(profile->ssid);
    if (index == 0 && !strcmp(profile->password, profiles[0].password)) {
        return ESP_OK;
    }
    profile_t updated[wifi_profile_limit];
    memcpy(updated, profiles, sizeof(updated));
    if (index < 0) {
        index = wifi_profile_limit - 1;
    }
    memmove(updated + 1, profiles, index * sizeof(*profile));
    updated[0] = *profile;
    ESP_RETURN_ON_ERROR(nvs_set_blob(settings, "networks", updated, sizeof(updated)), tag, "Write networks");
    ESP_RETURN_ON_ERROR(nvs_commit(settings), tag, "Save networks");
    memcpy(profiles, updated, sizeof(updated));
    view.configured = true;
    return ESP_OK;
}

static esp_err_t load_profiles(void)
{
    size_t size = sizeof(profiles);
    esp_err_t err = nvs_get_blob(settings, "networks", profiles, &size);
    if (err == ESP_OK && size == sizeof(profiles)) {
        for (unsigned i = 0; i < wifi_profile_limit; ++i) {
            profiles[i].ssid[32] = 0;
            profiles[i].password[64] = 0;
        }
        view.configured = profiles[0].ssid[0] != 0;
        return ESP_OK;
    }
    if (err != ESP_ERR_NVS_NOT_FOUND) {
        return ESP_ERR_INVALID_STATE;
    }
    // Both previous firmware versions stored the same 32-byte SSID and 64-byte password prefix.
    uint8_t old[121];
    size = sizeof(old);
    err = nvs_get_blob(settings, "frame_net", old, &size);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (err != ESP_OK || (size != 96 && size != sizeof(old))) {
        return ESP_ERR_INVALID_STATE;
    }
    profile_t profile = {0};
    memcpy(profile.ssid, old, 32);
    memcpy(profile.password, old + 32, 64);
    ESP_RETURN_ON_ERROR(remember(&profile), tag, "Migrate network");
    ESP_RETURN_ON_ERROR(nvs_erase_key(settings, "frame_net"), tag, "Retire previous record");
    return nvs_commit(settings);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(events, GOT_IP);
#ifdef CALENDAR_MAC_IPV6_TEST
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_netif_create_ip6_linklocal(esp_netif_get_handle_from_ifkey("WIFI_STA_DEF")));
#endif
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupSetBits(events, LOST_WIFI);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        xEventGroupSetBits(events, SCANNED);
    }
}

static bool add_network(const char *ssid, bool open, int rssi)
{
    if (!ssid[0] || strpbrk(ssid, "\r\n") || view.count >= sizeof(view.entries) / sizeof(view.entries[0])) {
        return false;
    }
    for (size_t i = 0; i < view.count; ++i) {
        if (!strcmp(view.entries[i].ssid, ssid)) {
            return false;
        }
    }
    wifi_entry_t *item = &view.entries[view.count++];
    strlcpy(item->ssid, ssid, sizeof(item->ssid));
    item->open = open;
    item->saved = saved_index(ssid) >= 0;
    item->rssi = rssi;
    return true;
}

static void finish_scan(bool completed)
{
    uint16_t count = wifi_scan_limit;
    wifi_ap_record_t *aps = completed ? calloc(count, sizeof(*aps)) : NULL;
    view.scan_failed = !aps || esp_wifi_scan_get_ap_records(&count, aps) != ESP_OK;
    if (view.scan_failed) {
        esp_wifi_clear_ap_list();
        count = 0;
    }
    view.count = 0;
    for (int i = 0; i < wifi_profile_limit && profiles[i].ssid[0]; ++i) {
        add_network(profiles[i].ssid, !profiles[i].password[0], 0);
    }
    for (int i = 0; i < count; ++i) {
        const char *name = (const char *)aps[i].ssid;
        bool open = aps[i].authmode == WIFI_AUTH_OPEN;
        if (open || aps[i].authmode == WIFI_AUTH_WPA2_PSK || aps[i].authmode == WIFI_AUTH_WPA_WPA2_PSK ||
            aps[i].authmode == WIFI_AUTH_WPA3_PSK || aps[i].authmode == WIFI_AUTH_WPA2_WPA3_PSK) {
            add_network(name, open, aps[i].rssi);
        }
    }
    free(aps);
    scan_running = false;
    view.scanning = false;
    ++view.revision;
    ESP_LOGI(tag, "Scan %s, %u networks", view.scan_failed ? "failed" : "ready", (unsigned)view.count);
}

void station_scan(void)
{
    if (events && !view.scanning && !manual) {
        scan_requested = true;
        view.scanning = true;
        view.result = JOIN_NONE;
        ++view.revision;
    }
}

static void disconnect_station(void)
{
    // Drain the last disconnect before trying a different password for the same SSID.
    xEventGroupClearBits(events, LOST_WIFI | GOT_IP);
    if (esp_wifi_disconnect() == ESP_OK && (join_deadline || view.connected[0])) {
        xEventGroupWaitBits(events, LOST_WIFI, pdTRUE, pdFALSE, pdMS_TO_TICKS(1200));
    }
    xEventGroupClearBits(events, LOST_WIFI | GOT_IP);
    view.connected[0] = 0;
    join_deadline = 0;
}

static void retry_later(void)
{
    join_deadline = 0;
    view.connected[0] = 0;
    if (manual) {
        view.result = JOIN_FAILED;
        ESP_LOGW(tag, "Wi-Fi setup failed");
        manual = false;
        next_saved = 0;
    }
    retry_at = esp_timer_get_time() + 5000000;
    ++view.revision;
}

static void start_join(const profile_t *network, bool requested)
{
    target = *network;
    manual = requested;
    retry_at = 0;
    wifi_config_t wifi = {0};
    memcpy(wifi.sta.ssid, network->ssid, strlen(network->ssid));
    memcpy(wifi.sta.password, network->password, strlen(network->password));
    wifi.sta.threshold.authmode = network->password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wifi.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    wifi.sta.pmf_cfg.capable = true;
    xEventGroupClearBits(events, GOT_IP | LOST_WIFI);
    if (esp_wifi_set_config(WIFI_IF_STA, &wifi) != ESP_OK || esp_wifi_connect() != ESP_OK) {
        retry_later();
        return;
    }
    join_deadline = esp_timer_get_time() + 15000000;
}

bool station_join(const char *ssid, const char *password)
{
    if (!events || !ssid || !*ssid || strlen(ssid) > 32 || manual || view.scanning) {
        return false;
    }
    profile_t network = {0};
    if (!password) {
        int index = saved_index(ssid);
        if (index < 0) {
            return false;
        }
        network = profiles[index];
    } else {
        size_t length = strlen(password);
        if ((length > 0 && length < 8) || length > 64 ||
            (length == 64 && strspn(password, "0123456789abcdefABCDEF") != 64)) {
            return false;
        }
        strcpy(network.ssid, ssid);
        strcpy(network.password, password);
    }
    disconnect_station();
    view.result = JOIN_BUSY;
    ++view.revision;
    start_join(&network, true);
    return true;
}

void station_cancel(void)
{
    if (manual) {
        disconnect_station();
        manual = false;
        next_saved = 0;
        retry_at = esp_timer_get_time();
    }
    view.result = JOIN_NONE;
    ++view.revision;
}

static void confirm_address(void)
{
    wifi_ap_record_t current;
    esp_netif_ip_info_t ip;
    if (esp_wifi_sta_get_ap_info(&current) != ESP_OK || strcmp(target.ssid, (char *)current.ssid) ||
        esp_netif_get_ip_info(esp_netif_get_handle_from_ifkey("WIFI_STA_DEF"), &ip) != ESP_OK || !ip.ip.addr) {
        return;
    }
    join_deadline = 0;
    strlcpy(view.connected, target.ssid, sizeof(view.connected));
    esp_err_t err = remember(&target);
    if (manual) {
        view.result = err == ESP_OK ? JOIN_SUCCESS : JOIN_SAVE_FAILED;
        if (err == ESP_OK) {
            ESP_LOGI(tag, "Wi-Fi configuration saved");
        } else {
            ESP_LOGE(tag, "Wi-Fi setup failed: storage");
        }
        manual = false;
    }
    ++view.revision;
    ESP_LOGI(tag, "Ready http://calendar-gift.local/ IP=" IPSTR, IP2STR(&ip.ip));
}

void station_poll(void)
{
    if (!events) {
        return;
    }
    int64_t now = esp_timer_get_time();
    EventBits_t bits = xEventGroupClearBits(events, GOT_IP | LOST_WIFI | SCANNED);
    if (bits & LOST_WIFI) {
        retry_later();
    } else if (bits & GOT_IP) {
        confirm_address();
    }
    if (join_deadline && now >= join_deadline) {
        disconnect_station();
        retry_later();
    }
    if (scan_running && ((bits & SCANNED) || now >= scan_deadline)) {
        if (!(bits & SCANNED)) {
            esp_wifi_scan_stop();
        }
        finish_scan((bits & SCANNED) != 0);
    }
    if (scan_requested && !join_deadline) {
        scan_requested = false;
        esp_err_t err = esp_wifi_scan_start(NULL, false);
        if (err != ESP_OK) {
            finish_scan(false);
        } else {
            scan_running = true;
            scan_deadline = now + 10000000;
        }
    }
    if (!view.scanning && !view.connected[0] && !join_deadline && view.configured && now >= retry_at) {
        if (next_saved >= wifi_profile_limit || !profiles[next_saved].ssid[0]) {
            next_saved = 0;
        }
        start_join(&profiles[next_saved++], false);
    }
}

static bool unhex(const char *text, uint8_t *dst, size_t capacity)
{
    size_t n = strlen(text);
    if (!n || n % 2 || n > capacity * 2 || strspn(text, "0123456789abcdef") != n) {
        return false;
    }
    for (size_t i = 0; i < n; i += 2) {
        char byte[] = {text[i], text[i + 1], 0};
        dst[i / 2] = strtoul(byte, NULL, 16);
        if (!dst[i / 2]) {
            return false;
        }
    }
    return true;
}

esp_err_t station_usb_setup(char *args)
{
    char *ssid = strsep(&args, " ");
    profile_t profile = {0};
    if (!ssid || !args || !unhex(ssid, (uint8_t *)profile.ssid, 32) || strlen(args) < 16 ||
        !unhex(args, (uint8_t *)profile.password, 63)) {
        return ESP_ERR_INVALID_ARG;
    }
    return station_join(profile.ssid, profile.password) ? ESP_OK : ESP_FAIL;
}

esp_err_t station_start(nvs_handle_t handle)
{
    settings = handle;
    ESP_RETURN_ON_ERROR(load_profiles(), tag, "Read saved networks");
    ESP_RETURN_ON_ERROR(esp_netif_init(), tag, "Netif");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), tag, "Event loop");
    ESP_RETURN_ON_FALSE(esp_netif_create_default_wifi_sta(), ESP_ERR_NO_MEM, tag, "Station interface");
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init), tag, "Wi-Fi driver");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), tag, "Wi-Fi storage");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), tag, "Station mode");
    events = xEventGroupCreate();
    ESP_RETURN_ON_FALSE(events, ESP_ERR_NO_MEM, tag, "Wi-Fi events");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL), tag, "Wi-Fi events");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL), tag, "IP events");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), tag, "Station start");
    if (mdns_init() == ESP_OK) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(mdns_hostname_set("calendar-gift"));
    }
    return ESP_OK;
}
