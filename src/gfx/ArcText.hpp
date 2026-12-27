#pragma once

#include "Canvas.hpp"
#include "Geometry.hpp"
#include "TextCache.hpp"
#include "TextDraw.hpp"
#include "Typeface.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <mcufont/Mcufont.hpp>
#include <string_view>
#include <type_traits>

namespace gfx { namespace Text {
    // ------------------------------------------------------------------ text on an arc

    namespace Detail {
        /// One line of text along the circle of `radius` about `centre`, its middle,
        /// start or end (`align`) at dial angle `deg`. Each glyph is decoded into a mask
        /// the size of the face's box and drawn turned to its place on the circle; the
        /// pen advances in pixels along the baseline, kerning included, converted to an
        /// angle. Emoji have no single mask and are skipped, counted as missing.
        template<typename Canvas,
                 typename T>
        constexpr void drawArcText(Canvas&                canvas,
                                   PointF                 centre,
                                   float                  radius,
                                   float                  deg,
                                   T const&               font,
                                   std::string_view       text,
                                   typename Canvas::Pixel colour,
                                   Align                  align,
                                   Facing                 facing) {
            GFX_PROFILE_SCOPE(ProfileArcText);
            using Face        = std::remove_cvref_t<T>;
            auto const& face  = Face::face();
            auto const* emoji = Face::emoji();
            if(radius <= 0.0f) { return; }

            constexpr int boxW = static_cast<int>(Face::face().metrics.width);
            constexpr int boxH = static_cast<int>(Face::face().metrics.height);
            static_assert(boxW > 0 && boxH > 0);

            auto const line = firstLine(text);
            auto const w    = width(font, line);
            if !consteval {
                if(canvas.recording()) {
                    auto const reach = radius + static_cast<float>(boxH) + 2.0f;
                    auto const h     = Canvas::hashOf(Op::arcText,
                                                      static_cast<void const*>(&face),
                                                      centre,
                                                      radius,
                                                      deg,
                                                      colour,
                                                      align,
                                                      facing);
                    canvas.recordCommand(
                      Canvas::circleBox(centre, reach),
                      ::gfx::Detail::hashBytes(h,
                                               std::span<std::uint8_t const>{
                                                 reinterpret_cast<std::uint8_t const*>(line.data()),
                                                 line.size()}));
                    return;
                }
            }
            auto const dir      = facing == Facing::outward ? 1.0f : -1.0f;
            auto const degPerPx = radToDeg / radius;
            auto const startPx  = align == Align::left ? 0 : align == Align::centre ? -w / 2 : -w;

            // A glyph's turned box reaches at most half its diagonal from its anchor;
            // this is the row test that lets a strip skip the glyphs it cannot touch.
            auto const reach
              = static_cast<int>(cx::sqrt(static_cast<float>((boxW * boxW) + (boxH * boxH)))) + 2;

            std::array<std::uint8_t,
                       static_cast<std::size_t>(boxW) * static_cast<std::size_t>(boxH)>
              mask{};

            // The mask's sink: writes runs and keeps the ink box, which the turned blit
            // then confines itself to.
            struct MaskFill {
                std::uint8_t* mask;
                int           x0{boxW};
                int           y0{boxH};
                int           x1{-1};
                int           y1{-1};

                constexpr void operator()(std::int16_t px0,
                                          std::int16_t py,
                                          std::uint8_t count,
                                          std::uint8_t alpha) {
                    if(alpha == 0 || py < 0 || py >= boxH) { return; }
                    auto const a = std::max(0, static_cast<int>(px0));
                    auto const b
                      = std::min(boxW - 1, static_cast<int>(px0) + static_cast<int>(count) - 1);
                    if(a > b) { return; }
                    auto* row
                      = mask + (static_cast<std::size_t>(py) * static_cast<std::size_t>(boxW));
                    for(int px = a; px <= b; ++px) { row[static_cast<std::size_t>(px)] = alpha; }
                    x0 = std::min(x0, a);
                    x1 = std::max(x1, b);
                    y0 = std::min(y0, static_cast<int>(py));
                    y1 = std::max(y1, static_cast<int>(py));
                }
            };

            using Cache = GlyphRunCache<typename Canvas::Pixel, typename Canvas::TraitsType>;

            int      pen  = startPx;
            char32_t prev = noKern;
            for(char32_t const c : mcufont::Utf8View{line}) {
                if(emoji != nullptr && emoji->contains(c)) {
                    noteSkipped();   // the face has it; a colour glyph has no single mask
                    pen += static_cast<int>(emoji->width(c));
                    prev = noKern;
                    continue;
                }
                if(prev != noKern) { pen += Face::kerning(prev, c); }
                int const cw = noteWidth(face, c);
                // The anchor: the middle of the advance box, on the baseline, on a whole pixel
                // (the column the glyph pivots on below).
                int const  halfW = cw / 2;
                auto const angle = deg + (dir * static_cast<float>(pen + halfW) * degPerPx);
                auto const at    = dialPoint(centre, radius, angle);

                if(canvas.coversRows(static_cast<int>(at.y) - reach, 2 * reach)) {
                    mask.fill(0);
                    MaskFill fill{mask.data()};
                    // The run cache the line text uses: a glyph on an arc is decoded once
                    // and its runs written into the mask thereafter.
                    bool filled = false;
                    if constexpr(Cache::enabled) {
                        if !consteval {
                            if(!Cache::replay(&face, c, 0, 0, fill)) {
                                Cache::record(face, c, 0, 0, fill);
                            }
                            filled = true;
                        }
                    }
                    if(!filled) { mcufont::renderCharacter(face, 0, 0, c, fill); }
                    if(fill.x1 >= fill.x0 && fill.y1 >= fill.y0) {
                        canvas.drawAlphaMaskRotated(
                          boxW,
                          boxH,
                          mask,
                          PointF{static_cast<float>(halfW),
                                 static_cast<float>(face.metrics.baselineY)},
                          at,
                          facing == Facing::outward ? angle : angle + 180.0f,
                          colour,
                          Rect{fill.x0, fill.y0, fill.x1 - fill.x0 + 1, fill.y1 - fill.y0 + 1});
                    }
                }
                pen += cw;
                prev = c;
            }
        }
    }   // namespace Detail

