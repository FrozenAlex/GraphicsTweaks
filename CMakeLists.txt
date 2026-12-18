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

execute_process(COMMAND git rev-parse --short=7 HEAD
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    OUTPUT_VARIABLE GIT_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET)
if(NOT GIT_COMMIT)
    set(GIT_COMMIT 0)
endif()

file(GLOB_RECURSE sources CONFIGURE_DEPENDS src/*.cpp src/*.c)
add_library(${COMPILE_ID} SHARED ${sources})
target_include_directories(${COMPILE_ID} PRIVATE . src include)
target_compile_definitions(${COMPILE_ID} PRIVATE
    MOD_ID="${COMPILE_ID}" VERSION="${MOD_VERSION}" GIT_COMMIT=0x${GIT_COMMIT})
target_compile_options(${COMPILE_ID} PRIVATE -frtti -fexceptions -fvisibility=hidden)
target_link_options(${COMPILE_ID} PRIVATE -Wl,--exclude-libs,ALL -Wl,--no-undefined)
target_link_libraries(${COMPILE_ID} PRIVATE log z)
qpm_apply_toolchain(${COMPILE_ID})

# ConditionalDependencies has no published QPM2 package yet. Use just its Replay lookup headers.
include(FetchContent)
FetchContent_Declare(conddeps
    URL https://codeload.github.com/bsq-ports/ConditionalDependencies/tar.gz/34e27295bdac7e873b656882fa9e6bddea518e2c
    URL_HASH SHA256=7276ee1053d7e547d2a939fc2fe5a14419d778392c2407589b6384663a5e6879
    SOURCE_SUBDIR shared)
FetchContent_MakeAvailable(conddeps)
target_include_directories(${COMPILE_ID} PRIVATE "${conddeps_SOURCE_DIR}" shared)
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

add_custom_command(TARGET ${COMPILE_ID} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${COMPILE_ID}>/debug"
    COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:${COMPILE_ID}>" "$<TARGET_FILE_DIR:${COMPILE_ID}>/debug/"
    COMMAND "${CMAKE_STRIP}" --strip-all "$<TARGET_FILE:${COMPILE_ID}>"
    VERBATIM
)
