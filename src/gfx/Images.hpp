#pragma once

#include "Color.hpp"
#include "Config.hpp"
#include "Geometry.hpp"
#include "Rle.hpp"
#include "Shapes.hpp"

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>

namespace gfx {

/// A read-only view of a rectangle of pixels: a Canvas, a table in flash, a slice of
/// either. Row-major, no stride -- a row is `width` pixels, the next row follows.
/// `pixels` has to hold at least `width * height` entries; drawImage() draws nothing
/// from a view that does not (`complete()`).
struct ImageView {
    int                     width{};
    int                     height{};
    std::span<Rgb565 const> pixels{};

    [[nodiscard]] constexpr bool complete() const {
        return width > 0 && height > 0
            && pixels.size() >= static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    }

    [[nodiscard]] constexpr Rgb565 const& at(int x,
                                             int y) const {
        return pixels[(static_cast<std::size_t>(y) * static_cast<std::size_t>(width))
                      + static_cast<std::size_t>(x)];
    }
};

/// An image whose size is part of its type: a constexpr table of `W * H` pixels, so a
/// table with the wrong number of entries does not compile. `view()` is what the draw
/// functions take.
///     constexpr gfx::Image<2, 2> Checker{{Colors::white, Colors::black,
///                                         Colors::black, Colors::white}};
template<int W, int H>
struct Image {
    static_assert(W > 0 && H > 0,
                  "an image needs a positive size");

    static constexpr int width  = W;
    static constexpr int height = H;

    /// What one of these costs in RAM, for a budget static_assert at the point of use.
    static constexpr std::size_t bytes
      = static_cast<std::size_t>(W) * static_cast<std::size_t>(H) * sizeof(Rgb565);

    std::array<Rgb565, static_cast<std::size_t>(W) * static_cast<std::size_t>(H)> pixels{};

    [[nodiscard]] constexpr ImageView view() const { return {W, H, pixels}; }
};

/// A one-bit-per-pixel mask, most significant bit first, each row padded to a whole
/// byte: the format icon editors and font tools emit. Sized by its type, so
/// `gfx::Mask<8, 8> Arrow{{...}}` with seven bytes does not compile.
template<int W, int H>
struct Mask {
    static_assert(W > 0 && H > 0,
                  "a mask needs a positive size");

    static constexpr int         width  = W;
    static constexpr int         height = H;
    static constexpr std::size_t stride = static_cast<std::size_t>((W + 7) / 8);

    std::array<std::uint8_t, stride* static_cast<std::size_t>(H)> bits{};
};

/// An eight-bit coverage mask (0 = transparent, 255 = solid): a prerendered antialiased
/// icon, `W * H` bytes, sized by its type.
template<int W, int H>
struct AlphaMask {
    static_assert(W > 0 && H > 0,
                  "a mask needs a positive size");

    static constexpr int width  = W;
    static constexpr int height = H;

    std::array<std::uint8_t, static_cast<std::size_t>(W) * static_cast<std::size_t>(H)> alpha{};
};

/// Images, masks and run-length pictures, over Shapes: the third layer of the painter
/// (Painter.hpp).
struct Images : Shapes {
    // ------------------------------------------------------------------ images, masks

    /// Copy an image with its top-left at (x, y), clipped. Rows are copied whole.
    /// Images are Rgb565; on a one-bit canvas each pixel is converted (Mono::fromRgb565).
    /// A view whose span is shorter than its size draws nothing.

public:
    template<Store Self>
    GFX_RAM constexpr void drawImage(this Self&       self,
                                     int              x,
                                     int              y,
                                     ImageView const& img) {
        self.template drawImageImpl<false>(x, y, img, Rgb565{});
    }

