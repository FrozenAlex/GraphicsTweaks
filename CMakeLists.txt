cmake_minimum_required(VERSION 3.25)

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/qpm2.json" QPM_MANIFEST)
string(JSON COMPILE_ID GET "${QPM_MANIFEST}" id)
string(JSON MOD_VERSION GET "${QPM_MANIFEST}" version)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    if(NOT DEFINED CMAKE_ANDROID_NDK)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ndkpath.txt")
            file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/ndkpath.txt" CMAKE_ANDROID_NDK LIMIT_COUNT 1)
        elseif(DEFINED ENV{ANDROID_NDK_HOME})
            set(CMAKE_ANDROID_NDK "$ENV{ANDROID_NDK_HOME}")
        elseif(DEFINED ENV{ANDROID_NDK_LATEST_HOME})
            set(CMAKE_ANDROID_NDK "$ENV{ANDROID_NDK_LATEST_HOME}")
        else()
            message(FATAL_ERROR "Run qpm2 ndk resolve or set ANDROID_NDK_HOME before building")
        endif()
    endif()
    file(TO_CMAKE_PATH "${CMAKE_ANDROID_NDK}" CMAKE_ANDROID_NDK)
    set(CMAKE_TOOLCHAIN_FILE "${CMAKE_ANDROID_NDK}/build/cmake/android.toolchain.cmake")
endif()
set(ANDROID_PLATFORM 29)
set(ANDROID_ABI arm64-v8a)
set(ANDROID_STL c++_static)
set(ANDROID_USE_LEGACY_TOOLCHAIN_FILE OFF)

project(${COMPILE_ID})
include(cmake/qpm-toolchain.cmake)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
option(CMAKE_INTERPROCEDURAL_OPTIMIZATION "Enable link-time optimization" "$ENV{GRAPHICSTWEAKS_LTO}")

if(NOT DEFINED CMAKE_CXX_COMPILER_LAUNCHER)
    find_program(CCACHE_PROGRAM ccache)
    if(CCACHE_PROGRAM)
        set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
    endif()
endif()

execute_process(COMMAND git rev-parse --short=7 HEAD
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    OUTPUT_VARIABLE GIT_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET)
if(NOT GIT_COMMIT)
    set(GIT_COMMIT 0)
endif()

file(GLOB_RECURSE sources CONFIGURE_DEPENDS src/*.cpp src/*.c)
add_library(${COMPILE_ID} SHARED ${sources})
target_include_directories(${COMPILE_ID} PRIVATE . src include shared)
target_compile_definitions(${COMPILE_ID} PRIVATE MOD_ID="${COMPILE_ID}" VERSION="${MOD_VERSION}")
# Only main.cpp needs the per-commit ID. Keep the other files cacheable.
set_property(SOURCE src/main.cpp APPEND PROPERTY COMPILE_DEFINITIONS GIT_COMMIT=0x${GIT_COMMIT})
target_compile_options(${COMPILE_ID} PRIVATE -frtti -fexceptions -fvisibility=hidden)
target_link_options(${COMPILE_ID} PRIVATE -Wl,--exclude-libs,ALL -Wl,--no-undefined)
target_link_libraries(${COMPILE_ID} PRIVATE log z GLESv3 EGL dl)
qpm_apply_toolchain(${COMPILE_ID})

include(cmake/assets.cmake)
generate_assets("${CMAKE_CURRENT_SOURCE_DIR}/assets" "${CMAKE_CURRENT_SOURCE_DIR}/include/assets.hpp")

option(GRAPHICSTWEAKS_SHADER_GPU_CHECK "Run one-time offscreen glow variant checks" OFF)
if(GRAPHICSTWEAKS_SHADER_GPU_CHECK)
    target_compile_definitions(${COMPILE_ID} PRIVATE GRAPHICSTWEAKS_SHADER_GPU_CHECK)
endif()
option(GRAPHICSTWEAKS_SHADER_DIAGNOSTICS "Log restored-bloom loads, replacements and keyword coverage" OFF)
if(GRAPHICSTWEAKS_SHADER_DIAGNOSTICS)
    target_compile_definitions(${COMPILE_ID} PRIVATE GRAPHICSTWEAKS_SHADER_DIAGNOSTICS)
endif()

option(GRAPHICSTWEAKS_GPU_PROFILING "Enable nonblocking bloom/wall GPU timestamp probes" OFF)
if(GRAPHICSTWEAKS_GPU_PROFILING)
    target_compile_definitions(${COMPILE_ID} PRIVATE GRAPHICSTWEAKS_GPU_PROFILING)
endif()

add_custom_command(TARGET ${COMPILE_ID} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${COMPILE_ID}>/debug"
    COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:${COMPILE_ID}>" "$<TARGET_FILE_DIR:${COMPILE_ID}>/debug/"
    COMMAND "${CMAKE_STRIP}" --strip-all "$<TARGET_FILE:${COMPILE_ID}>"
    VERBATIM
)
