# Build, flash, log and render helpers for the scale firmware.
#
#   just                 # this list, with examples
#   just build           # the default variant
#   just build-all       # all four variants, warning-free
#   just test            # the host build: screens to BMP, layout checks, static_asserts
#   just frames          # the same, then where the BMPs are
#   just flash debug && just log debug
#
# Two builds live here. build/ is the firmware (four variants out of
# kvasir_executable_variants); build/host/ is a separate CMake project under
# host/ that renders the same screens on the development machine.
#
# Dependencies (Kvasir SDK, chip_atsamd21, kvasir_devices, gfx) are sibling
# checkouts, overridable with `just chip_root=/path/to/chip_atsamd21 build` or
# $KVASIR_ROOT / $CHIP_ROOT / $KVASIR_DEVICES_ROOT / $GFX_ROOT. If the SDK
# siblings are not there, no path is passed to CMake for them and
# CMakeLists.txt clones all three with FetchContent into build/_deps. gfx has
# no public remote, so GFX_ROOT is always passed and must exist.
# The justfile's own tools (fw.py, tidy.py) come from a shallow SDK clone in .kvasir_sdk/
# when there is no sibling Kvasir_SDK (see kvasir_root below).
#
# Target is an ATSAMD21G17L (128 KiB flash, 16 KiB RAM): sercom0 SPI to an
# SSD1680 e-paper panel, sercom1 SPI to an AD7124 load cell ADC, sercom3 UART
# out, one button on EIC. See README.md.
#
# `just` itself: `sudo pacman -S just` (or `cargo install just`).

set shell := ["bash", "-euo", "pipefail", "-c"]
# Assignments are evaluated when a recipe uses them: the compiler/library mapping (fw.py config) starts python only
# for a recipe that needs a tree, never for a root recipe that merely loads this module.
set lazy := true

root := source_directory()
self := source_file()   # not justfile(): that names the ROOT justfile when loaded as a module
tree := parent_directory(root)
# The ARM compiler: clang (the default) or gcc. `just compiler=gcc build-all` here, or KVASIR_COMPILER=gcc in the
# environment (the work tree's `just compiler=gcc build` sets it for every module). A gcc build has trees of its
# own - the clang tree's name with _gcc - so both stay configured side by side.
compiler := env('KVASIR_COMPILER', 'clang')
# The C and C++ libraries: llvm (libc++ + llvm-libc, clang's default) or newlib (libstdc++ + newlib, gcc's default).
# `just libs=newlib build-all` here, or KVASIR_LIBS in the environment (the work tree's `just libs=newlib build`).
# The compiler's own default keeps the tree name above; the other one adds _newlib (clang) or _llvm (gcc): build,
# build_newlib, build_gcc, build_gcc_llvm.
libs := env('KVASIR_LIBS', if compiler == "gcc" { "newlib" } else { "llvm" })
compiler_suffix := shell('python3 -B "$1" config --compiler "$2" --libs "$3" suffix', fw, compiler, libs)
compiler_flag := shell('python3 -B "$1" config --compiler "$2" --libs "$3" cmake-flags', fw, compiler, libs)
build_dir := root / "build" + compiler_suffix
host_dir := build_dir / "host"
# A bare variable followed by "(" would parse as a function call, so the host
# build's source directory gets a name of its own rather than an inline expression.
host_src := root / "host"
# No -j on the cmake --build lines: ninja picks its own parallelism (cpus + 2)
# and, under the work tree's `just build`, draws from GNU make's shared job
# pool instead - an explicit -j would opt it out of that pool.

# Kvasir_SDK: $KVASIR_ROOT, else the sibling checkout, else a shallow clone of master (no submodules) in .kvasir_sdk/ -
# only for its tools (fw.py, tidy.py), which every recipe needs before CMake runs; CMake fetches its own copy into
# build/_deps. `just clean-all` removes the clone, the next recipe clones master again.
sibling_sdk := tree / "Kvasir_SDK"
kvasir_root := env('KVASIR_ROOT', if path_exists(sibling_sdk / "tools" / "fw.py") == "true" { sibling_sdk } else { root / ".kvasir_sdk" })
# The shared guard and build-all filter (Kvasir_SDK/tools/fw.py), from the SDK this tree builds with
fw := shell('[ -f "$1/tools/fw.py" ] || [ "$1" != "$2" ] || git clone --quiet --depth 1 https://github.com/kvasir-io/Kvasir_SDK.git "$1" >&2; echo "$1/tools/fw.py"', kvasir_root, root / ".kvasir_sdk")
chip_root := env('CHIP_ROOT', tree / 'chip_atsamd21')
devices_root := env('KVASIR_DEVICES_ROOT', tree / 'kvasir_devices')
gfx_root := env('GFX_ROOT', tree / 'gfx')