    /// Copy an image, leaving pixels of colour `key` untouched: one-bit transparency.
    template<Store Self>
    GFX_RAM constexpr void drawImage(this Self&       self,
                                     int              x,
                                     int              y,
                                     ImageView const& img,
                                     Rgb565           key) {
        self.template drawImageImpl<true>(x, y, img, key);
    }

protected:
    /// The one row loop: whole rows copied when nothing is keyed and the store holds
    /// pixels, a pixel at a time otherwise.
    template<bool  Keyed,
             Store Self>
    GFX_RAM constexpr void drawImageImpl(this Self&       self,
                                         int              x,
                                         int              y,
                                         ImageView const& img,
                                         Rgb565           key) {
        using Pixel = typename Self::Pixel;

        if(self.recordOr(Keyed ? Op::imageKeyed : Op::image,
                         Rect{x, y, img.width, img.height},
                         img.width,
                         img.height,
                         img.pixels,
                         key))
        {
            return;
        }
        if(!img.complete()) { return; }
        auto const rowFrom = std::max(self.top(), y);
        auto const rowTo   = std::min(self.bottom(), y + img.height);
        auto const colFrom = std::max(self.left(), x);
        auto const colTo   = std::min(self.right(), x + img.width);
        if(colFrom >= colTo) { return; }
        for(int row = rowFrom; row < rowTo; ++row) {
            if constexpr(!Keyed
                         && std::same_as<Pixel, Rgb565> && requires(Self& d) { d.store(0, 0); })
            {
                auto const src = img.pixels.subspan(
                  (static_cast<std::size_t>(row - y) * static_cast<std::size_t>(img.width))
                    + static_cast<std::size_t>(colFrom - x),
                  static_cast<std::size_t>(colTo - colFrom));
                std::copy(src.begin(), src.end(), &self.at(colFrom, row));
            } else {
                for(int col = colFrom; col < colTo; ++col) {
                    auto const c = img.at(col - x, row - y);
                    if(!Keyed || c != key) { self.writePixel(col, row, Pixel::fromRgb565(c)); }
                }
            }
        }
    }

public:
    template<Store Self,
             int   IW,
             int   IH>
    GFX_RAM constexpr void drawImage(this Self&       self,
                                     int              x,
                                     int              y,
                                     Image<IW,
                                           IH> const& img) {
        self.drawImage(x, y, img.view());
    }

    template<Store Self,
             int   IW,
             int   IH>
    GFX_RAM constexpr void drawImage(this Self&       self,
                                     int              x,
                                     int              y,
                                     Image<IW,
                                           IH> const& img,
                                     Rgb565           key) {
        self.drawImage(x, y, img.view(), key);
    }

    /// A sized mask (Mask<W, H>): the size and the byte count agree by construction.
    template<Store Self,
             int   MW,
             int   MH>
    GFX_RAM constexpr void drawMask(this Self&           self,
                                    int                  x,
                                    int                  y,
                                    Mask<MW,
                                         MH> const&      mask,
                                    typename Self::Pixel colour) {
        self.drawMask(x, y, MW, MH, mask.bits, colour);
    }

    template<Store Self,
             int   MW,
             int   MH>
    GFX_HOT constexpr void drawAlphaMask(this Self&           self,
                                         int                  x,
                                         int                  y,
                                         AlphaMask<MW,
                                                   MH> const& mask,
                                         typename Self::Pixel colour) {
        self.drawAlphaMask(x, y, MW, MH, mask.alpha, colour);
    }

    /// A one-bit-per-pixel mask, most significant bit first, each row padded to a whole
    /// byte: set bits are painted `colour`. The format icon editors and font tools emit.
    /// Too few bytes for the size draws nothing; Mask<W, H> makes that a compile error.
    template<Store Self>
    GFX_RAM constexpr void drawMask(this Self&                    self,
                                    int                           x,
                                    int                           y,
                                    int                           w,
                                    int                           h,
                                    std::span<std::uint8_t const> bits,
                                    typename Self::Pixel          colour) {
        if(self.recordOr(Op::mask, Rect{x, y, w, h}, w, h, bits, colour)) { return; }
        if(w <= 0 || h <= 0) { return; }
        auto const stride = static_cast<std::size_t>((w + 7) / 8);
        if(bits.size() < stride * static_cast<std::size_t>(h)) { return; }
        auto const rowFrom = std::max(self.top(), y);
        auto const rowTo   = std::min(self.bottom(), y + h);
        auto const colFrom = std::max(self.left(), x);
        auto const colTo   = std::min(self.right(), x + w);
        for(int row = rowFrom; row < rowTo; ++row) {
            auto const* line = &bits[static_cast<std::size_t>(row - y) * stride];
            auto const  set  = [&] [[gnu::always_inline]] (int col) {
                auto const i = static_cast<std::size_t>(col - x);
                return (line[i / 8] & static_cast<std::uint8_t>(0x80U >> (i % 8))) != 0;
            };
            int col = colFrom;
            while(col < colTo) {
                if(!set(col)) {
                    ++col;
                    continue;
                }
                int end = col + 1;
                while(end < colTo && set(end)) { ++end; }
                self.fillSpan(col, row, end - col, colour);
                col = end;
            }
        }
    }

