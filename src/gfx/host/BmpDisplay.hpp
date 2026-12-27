#pragma once

#include "../Color.hpp"
#include "../Display.hpp"
#include "../Geometry.hpp"
#include "Bmp.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace gfx::host {

/// A display that is a block of memory: what the panel's RAM would contain, on the host.
///
/// It meets the same `Display` contract as a real panel driver, so a StripRenderer feeds
/// it the same blits in the same order, and the image saved afterwards is what the panel
/// would have shown -- strip boundaries, clipping and all. It is always ready and every
/// transfer completes inside the call, which is the degenerate case of the asynchronous
/// contract.
///
/// Like a panel controller, its RAM can be larger than the glass: `RamW` x `RamH` with the
/// active area at (`ColumnOffset`, `RowOffset`). blitRaw() addresses the RAM directly, the
/// way a panel driver's raw window does, so diagnostics that draw outside the active area
/// can be checked here too.
template<int W, int H, int RamW = W, int RamH = H, int ColumnOffset = 0, int RowOffset = 0>
struct BmpDisplay {
    static constexpr int width  = W;
    static constexpr int height = H;

    static_assert(ColumnOffset + W <= RamW && RowOffset + H <= RamH,
                  "the active area must fit inside the RAM");

    static bool ready() { return true; }

    static bool failed() { return false; }

    static void turn() {}

    /// Every pixel of the RAM, row-major.
    static std::span<Rgb565> ram() {
        static std::vector<Rgb565> pixels(static_cast<std::size_t>(RamW) * RamH);
        return pixels;
    }

    static Rgb565& ramAt(int x,
                         int y) {
        return ram()[(static_cast<std::size_t>(y) * RamW) + static_cast<std::size_t>(x)];
    }

    /// Transfers to the active area. Out-of-range rectangles are refused rather than
    /// clipped: a panel would corrupt the picture, and this is where that is caught.
    static void blit(Rect const&             r,
                     std::span<Rgb565 const> pixels) {
        if(!fits(r) || pixels.size() < r.pixelCount()) {
            ++rejected_;
            return;
        }
        ++blits_;
        for(int row = 0; row < r.h; ++row) {
            std::copy_n(pixels.begin() + (static_cast<std::ptrdiff_t>(row) * r.w),
                        r.w,
                        &ramAt(r.x + ColumnOffset, r.y + RowOffset + row));
        }
    }

    static void fill(Rect const& r,
                     Rgb565      c) {
        if(!fits(r)) {
            ++rejected_;
            return;
        }
        ++fills_;
        for(int row = 0; row < r.h; ++row) {
            std::fill_n(&ramAt(r.x + ColumnOffset, r.y + RowOffset + row), r.w, c);
        }
    }

    /// Transfer to RAM coordinates, inclusive corners, like a panel's raw window.
    static void blitRaw(int                     x0,
                        int                     y0,
                        int                     x1,
                        int                     y1,
                        std::span<Rgb565 const> pixels) {
        auto const w = x1 - x0 + 1;
        auto const h = y1 - y0 + 1;
        if(x0 < 0 || y0 < 0 || w <= 0 || h <= 0 || x1 >= RamW || y1 >= RamH
           || pixels.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h))
        {
            ++rejected_;
            return;
        }
        ++blits_;
        for(int row = 0; row < h; ++row) {
            std::copy_n(pixels.begin() + (static_cast<std::ptrdiff_t>(row) * w),
                        w,
                        &ramAt(x0, y0 + row));
        }
    }

    static void clearRam(Rgb565 c = Colors::black) { std::ranges::fill(ram(), c); }

    /// The active area as a contiguous image.
    static std::vector<Rgb565> active() {
        std::vector<Rgb565> out(static_cast<std::size_t>(W) * H);
        for(int y = 0; y < H; ++y) {
            std::copy_n(&ramAt(ColumnOffset, RowOffset + y),
                        W,
                        out.begin() + (static_cast<std::ptrdiff_t>(y) * W));
        }
        return out;
    }

    /// Save the active area (what the glass shows).
    static bool save(std::string const& path) { return writeBmp(path, W, H, active()); }

    /// Save all of the RAM, active area at its offset.
    static bool saveRaw(std::string const& path) { return writeBmp(path, RamW, RamH, ram()); }

    static std::uint32_t blits() { return blits_; }

    static std::uint32_t fills() { return fills_; }

    /// Transfers refused for being out of range. A correct renderer never produces one.
    static std::uint32_t rejected() { return rejected_; }

    static void resetCounters() { blits_ = fills_ = rejected_ = 0; }

private:
    static constexpr bool fits(Rect const& r) {
        return !r.empty() && r.x >= 0 && r.y >= 0 && r.right() <= W && r.bottom() <= H;
    }

    static inline std::uint32_t blits_{};
    static inline std::uint32_t fills_{};
    static inline std::uint32_t rejected_{};
};

static_assert(Display<BmpDisplay<8,
                                 8>>);

/// A one-bit display that is a block of memory: the page-packed RAM image a
/// monochrome OLED would hold, saved as a black-and-white BMP.
template<int W, int H>
struct MonoBmpDisplay {
    static constexpr int width  = W;
    static constexpr int height = H;
    static constexpr int pages  = (H + 7) / 8;

    static bool ready() { return true; }

    static bool failed() { return false; }

    static void turn() {}

    static std::span<std::uint8_t> ram() {
        static std::vector<std::uint8_t> pagesHere(static_cast<std::size_t>(W) * pages);
        return pagesHere;
    }

    static void blitPages(std::span<std::uint8_t const> pagesHere) {
        if(pagesHere.size() < ram().size()) {
            ++rejected_;
            return;
        }
        ++blits_;
        std::copy_n(pagesHere.begin(), ram().size(), ram().begin());
    }

    /// The frame as pixels: lit is white.
    static std::vector<Rgb565> image() {
        std::vector<Rgb565> out(static_cast<std::size_t>(W) * H);
        for(int y = 0; y < H; ++y) {
            for(int x = 0; x < W; ++x) {
                auto const b
                  = ram()[(static_cast<std::size_t>(y / 8) * W) + static_cast<std::size_t>(x)];
                auto const on = (b & (1U << (static_cast<unsigned>(y) & 7U))) != 0;
                out[(static_cast<std::size_t>(y) * W) + static_cast<std::size_t>(x)]
                  = on ? Colors::white : Colors::black;
            }
        }
        return out;
    }

    static bool save(std::string const& path) { return writeBmp(path, W, H, image()); }

    static std::uint32_t blits() { return blits_; }

    static std::uint32_t rejected() { return rejected_; }

private:
    static inline std::uint32_t blits_{};
    static inline std::uint32_t rejected_{};
};

static_assert(MonoDisplay<MonoBmpDisplay<128,
                                         64>>);

}   // namespace gfx::host
