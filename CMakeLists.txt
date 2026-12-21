cmake_minimum_required(VERSION 3.20)
project(besta_emu LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/O2 /W3 /utf-8 /EHsc /DUNICODE /D_UNICODE /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS)
endif()

set(UNICORN_ROOT "" CACHE PATH "Path to Unicorn 2.x directory containing include/ and lib/")
if(NOT UNICORN_ROOT)
    if(DEFINED ENV{UNICORN_ROOT} AND NOT "$ENV{UNICORN_ROOT}" STREQUAL "")
        set(UNICORN_ROOT "$ENV{UNICORN_ROOT}")
    else()
        set(UNICORN_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/unicorn")
    endif()
endif()

set(UNICORN_INC "${UNICORN_ROOT}/include")
if(NOT EXISTS "${UNICORN_INC}/unicorn/unicorn.h")
    message(FATAL_ERROR
        "Unicorn 2.x headers not found at '${UNICORN_INC}/unicorn/unicorn.h'. "
        "Pass -DUNICORN_ROOT=<path>, set the UNICORN_ROOT environment variable, "
        "or place Unicorn under third_party/unicorn/.")
endif()

set(UNICORN_DLL "")
if(EXISTS "${UNICORN_ROOT}/lib/unicorn.dll")
    set(UNICORN_DLL "${UNICORN_ROOT}/lib/unicorn.dll")
elseif(EXISTS "${UNICORN_ROOT}/unicorn.dll")
    set(UNICORN_DLL "${UNICORN_ROOT}/unicorn.dll")
endif()

add_library(besta_core STATIC
    src/unicorn_loader.cpp
    src/profiles.cpp
    src/lcd.cpp
    src/nand.cpp
    src/peripherals.cpp
    src/audio.cpp
    src/input.cpp
    src/sdcard.cpp
    src/machine.cpp
)
target_include_directories(besta_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src" "${UNICORN_INC}")
target_link_libraries(besta_core PUBLIC winmm)

add_executable(besta_emu WIN32 src/main_gui.cpp src/hardware_ui.cpp)
target_link_libraries(besta_emu PRIVATE besta_core user32 gdi32 comdlg32 shell32 ole32 winmm comctl32 imm32)

add_executable(besta_emu_test src/test_runner.cpp)
target_link_libraries(besta_emu_test PRIVATE besta_core winmm)

add_executable(besta_bench src/bench_runner.cpp)
target_link_libraries(besta_bench PRIVATE besta_core winmm)

if(UNICORN_DLL)
    foreach(tgt besta_emu besta_emu_test besta_bench)
        add_custom_command(TARGET ${tgt} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${UNICORN_DLL}" "$<TARGET_FILE_DIR:${tgt}>/unicorn.dll"
        )
    endforeach()
endif()