    /// An eight-bit coverage mask (0 = transparent, 255 = solid), composited in
    /// `colour`. What a prerendered antialiased icon is.
    template<Store Self>
    GFX_HOT constexpr void drawAlphaMask(this Self&                    self,
                                         int                           x,
                                         int                           y,
                                         int                           w,
                                         int                           h,
                                         std::span<std::uint8_t const> alpha,
                                         typename Self::Pixel          colour) {
        if(self.recordOr(Op::alphaMask, Rect{x, y, w, h}, w, h, alpha, colour)) { return; }
        GFX_PROFILE_SCOPE(ProfileMask);
        if(w <= 0 || h <= 0
           || alpha.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h))
        {
            return;
        }
        auto const rowFrom = std::max(self.top(), y);
        auto const rowTo   = std::min(self.bottom(), y + h);
        auto const colFrom = std::max(self.left(), x);
        auto const colTo   = std::min(self.right(), x + w);
        if(colFrom >= colTo) { return; }
        auto const fg = prepare(colour);
        // Per pixel with the colour prepared once; a long solid run is a span. Runs of
        // one coverage are short in text (a stem is one or two pixels), so hunting for
        // them cost more than it saved (MASK BENCH, 2026-09-05).
        for(int row = rowFrom; row < rowTo; ++row) {
            auto const* line
              = &alpha[static_cast<std::size_t>(row - y) * static_cast<std::size_t>(w)];
            for(int col = colFrom; col < colTo;) {
                auto const a = line[static_cast<std::size_t>(col - x)];
                if(a == 0) {
                    ++col;
                    continue;
                }
                if(a == 255) {
                    int end = col + 1;
                    while(end < colTo && line[static_cast<std::size_t>(end - x)] == 255) { ++end; }
                    if(end - col >= 6) {
                        self.fillSpan(col, row, end - col, colour);
                    } else {
                        for(int px = col; px < end; ++px) { self.writePixel(px, row, colour); }
                    }
                    col = end;
                    continue;
                }
                self.writePixel(col,
                                row,
                                self.compositeAt(col, row, fg, self.readPixel(col, row), a));
                ++col;
            }
        }
    }

    /// A run-length image (Rle.hpp) with its top left at (x, y). Transparent runs cost
    /// nothing, opaque runs are spans, the antialiased edge pixels are composited over
    /// what is there. Rows outside the canvas are never visited.
    template<Store Self>
    GFX_HOT constexpr void drawRle(this Self&     self,
                                   int            x,
                                   int            y,
                                   RleView const& img) {
        using Pixel    = typename Self::Pixel;
        using Prepared = typename Self::Prepared;

        if(self
             .recordOr(Op::rle, Rect{x, y, img.width, img.height}, img.width, img.height, img.runs))
        {
            return;
        }
        GFX_PROFILE_SCOPE(ProfileImage);
        if(!img.complete()) { return; }
        auto const rowFrom = std::max(self.top(), y);
        auto const rowTo   = std::min(self.bottom(), y + img.height);
        Prepared   fg{};
        Rgb565     preparedFor{};
        bool       prepared = false;
        for(int py = rowFrom; py < rowTo; ++py) {
            auto const r    = static_cast<std::size_t>(py - y);
            auto const from = img.rowStart[r];
            auto const to   = img.rowStart[r + 1];
            int        px   = x;
            for(auto i = from; i < to; ++i) {
                auto const& run  = img.runs[i];
                int const   next = px + static_cast<int>(run.count);
                if(run.alpha != 0) {
                    auto const x0 = std::max(px, self.left());
                    auto const x1 = std::min(next, self.right());
                    if(x0 < x1) {
                        auto const c = run.colour();
                        if(run.alpha == 255) {
                            self.fillSpan(x0, py, x1 - x0, Pixel::fromRgb565(c));
                        } else {
                            // A glow is one colour in hundreds of runs: prepare it once.
                            if(!prepared || !(c == preparedFor)) {
                                fg          = prepare(Pixel::fromRgb565(c));
                                preparedFor = c;
                                prepared    = true;
                            }
                            self.blendSpan(x0, py, x1 - x0, fg, run.alpha);
                        }
                    }
                }
                px = next;
                if(px >= self.right()) { break; }
            }
        }
    }

