# Local development helpers for gfx.
#
# The tests are wired into the top-level build (GFX_BUILD_TESTS), so unlike
# aglio or the Kvasir SDK there is no separate tests/ project: configure the
# repository root. Builds live in build/<config>/, one tree per configuration.
#
#   just                    # build + run the tests with the default config
#   just test clang         # same, with clang
#   just test gcc panel     # only the panel driver test
#   just test-all           # every config
#   just deps               # what the build needs on the host, and what is missing
#
# Three test binaries: gfx_tests (the library's own pixel tests, mostly
# static_asserts), panel_test (every display chip policy against a mock
# bus) and ssd1680_test (the e-paper driver against a mock SPI master). The
# last two only exist when a Kvasir SDK checkout is found - see
# `kvasir_root` below - because it needs tests/support/FakeClock.hpp from it.
#
# `just --list` shows everything.

set shell := ["bash", "-euo", "pipefail", "-c"]

root := source_directory()
self := source_file()   # not justfile(): that names the ROOT justfile when loaded as a module
tree := parent_directory(root)
build_root := root / "build"
jobs := num_cpus()

# The SDK supplies FakeClock.hpp for the panel test. Override with
# `just kvasir_root=/path test` or $KVASIR_ROOT; without it that one is skipped.
kvasir_root := env('KVASIR_ROOT', tree / 'Kvasir_SDK')
# The SDK's tools (tidy.py, layer_check.py): kvasir_root if it has them, else a shallow clone of master (no submodules)
# in .kvasir_sdk/, made by the first recipe that needs it (sdk-tools); `just clean-all` removes it.
sdk_tools := if path_exists(kvasir_root / "tools" / "tidy.py") == "true" { kvasir_root } else { root / ".kvasir_sdk" }

default_config := "clang"

configs := "gcc clang clang-asan"

# Every configuration builds as CI does (.github/workflows/ci.yml): Release with its asserts (-O3, no NDEBUG: the
# assert()s of the firmware it ships in stay too), and mcufont's generator (cmake_helpers) without LTO and -march=native.
release_with_asserts := "-DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS_RELEASE=-O3 -DUSE_NDEBUG=OFF -DUSE_LTO=OFF -DUSE_NATIVE_FLAG=OFF"

# mcufont and its cmake_helpers: the checkouts next to this one when there are (a change in them counts before it is
# pushed), else their master, which CMakeLists.txt fetches. CI and a lone copy fetch.
sibling_mcufont := if path_exists(tree / "mcufont" / "CMakeLists.txt") == "true" { "-DFETCHCONTENT_SOURCE_DIR_MCUFONT=" + tree / "mcufont" } else { "" }
sibling_helpers := if path_exists(tree / "cmake_helpers" / "BuildOptions.cmake") == "true" { "-DFETCHCONTENT_SOURCE_DIR_CMAKE_HELPERS=" + tree / "cmake_helpers" } else { "" }
siblings := sibling_mcufont + " " + sibling_helpers

default: test

# Print the compilers and cmake flags for a configuration
[private]
flags config:
    #!/usr/bin/env bash
    set -euo pipefail
    case "{{ config }}" in
        gcc)        echo "gcc g++ " ;;
        clang)      echo "clang clang++ " ;;
        clang-asan) echo "clang clang++ -DUSE_SANITIZER=address -DUSE_STDLIB_DEBUG=true" ;;
        *)
            echo "unknown config '{{ config }}'; known: {{ configs }}" >&2
            exit 1 ;;
    esac

