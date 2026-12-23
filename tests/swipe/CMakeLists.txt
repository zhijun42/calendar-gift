cmake_minimum_required(VERSION 3.18)
project(calendar_swipe_test C)
enable_testing()

add_executable(swipe_test swipe_test.c ../../main/swipe.c)
target_include_directories(swipe_test PRIVATE ../../main)
add_test(NAME gestures COMMAND swipe_test gestures)
add_test(NAME scanlines COMMAND swipe_test scanlines)
