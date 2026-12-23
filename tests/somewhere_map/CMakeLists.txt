cmake_minimum_required(VERSION 3.18)
project(somewhere_map_test C)
enable_testing()

set(ROOT "${CMAKE_CURRENT_LIST_DIR}/../..")
set(IDF_BUILD_DIR "${ROOT}/build" CACHE PATH "ESP-IDF firmware build directory")
set(QR "${ROOT}/managed_components/espressif__qrcode")
add_executable(map_test map_test.c "${ROOT}/main/somewhere_map.c"
    "${QR}/esp_qrcode_main.c" "${QR}/esp_qrcode_wrapper.c" "${QR}/qrcodegen.c")
target_include_directories(map_test PRIVATE . "${ROOT}/main" "${QR}/include"
    "$ENV{IDF_PATH}/components/esp_common/include" "${IDF_BUILD_DIR}/config")
add_test(NAME map_urls COMMAND map_test urls)
add_test(NAME map_render COMMAND map_test render)

find_program(ZBARIMG zbarimg)
if(ZBARIMG)
    add_test(NAME map_decode COMMAND "${CMAKE_COMMAND}" "-DZBARIMG=${ZBARIMG}"
        -P "${CMAKE_CURRENT_LIST_DIR}/decode.cmake")
    set_tests_properties(map_render PROPERTIES FIXTURES_SETUP map_image)
    set_tests_properties(map_decode PROPERTIES FIXTURES_REQUIRED map_image)
endif()