    /// A sized image (RleImage, a baked layer): its view.
    template<Store       Self,
             std::size_t Runs,
             int         IH>
    constexpr void drawRle(this Self&          self,
                           int                 x,
                           int                 y,
                           RleImage<Runs,
                                    IH> const& img) {
        self.drawRle(x, y, img.view());
    }

    /// A layer (Rle.hpp) of an image whose top left is at (x, y).
    template<Store Self>
    GFX_RAM constexpr void drawRle(this Self&      self,
                                   int             x,
                                   int             y,
                                   RleLayer const& layer) {
        self.drawRle(x + layer.x, y + layer.y, layer.image);
    }

    /// An eight-bit coverage mask drawn rotated: the mask's point `anchor` (in mask
    /// pixels, fractional allowed) lands on the canvas point `at`, and the mask is turned
    /// `deg` clockwise about it. Each canvas pixel in the turned box is mapped back into
    /// the mask and sampled bilinearly, so the edges stay antialiased at any angle. At
    /// zero degrees with an integer anchor the samples fall on mask pixels exactly and the
    /// result is drawAlphaMask()'s, pixel for pixel. The primitive under Text::drawArc.
    ///
    /// `ink` is the box of the mask's non-zero pixels, when the caller knows it (a glyph
    /// is much smaller than its face box): only its turned image is scanned. Samples
    /// outside it are zero anyway, so the pixels are the same.
    template<Store Self>
    GFX_RAM constexpr void drawAlphaMaskRotated(this Self&                    self,
                                                int                           w,
                                                int                           h,
                                                std::span<std::uint8_t const> alpha,
                                                PointF                        anchor,
                                                PointF                        at,
                                                float                         deg,
                                                typename Self::Pixel          colour) {
        self.drawAlphaMaskRotated(w, h, alpha, anchor, at, deg, colour, Rect{0, 0, w, h});
    }

    template<Store Self>
    GFX_HOT constexpr void drawAlphaMaskRotated(this Self&                    self,
                                                int                           w,
                                                int                           h,
                                                std::span<std::uint8_t const> alpha,
                                                PointF                        anchor,
                                                PointF                        at,
                                                float                         deg,
                                                typename Self::Pixel          colour,
                                                Rect const&                   ink) {
        if(self.recording()) {
            auto const reach
              = cx::sqrt(static_cast<float>((ink.w * ink.w) + (ink.h * ink.h))) + 2.0f;
            self.recordCommand(
              circleBox(at, reach),
              hashOf(Op::alphaMaskRotated, w, h, alpha, anchor, at, deg, colour, ink));
            return;
        }
        GFX_PROFILE_SCOPE(ProfileMaskRot);
        if(w <= 0 || h <= 0 || ink.w <= 0 || ink.h <= 0
           || alpha.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h))
        {
            return;
        }
        auto const rad = deg * degToRad;
        auto const cs  = cx::cos(rad);
        auto const sn  = cx::sin(rad);

