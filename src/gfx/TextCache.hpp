#pragma once

#include "Config.hpp"

#include <cstddef>
#include <cstdint>
#include <mcufont/Mcufont.hpp>

/// The run cache behind Text::draw (TextDraw.hpp): a decoded glyph's runs kept between
/// strips and frames, for the face's glyphs and for the colour glyphs (emoji) alike.
/// Sized by the canvas traits (Config.hpp glyphCacheRuns / iconCacheRuns), one arena per
/// pixel type and traits.
namespace gfx::Text::Detail {

/// A run of a glyph relative to its origin: x, y, length, coverage.
struct GlyphRun {
    std::uint8_t dx;
    std::uint8_t dy;
    std::uint8_t count;
    std::uint8_t alpha;
};

/// The same with the run's colour (an emoji's layers carry one each), six bytes.
struct IconRun {
    std::uint8_t  dx;
    std::uint8_t  dy;
    std::uint8_t  count;
    std::uint8_t  alpha;
    std::uint16_t rgb;
};

/// Draw one glyph of `font` through `sink`: a colour font renders its layers, a face
/// renders through mcufont's fallback (the substitute glyph for one it lacks).
template<typename Font,
         typename Sink>
GFX_RAM constexpr void renderGlyph(Font const&  font,
                                   std::int16_t x,
                                   std::int16_t y,
                                   char32_t     cp,
                                   Sink&        sink) {
    if constexpr(std::same_as<Font, mcufont::ColorFont>) {
        font.render(x, y, cp, sink);
    } else {
        // mcufont::renderCharacter's fallback, written here so that the decode path
        // stays in the RAM the decoder itself is placed in (MCUFONT_CODE_IN_RAM).
        if(font.render(x, y, cp, sink) == 0) { font.render(x, y, font.metrics.fallback, sink); }
    }
}

/// A sink that draws nothing: the second recording of a glyph whose pixels are
/// already on the canvas.
struct DropSink {
    template<typename... Colour>
    void operator()(std::int16_t,
                    std::int16_t,
                    std::uint8_t,
                    std::uint8_t,
                    Colour...) const {}
};

/// Runs of decoded glyphs, kept. The strip renderer draws a page once per strip,
/// so a glyph was RLE-decoded once for every strip it touched, every frame; on the
/// glass that was two thirds of the text cost (RPM's four big digits: 8 ms a frame
/// of decoding for 3 ms of pixels), and an icon decoded layer by layer into every
/// strip was 18 ms a frame for twenty of them. Here a glyph is decoded once, its
/// runs - relative to the glyph's origin - are kept, and replayed through the same
/// sink the decoder fed, so the pixels are the same; rows outside the strip cost
/// one compare each.
///
/// Direct-mapped on (font, code point). When the arena is nearly full it starts
/// over: a page's handful of glyphs is decoded once more and settles again. `Tag`
/// (the canvas's pixel type) keeps the two cores' painters apart (an Rgb565 panel
/// on one, a Mono OLED on the other) while two canvases of the same kind share the
/// arena; constant evaluation bypasses it. `Runs` 0 turns it off.
template<typename Run, std::size_t Runs, std::size_t Entries, typename Tag>
struct RunCache {
    static constexpr bool enabled = Runs > 0;

    struct Entry {
        void const*   font{};
        char32_t      cp{};
        std::uint32_t first{};
        std::uint32_t count{};
        bool          valid{};
    };

    static inline Run           runs[enabled ? Runs : 1]{};
    static inline Entry         entries[enabled ? Entries : 1]{};
    static inline std::uint32_t used = 0;

    static std::size_t slotOf(void const* font,
                              char32_t    cp) {
        auto h = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(font))
               ^ (static_cast<std::uint32_t>(cp) * 2654435761U);
        h ^= h >> 16;
        return h & (Entries - 1);
    }

    static void reset() {
        GFX_PROFILE_ADD_COUNT(ProfileReset);
        used = 0;
        for(auto& e : entries) { e.valid = false; }
    }

