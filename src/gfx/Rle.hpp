#pragma once
/// Run-length images: artwork with transparency and antialiased edges, in flash.
///
/// A picture of the vehicle rendered from vector art is mostly flat colour: a 394 x 204
/// side view is 161 KB as an Image<> and reads the same 161 KB out of XIP flash every
/// frame, while as runs it is a few tens of KB and its interior goes onto the canvas as
/// spans. Each run is `count` pixels of one Rgb565 colour at one coverage: coverage 0
/// is transparent (skipped: the art sits on whatever the page drew), 255 is stored
/// outright, anything between is composited per pixel, which is what keeps the edges
/// antialiased over any ground. Rows are indexed, so a strip renderer starts at its own
/// first row.
///
/// `RleLayer` is an image with an offset inside another: the lit lens and the glow of a
/// lamp, drawn over the base picture when that lamp is on (assets/Defender.hpp).
///
/// The tables are produced by the artwork's generator (downloads/defender/stylized/
/// generate.py writes assets/Defender.hpp); nothing here parses a file at run time.
#include "Color.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace gfx {

struct RleRun {
    std::uint8_t count;   ///< pixels, 1..255
    std::uint8_t alpha;   ///< coverage: 0 transparent, 255 opaque
    std::uint8_t hi;      ///< the colour, Rgb565 wire order
    std::uint8_t lo;

    [[nodiscard]] constexpr Rgb565 colour() const {
        Rgb565 c{};
        c.hi = static_cast<std::byte>(hi);
        c.lo = static_cast<std::byte>(lo);
        return c;
    }
};

/// A view of a run-length image: what drawRle() takes.
struct RleView {
    int                            width{};
    int                            height{};
    std::span<std::uint32_t const> rowStart{};   ///< height + 1 entries: first run of each row
    std::span<RleRun const>        runs{};

    [[nodiscard]] constexpr bool complete() const {
        return width > 0 && height > 0 && rowStart.size() == static_cast<std::size_t>(height) + 1
            && rowStart[static_cast<std::size_t>(height)] <= runs.size();
    }

    /// The whole table, checked: rows in order, every row's runs adding up to exactly
    /// `width`, no empty run. What a static_assert on a generated or baked image uses.
    [[nodiscard]] constexpr bool valid() const {
        if(!complete()) { return false; }
        for(int y = 0; y < height; ++y) {
            auto const from = rowStart[static_cast<std::size_t>(y)];
            auto const to   = rowStart[static_cast<std::size_t>(y) + 1];
            if(to < from) { return false; }
            int sum = 0;
            for(auto i = from; i < to; ++i) {
                if(runs[i].count == 0) { return false; }
                sum += runs[i].count;
            }
            if(sum != width) { return false; }
        }
        return true;
    }
};

/// A run-length image whose size is part of its type: constexpr tables in flash.
template<std::size_t Runs, int H>
struct RleImage {
    int                                                        width;
    int                                                        height;
    std::array<std::uint32_t, static_cast<std::size_t>(H) + 1> rows;
    std::array<RleRun, Runs>                                   runs;

    [[nodiscard]] constexpr RleView view() const { return RleView{width, height, rows, runs}; }

    [[nodiscard]] constexpr bool valid() const { return view().valid(); }
};

/// An image placed inside another, by the offset of its top left corner.
struct RleLayer {
    int     x{};
    int     y{};
    RleView image{};
};

/// A pixel as the encoder sees it: coverage and the colour's raw RGB565 value.
struct RlePixel {
    std::uint8_t  alpha{};
    std::uint16_t rgb{};
};

/// Run-length encode a `w` x `h` picture: `load(x, y)` gives an RlePixel, a run is up
/// to 255 pixels of one coverage and (unless transparent) one colour. `row(y, first)`
/// is told each row's first run index before the row is walked, `run(RleRun)` each
/// run; `run` returns false to stop (a table that is full). Returns the run count.
/// The one encoder behind bake(), prerenderIcon() and the icon's ink count.
template<typename Load,
         typename Row,
         typename Run>
constexpr std::size_t rleEncode(int    w,
                                int    h,
                                Load&& load,
                                Row&&  row,
                                Run&&  run) {
    std::size_t count = 0;
    for(int y = 0; y < h; ++y) {
        row(y, count);
        int x = 0;
        while(x < w) {
            auto const p   = load(x, y);
            int        len = 1;
            while(x + len < w && len < 255) {
                auto const q = load(x + len, y);
                if(q.alpha != p.alpha || (p.alpha != 0 && q.rgb != p.rgb)) { break; }
                ++len;
            }
            if(!run(RleRun{static_cast<std::uint8_t>(len),
                           p.alpha,
                           static_cast<std::uint8_t>(p.rgb >> 8U),
                           static_cast<std::uint8_t>(p.rgb & 0xFFU)}))
            {
                return count;
            }
            ++count;
            x += len;
        }
    }
    return count;
}

}   // namespace gfx