        // The mask region that can produce a non-zero sample: the ink box grown by the
        // bilinear support of one pixel (a sample at ink.x - 1 + 0.5 still taps ink.x).
        float const loX = static_cast<float>(ink.x) - 1.0f;
        float const hiX = static_cast<float>(ink.x + ink.w);
        float const loY = static_cast<float>(ink.y) - 1.0f;
        float const hiY = static_cast<float>(ink.y + ink.h);

        // Its turned box on the canvas, from its four corners through the forward
        // rotation: the rows to visit.
        float minX = 1e30f;
        float maxX = -1e30f;
        float minY = 1e30f;
        float maxY = -1e30f;
        for(int corner = 0; corner < 4; ++corner) {
            auto const mx = ((corner & 1) != 0 ? hiX : loX) - anchor.x;
            auto const my = ((corner & 2) != 0 ? hiY : loY) - anchor.y;
            auto const px = at.x + (cs * mx) - (sn * my);
            auto const py = at.y + (sn * mx) + (cs * my);
            minX          = std::min(minX, px);
            maxX          = std::max(maxX, px);
            minY          = std::min(minY, py);
            maxY          = std::max(maxY, py);
        }

        auto const rowFrom = std::max(self.top(), static_cast<int>(cx::floor(minY)) - 1);
        auto const rowTo   = std::min(self.bottom() - 1, static_cast<int>(cx::ceil(maxY)) + 1);
        auto const colFrom = std::max(self.left(), static_cast<int>(cx::floor(minX)) - 1);
        auto const colTo   = std::min(self.right() - 1, static_cast<int>(cx::ceil(maxX)) + 1);
        if(rowFrom > rowTo || colFrom > colTo) { return; }

        auto const fg = prepare(colour);

        auto const tap = [&] [[gnu::always_inline]] (int i, int j) -> float {
            if(i < 0 || j < 0 || i >= w || j >= h) { return 0.0f; }
            return static_cast<float>(
              alpha[(static_cast<std::size_t>(j) * static_cast<std::size_t>(w))
                    + static_cast<std::size_t>(i)]);
        };

        // On a row the inverse map is linear in the column: mx = bx + cs * dx and
        // my = by - sn * dx. Each of the four bounds is then one end of a dx interval,
        // and the row's pixels worth visiting are that interval - the turned box's
        // bounding box is up to twice its area at 45 degrees. Reciprocals once.
        constexpr float far    = 1.0e9f;
        bool const      csFlat = cs > -1.0e-6f && cs < 1.0e-6f;
        bool const      snFlat = sn > -1.0e-6f && sn < 1.0e-6f;
        float const     invCs  = csFlat ? 0.0f : 1.0f / cs;
        float const     invSn  = snFlat ? 0.0f : 1.0f / sn;

