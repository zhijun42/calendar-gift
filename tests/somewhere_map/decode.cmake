set(expected "https://maps.apple.com/place?coordinate=34.036768,-118.676166&name=Malibu%20Pier&map=hybrid")
foreach(image malibu.pgm screen.pgm)
    execute_process(COMMAND "${ZBARIMG}" --quiet --raw "${image}"
        RESULT_VARIABLE result OUTPUT_VARIABLE decoded OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT result STREQUAL "0" OR NOT decoded STREQUAL expected)
        message(FATAL_ERROR "QR decode failed for ${image} (zbarimg ${result}), got '${decoded}'")
    endif()
endforeach()
