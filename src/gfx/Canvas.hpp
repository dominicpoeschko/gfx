#pragma once

#include "Color.hpp"
#include "Config.hpp"
#include "Geometry.hpp"
#include "Images.hpp"
#include "Painter.hpp"
#include "Shapes.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>

namespace gfx {

/// The complete painter: every store derives from this. The three layers are
/// PainterBase (Painter.hpp: origin, clip, recording, pixels, spans), Shapes
/// (Shapes.hpp) and Images (Images.hpp); a store adds its pixel memory and the aliases
/// `Pixel`, `TraitsType`, `Prepared` and `Band`.
struct Painter : Images {};

/// A rectangle of pixels the application owns, sized at compile time.
///
/// A display driver deliberately does not have one of these: a 466 x 466 surface is
/// 424 KB of an RP2350's 520 KB, and most drawing does not need it. Sizing the surface
/// here lets the application pick -- a 466 x 48 strip is 44 KB and renders a full screen
/// in ten blits, while Canvas<466, 466> also compiles for anyone who wants to pay for it.
/// The pixels are already in wire order (see Rgb565), so span() goes straight to a DMA
/// with no conversion pass.
template<int W, int H, Traits T = DefaultTraits>
struct Canvas : Painter {
    static_assert(W > 0 && H > 0,
                  "a canvas needs a positive size");

    using Pixel      = Rgb565;
    using TraitsType = T;
    using Prepared   = PreparedFor<Pixel>;
    using Band       = gfx::Band<Pixel>;

    static constexpr int width  = W;
    static constexpr int height = H;

    /// What one of these costs in RAM, for a budget static_assert at the point of use.
    static constexpr std::size_t bytes
      = static_cast<std::size_t>(W) * static_cast<std::size_t>(H) * sizeof(Rgb565);

    // Word aligned by its own declaration: fillRow and the row hash store and load words over the pixels, and a
    // pixel alone is two bytes of alignment 1 - without this the alignment is whatever the members before happen
    // to leave.
    alignas(4) std::array<Rgb565,
                          static_cast<std::size_t>(W) * static_cast<std::size_t>(H)> pixels{};

    [[nodiscard]] constexpr Rgb565 load(int lx,
                                        int ly) const {
        return store(lx, ly);
    }

    GFX_RAM constexpr void put(int    lx,
                               int    ly,
                               Rgb565 p) {
        store(lx, ly) = p;
    }

    /// The row's pixels, for a rasteriser that resolves the address once per span.
    [[nodiscard]] constexpr Rgb565* rowPointer(int ly) { return &store(0, ly); }

    /// A row is contiguous: a flat run is one fill (Painter::span). Two pixels per
    /// word store: the halfword loop was 1.5 cycles a pixel, a clear 0.6 (2026-09-05).
    GFX_RAM constexpr void fillRow(int    lx,
                                   int    ly,
                                   int    len,
                                   Rgb565 p) {
        if consteval {
            std::fill_n(&store(lx, ly), static_cast<std::size_t>(len), p);
        } else {
            if(len <= 0) { return; }
            auto* dst = &store(lx, ly);
            if((reinterpret_cast<std::uintptr_t>(dst) & 2U) != 0U) {
                *dst++ = p;
                --len;
            }
            using Word [[gnu::may_alias]] = std::uint32_t;
            auto const h                  = std::bit_cast<std::uint16_t>(p);
            auto const w = static_cast<std::uint32_t>(h) | (static_cast<std::uint32_t>(h) << 16U);
            // through void*: dst is 4-aligned here (the test above), which a reinterpret_cast from Rgb565* does not
            // tell gcc (-Wcast-align)
            auto* d32 = static_cast<Word*>(static_cast<void*>(dst));
            for(; len >= 8; len -= 8, d32 += 4) {
                d32[0] = w;
                d32[1] = w;
                d32[2] = w;
                d32[3] = w;
            }
            for(; len >= 2; len -= 2) { *d32++ = w; }
            if(len > 0) { *static_cast<Rgb565*>(static_cast<void*>(d32)) = p; }
        }
    }

    [[nodiscard]] constexpr Rgb565& store(int lx,
                                          int ly) {
        return pixels[static_cast<std::size_t>(ly) * static_cast<std::size_t>(W)
                      + static_cast<std::size_t>(lx)];
    }

    [[nodiscard]] constexpr Rgb565 const& store(int lx,
                                                int ly) const {
        return pixels[static_cast<std::size_t>(ly) * static_cast<std::size_t>(W)
                      + static_cast<std::size_t>(lx)];
    }

    constexpr void fillAll(Rgb565 c) { pixels.fill(c); }

    /// The pixels, row-major, in wire order. The first `rows` rows are
    /// `span().first(rows * width)`.
    [[nodiscard]] constexpr std::span<Rgb565 const> span() const { return pixels; }

