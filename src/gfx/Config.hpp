#pragma once

#include <concepts>
#include <cstddef>

/// Where the pixel loops live. A microcontroller that executes from XIP flash pays cache
/// misses in exactly the code that runs per pixel; a build that defines GFX_CODE_IN_RAM
/// puts the code marked GFX_HOT and GFX_RAM, and the blend tables, into RAM (a hundred
/// KB). GFX_HOT is for the rasterisers: RAM and never inlined, so a page in flash calls
/// into RAM rather than pulling the loop out to itself. GFX_RAM is for the leaf helpers a
/// rasteriser calls per pixel or per run (the blends, a row fill): RAM for the copy the
/// compiler does not inline, and no say on inlining, because a copy the compiler did
/// choose to leave out of line and in flash costs every blended pixel a fetch from XIP
/// (Rgb565::blend, 2026-09-05: sectors 60 % slower). The host build and constant
/// evaluation see plain functions: the macros are placement, not behaviour.
#ifdef GFX_CODE_IN_RAM
    #define GFX_HOT [[gnu::section(".data"), gnu::noinline]]
    #define GFX_RAM [[gnu::section(".data")]]
#else
    #define GFX_HOT
    #define GFX_RAM
#endif

/// Where a page would otherwise draw the wrong thing in silence -- a Path past its
/// capacity, a polygon with more vertices than the traits allow, a Text::Line that
/// truncates -- GFX_ASSERT stops instead. A build says GFX_ASSERTS=1 or 0 (this project:
/// on in the host tools and the debug and sanitize variants, off in the release ones);
/// one that says nothing gets them unless NDEBUG is defined. Never anything during
/// constant evaluation, where the
/// compiler already refuses the bad case. A trap rather than a message: the library has
/// no output, and a debugger stops on it with the call stack that matters.
#ifndef GFX_ASSERTS
    #ifdef NDEBUG
        #define GFX_ASSERTS 0
    #else
        #define GFX_ASSERTS 1
    #endif
#endif
#if GFX_ASSERTS
    #define GFX_ASSERT(cond)                      \
        do {                                      \
            if !consteval {                       \
                if(!(cond)) { __builtin_trap(); } \
            }                                     \
        } while(false)
#else
    #define GFX_ASSERT(cond) \
        do {                 \
        } while(false)
#endif

/// Profiling hook, for finding out where a frame's time goes on the target rather than
/// guessing from a host profile: a build that defines GFX_PROFILE wraps the rasterisers
/// in GFX_PROFILE_SCOPE and accumulates, per slot, the time between two readings of a
/// clock the application provides (`gfx::profileNow()`, any unit). Off, it is nothing.
#ifdef GFX_PROFILE
    #include <cstdint>

namespace gfx {
std::uint32_t profileNow();      // the application's: microseconds, say
bool          profileActive();   // the application's: true on the core being profiled

inline std::uint32_t profileAccum[16]{};
inline std::uint32_t profileCount[16]{};
// sector's work, by kind: rows visited, pixels stored flat, pixels through the exact
// path that came out solid, pixels blended.
inline std::uint32_t profilePixels[4]{};
    #define GFX_PROFILE_ADD(slot, n)                                             \
        do {                                                                     \
            if !consteval {                                                      \
                if(::gfx::profileActive()) {                                     \
                    ::gfx::profilePixels[slot] += static_cast<std::uint32_t>(n); \
                }                                                                \
            }                                                                    \
        } while(false)

enum ProfileSlot : int {
    ProfileSector  = 0,
    ProfileText    = 1,
    ProfileConvex  = 2,
    ProfileTextRun = 3,   // inside ProfileText: the pixels, as opposed to the decoding
    ProfileCircle  = 4,
    ProfileClear   = 5,
    ProfileLine    = 6,
    ProfileDraw    = 7,    // the application's whole draw callback
    ProfileDecode  = 8,    // glyph cache: decoding a glyph (a miss)
    ProfileReplay  = 9,    // glyph cache: replaying a cached one (a hit)
    ProfileReset   = 10,   // glyph cache: arena started over (count only)
    ProfileStep    = 11,   // the application's renderer step: draw plus the wait for the wire
    ProfileMask    = 12,   // drawAlphaMask: prerendered text, icons
    ProfileMaskRot = 13,   // drawAlphaMaskRotated: text on an arc, per glyph
    ProfileArcText = 14,   // drawArcText as a whole: decoding plus the turned blits
    ProfileImage   = 15    // drawRle: run-length artwork
};

// Usable inside constexpr functions: does nothing during constant evaluation (the
// compile-time rendered masks go through the same rasterisers).
struct ProfileScope {
    int           id;
    std::uint32_t t0{};

