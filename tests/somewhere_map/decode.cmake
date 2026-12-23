execute_process(COMMAND "${ZBARIMG}" --quiet --raw malibu.pgm
    RESULT_VARIABLE result OUTPUT_VARIABLE decoded OUTPUT_STRIP_TRAILING_WHITESPACE)
set(expected "https://maps.apple.com/place?coordinate=34.036768,-118.676166&name=Malibu%20Pier&map=hybrid")
if(NOT result STREQUAL "0" OR NOT decoded STREQUAL expected)
    message(FATAL_ERROR "QR decode failed (zbarimg ${result}), got '${decoded}'")
endif()