    /// Text along a circle: the baseline lies on the circle of `radius` about `centre`,
    /// and the text's centre (or start, or end, by `align`) sits at dial angle `deg`.
    /// `Facing` says which way the glyph tops point; see the enum. Single line; a
    /// literal's fit is `Checked::fitsArc(radius, sweepDeg)`.
    template<typename Canvas,
             Run T>
    constexpr void drawArc(Canvas&                canvas,
                           PointF                 centre,
                           float                  radius,
                           float                  deg,
                           T const&               text,
                           typename Canvas::Pixel colour,
                           Align                  align  = Align::centre,
                           Facing                 facing = Facing::outward) {
        Detail::drawArcText(canvas,
                            centre,
                            radius,
                            deg,
                            typename T::Font{},
                            text.view(),
                            colour,
                            align,
                            facing);
    }

    /// Run-time text on an arc, unchecked, with its face.
    template<typename Canvas,
             typename F>
    constexpr void drawArc(Canvas&                canvas,
                           PointF                 centre,
                           float                  radius,
                           float                  deg,
                           F const&               font,
                           std::string_view       text,
                           typename Canvas::Pixel colour,
                           Align                  align  = Align::centre,
                           Facing                 facing = Facing::outward) {
        Detail::drawArcText(canvas, centre, radius, deg, font, text, colour, align, facing);
    }

    template<typename Canvas,
             typename F>
    void drawArc(Canvas&,
                 PointF,
                 float,
                 float,
                 F const&,
                 char const*,
                 typename Canvas::Pixel,
                 Align  = Align::centre,
                 Facing = Facing::outward)
      = delete("a string literal must be checked against its face first: write Face::lit<\"...\">");
}}   // namespace gfx::Text