    constexpr explicit ProfileScope(int i) : id{i} {
        if !consteval { t0 = profileActive() ? profileNow() : 0; }
    }

    constexpr ~ProfileScope() {
        if !consteval {
            if(profileActive()) {
                profileAccum[id] += profileNow() - t0;
                ++profileCount[id];
            }
        }
    }
};
}   // namespace gfx

    #define GFX_PROFILE_SCOPE(slot)                         \
        ::gfx::ProfileScope const gfxProfileScope_ { slot }
    #define GFX_PROFILE_ADD_COUNT(slot)                                     \
        do {                                                                \
            if !consteval {                                                 \
                if(::gfx::profileActive()) { ++::gfx::profileCount[slot]; } \
            }                                                               \
        } while(false)
#else
    #define GFX_PROFILE_SCOPE(slot)
    #define GFX_PROFILE_ADD(slot, n)
    #define GFX_PROFILE_ADD_COUNT(slot)
#endif

namespace gfx {

/// `v` rounded to the nearest integer, halves up: `v + 1/2` truncated. For v >= 0 only (a
/// coverage, an alpha, a level) - a negative `v` would round toward zero, the case
/// bugprone-incorrect-roundings is about; every caller passes a non-negative value. Forced
/// inline: it is called from RAM functions (GFX_HOT, GFX_RAM), where an out-of-line copy could
/// stay in flash.
template<std::integral       I,
         std::floating_point F>
[[nodiscard,
  gnu::always_inline]] constexpr I
roundNonNegative(F v) {
    constexpr F half{0.5};
    return static_cast<I>(v + half);
}

/// Compile-time choices for a canvas: what it spends flash, RAM and cycles on.
///
/// Every knob is a `static constexpr` member of a traits type handed to `Canvas` (and
/// through it to `Painter`) as a template parameter. There are no preprocessor switches:
/// two canvases with different traits coexist in one image, and the choice is visible at
/// the point of use rather than in a build flag.
///
///   antialias          Shapes get fractional edge coverage, composited per pixel. Off,
///                      every pixel with more than half coverage is written solid and
///                      the rest skipped: no blend, no LUT lookups, jagged edges. Text
///                      keeps mcufont's coverage but is thresholded the same way.
///   linearBlend        Composite in linear light through the sRGB tables (Color.hpp).
///                      Off, compositing mixes code values: 2 KB less flash, a few cycles
///                      less per edge pixel, and bright shapes on dark grounds get the
///                      dark halo that non-gamma-aware rendering is known for.
///   maxPolygonVertices Vertices a convex polygon may have. Sets the size of a
///                      stack-allocated edge table in fillConvex().
///   rowSpanSkip        In sector() and the other row-scanned shapes, jump over the hole
///                      of a ring rather than testing every pixel across it. Only worth
///                      turning off to measure what it saves.
///   dither             Composite partial coverage by ordered (4 x 4 Bayer) dithering
///                      instead of by blending. What a one-bit canvas wants: an
///                      antialiased edge becomes a stipple the eye averages, and a
///                      gradient becomes a halftone. Meaningless on an RGB canvas.
///   glyphCacheRuns     Runs of decoded glyph coverage kept between strips and frames
///                      (TextCache.hpp GlyphRunCache), 4 bytes each, one arena per
///                      pixel type and traits; 0 turns the cache off. A page's text is
///                      decoded once instead of once per strip it touches, per frame;
///                      text on an arc builds its glyph masks from the same runs.
///   iconCacheRuns      The same for colour glyphs (emoji), 6 bytes a run.
///                      Both sizes are stated by every traits type, so what a canvas
///                      costs in .bss is written where it is chosen (a default nobody
///                      wrote down put 38 KB of caches behind FastTraits, 2026-09-05).
template<typename T>
concept Traits = requires {
    { T::antialias } -> std::convertible_to<bool>;
    { T::linearBlend } -> std::convertible_to<bool>;
    { T::maxPolygonVertices } -> std::convertible_to<std::size_t>;
    { T::rowSpanSkip } -> std::convertible_to<bool>;
    { T::dither } -> std::convertible_to<bool>;
    { T::glyphCacheRuns } -> std::convertible_to<std::size_t>;
    { T::iconCacheRuns } -> std::convertible_to<std::size_t>;
};

/// The quality setting: everything on. What the demo pages are drawn with.
struct DefaultTraits {
    static constexpr bool        antialias          = true;
    static constexpr bool        linearBlend        = true;
    static constexpr std::size_t maxPolygonVertices = 8;
    static constexpr bool        rowSpanSkip        = true;
    static constexpr bool        dither             = false;
    // The two caches (Text.hpp): a page's text decoded once instead of once per strip
    // per frame, 4 bytes a run; 0 turns one off. Colour glyphs are nearly a run per
    // pixel (a 28 px emoji is 282 runs), so that one holds a handful: the pictograms a
    // page draws are prerendered (Icons.hpp) and the cache serves the odd emoji in a
    // run-time string.
    static constexpr std::size_t glyphCacheRuns = 8192;   // 32 KB
    static constexpr std::size_t iconCacheRuns  = 2048;   // 12 KB
};

/// The speed setting: no antialiasing, no gamma. For a slow core, a big screen, or a
/// canvas that only ever draws axis-aligned things and text.
struct FastTraits {
    static constexpr bool        antialias          = false;
    static constexpr bool        linearBlend        = false;
    static constexpr std::size_t maxPolygonVertices = 8;
    static constexpr bool        rowSpanSkip        = true;
    static constexpr bool        dither             = false;
    // The text caches are speed too, and cost the same RAM here as in DefaultTraits;
    // a canvas that draws little text sets them smaller, or to 0.
    static constexpr std::size_t glyphCacheRuns = 8192;   // 32 KB
    static constexpr std::size_t iconCacheRuns  = 2048;   // 12 KB
};

/// For a one-bit canvas: shapes are computed antialiased and the coverage is dithered.
/// Text too -- mcufont's 16 coverage levels become a stipple at the glyph edges, which
/// on a 128 x 64 OLED reads better than a hard threshold.
struct MonoTraits {
    static constexpr bool        antialias          = true;
    static constexpr bool        linearBlend        = false;
    static constexpr std::size_t maxPolygonVertices = 8;
    static constexpr bool        rowSpanSkip        = true;
    static constexpr bool        dither             = true;
    static constexpr std::size_t glyphCacheRuns     = 512;   // a status line's worth, 2 KB
    static constexpr std::size_t iconCacheRuns      = 0;     // no emoji on a one-bit panel
};

/// A one-bit canvas with hard edges: no dithering, coverage thresholded at one half.
/// Crisper for small text and pixel art, at the cost of jagged curves.
struct MonoCrispTraits : MonoTraits {
    static constexpr bool antialias = false;
    static constexpr bool dither    = false;
};

static_assert(Traits<DefaultTraits>);
static_assert(Traits<FastTraits>);
static_assert(Traits<MonoTraits>);
static_assert(Traits<MonoCrispTraits>);

}   // namespace gfx
