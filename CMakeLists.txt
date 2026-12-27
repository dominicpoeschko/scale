cmake_minimum_required(VERSION 3.28)

# Kvasir_SDK: KVASIR_ROOT (variable or environment), else the checkout next to this repository, else fetched; the chip
# package and kvasir_devices the same way (kvasir_locate: Kvasir_SDK cmake/kvasir_locate.cmake)
if(NOT KVASIR_ROOT AND DEFINED ENV{KVASIR_ROOT})
    set(KVASIR_ROOT "$ENV{KVASIR_ROOT}")
endif()
if(NOT KVASIR_ROOT AND EXISTS "${CMAKE_CURRENT_LIST_DIR}/../Kvasir_SDK/cmake/kvasir_locate.cmake")
    get_filename_component(KVASIR_ROOT "${CMAKE_CURRENT_LIST_DIR}/../Kvasir_SDK" ABSOLUTE)
elseif(NOT KVASIR_ROOT)
    include(FetchContent)
    FetchContent_Declare(
        kvasir_sdk
        GIT_REPOSITORY https://github.com/kvasir-io/Kvasir_SDK.git
        GIT_TAG master
        GIT_SHALLOW TRUE
        GIT_SUBMODULES "" SOURCE_SUBDIR fetch-only)
    FetchContent_MakeAvailable(kvasir_sdk)
    set(KVASIR_ROOT "${kvasir_sdk_SOURCE_DIR}")
endif()
include("${KVASIR_ROOT}/cmake/kvasir_locate.cmake")
kvasir_locate(USE_ENVIRONMENT SDK_SUBMODULES ALL CHIP chip_atsamd21 DEVICES)

include(${KVASIR_ROOT}/cmake/kvasir.cmake)

project(
    "scale"
    VERSION 0.2.0
    DESCRIPTION "Battery scale firmware: AD7124 load cells and an SSD1680 e-paper display, using Kvasir SDK")

# util.cmake pulls in KVASIR_DEVICES_ROOT itself and defines kvasir::devices (the AD7124 driver).
include(${KVASIR_ROOT}/cmake/util.cmake)

# The drawing library and the e-paper driver are the sibling gfx checkout (GFX_ROOT), which brings mcufont along: the
# encoder is a host tool that renders the TTF into a table at build time, the header-only decoder is what the target
# compiles. gfx has no public remote, so there is no FetchContent fallback.
if(NOT GFX_ROOT)
    if(DEFINED ENV{GFX_ROOT})
        set(GFX_ROOT $ENV{GFX_ROOT})
    else()
        get_filename_component(GFX_ROOT "${CMAKE_CURRENT_LIST_DIR}/../gfx" ABSOLUTE)
    endif()
endif()
if(NOT EXISTS "${GFX_ROOT}/CMakeLists.txt")
    message(FATAL_ERROR "GFX_ROOT does not point at a gfx checkout: ${GFX_ROOT}")
endif()
message(STATUS "scale: GFX_ROOT=${GFX_ROOT}")
add_subdirectory(${GFX_ROOT} ${CMAKE_BINARY_DIR}/gfx_build)

# The fonts, shared with the host build (host/CMakeLists.txt): one definition, both compilers.
include(cmake/fonts.cmake)
scale_fonts()

kvasir_executable_variants(
    ""
    SOURCES
    src/main.cpp
    LIBRARIES
    kvasir::devices
    gfx::gfx
    OPTIMIZATION
    size)

foreach(variant debug release release_log sanitize)
    mcufont_add_library(${variant} FONTS ${SCALE_FONTS})
    # A checked literal (Fonts::Big::Lit<"OFF">) is measured at compile time.
    kvasir_constexpr_budget(16777216 ${variant})
    # The drawing library's asserts (gfx/Config.hpp GFX_ASSERT): on in the debugging variants.
    if(variant STREQUAL debug OR variant STREQUAL sanitize)
        target_compile_definitions(${variant} PRIVATE GFX_ASSERTS=1)
    else()
        target_compile_definitions(${variant} PRIVATE GFX_ASSERTS=0)
    endif()
endforeach()
