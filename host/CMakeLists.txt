# The host build: the screens, the fonts and the weighing arithmetic, compiled for the machine you are sitting at. It
# renders every screen to a BMP and checks the layout; the static_asserts in Filters.hpp, Scale.hpp and Telemetry.hpp
# are compiled here too. From the SDK only its standard-only headers (kvasir/Control, through kvasir::devices' include
# path); nothing from here goes onto the target.
#
# cmake -S host -B build/host && cmake --build build/host --parallel && ctest --test-dir build/host
#
# or `just test` / `just frames`.
cmake_minimum_required(VERSION 3.28)

project(scale_host LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# No build type is CI's build (.github/workflows/ci.yml): Release with its asserts, -O3 without NDEBUG - the firmware
# keeps its assert()s too; mcufont's encoder (cmake_helpers' options) without LTO and -march=native.
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE
        Release
        CACHE STRING "" FORCE)
    set(CMAKE_CXX_FLAGS_RELEASE
        -O3
        CACHE STRING "" FORCE)
    set(USE_NDEBUG
        OFF
        CACHE BOOL "")
    set(USE_LTO
        OFF
        CACHE BOOL "")
    set(USE_NATIVE_FLAG
        OFF
        CACHE BOOL "")
endif()

set(root ${CMAKE_CURRENT_SOURCE_DIR}/..)

if(NOT GFX_ROOT)
    if(DEFINED ENV{GFX_ROOT})
        set(GFX_ROOT $ENV{GFX_ROOT})
    else()
        get_filename_component(GFX_ROOT "${root}/../gfx" ABSOLUTE)
    endif()
endif()
# gfx has no remote yet, so a lone checkout cannot fetch it: GFX_ROOT must name a checkout
if(NOT EXISTS ${GFX_ROOT}/CMakeLists.txt)
    message(FATAL_ERROR "scale's host build needs gfx: no checkout at '${GFX_ROOT}' (GFX_ROOT, or gfx next to scale)")
endif()
# gfx fetches mcufont, and mcufont cmake_helpers, at their master (FetchContent). The checkouts next to gfx come first
# when there are: a change in them counts before it is pushed, as in the firmware tree. A lone copy fetches.
foreach(sibling IN ITEMS "mcufont:CMakeLists.txt" "cmake_helpers:BuildOptions.cmake")
    string(REPLACE ":" ";" sibling "${sibling}")
    list(GET sibling 0 name)
    list(GET sibling 1 marker)
    string(TOUPPER ${name} upper)
    if(NOT FETCHCONTENT_SOURCE_DIR_${upper} AND EXISTS ${GFX_ROOT}/../${name}/${marker})
        get_filename_component(checkout ${GFX_ROOT}/../${name} ABSOLUTE)
        set(FETCHCONTENT_SOURCE_DIR_${upper}
            ${checkout}
            CACHE PATH "the checkout next to gfx" FORCE)
    endif()
endforeach()
set(GFX_BUILD_TESTS OFF)
add_subdirectory(${GFX_ROOT} gfx)

# Kvasir_SDK: KVASIR_ROOT (variable or environment), else the checkout next to this repository, else fetched;
# kvasir_devices the same way (kvasir_locate: Kvasir_SDK cmake/kvasir_locate.cmake). Only the SDK's src/ is read (no
# submodules); FETCHCONTENT_SOURCE_DIR_<NAME> points a fetch at a local copy.
if(NOT KVASIR_ROOT AND DEFINED ENV{KVASIR_ROOT})
    set(KVASIR_ROOT "$ENV{KVASIR_ROOT}")
endif()
if(NOT KVASIR_ROOT AND EXISTS "${root}/../Kvasir_SDK/cmake/kvasir_locate.cmake")
    get_filename_component(KVASIR_ROOT "${root}/../Kvasir_SDK" ABSOLUTE)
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
kvasir_locate(USE_ENVIRONMENT DEVICES)
# mp-units, for the reading's unit (Scale.hpp), the way the firmware gets it: kvasir_devices' CMakeLists fetches and
# pins it and attaches it as SYSTEM includes.
add_subdirectory(${KVASIR_DEVICES_ROOT} kvasir_devices)
include(${root}/cmake/fonts.cmake)
scale_fonts()

enable_testing()

add_executable(render_screens render_screens.cpp)
target_include_directories(render_screens PRIVATE ${root}/src)
target_link_libraries(render_screens gfx::gfx kvasir::devices)
mcufont_add_library(render_screens FONTS ${SCALE_FONTS})
target_compile_definitions(render_screens PRIVATE GFX_ASSERTS=1)
add_test(NAME screens COMMAND render_screens --out ${CMAKE_CURRENT_BINARY_DIR}/frames)

# A recording of the UART stream through the firmware's own Controller: what the scale would have shown.
add_executable(replay_csv replay_csv.cpp)
target_include_directories(replay_csv PRIVATE ${root}/src)
target_link_libraries(replay_csv kvasir::devices)
add_test(NAME replay COMMAND replay_csv ${CMAKE_CURRENT_SOURCE_DIR}/replay_sample.csv)

# The debugger's block (Service.hpp), and the tool on its other end against a simulated scale.
add_executable(service_test service_test.cpp)
target_include_directories(service_test PRIVATE ${root}/src)
target_link_libraries(service_test kvasir::devices)
add_test(NAME service COMMAND service_test)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME calibrate_tool COMMAND ${Python3_EXECUTABLE} -B ${root}/tools/test_calibrate.py)

# The same warning set the target build enforces (Kvasir_SDK/cmake/arm_clang.cmake), so a header that is clean here is
# clean there. gcc gets the closest it has.
foreach(tool render_screens replay_csv service_test)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(
            ${tool}
            PRIVATE -Weverything
                    -Wno-switch-default
                    -Wno-c++98-compat
                    -Wno-c++98-compat-pedantic
                    -Wno-c++20-compat
                    -Wno-pre-c2x-compat
                    -pedantic-errors
                    -Wno-padded
                    -Wno-covered-switch-default
                    -Wno-switch-enum
                    -Wno-float-equal
                    -Wno-unknown-warning-option
                    -Wno-reserved-identifier
                    -Wno-zero-as-null-pointer-constant
                    -Wno-documentation-unknown-command
                    -Wno-documentation
                    -Wno-declaration-after-statement
                    -Wno-braced-scalar-init
                    -Wno-unsafe-buffer-usage
                    -Wno-nrvo
                    -Wno-exit-time-destructors
                    -Wno-global-constructors
                    # -Wlifetime-safety-* is part of -Weverything; the two suggestion groups only propose
                    # [[clang::lifetimebound]] marks, and the firmware's list leaves them out too
                    # (Kvasir_SDK/cmake/kvasir_warnings.cmake)
                    -Wno-lifetime-safety-intra-tu-suggestions
                    -Wno-lifetime-safety-intra-tu-constructor-suggestions
                    -fconstexpr-steps=268435456)
    else()
        target_compile_options(${tool} PRIVATE -Wall -Wextra -pedantic -Wconversion -Wsign-conversion
                                               -fconstexpr-ops-limit=268435456)
    endif()
endforeach()
