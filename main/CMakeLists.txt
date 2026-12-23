idf_component_register(SRCS "calendar.c" "somewhere_map.c" INCLUDE_DIRS "."
    REQUIRES esp_driver_gpio esp_driver_i2c esp_driver_uart esp_driver_usb_serial_jtag esp_lcd esp_timer nvs_flash
    EMBED_FILES "calendar_assets.bin")

# The encoder's info log would expose the entire map URL and its coordinates on UART.
idf_component_get_property(qr_lib espressif__qrcode COMPONENT_LIB)
target_compile_definitions(${qr_lib} PRIVATE LOG_LOCAL_LEVEL=ESP_LOG_WARN)
