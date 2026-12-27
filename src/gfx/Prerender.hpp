#pragma once

#include "Canvas.hpp"
#include "Color.hpp"
#include "Geometry.hpp"
#include "Rle.hpp"
#include "TextDraw.hpp"
#include "Typeface.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <mcufont/Mcufont.hpp>
#include <string_view>
#include <type_traits>
#include <utility>

namespace gfx { namespace Text {
    // ------------------------------------------------------------------ prerendered icons

    /// A colour glyph (an emoji) as a run-length image: what prerenderIcon() makes and
    /// drawIcon() draws. The glyph's layers are composited into one picture at compile
    /// time, each pixel once, and the interior antialiasing between two of its colours
    /// is snapped, so on the target it is spans and the odd edge blend, no decoding and
    /// no run cache. A type-erased IconView is what a page keeps in an array.
    struct IconView {
        int     advance{};   ///< the glyph's advance in its font: horizontal centring
        int     cellH{};     ///< the emoji font's cell height: vertical centring
        int     offsetX{};   ///< the ink's top left relative to the pen position
        int     offsetY{};
        RleView image{};
    };

    template<typename F, std::size_t Runs, int H>
    struct PrerenderedIcon {
        using Font = F;

        int               advance{};
        int               cellH{};
        int               offsetX{};
        int               offsetY{};
        RleImage<Runs, H> image{};

        [[nodiscard]] constexpr IconView view() const {
            return IconView{advance, cellH, offsetX, offsetY, image.view()};
        }
    };

    namespace Detail {
        constexpr int iconPad = 8;   ///< room for a glyph that reaches outside its cell

        constexpr char32_t firstCodepoint(std::string_view text) {
            for(char32_t const c : mcufont::Utf8View{text}) { return c; }
            return 0;
        }

        template<int W, int H>
        struct IconBuffer {
            std::array<std::uint16_t, static_cast<std::size_t>(W) * static_cast<std::size_t>(H)>
              rgb{};
            std::array<std::uint8_t, static_cast<std::size_t>(W) * static_cast<std::size_t>(H)>
              alpha{};
        };

