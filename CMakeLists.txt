cmake_minimum_required(VERSION 3.16)

project(light_printer_maintenance
    VERSION 2.0.0
    DESCRIPTION "Read-Only Windows USB / IEEE 1284.4 (D4) diagnostic utility for Epson L4150"
    LANGUAGES C CXX
)

if(NOT WIN32)
    message(FATAL_ERROR "light_printer_maintenance targets Windows (Win32 SetupAPI / usbprint.sys).")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Pure C static library for low-level Win32 USB I/O (linked to C++ strictly via extern "C")
add_library(usb_transport STATIC
    src/usb_transport.c
    include/usb_transport.h
)

target_include_directories(usb_transport
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_definitions(usb_transport
    PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
)

target_link_libraries(usb_transport
    PUBLIC
        setupapi
)

# Modern C++20 Read-Only D4 diagnostic application
add_executable(light_printer_maintenance
    src/d4_transport.cpp
    src/epson_protocol.cpp
    src/main.cpp
    include/d4_transport.hpp
    include/epson_protocol.hpp
)

target_include_directories(light_printer_maintenance
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_definitions(light_printer_maintenance
    PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
)

target_link_libraries(light_printer_maintenance
    PRIVATE
        usb_transport
)

if(MSVC)
    target_compile_options(usb_transport PRIVATE /W4 /utf-8 /D_CRT_SECURE_NO_WARNINGS)
    target_compile_options(light_printer_maintenance PRIVATE /W4 /utf-8 /EHsc /D_CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(usb_transport PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(light_printer_maintenance PRIVATE -Wall -Wextra -Wpedantic)
    if(MINGW)
        target_link_options(light_printer_maintenance PRIVATE -static-libgcc -static-libstdc++)
    endif()
endif()