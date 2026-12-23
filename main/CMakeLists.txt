idf_component_register(SRCS "calendar.c" "swipe.c" "somewhere_map.c" "photo_store.c" "photo_server.c" "wifi_station.c" "wifi_ui.c" INCLUDE_DIRS "."
    REQUIRES esp_driver_gpio esp_driver_i2c esp_driver_uart esp_driver_usb_serial_jtag esp_lcd esp_timer nvs_flash
             esp_wifi esp_event esp_netif esp_http_server esp_partition)

# The encoder's info log would expose the entire map URL and its coordinates on UART.
idf_component_get_property(qr_lib espressif__qrcode COMPONENT_LIB)
target_compile_definitions(${qr_lib} PRIVATE LOG_LOCAL_LEVEL=ESP_LOG_WARN)

# With PSRAM XIP, embedding the artwork would leave too little working memory for Wi-Fi and photo decoding.
set(artwork "${CMAKE_CURRENT_SOURCE_DIR}/calendar_assets.bin")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${artwork}")
file(SIZE "${artwork}" artwork_size)
partition_table_get_partition_info(artwork_capacity "--partition-name artwork" "size")
if(artwork_size GREATER artwork_capacity)
    message(FATAL_ERROR "Calendar artwork exceeds the artwork partition")
endif()
target_compile_definitions(${COMPONENT_LIB} PRIVATE ARTWORK_BYTES=${artwork_size})
esptool_py_flash_to_partition(flash artwork "${artwork}")

if(CALENDAR_PACK_DIR)
    target_sources(${COMPONENT_LIB} PRIVATE pack_sd.c)
    target_include_directories(${COMPONENT_LIB} PRIVATE "${CALENDAR_PACK_DIR}")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CALENDAR_PACK_TEST=1)
    target_link_libraries(${COMPONENT_LIB} PRIVATE idf::fatfs idf::mbedtls)
    option(CALENDAR_PACK_POOL "Choose one Pack per display day and persist its identity" ON)
    if(CALENDAR_PACK_POOL)
        target_sources(${COMPONENT_LIB} PRIVATE pack_pool.c pack_player.c)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE CALENDAR_PACK_POOL=1)
        if(CALENDAR_POOL_SANDBOX)
            if(NOT CALENDAR_POOL_SANDBOX MATCHES "^T[0-9A-F]+$" OR CALENDAR_POOL_SANDBOX MATCHES ".........")
                message(FATAL_ERROR "Use an isolated FAT short name, e.g. T1234567")
            endif()
            target_compile_definitions(${COMPONENT_LIB} PRIVATE CALENDAR_POOL_SANDBOX="${CALENDAR_POOL_SANDBOX}")
        endif()
    endif()
endif()
