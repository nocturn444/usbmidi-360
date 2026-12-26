cmake_minimum_required(VERSION 3.20)
project(usbmidi_360 C)

set(USBMIDI_TARGET "HOST" CACHE STRING "Build target (HOST or CONSOLE)")
set_property(CACHE USBMIDI_TARGET PROPERTY STRINGS HOST CONSOLE)

if(NOT USBMIDI_TARGET STREQUAL "HOST" AND NOT USBMIDI_TARGET STREQUAL "CONSOLE")
    message(FATAL_ERROR "Invalid USBMIDI_TARGET '${USBMIDI_TARGET}': expected HOST or CONSOLE")
endif()

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(USBMIDI_TARGET STREQUAL "CONSOLE")
    set(CMAKE_C_EXTENSIONS ON)
else()
    set(CMAKE_C_EXTENSIONS OFF)
endif()

add_library(usbmidi_core STATIC
    core/usbmidi_proto.c
)
target_include_directories(usbmidi_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/core
)
target_compile_options(usbmidi_core PRIVATE -Wall -Wextra -Werror)

if(USBMIDI_TARGET STREQUAL "CONSOLE")
    target_compile_options(usbmidi_core PRIVATE
        -msoft-float
        -mno-altivec
        -fno-tree-loop-distribute-patterns
    )

    set(USBMIDI_TITLE_ID "0xFFFF0362" CACHE STRING "Xbox 360 Title ID")
    set(USBMIDI_NAME "USB-MIDI 360" CACHE STRING "Xbox 360 XEX Title Name")

    if(NOT USBMIDI_TITLE_ID MATCHES "^0[xX][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f]$")
        message(FATAL_ERROR "Invalid USBMIDI_TITLE_ID '${USBMIDI_TITLE_ID}': expected 8-digit hex like 0xFFFF0362")
    endif()
    if(NOT USBMIDI_NAME OR USBMIDI_NAME STREQUAL "")
        message(FATAL_ERROR "USBMIDI_NAME must not be empty")
    endif()

    # CRITICAL: platform/xbox360/main.c MUST be the VERY FIRST source file
    # to avoid elf2xex section .init overlapping PE headers.
    add_executable(usbmidi_monitor
        platform/xbox360/main.c
        platform/xbox360/usbd_midi_360.c
    )
    target_link_libraries(usbmidi_monitor PRIVATE usbmidi_core)
    target_compile_options(usbmidi_monitor PRIVATE -Wall -Wextra -Werror)
    set_source_files_properties(platform/xbox360/usbd_midi_360.c PROPERTIES
        COMPILE_OPTIONS "-msoft-float;-mno-altivec;-fno-tree-loop-distribute-patterns"
    )

    xsdk_add_xex(usbmidi_monitor TITLE_ID ${USBMIDI_TITLE_ID} NAME "${USBMIDI_NAME}")

    add_library(usbmidi_360 OBJECT
        core/usbmidi_proto.c
        platform/xbox360/usbd_midi_360.c
        platform/xbox360/plugin_main.c
    )
    target_include_directories(usbmidi_360 PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/core
        ${CMAKE_CURRENT_SOURCE_DIR}/platform/xbox360
    )
    target_compile_options(usbmidi_360 PRIVATE -Wall -Wextra -Werror)
    xsdk_add_plugin(usbmidi_360 BASE 0x91440000)
elseif(USBMIDI_TARGET STREQUAL "HOST")
    enable_testing()

    add_executable(test_usbmidi_proto
        tests/host/test_usbmidi_proto.c
    )
    target_link_libraries(test_usbmidi_proto PRIVATE usbmidi_core)
    target_compile_options(test_usbmidi_proto PRIVATE -Wall -Wextra -Werror)
    add_test(NAME test_usbmidi_proto COMMAND test_usbmidi_proto)
endif()