        /// The glyph's layers, composited: each pixel one colour at one coverage, and
        /// an interior pixel (all four neighbours inked) solid.
        template<typename F,
                 char32_t C>
        consteval auto iconBuffer() {
            constexpr auto&  e = *F::emoji();
            constexpr int    w = static_cast<int>(e.metrics.width) + (2 * iconPad);
            constexpr int    h = static_cast<int>(e.metrics.height) + (2 * iconPad);
            IconBuffer<w, h> buf{};
            auto             sink = [&](std::int16_t  x,
                                        std::int16_t  y,
                                        std::uint8_t  count,
                                        std::uint8_t  a,
                                        std::uint16_t rgb) {
                if(a == 0 || y < 0 || y >= h) { return; }
                for(int i = 0; i < static_cast<int>(count); ++i) {
                    auto const px = static_cast<int>(x) + i;
                    if(px < 0 || px >= w) { continue; }
                    auto const idx = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w))
                                   + static_cast<std::size_t>(px);
                    // Layers are disjoint; where two meet, keep the fuller one.
                    if(a >= buf.alpha[idx]) {
                        buf.alpha[idx] = a;
                        buf.rgb[idx]   = rgb;
                    }
                }
            };
            e.render(iconPad, iconPad, C, sink);
            auto snapped = buf;
            for(int y = 1; y + 1 < h; ++y) {
                for(int x = 1; x + 1 < w; ++x) {
                    auto const at = [&](int xx, int yy) {
                        return buf
                          .alpha[(static_cast<std::size_t>(yy) * static_cast<std::size_t>(w))
                                 + static_cast<std::size_t>(xx)];
                    };
                    auto const idx = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w))
                                   + static_cast<std::size_t>(x);
                    if(buf.alpha[idx] != 0 && buf.alpha[idx] != 255 && at(x - 1, y) != 0
                       && at(x + 1, y) != 0 && at(x, y - 1) != 0 && at(x, y + 1) != 0)
                    {
                        snapped.alpha[idx] = 255;
                    }
                }
            }
            return snapped;
        }

        struct IconInk {
            int         x0{}, y0{}, x1{}, y1{};   ///< the ink box, x1/y1 exclusive
            std::size_t runs{};
        };

        /// The ink box of a composited glyph and the run count of its encoding, from
        /// the buffer prerenderIcon() already has (it was rendered twice before,
        /// 2026-09-05).
        template<int W,
                 int H>
        consteval IconInk iconInk(IconBuffer<W,
                                             H> const& buf) {
            auto const alphaAt = [&](int x, int y) {
                return buf.alpha[(static_cast<std::size_t>(y) * static_cast<std::size_t>(W))
                                 + static_cast<std::size_t>(x)];
            };
            IconInk ink{W, H, 0, 0, 0};
            for(int y = 0; y < H; ++y) {
                for(int x = 0; x < W; ++x) {
                    if(alphaAt(x, y) != 0) {
                        ink.x0 = std::min(ink.x0, x);
                        ink.y0 = std::min(ink.y0, y);
                        ink.x1 = std::max(ink.x1, x + 1);
                        ink.y1 = std::max(ink.y1, y + 1);
                    }
                }
            }
            if(ink.x1 <= ink.x0) { return IconInk{0, 0, 1, 1, 1}; }
            ink.runs = rleEncode(
              ink.x1 - ink.x0,
              ink.y1 - ink.y0,
              [&](int x, int y) {
                  auto const i
                    = (static_cast<std::size_t>(y + ink.y0) * static_cast<std::size_t>(W))
                    + static_cast<std::size_t>(x + ink.x0);
                  return RlePixel{buf.alpha[i], buf.rgb[i]};
              },
              [](int, std::size_t) {},
              [](RleRun) { return true; });
            return ink;
        }
    }   // namespace Detail

    /// An emoji rendered at compile time:
    ///     inline constexpr auto FuelText = Fonts::Icon::check("\u26FD");
    ///     inline constexpr auto Fuel     = gfx::Text::prerenderIcon<FuelText>();
    /// `L` is a reference to the checked literal, which has to be exactly one emoji of
    /// the typeface's colour font. The result draws with drawIcon() like the literal did,
    /// and its `view()` goes into arrays and structs.
    template<auto const& L>
    [[nodiscard]] consteval auto prerenderIcon() {
        using F = typename std::remove_cvref_t<decltype(L)>::Font;
        static_assert(F::hasEmoji, "prerenderIcon needs a typeface that carries an emoji font");
        constexpr char32_t c = Detail::firstCodepoint(L.text);
        static_assert(F::isEmoji(c), "prerenderIcon takes one emoji of the typeface's colour font");
        constexpr auto  buf = Detail::iconBuffer<F, c>();
        constexpr auto  ink = Detail::iconInk(buf);
        constexpr auto& e   = *F::emoji();
        constexpr int   w   = static_cast<int>(e.metrics.width) + (2 * Detail::iconPad);
        constexpr int   iw  = ink.x1 - ink.x0;
        constexpr int   ih  = ink.y1 - ink.y0;
        PrerenderedIcon<F, ink.runs, ih> out{};
        out.advance       = static_cast<int>(e.width(c));
        out.cellH         = static_cast<int>(e.metrics.height);
        out.offsetX       = ink.x0 - Detail::iconPad;
        out.offsetY       = ink.y0 - Detail::iconPad;
        out.image.width   = iw;
        out.image.height  = ih;
        std::size_t n     = 0;
        auto const  total = rleEncode(
          iw,
          ih,
          [&](int x, int y) {
              auto const i = (static_cast<std::size_t>(y + ink.y0) * static_cast<std::size_t>(w))
                           + static_cast<std::size_t>(x + ink.x0);
              return RlePixel{buf.alpha[i], buf.rgb[i]};
          },
          [&](int y, std::size_t first) {
              out.image.rows[static_cast<std::size_t>(y)] = static_cast<std::uint32_t>(first);
          },
          [&](RleRun r) {
              out.image.runs[n++] = r;
              return true;
          });
        out.image.rows[static_cast<std::size_t>(ih)] = static_cast<std::uint32_t>(total);
        return out;
    }

    /// A prerendered pictogram centred on a point, placed exactly where drawIcon() puts
    /// the literal: the cell on the baseline, the ink at its offset. It carries its own
    /// colours, so unlike the literal form there is no colour to give.
    template<typename Canvas>
    constexpr int drawIcon(Canvas&         canvas,
                           Point           centre,
                           IconView const& icon) {
        auto const x0 = centre.x - (icon.advance / 2);
        auto const y0 = centre.y + (icon.cellH / 2) - icon.cellH;
        canvas.drawRle(x0 + icon.offsetX, y0 + icon.offsetY, icon.image);
        return x0 + icon.advance;
    }

    template<typename Canvas,
             typename F,
             std::size_t N,
             int         H>
    constexpr int drawIcon(Canvas&                   canvas,
                           Point                     centre,
                           PrerenderedIcon<F,
                                           N,
                                           H> const& icon) {
        return drawIcon(canvas, centre, icon.view());
    }

    // ------------------------------------------------------------------ prerendered text

    /// A single line of checked text rendered, at compile time, into a coverage mask the
    /// exact size of its glyph box. Drawn like a `Checked<F>` -- same anchors, same
    /// alignments, same face -- but by compositing the mask instead of decoding the
    /// glyphs, which is what a label that never changes wants: the decoder's work is
    /// done once, by the compiler, and the mask lives in flash. Made by prerender().
    template<typename F, int Advance, int W, int H>
    struct Prerendered {
        using Font = F;

        static constexpr int width  = Advance;   ///< the text's advance width: alignment
        static constexpr int height = H;
        static constexpr int inkW   = W;   ///< the mask's width: the ink, which may overhang

        int             offset{};   ///< the ink's left edge relative to the pen start
        AlphaMask<W, H> mask{};
    };

    namespace Detail {
        /// The literal drawn with a glyph box's width of room either side, so that ink
        /// overhanging the advance (a T at the end, a J at the start) is kept.
        template<auto const& L>
        consteval auto prerenderWide() {
            using F             = typename std::remove_cvref_t<decltype(L)>::Font;
            constexpr int     p = static_cast<int>(F::face().metrics.width);
            constexpr int     w = (L.width > 0 ? L.width : 1) + (2 * p);
            constexpr int     h = static_cast<int>(F::face().metrics.height);
            AlphaCanvas<w, h> c{};
            drawLines(c, p, 0, F{}, L.text, Alpha::solid(), Align::left, L.width, VAlign::top, 1);
            return c;
        }

        /// The columns of the wide rendering that carry ink: {first, count}, `first`
        /// relative to the pen start. Text with no ink gives one blank column.
        template<auto const& L>
        consteval std::pair<int,
                            int>
        inkColumns() {
            using F          = typename std::remove_cvref_t<decltype(L)>::Font;
            constexpr int p  = static_cast<int>(F::face().metrics.width);
            auto const    c  = prerenderWide<L>();
            int           x0 = c.width;
            int           x1 = -1;
            for(int y = 0; y < c.height; ++y) {
                for(int x = 0; x < c.width; ++x) {
                    if(c.load(x, y).a != 0) {
                        x0 = std::min(x0, x);
                        x1 = std::max(x1, x);
                    }
                }
            }
            if(x1 < x0) { return {0, 1}; }
            return {x0 - p, x1 - x0 + 1};
        }
    }   // namespace Detail

    /// Render a checked literal at compile time:
    ///     inline constexpr auto CoolantLabel = Fonts::Small::check("COOLANT");
    ///     inline constexpr auto Coolant      = gfx::Text::prerender<CoolantLabel>();
    /// `L` is a reference to the constant (a Checked holds a pointer into its literal,
    /// which cannot itself be a template argument). Single line, no emoji: both are
    /// compile errors. The mask is trimmed to the ink, so it costs what the text covers.
    template<auto const& L>
    [[nodiscard]] consteval auto prerender() {
        using F = typename std::remove_cvref_t<decltype(L)>::Font;
        static_assert(L.lines == 1, "prerender takes a single line of text");
        for(char32_t const c : mcufont::Utf8View{L.text}) {
            Detail::requirePlain(c, F::face().metrics.shortName, !F::isEmoji(c));
        }
        constexpr auto                         ink  = Detail::inkColumns<L>();
        constexpr int                          p    = static_cast<int>(F::face().metrics.width);
        constexpr int                          h    = static_cast<int>(F::face().metrics.height);
        auto const                             wide = Detail::prerenderWide<L>();
        Prerendered<F, L.width, ink.second, h> out{};
        out.offset    = ink.first;
        std::size_t i = 0;   // row by row, so the next alpha is the next index
        for(int y = 0; y < h; ++y) {
            for(int x = 0; x < ink.second; ++x) {
                out.mask.alpha[i++] = wide.load(x + p + ink.first, y).a;
            }
        }
        return out;
    }

    template<typename F,
             int A,
             int W,
             int H>
    constexpr int width(Prerendered<F,
                                    A,
                                    W,
                                    H> const&) {
        return A;
    }

    template<typename F,
             int A,
             int W,
             int H>
    constexpr Rect bounds(Prerendered<F,
                                      A,
                                      W,
                                      H> const&,
                          Point at,
                          Align align = Align::left) {
        return {Detail::leftFor(at.x, A, align), at.y, A, H};
    }

    /// Prerendered text at a point: the same anchors as a run, by a mask blit instead
    /// of the decoder.
    template<typename Canvas,
             typename F,
             int A,
             int W,
             int H>
    constexpr int draw(Canvas&                canvas,
                       Point                  at,
                       Prerendered<F,
                                   A,
                                   W,
                                   H> const&  text,
                       typename Canvas::Pixel colour,
                       Anchor                 anchor = Anchor::topLeft()) {
        auto const x0 = Detail::leftFor(at.x, A, anchor.align);
        auto const y0 = Detail::topFor(F{}, at.y, 1, anchor.valign);
        if(canvas.coversRows(y0, H)) {
            canvas.drawAlphaMask(x0 + text.offset, y0, text.mask, colour);
        }
        return x0 + A;
    }

    template<typename Canvas,
             typename T,
             typename F,
             int A,
             int W,
             int H>
    constexpr int draw(Canvas& canvas,
                       Point   at,
                       T const&,
                       Prerendered<F,
                                   A,
                                   W,
                                   H> const&  text,
                       typename Canvas::Pixel colour,
                       Anchor                 anchor = Anchor::topLeft()) {
        Detail::sameFace<T, F>();
        return draw(canvas, at, text, colour, anchor);
    }
}}   // namespace gfx::Text
