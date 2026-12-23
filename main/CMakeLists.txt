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