        for(int py = rowFrom; py <= rowTo; ++py) {
            auto const  dy = static_cast<float>(py) - at.y;
            float const bx = anchor.x + (sn * dy);
            float const by = anchor.y + (cs * dy);
            float       lo = -far;
            float       hi = far;
            if(csFlat) {
                if(bx < loX || bx > hiX) { continue; }
            } else if(cs > 0.0f) {
                lo = std::max(lo, (loX - bx) * invCs);
                hi = std::min(hi, (hiX - bx) * invCs);
            } else {
                lo = std::max(lo, (hiX - bx) * invCs);
                hi = std::min(hi, (loX - bx) * invCs);
            }
            if(snFlat) {
                if(by < loY || by > hiY) { continue; }
            } else if(sn < 0.0f) {   // my = by - sn * dx rises with dx
                lo = std::max(lo, (by - loY) * invSn);
                hi = std::min(hi, (by - hiY) * invSn);
            } else {
                lo = std::max(lo, (by - hiY) * invSn);
                hi = std::min(hi, (by - loY) * invSn);
            }
            if(lo > hi) { continue; }
            auto const xa = std::max(colFrom, static_cast<int>(cx::ceil(at.x + lo)) - 1);
            auto const xb = std::min(colTo, static_cast<int>(cx::floor(at.x + hi)) + 1);

            // The inverse map is linear along the row: step it rather than multiply per
            // pixel, and weigh the four taps in 8-bit integers.
            float mx = bx + (cs * (static_cast<float>(xa) - at.x));
            float my = by - (sn * (static_cast<float>(xa) - at.x));
            for(int px = xa; px <= xb; ++px, mx += cs, my -= sn) {
                if(mx < loX || my < loY || mx > hiX || my > hiY) { continue; }
                auto const fx0 = cx::floor(mx);
                auto const fy0 = cx::floor(my);
                auto const i0  = static_cast<int>(fx0);
                auto const j0  = static_cast<int>(fy0);
                auto const tx  = static_cast<unsigned>((mx - fx0) * 256.0f);
                auto const ty  = static_cast<unsigned>((my - fy0) * 256.0f);
                unsigned   a00{};
                unsigned   a10{};
                unsigned   a01{};
                unsigned   a11{};
                if(i0 >= 0 && j0 >= 0 && i0 + 1 < w && j0 + 1 < h) {
                    auto const row0 = static_cast<std::size_t>(j0) * static_cast<std::size_t>(w);
                    auto const row1 = row0 + static_cast<std::size_t>(w);
                    auto const i    = static_cast<std::size_t>(i0);
                    a00             = alpha[row0 + i];
                    a10             = alpha[row0 + i + 1];
                    a01             = alpha[row1 + i];
                    a11             = alpha[row1 + i + 1];
                } else {
                    a00 = static_cast<unsigned>(tap(i0, j0));
                    a10 = static_cast<unsigned>(tap(i0 + 1, j0));
                    a01 = static_cast<unsigned>(tap(i0, j0 + 1));
                    a11 = static_cast<unsigned>(tap(i0 + 1, j0 + 1));
                }
                if((a00 | a10 | a01 | a11) == 0) { continue; }
                auto const top    = (a00 * (256U - tx)) + (a10 * tx);
                auto const bottom = (a01 * (256U - tx)) + (a11 * tx);
                auto const a      = ((top * (256U - ty)) + (bottom * ty)) >> 16U;
                if(a == 0) { continue; }
                self.coverPixel(px,
                                py,
                                fg,
                                std::min(static_cast<float>(a) * (1.0f / 255.0f), 1.0f));
            }
        }
    }

    template<Store Self,
             int   MW,
             int   MH>
    GFX_RAM constexpr void drawAlphaMaskRotated(this Self&           self,
                                                int                  x,
                                                int                  y,
                                                AlphaMask<MW,
                                                          MH> const& mask,
                                                PointF               anchor,
                                                float                deg,
                                                typename Self::Pixel colour) {
        self.drawAlphaMaskRotated(MW,
                                  MH,
                                  mask.alpha,
                                  anchor,
                                  PointF{static_cast<float>(x), static_cast<float>(y)},
                                  deg,
                                  colour);
    }

    // ------------------------------------------------------------- at a Point
    //
    // The same draws with a Point for the top-left corner, for a page that keeps its
    // layout in Points and Rects.

    template<Store Self,
             typename Img>
        requires requires(Self&      d,
                          Img const& i) { d.drawImage(0, 0, i); }
    constexpr void drawImage(this Self& self,
                             Point      at,
                             Img const& img) {
        self.drawImage(at.x, at.y, img);
    }

    template<Store Self,
             int   MW,
             int   MH>
    constexpr void drawMask(this Self&           self,
                            Point                at,
                            Mask<MW,
                                 MH> const&      mask,
                            typename Self::Pixel colour) {
        self.drawMask(at.x, at.y, mask, colour);
    }

    template<Store Self,
             int   MW,
             int   MH>
    constexpr void drawAlphaMask(this Self&           self,
                                 Point                at,
                                 AlphaMask<MW,
                                           MH> const& mask,
                                 typename Self::Pixel colour) {
        self.drawAlphaMask(at.x, at.y, mask, colour);
    }

    template<Store Self,
             typename Img>
        requires requires(Self&      d,
                          Img const& i) { d.drawRle(0, 0, i); }
    constexpr void drawRle(this Self& self,
                           Point      at,
                           Img const& img) {
        self.drawRle(at.x, at.y, img);
    }
};

}   // namespace gfx