# Wipe a build tree whose recorded source directory is not this one any more -
# what a moved checkout leaves behind. Without this CMake refuses outright:
# "the current CMakeCache.txt directory ... is different than the directory".
#
# Also wipes a tree configured with another generator: every recipe here drives
# Ninja, and CMake refuses to switch a tree's generator in place.
[private]
guard dir src:
    #!/usr/bin/env bash
    set -euo pipefail
    cache="{{ dir }}/CMakeCache.txt"
    [ -f "$cache" ] || exit 0
    why=""
    home=$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$cache")
    [ "$home" = "{{ src }}" ] || why="source moved ($home)"
    for v in KVASIR_ROOT MCUFONT_ROOT; do
        p=$(sed -n "s/^${v}:[A-Za-z]*=//p" "$cache" | head -1)
        [ -z "$p" ] || [ -d "$p" ] || why="$v gone ($p)"
    done
    gen=$(sed -n 's/^CMAKE_GENERATOR:INTERNAL=//p' "$cache")
    [ "$gen" = Ninja ] || why="generator is '$gen', not Ninja"
    if [ -n "$why" ]; then
        echo "==> wiping {{ dir }}: $why"
        rm -rf "{{ dir }}"
    fi

# What the build needs on the host, and what is missing
deps:
    #!/usr/bin/env bash
    set -uo pipefail
    rc=0
    for t in cmake ninja python3; do
        p=$(command -v "$t") && printf '  %-16s %s\n' "$t" "$p" \
            || { printf '  %-16s MISSING\n' "$t"; rc=1; }
    done
    if pkg-config --exists freetype2 2>/dev/null; then
        printf '  %-16s %s\n' freetype "$(pkg-config --modversion freetype2)"
    else
        printf '  %-16s MISSING (the mcufont encoder needs it)\n' freetype; rc=1
    fi
    # The same roots mcufont_find_font globs (mcufont/CMakeLists.txt:62), by
    # exact filename - fc-match is no use here, it always substitutes something.
    roots=(/usr/share/fonts /usr/local/share/fonts "$HOME/.local/share/fonts" "$HOME/.fonts")
    present=()
    for r in "${roots[@]}"; do [ -d "$r" ] && present+=("$r"); done
    for f in DejaVuSans.ttf DejaVuSans-Bold.ttf; do
        hit=""
        [ ${#present[@]} -eq 0 ] || hit=$(find "${present[@]}" -name "$f" -print -quit 2>/dev/null)
        if [ -n "$hit" ]; then
            printf '  %-16s %s\n' "${f%.ttf}" "$hit"
        else
            printf '  %-16s MISSING (test/fonts.cmake needs it)\n' "${f%.ttf}"; rc=1
        fi
    done
    if [ -f "{{ kvasir_root }}/tests/support/FakeI2C.hpp" ]; then
        printf '  %-16s %s\n' KVASIR_ROOT "{{ kvasir_root }}"
    else
        printf '  %-16s %s (no FakeClock.hpp - the panel test is skipped)\n' \
            KVASIR_ROOT "{{ kvasir_root }}"
    fi
    exit $rc

# Configure build/<config> if it does not exist yet; a tree configured with other build options (Debug, before CI went
# to Release with asserts) gets them in place, once
configure config=default_config: (guard (build_root / config) root)
    #!/usr/bin/env bash
    set -euo pipefail
    dir="{{ build_root }}/{{ config }}"
    if [ -f "$dir/build.ninja" ]; then
        stale=()
        for opt in {{ release_with_asserts }} {{ siblings }}; do
            kv=${opt#-D}
            grep -q -x -F -e "${kv%%=*}:BOOL=${kv#*=}" -e "${kv%%=*}:STRING=${kv#*=}" \
                -e "${kv%%=*}:UNINITIALIZED=${kv#*=}" "$dir/CMakeCache.txt" || stale+=("$opt")
        done
        [ ${#stale[@]} -eq 0 ] || cmake "$dir" "${stale[@]}" > /dev/null
        exit 0
    fi
    read -r cc cxx rest < <(just --justfile "{{ self }}" flags "{{ config }}")
    launcher=""
    command -v ccache >/dev/null && launcher="-DCMAKE_CXX_COMPILER_LAUNCHER=ccache"
    env CC="$cc" CXX="$cxx" cmake -S "{{ root }}" -B "$dir" -G Ninja \
        {{ release_with_asserts }} {{ siblings }} -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
        -DGFX_BUILD_TESTS=ON -DKVASIR_ROOT="{{ kvasir_root }}" \
        $launcher $rest

# Wipe build/<config> and configure it again
reconfigure config=default_config: (clean config) (configure config)

# Build everything of a configuration (incremental)
build config=default_config: (configure config)
    cmake --build "{{ build_root }}/{{ config }}" -j{{ jobs }}

# Build and run the tests; FILTER is a ctest -R regex ("gfx", "panel")
test config=default_config filter="": (build config)
    ctest --test-dir "{{ build_root }}/{{ config }}" --output-on-failure -j{{ jobs }} \
        {{ if filter == "" { "" } else { "-R '" + filter + "'" } }}

# Rerun only the tests that failed last time
retest config=default_config:
    ctest --test-dir "{{ build_root }}/{{ config }}" --output-on-failure -j{{ jobs }} --rerun-failed

# List the tests of a configuration
list config=default_config: (configure config)
    ctest --test-dir "{{ build_root }}/{{ config }}" -N

# Build every configuration
build-all:
    #!/usr/bin/env bash
    set -euo pipefail
    for c in {{ configs }}; do
        echo "==> build $c"
        just --justfile "{{ self }}" build "$c"
    done

# Run the tests in every configuration (continues after failures)
test-all filter="":
    #!/usr/bin/env bash
    set -uo pipefail
    failed=()
    for c in {{ configs }}; do
        echo "==> test $c"
        just --justfile "{{ self }}" test "$c" "{{ filter }}" || failed+=("$c")
    done
    if [ ${#failed[@]} -ne 0 ]; then
        echo "FAILED: ${failed[*]}" >&2
        exit 1
    fi
    echo "all configurations passed"

# Initialise submodules that are missing. Populated ones are deliberately left
# alone: `git submodule update` discards uncommitted work inside them, and this
# tree has some.
submodules:
    #!/usr/bin/env bash
    set -euo pipefail
    status=$(git -C "{{ root }}" submodule status 2>&1) || {
        echo "$status" >&2
        echo "git cannot read the submodule state here - see the note in this justfile" >&2
        exit 1
    }
    mapfile -t missing < <(awk '/^-/ {print $2}' <<<"$status")
    if [ ${#missing[@]} -eq 0 ]; then
        echo "all submodules present"
        exit 0
    fi
    printf 'initialising: %s\n' "${missing[*]}"
    git -C "{{ root }}" submodule update --init --recursive -- "${missing[@]}"

# Remove build/<config>
clean config=default_config:
    rm -rf "{{ build_root }}/{{ config }}"

# Remove every build directory and the cloned SDK tools (.kvasir_sdk/)
clean-all:
    rm -rf "{{ build_root }}" "{{ root }}/.kvasir_sdk"

# Clone the SDK's tools into .kvasir_sdk/ when there is no Kvasir_SDK to take them from
[private]
sdk-tools:
    @[ -f "{{ sdk_tools }}/tools/tidy.py" ] || git clone --quiet --depth 1 https://github.com/kvasir-io/Kvasir_SDK.git "{{ sdk_tools }}"

# --- clang-tidy ----------------------------------------------------------------

# Kvasir_SDK/tools/tidy.py with the SDK's .clang-tidy over build/clang (mcufont is not tidied): findings in this repository fail, the
# other libraries' count as foreign. `just tidy --changed`, `just tidy --fix`, `--audit <check>`, `--only '<glob>'`.
# clang-tidy over the clang host tree (exit 0 clean, 1 findings)
[positional-arguments]
tidy *args: sdk-tools (configure "clang")
    python3 -B "{{ sdk_tools }}/tools/tidy.py" --tree "{{ build_root }}/clang" --repo "{{ root }}" "$@"

# The configured clang tree `tidy` reads, if there is one (the workspace's `just tidy` collects them)
tidy-trees:
    @[ ! -f "{{ build_root }}/clang/compile_commands.json" ] || echo "{{ build_root }}/clang"
