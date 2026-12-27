# The library's tests: pixel-exact static_asserts over compile-time renderings (strip independence of the antialiased
# primitives, the clip, a disc's symmetry, compositing in linear light, MonoCanvas packing, images and masks, text
# placement), plus a main() that checks the two run-time paths. A failed test is a failed build.
#
# cmake -S . -B build && cmake --build build --parallel && ctest --test-dir build
include(fonts.cmake)
gfx_test_fonts()

add_executable(gfx_tests gfx_tests.cpp)
target_include_directories(gfx_tests PRIVATE ${CMAKE_CURRENT_LIST_DIR})
target_link_libraries(gfx_tests gfx::gfx)
mcufont_add_library(gfx_tests FONTS ${GFX_TEST_FONTS})
# The library's asserts (gfx/Config.hpp GFX_ASSERT) stay on whatever the build type.
target_compile_definitions(gfx_tests PRIVATE GFX_ASSERTS=1)

# The same warning set the Kvasir SDK's target build enforces (Kvasir_SDK/cmake/arm_clang.cmake), so a header that is
# clean here is clean there. gcc gets the closest it has.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(
        gfx_tests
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
                # #embed (gfx/Embed.hpp) is C++26; clang 22 still files it under its C23 extensions.
                -Wno-c23-extensions
                # -Wlifetime-safety-* is part of -Weverything; the two suggestion groups only propose
                # [[clang::lifetimebound]] marks, and the firmware's list leaves them out too
                # (Kvasir_SDK/cmake/kvasir_warnings.cmake)
                -Wno-lifetime-safety-intra-tu-suggestions
                -Wno-lifetime-safety-intra-tu-constructor-suggestions
                # A checked literal is measured at compile time, kerning included, and a kerning pair decodes two
                # glyphs; the suite's literals exceed clang's default million steps.
                -fconstexpr-steps=268435456)
else()
    target_compile_options(gfx_tests PRIVATE -Wall -Wextra -pedantic -Wconversion -Wsign-conversion
                                             -fconstexpr-ops-limit=67108864)
endif()

add_test(NAME gfx COMMAND gfx_tests)

# ---- the display drivers ---------------------------------------------------------------------------------------------
#
# The DCS panel driver, the SSD1680 e-paper and the line policies moved to kvasir_devices (src/kvasir/Devices/Display/,
# test/display/) and the PIO QSPI bus to chip_rp_common (pio/PioQspi.hpp) on 2026-09-26: this library is the drawing
# only. The drivers meet gfx::Display / gfx::MonoPanel structurally and are tested there.