    /// Hand a cached glyph's runs, placed at (x, y), to `sink`; false if it is not
    /// cached. The sink is the decoder's (a run with, for a colour glyph, its colour):
    /// the text draw's blend, or arc text's mask fill.
    template<typename Sink>
    static bool replay(void const* font,
                       char32_t    cp,
                       int         x,
                       int         y,
                       Sink&       sink) {
        auto const& e = entries[slotOf(font, cp)];
        if(!e.valid || e.font != font || e.cp != cp) { return false; }
        GFX_PROFILE_SCOPE(ProfileReplay);
        auto const end = e.first + e.count;
        for(std::uint32_t i = e.first; i < end; ++i) {
            auto const& r = runs[i];
            if constexpr(requires { r.rgb; }) {
                sink(static_cast<std::int16_t>(x + r.dx),
                     static_cast<std::int16_t>(y + r.dy),
                     r.count,
                     r.alpha,
                     r.rgb);
            } else {
                sink(static_cast<std::int16_t>(x + r.dx),
                     static_cast<std::int16_t>(y + r.dy),
                     r.count,
                     r.alpha);
            }
        }
        return true;
    }

    /// The decoder's sink while a glyph is recorded: forwards every run to the
    /// real sink and appends it to the arena. `ok` goes false if the glyph does
    /// not fit the run format or the arena, in which case nothing is kept.
    template<typename Inner>
    struct Recorder {
        Inner&        inner;
        std::int16_t  x0;
        std::int16_t  y0;
        std::uint32_t begin;
        std::uint32_t n{};
        bool          ok{true};

        template<typename... Colour>
        void operator()(std::int16_t px0,
                        std::int16_t py,
                        std::uint8_t count,
                        std::uint8_t alpha,
                        Colour... colour) {
            inner(px0, py, count, alpha, colour...);
            if(!ok || alpha == 0) { return; }
            int const dx = px0 - x0;
            int const dy = py - y0;
            if(dx < 0 || dx > 255 || dy < 0 || dy > 255 || begin + n >= Runs) {
                ok = false;
                return;
            }
            runs[begin + n] = Run{static_cast<std::uint8_t>(dx),
                                  static_cast<std::uint8_t>(dy),
                                  count,
                                  alpha,
                                  colour...};
            ++n;
        }
    };

    /// Decode `cp` of `font` at (x, y) through the real sink and keep its runs.
    template<typename Font,
             typename Inner>
    static void record(Font const& font,
                       char32_t    cp,
                       int         x,
                       int         y,
                       Inner&      inner) {
        GFX_PROFILE_SCOPE(ProfileDecode);
        Recorder<Inner> rec{inner,
                            static_cast<std::int16_t>(x),
                            static_cast<std::int16_t>(y),
                            used};
        renderGlyph(font, static_cast<std::int16_t>(x), static_cast<std::int16_t>(y), cp, rec);
        if(rec.ok) {
            entries[slotOf(&font, cp)] = Entry{&font, cp, used, rec.n, true};
            used += rec.n;
            return;
        }
        // The arena is full (or the glyph does not fit the run format): start over,
        // and have this glyph as the first of the new generation. The pixels are
        // already on the canvas, so the inner sink is a no-op now.
        if(used == 0) { return; }
        reset();

        DropSink drop{};

        Recorder<DropSink> again{drop,
                                 static_cast<std::int16_t>(x),
                                 static_cast<std::int16_t>(y),
                                 0};
        renderGlyph(font, static_cast<std::int16_t>(x), static_cast<std::int16_t>(y), cp, again);
        if(!again.ok) { return; }
        entries[slotOf(&font, cp)] = Entry{&font, cp, 0, again.n, true};
        used                       = again.n;
    }
};

/// The face's glyphs, 4 bytes a run, Traits::glyphCacheRuns of them.
template<typename Pixel, typename Traits>
using GlyphRunCache = RunCache<GlyphRun, Traits::glyphCacheRuns, 128, Pixel>;

/// The colour glyphs, 6 bytes a run, Traits::iconCacheRuns of them.
template<typename Pixel, typename Traits>
using IconRunCache = RunCache<IconRun, Traits::iconCacheRuns, 32, Pixel>;

}   // namespace gfx::Text::Detail
