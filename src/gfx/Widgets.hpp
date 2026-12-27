#pragma once

#include "Canvas.hpp"
#include "Text.hpp"

#include <algorithm>

/// Instrument building blocks over the primitives: the things every gauge page draws and
/// every application would write again. Each takes its geometry explicitly (centre,
/// radii, the dial's start and sweep in dial degrees), so nothing here knows a screen.
namespace gfx::widgets {

/// A dial's track with its lit portion: `frac` of the sweep in `value`, the rest in
/// `track`. The lit arc is drawn first and the track from where it ends, so no pixel is
/// blended twice.
template<typename C>
constexpr void dial(C&                s,
                    Sector const&     track,
                    float             frac,
                    typename C::Pixel trackColour,
                    typename C::Pixel valueColour) {
    auto const f = std::clamp(frac, 0.0f, 1.0f);
    if(f > 0.0f) { s.fill(track.sweep(f), valueColour); }
    if(f < 1.0f) { s.fill(track.rest(f), trackColour); }
}

/// A dial's track as a value, from the pixel form every instrument page keeps its
/// radii in: an integer centre and inclusive integer radii (`arc()`'s terms, `rOut -
/// rIn + 1` pixels thick), so a page writes `track({Cx, Cy}, 182, 214)` and `dial()`
/// draws exactly what `arc()` drew.
[[nodiscard]] constexpr Sector track(Point centre,
                                     int   rIn,
                                     int   rOut,
                                     float startDeg,
                                     float sweepDeg) {
    return {PointF{centre},
            static_cast<float>(rIn) - 0.5f,
            static_cast<float>(rOut) + 0.5f,
            startDeg,
            sweepDeg};
}

/// `count + 1` radial ticks from the dial's start to its end, `thickness` wide, on the
/// pixel form (`radialTick()`: a Point centre and inclusive integer radii).
template<typename C>
constexpr void ticks(C&                s,
                     Point             centre,
                     int               rIn,
                     int               rOut,
                     float             startDeg,
                     float             sweepDeg,
                     int               count,
                     int               thickness,
                     typename C::Pixel colour) {
    for(int i = 0; i <= count; ++i) {
        auto const d = startDeg + (sweepDeg * static_cast<float>(i) / static_cast<float>(count));
        s.radialTick(centre, rIn, rOut, d, thickness, colour);
    }
}

/// A tell-tale: a dot and its label, the dot lit in `on` colour or dimmed, the label in
/// `lit` or `dim` text colour, the pair centred on `cx`.
template<typename C,
         typename Txt>
constexpr void legend(C&                s,
                      int               cx,
                      int               y,
                      Txt const&        name,
                      bool              on,
                      typename C::Pixel onColour,
                      typename C::Pixel offColour,
                      typename C::Pixel litText,
                      typename C::Pixel dimText) {
    auto const w = Text::width(name);
    auto const x = cx - ((w + 18) / 2);
    s.fillCircle({x + 5, y + 8}, 5, on ? onColour : offColour);
    Text::draw(s, {x + 18, y}, name, on ? litText : dimText);
}

/// A horizontal bar from `box.x` filled to `frac` of its width.
template<typename C>
constexpr void hBar(C&                s,
                    Rect const&       box,
                    float             frac,
                    typename C::Pixel track,
                    typename C::Pixel value) {
    auto const f = std::clamp(frac, 0.0f, 1.0f);
    auto const w = static_cast<int>(static_cast<float>(box.w) * f);
    s.fillRect(box.x, box.y, box.w, box.h, track);
    if(w > 0) { s.fillRect(box.x, box.y, w, box.h, value); }
}

}   // namespace gfx::widgets
