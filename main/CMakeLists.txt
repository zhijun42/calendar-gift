idf_component_register(SRCS "calendar.c" INCLUDE_DIRS "."
    REQUIRES esp_driver_gpio esp_driver_i2c esp_driver_uart esp_driver_usb_serial_jtag esp_lcd esp_timer nvs_flash
    EMBED_FILES "calendar_assets.bin")
