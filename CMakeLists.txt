cmake_minimum_required(VERSION 3.28)

# gfx: a small 2D drawing library for microcontroller displays that also compiles, unchanged, on the host. Antialiased
# shapes from geometry, text from mcufont's compressed fonts, one coordinate system whether a page draws into a whole
# framebuffer or into strips, and everything constexpr. It depends on the standard library and on mcufont's header-only
# decoder (the submodule), and on nothing else; a display driver meets the gfx::Display or gfx::MonoDisplay concept
# (src/gfx/Display.hpp) and the renderers feed it.
#
# add_subdirectory(path/to/gfx)          # or find it as a sibling checkout target_link_libraries(app PRIVATE gfx::gfx)
#
# Fonts: a 14 px face is checked in (src/gfx/fonts/Sans14.hpp). More come from mcufont_generate() /
# mcufont_add_library() (mcufont/CMakeLists.txt), which render a TTF at build time on the host; test/fonts.cmake shows
# the calls.
project(
    gfx
    VERSION 0.1.0
    DESCRIPTION "a constexpr 2D drawing library for microcontroller displays"
    LANGUAGES CXX)

if(TARGET gfx)
    return()
endif()

# gfx on its own (its tests) without a build type: CI's build (.github/workflows/ci.yml), Release with its asserts (-O3
# without NDEBUG), and mcufont's generator (cmake_helpers' options) without LTO and -march=native. Otherwise mcufont's
# cmake_helpers would make it a Release with NDEBUG.
if(PROJECT_IS_TOP_LEVEL AND NOT CMAKE_BUILD_TYPE)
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

# The decoder the text path needs (header-only), and the encoder as a host tool for generated faces: mcufont from its
# master. A project that declared it first, or a FETCHCONTENT_SOURCE_DIR_MCUFONT (a local checkout), decides which one;
# mcufont's CMakeLists returns early when its targets exist, so a project that already added it is fine.
include(FetchContent)
FetchContent_Declare(
    mcufont
    GIT_REPOSITORY https://github.com/dominicpoeschko/mcufont.git
    GIT_TAG master)
FetchContent_MakeAvailable(mcufont)

add_library(gfx INTERFACE)
target_include_directories(gfx INTERFACE ${CMAKE_CURRENT_LIST_DIR}/src)
target_link_libraries(gfx INTERFACE mcufont)
target_compile_features(gfx INTERFACE cxx_std_26)
add_library(gfx::gfx ALIAS gfx)

# The library's own tests: static_asserts over compile-time renderings, so most of the suite runs inside the compiler. A
# host-only build, on by default when gfx is the top-level project.
option(GFX_BUILD_TESTS "Build the gfx test suite (host only)" ${PROJECT_IS_TOP_LEVEL})
if(GFX_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    enable_testing()
    add_subdirectory(test)
endif()