    [[nodiscard]] constexpr std::span<Rgb565> span() { return pixels; }

    [[nodiscard]] constexpr std::span<Rgb565 const> rows(int count) const {
        return span().first(static_cast<std::size_t>(count) * static_cast<std::size_t>(W));
    }

    /// The whole canvas as an image, for drawImage() into another canvas.
    [[nodiscard]] constexpr ImageView image() const { return {W, H, span()}; }
};

/// A one-bit canvas, packed the way the SSD1306 family's display RAM is: each byte
/// holds eight vertically adjacent pixels of one column, bit 0 the topmost, and the
/// bytes run column by column across a "page" of eight rows, page after page. pageBytes()
/// is therefore exactly what the controller wants written, with no repacking.
///
/// 128 x 64 is a kilobyte. Every primitive of Painter works on it; with MonoTraits the
/// antialiasing becomes dithering, with MonoCrispTraits a plain threshold.
template<int W, int H, Traits T = MonoTraits>
struct MonoCanvas : Painter {
    static_assert(W > 0 && H > 0,
                  "a canvas needs a positive size");

    using Pixel      = Mono;
    using TraitsType = T;
    using Prepared   = PreparedFor<Pixel>;
    using Band       = gfx::Band<Pixel>;

    static constexpr int width  = W;
    static constexpr int height = H;
    static constexpr int pages  = (H + 7) / 8;

    static constexpr std::size_t bytesValue
      = static_cast<std::size_t>(W) * static_cast<std::size_t>(pages);

    std::array<std::uint8_t, bytesValue> bytes{};

    [[nodiscard]] static constexpr std::size_t index(int lx,
                                                     int ly) {
        return (static_cast<std::size_t>(ly / 8) * static_cast<std::size_t>(W))
             + static_cast<std::size_t>(lx);
    }

    [[nodiscard]] static constexpr std::uint8_t bit(int ly) {
        return static_cast<std::uint8_t>(1U << (static_cast<unsigned>(ly) & 7U));
    }

    [[nodiscard]] constexpr Mono load(int lx,
                                      int ly) const {
        return Mono{(bytes[index(lx, ly)] & bit(ly)) != 0};
    }

    GFX_RAM constexpr void put(int  lx,
                               int  ly,
                               Mono p) {
        auto& b = bytes[index(lx, ly)];
        b = p.on ? static_cast<std::uint8_t>(b | bit(ly)) : static_cast<std::uint8_t>(b & ~bit(ly));
    }

    constexpr void fillAll(Mono c) { bytes.fill(c.on ? std::uint8_t{0xFF} : std::uint8_t{0x00}); }

    /// The page-packed bytes, page 0 first: the controller's RAM image.
    [[nodiscard]] constexpr std::span<std::uint8_t const> pageBytes() const { return bytes; }

    /// One page's bytes.
    [[nodiscard]] constexpr std::span<std::uint8_t const> page(int p) const {
        return std::span<std::uint8_t const>{bytes}.subspan(static_cast<std::size_t>(p)
                                                              * static_cast<std::size_t>(W),
                                                            static_cast<std::size_t>(W));
    }
};

/// MonoCanvas over page storage somebody else owns -- the page RAM inside a display
/// driver, so the frame exists once instead of being drawn here and copied there. Same
/// layout, same primitives; what it adds is `dirty`, a bit per page set by every write, so
/// a driver that knows only page 3 changed sends that page and no other.
///
/// It addresses the pages as pages, not as one flat run of bytes, because the storage it
/// borrows is an array of per-page arrays and walking off the end of one of them into the
/// next is not something a program may do.
///
///     MonoCanvasView<128, 64> c{panel.pageRam()};
///     c.clear(Mono::unlit());
///     Text::draw(c, {64, 32}, Sans{}, "hello", Mono::lit(), Anchor::centre());
///     panel.pagesChanged(c.takeDirty());
template<int W, int H, Traits T = MonoTraits>
struct MonoCanvasView : Painter {
    static_assert(W > 0 && H > 0,
                  "a canvas needs a positive size");

    using Pixel      = Mono;
    using TraitsType = T;
    using Prepared   = PreparedFor<Pixel>;
    using Band       = gfx::Band<Pixel>;

    static constexpr int width      = W;
    static constexpr int height     = H;
    static constexpr int pagesValue = (H + 7) / 8;

    using PageBytes = std::array<std::uint8_t, static_cast<std::size_t>(W)>;

    static constexpr std::uint32_t allPages
      = static_cast<std::uint32_t>((std::uint64_t{1} << pagesValue) - 1U);

    std::span<PageBytes, static_cast<std::size_t>(pagesValue)> pages;

    /// One bit per page written since the last takeDirty().
    std::uint32_t dirty{};