probe := ""

variants := "debug release release_log sanitize"
default_variant := "debug"

# This list, with examples. `just` on its own.
default:
    @just --list --unsorted
    @echo ""
    @echo "EXAMPLES"
    @echo "  just test                        host: screens, layout, static_asserts - no board"
    @echo "  just build-all                   all four variants, warning-free"
    @echo "  just build release_log           one variant, incremental"
    @echo "  just flash debug                 build it, then write it to the board"
    @echo "  just log debug                   uc_log_printer on that image"
    @echo ""
    @echo "VARIANTS  {{ variants }}"
    @echo "PATHS     KVASIR_ROOT  {{ kvasir_root }}"
    @echo "          CHIP_ROOT    {{ chip_root }}"
    @echo "          DEVICES_ROOT {{ devices_root }}"
    @echo "          GFX_ROOT     {{ gfx_root }}"
    @echo "          (missing SDK ones are cloned by FetchContent into build/_deps)"

# Wipe a build tree the checkout outgrew: a moved source directory, a recorded dependency checkout (any *_ROOT in
# the cache) that no longer exists, a tree configured with another generator (every recipe here drives Ninja), or a
# configure that never finished (an interrupted one leaves a CMakeCache.txt without CMAKE_PROJECT_NAME). Without
# this CMake refuses outright: "the current CMakeCache.txt directory ... is different than the directory".
# Kvasir_SDK/tools/fw.py guard.
[private]
guard dir src:
    @python3 -B "{{ fw }}" guard --tree "{{ dir }}" --source "{{ src }}"

# Configure build/ if it is not configured yet (no-op afterwards)
configure: (guard build_dir root)
    #!/usr/bin/env bash
    set -euo pipefail
    # build.ninja, not CMakeCache.txt: an interrupted configure leaves a cache and no build files.
    if [ -f "{{ build_dir }}/build.ninja" ]; then exit 0; fi
    [ -d "{{ gfx_root }}" ] || { echo "not a directory: {{ gfx_root }} (GFX_ROOT)" >&2; exit 1; }
    # All three SDK roots or none: a half-filled set would mix a sibling SDK
    # with freshly cloned masters of the other two; the tools clone in
    # .kvasir_sdk/ has no submodules and never goes to CMake.
    roots=()
    if [ "{{ kvasir_root }}" != "{{ root }}/.kvasir_sdk" ] && [ -d "{{ chip_root }}" ] && [ -d "{{ devices_root }}" ]; then
        roots=(-DKVASIR_ROOT="{{ kvasir_root }}"
               -DCHIP_ROOT="{{ chip_root }}"
               -DKVASIR_DEVICES_ROOT="{{ devices_root }}")
    else
        echo "==> no sibling checkouts; FetchContent will clone into {{ build_dir }}/_deps"
    fi
    # CC/CXX are for the NATIVE sub-builds (uc_log_printer, svd_converter, the
    # mcufont encoder); the ARM toolchain file is chosen by the SDK from
    # COMPILE_TARGET.
    env CC=clang CXX=clang++ cmake -S "{{ root }}" -B "{{ build_dir }}" -G Ninja \
        {{ compiler_flag }} \
        "${roots[@]}" \
        -DGFX_ROOT="{{ gfx_root }}" \
        -DUSE_FORCE_FETCH=ON \
        {{ if probe == "" { "" } else { "-DJLINK_PROBE='" + probe + "'" } }}

# Wipe build/ and configure it again
reconfigure: clean configure

# Build one variant (incremental)
build variant=default_variant: configure
    cmake --build "{{ build_dir }}" --target {{ variant }}

# Build all four variants. Silence is the pass condition - a warning is a failure.
build-all: configure
    @python3 -B "{{ fw }}" build-all --tree "{{ build_dir }}" --ok "all four variants built warning-free" -- {{ variants }}

# ---------------------------------------------------------------------------
# The host build
# ---------------------------------------------------------------------------

# The host build as CI builds it (host/CMakeLists.txt's default, spelled out): Release with its asserts (-O3, no
# NDEBUG), mcufont's encoder (cmake_helpers) without LTO and -march=native
release_with_asserts := "-DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS_RELEASE=-O3 -DUSE_NDEBUG=OFF -DUSE_LTO=OFF -DUSE_NATIVE_FLAG=OFF"

