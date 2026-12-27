#pragma once

#include "Canvas.hpp"
#include "Config.hpp"
#include "Rle.hpp"

#include <cstddef>
#include <cstdint>

namespace gfx {

/// A drawing rendered by the compiler into a run-length image in flash: a page's static
/// layer - the rim, the ticks, the labels, the track - drawn once by the compiler and put
/// on the strip with drawRle() every frame, as spans. Black is transparent, so the page
/// clears and draws the layer, then its moving parts over it; the antialiased edges are
/// already composited over black and go out as opaque pixels.
///
///     inline constexpr auto FaceRaw = gfx::bake<466, 466, [](auto& c) { c.ring(...); }>();
///     inline constexpr auto Face    = gfx::trim<FaceRaw>();
///     ...
///     s.clear(Colors::black);
///     s.drawRle(0, 0, Face);
///
/// Two steps because the table's size is part of its type: bake() renders once into a
/// table with room for `MaxRuns` (never emitted, it only feeds constant evaluation), and
/// trim() copies exactly the runs there are into the image the page keeps. `Draw` is a
/// captureless lambda (a structural type) taking the canvas; everything it calls has to
/// be constexpr, which every primitive and Text::draw is. A full screen is a few seconds
/// of compile time, so a baked layer belongs in a header the pages include and nothing
/// else does. The canvas starts black; the drawing need not clear it.
template<std::size_t MaxRuns, int H>
struct BakedRaw {
    int                                                        width{};
    int                                                        height{};
    std::size_t                                                count{};
    bool                                                       overflow{};
    std::array<std::uint32_t, static_cast<std::size_t>(H) + 1> rows{};
    std::array<RleRun, MaxRuns>                                runs{};
};

template<int         W,
         int         H,
         auto        Draw,
         Traits      T       = DefaultTraits,
         std::size_t MaxRuns = 24576>
[[nodiscard]] consteval auto bake() {
    Canvas<W, H, T> c{};
    Draw(c);
    BakedRaw<MaxRuns, H> out{W, H, 0, false, {}, {}};
    // Black is transparent; anything else is an opaque run of its colour.
    out.count = rleEncode(
      W,
      H,
      [&](int x, int y) {
          auto const p = c.load(x, y);
          return RlePixel{static_cast<std::uint8_t>(p == Rgb565{} ? 0 : 255), p.toRaw()};
      },
      [&](int y, std::size_t first) {
          out.rows[static_cast<std::size_t>(y)] = static_cast<std::uint32_t>(first);
      },
      [&](RleRun r) {
          if(out.count == MaxRuns) {
              out.overflow = true;
              return false;
          }
          out.runs[out.count++] = r;
          return true;
      });
    if(out.overflow) { return out; }
    out.rows[static_cast<std::size_t>(H)] = static_cast<std::uint32_t>(out.count);
    return out;
}

/// The baked table, exactly sized.
template<auto const& Raw>
[[nodiscard]] consteval auto trim() {
    static_assert(!Raw.overflow, "the baked layer has more runs than bake<>'s MaxRuns; raise it");
    constexpr std::size_t n = Raw.count;
    constexpr int         h = static_cast<int>(Raw.rows.size()) - 1;
    RleImage<n, h>        out{Raw.width, Raw.height, {}, {}};
    for(std::size_t i = 0; i < Raw.rows.size(); ++i) { out.rows[i] = Raw.rows[i]; }
    for(std::size_t i = 0; i < n; ++i) { out.runs[i] = Raw.runs[i]; }
    return out;
}

}   // namespace gfx