    /// A canvas over the driver's pages. Not an aggregate, so the borrowed storage is named
    /// rather than following an empty brace pair for the Painter base.
    constexpr explicit MonoCanvasView(std::span<PageBytes,
                                                static_cast<std::size_t>(pagesValue)> ram)
      : pages{ram} {}

    [[nodiscard]] static constexpr std::uint8_t bit(int ly) {
        return static_cast<std::uint8_t>(1U << (static_cast<unsigned>(ly) & 7U));
    }

    [[nodiscard]] constexpr Mono load(int lx,
                                      int ly) const {
        return Mono{
          (pages[static_cast<std::size_t>(ly / 8)][static_cast<std::size_t>(lx)] & bit(ly)) != 0};
    }

    GFX_RAM constexpr void put(int  lx,
                               int  ly,
                               Mono p) {
        auto& b = pages[static_cast<std::size_t>(ly / 8)][static_cast<std::size_t>(lx)];
        b = p.on ? static_cast<std::uint8_t>(b | bit(ly)) : static_cast<std::uint8_t>(b & ~bit(ly));
        dirty |= 1U << (ly / 8);
    }

    constexpr void fillAll(Mono c) {
        auto const v = c.on ? std::uint8_t{0xFF} : std::uint8_t{0x00};
        for(auto& page : pages) { page.fill(v); }
        dirty = allPages;
    }

    /// Which pages have been written since this was last asked, and forget them.
    [[nodiscard]] constexpr std::uint32_t takeDirty() {
        auto const d = dirty;
        dirty        = 0;
        return d;
    }

    /// One page's bytes.
    [[nodiscard]] constexpr std::span<std::uint8_t const> page(int p) const {
        return pages[static_cast<std::size_t>(p)];
    }
};

/// A coverage canvas: one byte per pixel, no colour. Every primitive and Text::draw work
/// on it, and mask() is the AlphaMask the result becomes -- which, since all of it is
/// constexpr, can happen at compile time:
///     constexpr auto Arrow = gfx::renderMask<24, 24>([](auto& c) {
///         c.fillTriangle({12, 2}, {22, 20}, {2, 20}, gfx::Colors::white);
///     });
/// is an antialiased icon in flash, drawn later in any colour with drawAlphaMask().
template<int W, int H, Traits T = DefaultTraits>
struct AlphaCanvas : Painter {
    static_assert(W > 0 && H > 0,
                  "a canvas needs a positive size");

    using Pixel      = Alpha;
    using TraitsType = T;
    using Prepared   = PreparedFor<Pixel>;
    using Band       = gfx::Band<Pixel>;

    static constexpr int width  = W;
    static constexpr int height = H;

    static constexpr std::size_t bytes = static_cast<std::size_t>(W) * static_cast<std::size_t>(H);

    std::array<std::uint8_t, bytes> alpha{};

    [[nodiscard]] constexpr Alpha load(int lx,
                                       int ly) const {
        return Alpha{alpha[index(lx, ly)]};
    }

    GFX_RAM constexpr void put(int   lx,
                               int   ly,
                               Alpha p) {
        alpha[index(lx, ly)] = p.a;
    }

    constexpr void fillAll(Alpha c) { alpha.fill(c.a); }

    [[nodiscard]] static constexpr std::size_t index(int lx,
                                                     int ly) {
        return (static_cast<std::size_t>(ly) * static_cast<std::size_t>(W))
             + static_cast<std::size_t>(lx);
    }

    /// The coverage as a sized mask, for drawAlphaMask().
    [[nodiscard]] constexpr AlphaMask<W,
                                      H>
    mask() const {
        return AlphaMask<W, H>{alpha};
    }
};

static_assert(Store<Canvas<8,
                           8>>
              && Store<MonoCanvas<8,
                                  8>>
              && Store<AlphaCanvas<8,
                                   8>>);

/// Draw into a fresh W x H canvas and hand back the pixels. Constexpr, so a constant
/// image is rendered by the compiler and lives in flash.
template<int                        W,
         int                        H,
         Traits                     T = DefaultTraits,
         std::invocable<Canvas<W,
                               H,
                               T>&> Draw>
[[nodiscard]] constexpr Image<W,
                              H>
render(Draw&& draw) {
    Canvas<W, H, T> c{};
    draw(c);
    return Image<W, H>{c.pixels};
}

/// The same for a coverage mask: draw in any colour, keep the ink.
template<int                             W,
         int                             H,
         Traits                          T = DefaultTraits,
         std::invocable<AlphaCanvas<W,
                                    H,
                                    T>&> Draw>
[[nodiscard]] constexpr AlphaMask<W,
                                  H>
renderMask(Draw&& draw) {
    AlphaCanvas<W, H, T> c{};
    draw(c);
    return c.mask();
}

}   // namespace gfx