# Configure build/host if it is not configured yet, or give it those options
[private]
host-configure: (guard host_dir host_src)
    #!/usr/bin/env bash
    set -euo pipefail
    dir="{{ host_dir }}"
    if [ -f "$dir/CMakeCache.txt" ]; then
        # a tree configured with other build options (Release with NDEBUG, before CI's asserts) gets them in place, once
        stale=()
        for opt in {{ release_with_asserts }}; do
            kv=${opt#-D}
            grep -q -x -F -e "${kv%%=*}:BOOL=${kv#*=}" -e "${kv%%=*}:STRING=${kv#*=}" \
                -e "${kv%%=*}:UNINITIALIZED=${kv#*=}" "$dir/CMakeCache.txt" || stale+=("$opt")
        done
        # a configure that failed after writing the cache left no build.ninja: run it again in place
        if [ ${#stale[@]} -ne 0 ] || [ ! -f "$dir/build.ninja" ]; then cmake "$dir" "${stale[@]}" > /dev/null; fi
        exit 0
    fi
    env CC=clang CXX=clang++ cmake -S "{{ host_src }}" -B "$dir" -G Ninja \
        {{ release_with_asserts }} -DGFX_ROOT="{{ gfx_root }}" \
        -DKVASIR_DEVICES_ROOT="{{ devices_root }}"

# The host tests: every screen rendered and its layout checked, the static_asserts compiled
test: host-configure
    cmake --build "{{ host_dir }}"
    ctest --test-dir "{{ host_dir }}" --output-on-failure -j{{ num_cpus() }}

# Render every screen to a BMP in build/host/frames - no board
frames: test
    @echo "frames: {{ host_dir }}/frames"

# ---------------------------------------------------------------------------
# The board
# ---------------------------------------------------------------------------

# Which J-Link the board is on, asked before anything touches it (Kvasir_SDK/tools/fw.py): `just probe=<nickname or
# serial> ...` puts the tree on it, and there it stays; no name anywhere is refused
[private]
_jlink: configure
    @python3 -B "{{ fw }}" jlink --tree "{{ build_dir }}" --want '{{ probe }}'

# Build a variant and write it to the board over J-Link
flash variant=default_variant: _jlink
    cmake --build "{{ build_dir }}" --target flash_{{ variant }}

# Run uc_log_printer against a variant's log
log variant=default_variant: _jlink
    cmake --build "{{ build_dir }}" --target log_{{ variant }}

# Reset the board through the probe
reset: _jlink
    cmake --build "{{ build_dir }}" --target reset

# Attach to the board through the probe without resetting it
connect: configure
    cmake --build "{{ build_dir }}" --target connect

# Calibrate through the debugger (tools/calibrate.py): `just calibrate cells` upside down, `just calibrate platform`
# upright, `just calibrate watch|report|save`; the sanitize build is the one on the board unless --target says else
[positional-arguments]
calibrate *args:
    @python3 -B "{{ root }}/tools/calibrate.py" "$@"

# Every target CMake generates, for when a name is not obvious
targets: configure
    @cmake --build "{{ build_dir }}" --target help | sed 's/^\.\.\. //' | sort

# Remove build/ (the host build inside it included)
clean:
    rm -rf "{{ build_dir }}"

# Remove build/, the container-side docker_build/ and the cloned SDK tools (.kvasir_sdk/)
clean-all:
    rm -rf "{{ build_dir }}" "{{ root }}/docker_build" "{{ root }}/.kvasir_sdk"

# --- clang-tidy ----------------------------------------------------------------

# Kvasir_SDK/tools/tidy.py with the SDK's .clang-tidy: findings in this repository fail, the libraries' count as
# foreign. `just tidy --changed`, `just tidy --fix`, `--audit <check>`, `--only '<glob>'`. A gcc tree (compiler=gcc)
# is refused: clang-tidy reads clang command lines only.
# clang-tidy over this firmware's clang tree (exit 0 clean, 1 findings)
[positional-arguments]
tidy *args: configure
    python3 -B "{{ kvasir_root }}/tools/tidy.py" --tree "{{ build_dir }}" --repo "{{ root }}" \
        {{ if path_exists(tree / "tools" / "tidy_keep_workspace.toml") == "true" { "--overlay '" + tree / "tools" / "tidy_keep_workspace.toml" + "'" } else { "" } }} "$@"

# The configured clang tree `tidy` reads, if there is one (the workspace's `just tidy` collects them)
tidy-trees:
    #!/usr/bin/env bash
    set -euo pipefail
    d=$(KVASIR_COMPILER=clang KVASIR_LIBS=llvm just --justfile "{{ source_file() }}" --evaluate build_dir)
    [ ! -f "$d/compile_commands.json" ] || echo "$d"
