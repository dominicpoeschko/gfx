#pragma once

#include "Color.hpp"
#include "Config.hpp"
#include "Geometry.hpp"
#include "Painter.hpp"
#include "Path.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <span>
#include <type_traits>

namespace gfx {

/// Shapes as values, for `Painter::fill()`: a sector a page keeps as a constant and draws
/// in two colours, a needle whose geometry is one line to read. Designated initialisers
/// make the call self-describing:
///     constexpr gfx::Sector Track{.centre = {233, 233}, .rIn = 182, .rOut = 214,
///                                 .startDeg = 225, .sweepDeg = 270};
///     s.fill(Track, Dim);
///     s.fill(Track.sweep(frac), colour);
struct Sector {
    PointF centre{};
    float  rIn{};
    float  rOut{};
    float  startDeg{};
    float  sweepDeg{360.0f};

    /// The first `frac` of this sector.
    [[nodiscard]] constexpr Sector sweep(float frac) const {
        return {centre, rIn, rOut, startDeg, sweepDeg * frac};
    }

    /// The rest of this sector after `frac` of it.
    [[nodiscard]] constexpr Sector rest(float frac) const {
        return {centre, rIn, rOut, startDeg + (sweepDeg * frac), sweepDeg * (1.0f - frac)};
    }
};

struct Needle {
    PointF centre{};
    float  rFrom{};
    float  rTo{};
    float  deg{};
    float  baseHalf{4.0f};
    float  tipHalf{1.0f};
};

struct Circle {
    PointF centre{};
    float  r{};
};

/// One band of a fan (Shapes::fan): `sweepDeg` of arc in `colour`, following the band
/// before it. A store's `Band` alias is this for its pixel type.
template<Pixel P>
struct Band {
    float sweepDeg;
    P     colour;
};

namespace Detail {
    /// Bresenham's walk from (x0, y0) to (x1, y1), both ends included: `visit(x, y)` per
    /// pixel. The one stepping loop behind line() and dashedLine().
    template<typename Visit>
    constexpr void bresenham(int     x0,
                             int     y0,
                             int     x1,
                             int     y1,
                             Visit&& visit) {
        auto const dx = x1 > x0 ? x1 - x0 : x0 - x1;
        auto const dy = y1 > y0 ? y1 - y0 : y0 - y1;
        auto const sx = x0 < x1 ? 1 : -1;
        auto const sy = y0 < y1 ? 1 : -1;
        auto       e  = dx - dy;
        while(true) {
            visit(x0, y0);
            if(x0 == x1 && y0 == y1) { break; }
            auto const e2 = 2 * e;
            if(e2 > -dy) {
                e -= dy;
                x0 += sx;
            }
            if(e2 < dx) {
                e += dx;
                y0 += sy;
            }
        }
    }

    /// One direction memo per canvas type (Shapes::directionOf).
    struct DirectionMemo {
        std::uint32_t bits{0xFFFFFFFFU};   // a NaN pattern: never a real angle
        PointF        dir{};
    };

    inline constexpr std::size_t directionMemoSize = 256;

    template<typename Store>
    inline DirectionMemo directionMemo[directionMemoSize]{};
}   // namespace Detail

/// The antialiased shapes and the aliased lines, over PainterBase: the second layer of
/// the painter (Painter.hpp).
struct Shapes : PainterBase {
    // ---------------------------------------------------------------- antialiased shapes
    //
    // Everything below is drawn from geometry rather than by stepping along it: each
    // pixel gets the fraction of its unit square the shape covers, approximated from the
    // shape's edge distance, and is composited in linear light. Pixel (x, y) is the
    // square centred on (x, y), so an edge through integer coordinates covers a pixel
    // by exactly one half. The cost is paid only at edges: interior pixels are
    // identified per row and written without a distance test.

    // ---------------------------------------------------------------- row spans
    //
    // Every antialiased shape below is drawn row by row as spans whose two ends are edges
    // crossing the pixel row: the left edge enters the row at x = la (the row's top) and
    // leaves at lb (its bottom), the right edge at ra / rb. A pixel under an edge gets the
    // exact area of its square on the inside of the straight line between those two
    // crossings - exact for a polygon edge, and off by the sagitta of an arc across one
    // pixel row for a circle, which is nothing a panel shows. Between the two ramps every
    // pixel is solid and goes out as one span. A shape therefore costs its edge pixels and
    // one span per row; an edge pixel costs two ramp evaluations and a blend, not a square
    // root, two clamps and the angular products it used to (about 250 cycles a pixel on the
    // Cortex-M33, 2026-09-05).

    /// The integral from -inf to `x` of the ramp clamp((t - a) / w, 0, 1), with `invW`
    /// 1 / w (or 0 for a vertical edge, w = 0). Branchless: the two clamps are one
    /// VMAXNM and one VMINNM each on the Cortex-M33, where the compare-and-branch form
    /// paid a VMRS round trip per case, a dozen a pixel (2026-09-05).

protected:
    [[nodiscard,
      gnu::always_inline]] static constexpr float
    rampIntegral(float x,
                 float a,
                 float w,
                 float invW) {
        auto const t = x - a;
        auto const c = __builtin_fminf(__builtin_fmaxf(t, 0.0f), w);
        return ((0.5f * invW) * c * c) + __builtin_fmaxf(t - w, 0.0f);
    }

    /// The area of pixel `px` (the unit square about it) to the right of an edge that
    /// crosses the row between x = lo and x = lo + w: exact for a straight edge.
    [[nodiscard,
      gnu::always_inline]] static constexpr float
    rampCover(int   px,
              float lo,
              float w,
              float invW) {
        auto const x0 = static_cast<float>(px) - 0.5f;
        return rampIntegral(x0 + 1.0f, lo, w, invW) - rampIntegral(x0, lo, w, invW);
    }

    // Closures inside the rasterisers carry [[gnu::always_inline]]: a lambda the compiler
    // leaves out of line does not inherit its enclosing function's RAM section, and the
    // edge-pixel lambda of rowSpan ran from flash for every edge pixel (2026-09-05).

    /// One span on row `py`, from a left edge whose crossings span [l0, l1] to a right
    /// edge whose crossings span [r0, r1]. The row is known to be drawable; x is clipped
    /// here. `fg` is the prepared colour, `colour` the plain one for the span.
    ///
    /// The pixel is the cost (145 cycles measured, 2026-09-05), so the loop keeps it
    /// short: the blend table and the row's address are resolved once per span, not per
    /// pixel; a pixel under one ramp evaluates that ramp alone; and inside a ramp the
    /// coverage grows by 1 / w a pixel, so only the ramp's end pixels see the quadratic.
    template<Store Self,
             typename Q>
    GFX_HOT constexpr void rowSpan(this Self&           self,
                                   int                  py,
                                   float                l0,
                                   float                l1,
                                   float                r0,
                                   float                r1,
                                   Q const&             fg,
                                   typename Self::Pixel colour,
                                   float                scale  = 1.0f,
                                   int                  pxFrom = std::numeric_limits<int>::min(),
                                   int                  pxTo   = std::numeric_limits<int>::max()) {
        using Pixel = typename Self::Pixel;
        using T     = typename Self::TraitsType;

        if(!(r1 > l0)) { return; }
        int const first
          = std::max(std::max(self.left(), pxFrom), static_cast<int>(cx::floor(l0 + 0.5f)));
        int const last
          = std::min(std::min(self.right() - 1, pxTo), static_cast<int>(cx::ceil(r1 - 0.5f)));
        if(first > last) { return; }
        float const wL   = l1 - l0;
        float const wR   = r1 - r0;
        float const invL = wL > 1e-6f ? 1.0f / wL : 0.0f;
        float const invR = wR > 1e-6f ? 1.0f / wR : 0.0f;
        // Coverage to 8-bit alpha: full, empty and blended become integer tests.
        float const toAlpha = 255.0f * scale;

        // The pixel sink. A canvas whose rows are arrays and whose blend is the linear
        // one gets the direct path: the row's address once, the colour's composites over
        // black from its table, the arithmetic only over another colour.
        constexpr bool direct = std::same_as<Pixel, Rgb565> && std::same_as<Q, Rgb565Prepared>
                             && T::antialias && T::linearBlend && !T::dither
                             && requires(Self& d) { d.rowPointer(0); };
        // The direct path's per-span state (unused otherwise).
        [[maybe_unused]] Pixel*                  rowAt = nullptr;
        [[maybe_unused]] Linear::OverBlackTable* lut   = nullptr;
        if constexpr(direct) {
            if !consteval {
                rowAt = self.rowPointer(py - self.originY_);
                lut   = fg.overBlack != nullptr && fg.overBlack->key == Linear::rawOf(fg.colour)
                        ? fg.overBlack
                        : nullptr;
            }
        }
        auto const paint = [&] [[gnu::always_inline]] (int px, int alpha) {
            if constexpr(direct) {
                if !consteval {
                    if(alpha <= 0) { return; }
                    auto* const at = rowAt + (px - self.originX_);
                    if(alpha >= 255) {
                        *at = colour;
                        return;
                    }
                    auto const bg = *at;
                    if(bg == Pixel{}) {
                        if(lut != nullptr) {
                            auto const w   = static_cast<std::size_t>(alpha >> 5);
                            auto const bit = 1U << (static_cast<unsigned>(alpha) & 31U);
                            if((lut->have[w] & bit) != 0U) {
                                *at = lut->lut[static_cast<std::size_t>(alpha)];
                                return;
                            }
                            auto const v
                              = Pixel::overBlackComposite(fg, static_cast<std::uint8_t>(alpha));
                            lut->lut[static_cast<std::size_t>(alpha)] = v;
                            lut->have[w] |= bit;
                            *at = v;
                            return;
                        }
                        *at = Pixel::overBlackComposite(fg, static_cast<std::uint8_t>(alpha));
                        return;
                    }
                    if(bg == colour) { return; }
                    *at = Pixel::blend(fg, bg, static_cast<std::uint8_t>(alpha));
                    return;
                }
            }
            self.paintAlpha(px, py, fg, alpha);
        };
        auto const alphaOf
          = [&] [[gnu::always_inline]] (float cov) { return roundNonNegative<int>(cov * toAlpha); };
        auto const flat = [&] [[gnu::always_inline]] (int s0, int s1) {
            // Without antialiasing a span is ink from half coverage on.
            if(scale >= (T::antialias ? 0.998f : 0.5f)) {
                self.fillSpan(s0, py, s1 - s0 + 1, colour);
            } else if constexpr(T::antialias) {
                self.blendSpan(s0,
                               py,
                               s1 - s0 + 1,
                               fg,
                               roundNonNegative<std::uint8_t>(scale * 255.0f));
            }
        };
        int const solidFrom = static_cast<int>(cx::ceil(l1 + 0.5f));
        int const solidTo   = static_cast<int>(cx::floor(r0 - 0.5f));
        if(solidFrom <= solidTo) {
            // Left ramp alone: the right one is nowhere near. Inside the ramp (the pixel
            // square within [l0, l1]) the coverage is (px - l0) / w exactly.
            int const a1      = std::min(solidFrom - 1, last);
            int const linFrom = static_cast<int>(cx::ceil(l0 + 0.5f));
            int const linTo   = static_cast<int>(cx::floor(l1 - 0.5f));
            for(int px = first; px <= a1; ++px) {
                auto const cov = px >= linFrom && px <= linTo ? (static_cast<float>(px) - l0) * invL
                                                              : rampCover(px, l0, wL, invL);
                paint(px, alphaOf(cov));
            }
            int const s0 = std::max(first, solidFrom);
            int const s1 = std::min(last, solidTo);
            if(s0 <= s1) { flat(s0, s1); }
            int const b0      = std::max(first, solidTo + 1);
            int const rinFrom = static_cast<int>(cx::ceil(r0 + 0.5f));
            int const rinTo   = static_cast<int>(cx::floor(r1 - 0.5f));
            for(int px = b0; px <= last; ++px) {
                auto const cov = px >= rinFrom && px <= rinTo
                                 ? 1.0f - ((static_cast<float>(px) - r0) * invR)
                                 : 1.0f - rampCover(px, r0, wR, invR);
                paint(px, alphaOf(cov));
            }
        } else {
            // A thin row: both ramps meet on every pixel.
            for(int px = first; px <= last; ++px) {
                auto const cov = rampCover(px, l0, wL, invL) * (1.0f - rampCover(px, r0, wR, invR));
                paint(px, alphaOf(cov));
            }
        }
    }

    /// dialDirection() with a memo (detail::directionMemo). A page is drawn once per
    /// strip, so every sector is set up once per strip with the same two angles and the
    /// same sines are computed ten times a frame: SPECTRUM's 96 bands were 3,840 libm
    /// calls a frame, several milliseconds on a Cortex-M. The table is direct-mapped on
    /// the angle's bits and hands back exactly what dialDirection() returned, so the
    /// picture is unchanged. One table per canvas type, which is what keeps the two
    /// cores' painters apart. Constant evaluation computes directly.

    template<Store Self>
    GFX_RAM constexpr PointF directionOf(this Self&,
                                         float deg) {
        if consteval {
            return dialDirection(deg);
        } else {
            auto const bits = std::bit_cast<std::uint32_t>(deg);
            auto&      slot
              = Detail::directionMemo<std::remove_cv_t<Self>>[(bits ^ (bits >> 13) ^ (bits >> 21))
                                                              & (Detail::directionMemoSize - 1)];
            if(slot.bits == bits) { return slot.dir; }
            auto const d = dialDirection(deg);
            slot         = Detail::DirectionMemo{bits, d};
            return d;
        }
    }

    /// Float bounds of a shape, for the row range and the recorded box.
    struct Bounds {
        float x0, y0, x1, y1;
    };

    /// The bounds of the wedge of the ring `rIn`..`rOut` about `c` between the rays `s`
    /// (at `startDeg`) and `e` (`sweepDeg` on), with the antialiasing slack: the wedge's
    /// own box, not the ring's (a 5 degree band on a 220 px ring is a few hundred
    /// pixels; the ring is a hundred thousand).
    [[nodiscard]] GFX_RAM static constexpr Bounds wedgeBounds(PointF c,
                                                              float  rIn,
                                                              float  rOut,
                                                              float  startDeg,
                                                              float  sweepDeg,
                                                              PointF s,
                                                              PointF e) {
        auto       minX = c.x + (rOut * s.x);
        auto       maxX = minX;
        auto       minY = c.y + (rOut * s.y);
        auto       maxY = minY;
        auto const grow = [&] [[gnu::always_inline]] (float x, float y) {
            minX = std::min(minX, x);
            maxX = std::max(maxX, x);
            minY = std::min(minY, y);
            maxY = std::max(maxY, y);
        };
        grow(c.x + (rOut * e.x), c.y + (rOut * e.y));
        grow(c.x + (rIn * s.x), c.y + (rIn * s.y));
        grow(c.x + (rIn * e.x), c.y + (rIn * e.y));
        auto const d0 = startDeg - (360.0f * cx::floor(startDeg / 360.0f));
        for(int k = 0; k < 4; ++k) {
            auto d = (90.0f * static_cast<float>(k)) - d0;
            if(d < 0.0f) { d += 360.0f; }
            if(d <= sweepDeg) {
                switch(k) {
                case 0:  grow(c.x, c.y - rOut); break;
                case 1:  grow(c.x + rOut, c.y); break;
                case 2:  grow(c.x, c.y + rOut); break;
                default: grow(c.x - rOut, c.y); break;
                }
            }
        }
        return {minX - 1.5f, minY - 1.5f, maxX + 1.5f, maxY + 1.5f};
    }

    /// A full ring (`rIn` > 0) or disc: the rows are known to overlap the canvas.
    template<Store Self>
    GFX_HOT constexpr void annulusImpl(this Self&           self,
                                       PointF               c,
                                       float                rIn,
                                       float                rOut,
                                       typename Self::Pixel colour) {
        bool const hole    = rIn > 0.0f;
        auto const fg      = prepare(colour);
        auto const rowFrom = std::max(self.top(), static_cast<int>(cx::floor(c.y - rOut - 1.0f)));
        auto const rowTo
          = std::min(self.bottom() - 1, static_cast<int>(cx::ceil(c.y + rOut + 1.0f)));
        auto const ro2 = rOut * rOut;
        auto const ri2 = rIn * rIn;
        // Branchless: the chord beyond the apex is the root of a clamped zero.
        auto const chord = [] [[gnu::always_inline]] (float r2, float dy) {
            return cx::sqrt(__builtin_fmaxf(r2 - (dy * dy), 0.0f));
        };
        for(int py = rowFrom; py <= rowTo; ++py) {
            auto const dyT = static_cast<float>(py) - c.y - 0.5f;
            auto const dyB = dyT + 1.0f;
            auto const xoT = chord(ro2, dyT);
            auto const xoB = chord(ro2, dyB);
            auto const oLo = __builtin_fminf(xoT, xoB);
            auto const oHi = __builtin_fmaxf(xoT, xoB);
            if(oHi <= 0.0f) { continue; }   // a row beyond the circle
            auto const dyC = dyT + 0.5f;
            if(hole && __builtin_fabsf(dyC) < rIn) {
                auto const xiT = chord(ri2, dyT);
                auto const xiB = chord(ri2, dyB);
                auto const iLo = __builtin_fminf(xiT, xiB);
                auto const iHi = __builtin_fmaxf(xiT, xiB);
                self.rowSpan(py, c.x - oHi, c.x - oLo, c.x - iHi, c.x - iLo, fg, colour);
                self.rowSpan(py, c.x + iLo, c.x + iHi, c.x + oLo, c.x + oHi, fg, colour);
            } else {
                self.rowSpan(py, c.x - oHi, c.x - oLo, c.x + oLo, c.x + oHi, fg, colour);
            }
        }
    }

    /// A narrow wedge (under 180 degrees) as the convex polygon of its chords, when few
    /// enough chords keep every edge within `sagMax` of the true arc: the outer arc in up
    /// to five chords, the inner arc as one (or the centre for a pie). Returns false, and
    /// draws nothing, for a wedge that needs more.
    template<Store Self>
    GFX_HOT constexpr bool thinSectorImpl(this Self&           self,
                                          PointF               c,
                                          float                rIn,
                                          float                rOut,
                                          float                sweepDeg,
                                          PointF               s,
                                          PointF               e,
                                          typename Self::Pixel colour) {
        using T = typename Self::TraitsType;

        constexpr float sagMax    = 0.1f;
        constexpr float degPerRad = 57.29578f;
        if(sweepDeg >= 175.0f) { return false; }
        // A chord's sagitta is r (1 - cos(half angle)): the half angle is sqrt(2 sag / r).
        auto const outerChordDeg = 2.0f * cx::sqrt(2.0f * sagMax / rOut) * degPerRad;
        auto const nOuter        = static_cast<int>(cx::ceil(sweepDeg / outerChordDeg));
        if(nOuter > 5) { return false; }
        auto const rInner = std::max(rIn, 0.0f);
        if(rInner > 0.0f && sweepDeg > 2.0f * cx::sqrt(2.0f * sagMax / rInner) * degPerRad) {
            return false;
        }
        // The chord vertices by rotating the start ray a step at a time; the step's sine
        // and cosine from their series (a step is a few degrees), the end ray as given,
        // so nothing drifts.
        auto const  step = (sweepDeg / static_cast<float>(nOuter)) / degPerRad;
        auto const  st2  = step * step;
        float const cs   = 1.0f - (st2 * (0.5f - (st2 * ((1.0f / 24.0f) - (st2 / 720.0f)))));
        float const sn
          = step * (1.0f - (st2 * ((1.0f / 6.0f) - (st2 * ((1.0f / 120.0f) - (st2 / 5040.0f))))));
        std::array<PointF, T::maxPolygonVertices> pts{};
        std::size_t                               n = 0;
        auto                                      d = s;
        for(int i = 0; i < nOuter; ++i) {
            pts[n++] = PointF{c.x + (rOut * d.x), c.y + (rOut * d.y)};
            d        = PointF{(d.x * cs) - (d.y * sn), (d.y * cs) + (d.x * sn)};
        }
        pts[n++] = PointF{c.x + (rOut * e.x), c.y + (rOut * e.y)};
        if(rInner > 0.0f) {
            pts[n++] = PointF{c.x + (rInner * e.x), c.y + (rInner * e.y)};
            pts[n++] = PointF{c.x + (rInner * s.x), c.y + (rInner * s.y)};
        } else {
            pts[n++] = c;
        }
        self.fillConvexImpl(std::span<PointF const>{pts.data(), n}, colour);
        return true;
    }

    /// Annular sector with antialiased edges: the ring between radius `rIn` and `rOut`
    /// around `c`, from dial angle `startDeg` sweeping `sweepDeg` clockwise. `rIn` of
    /// zero (or less) makes it a pie slice, a sweep of 360 or more a full ring.
    ///
    /// The radii are geometric: the shape's edges are exactly `rIn` and `rOut` pixels
    /// from the centre, and a pixel whose centre sits on the edge is half covered.
    /// Every other radial primitive is drawn by this one.

public:
    template<Store Self>
    GFX_RAM constexpr void sector(this Self&           self,
                                  PointF               c,
                                  float                rIn,
                                  float                rOut,
                                  float                startDeg,
                                  float                sweepDeg,
                                  typename Self::Pixel colour) {
#ifdef GFX_PROFILE
        if !consteval {
            GFX_PROFILE_SCOPE(ProfileSector);
            self.sectorImpl(c, rIn, rOut, startDeg, sweepDeg, colour);
            return;
        }
#endif
        self.sectorImpl(c, rIn, rOut, startDeg, sweepDeg, colour);
    }

    /// The recording of a wedge: pieces cut at fixed angles, each its own command with
    /// the wedge's own box: a dial's value arc then changes only in the piece its end is
    /// in, and the panel keeps every strip the other pieces cover (TRIPLE was ten dirty
    /// strips a frame for a reading that moved a degree). The count changes when the
    /// end crosses a cut, which redraws that one frame whole -- unless a track arc gives
    /// the piece up as the value takes it (Dash::dial). `shapeHash` covers everything
    /// but the angles.

protected:
    template<Store Self>
    GFX_RAM constexpr void recordSectorChunks(this Self&    self,
                                              PointF        c,
                                              float         rIn,
                                              float         rOut,
                                              float         startDeg,
                                              float         sweepDeg,
                                              std::uint32_t shapeHash) {
        constexpr float chunkDeg = 22.5f;
        auto const      a0       = startDeg - (360.0f * cx::floor(startDeg / 360.0f));
        auto const      a1       = a0 + sweepDeg;
        auto const      rInner   = std::max(rIn, 0.0f);
        // An integer chunk counter: k is a multiple of chunkDeg, exact in a float.
        for(auto i = static_cast<int>(cx::floor(a0 / chunkDeg));
            static_cast<float>(i) * chunkDeg < a1;
            ++i)
        {
            auto const k    = static_cast<float>(i) * chunkDeg;
            auto const from = std::max(k, a0);
            auto const to   = std::min(k + chunkDeg, a1);
            auto const b    = wedgeBounds(c,
                                          rInner,
                                          rOut,
                                          from,
                                          to - from,
                                          self.directionOf(from),
                                          self.directionOf(to));
            auto const x0   = static_cast<int>(cx::floor(b.x0));
            auto const y0   = static_cast<int>(cx::floor(b.y0));
            self.recordCommand(Rect{x0,
                                    y0,
                                    static_cast<int>(cx::ceil(b.x1)) + 1 - x0,
                                    static_cast<int>(cx::ceil(b.y1)) + 1 - y0},
                               hashOf(shapeHash, from, to - from));
        }
    }

    template<Store Self>
    GFX_HOT constexpr void sectorImpl(this Self&           self,
                                      PointF               c,
                                      float                rIn,
                                      float                rOut,
                                      float                startDeg,
                                      float                sweepDeg,
                                      typename Self::Pixel colour) {
        if(rOut <= 0.0f || sweepDeg <= 0.0f || rIn >= rOut) { return; }

        // The angles on a grid of 1/1024 degree (four thousandths of a pixel at the rim
        // of this panel): a dial track's end computed as start + (sweep - start) lands a
        // rounding error either side of the cut its recording is made at, and every
        // frame the sliver came and went, shifting every command after it and redrawing
        // the whole frame (TRIPLE, every other frame). Drawn and recorded from the same
        // snapped values, so a recorded hash is exactly what the pixels depend on.
        {
            constexpr float grid = 1024.0f;
            auto const      a0   = cx::floor((startDeg * grid) + 0.5f) / grid;
            auto const      a1   = cx::floor(((startDeg + sweepDeg) * grid) + 0.5f) / grid;
            startDeg             = a0;
            sweepDeg             = a1 - a0;
            if(sweepDeg <= 0.0f) { return; }
        }

        bool const full   = sweepDeg >= 360.0f;
        bool const reflex = sweepDeg > 180.0f;

        if(self.recording()) {
            if(full) {
                self.recordCommand(circleBox(c, rOut), hashOf(Op::sector, c, rIn, rOut, colour));
                return;
            }
            self.recordSectorChunks(c,
                                    rIn,
                                    rOut,
                                    startDeg,
                                    sweepDeg,
                                    hashOf(Op::sector, c, rIn, rOut, colour));
            return;
        }

        // Rows first: a page is drawn once per strip, and most of its sectors are not
        // in most strips.
        if(c.y + rOut + 0.5f < static_cast<float>(self.top())
           || c.y - rOut - 0.5f > static_cast<float>(self.bottom() - 1))
        {
            return;
        }

        // A full ring or disc has no rays: four square roots a row and one or two spans.
        if(full) {
            self.annulusImpl(c, rIn, rOut, colour);
            return;
        }

        // Unit vectors along the two bounding rays: the inside is clockwise of the
        // start ray (s.x * dy - s.y * dx > 0) and anticlockwise of the end ray
        // (e.y * dx - e.x * dy > 0), so on a row each ray is one bound on x.
        auto const s = self.directionOf(startDeg);
        auto const e = self.directionOf(startDeg + sweepDeg);

        // A narrow wedge is a polygon of its chords, to a tenth of a pixel: the general
        // row below costs its six edges whether or not they bound anything, and a radar
        // trail or a spectrum band is all rows and no interior.
        if(!reflex && self.thinSectorImpl(c, rIn, rOut, sweepDeg, s, e, colour)) { return; }

        auto const fg = prepare(colour);
        self.sectorRows(
          c,
          rIn,
          rOut,
          startDeg,
          sweepDeg,
          s,
          e,
          [&] [[gnu::always_inline]] (int py, float a0, float a1, float b0, float b1, float scale) {
              self.rowSpan(py, a0, a1, b0, b1, fg, colour, scale);
          });
    }

    /// The rows of a wedge that is neither full nor thin: the ring's one or two spans on
    /// each row, cut by the two rays, handed to `emit(py, l0, l1, r0, r1, scale)` as the
    /// crossings of the span's two edges at the row's top and bottom (rowSpan's terms).
    /// `s` and `e` are the rays' unit vectors. Sectors and fans share this.
    template<Store Self,
             typename Emit>
    GFX_HOT constexpr void sectorRows(this Self& self,
                                      PointF     c,
                                      float      rIn,
                                      float      rOut,
                                      float      startDeg,
                                      float      sweepDeg,
                                      PointF     s,
                                      PointF     e,
                                      Emit&&     emit) {
        bool const hole   = rIn > 0.0f;
        bool const full   = false;
        bool const reflex = sweepDeg > 180.0f;
        // A ray within a tenth of a degree of horizontal bounds rows, not columns (its
        // crossing would move a screen per row); cos(90 degrees) is not exactly zero.
        constexpr float flat  = 2.0e-3f;
        bool const      sFlat = s.y > -flat && s.y < flat;
        bool const      eFlat = e.y > -flat && e.y < flat;
        float const     invSy = sFlat ? 0.0f : 1.0f / s.y;
        float const     invEy = eFlat ? 0.0f : 1.0f / e.y;

        // The wedge's own bounding box, not the ring's.
        auto const b       = wedgeBounds(c, std::max(rIn, 0.0f), rOut, startDeg, sweepDeg, s, e);
        auto const rowFrom = std::max(self.top(), static_cast<int>(cx::floor(b.y0)));
        auto const rowTo   = std::min(self.bottom() - 1, static_cast<int>(cx::ceil(b.y1)));

        auto const ro2 = rOut * rOut;
        auto const ri2 = rIn * rIn;
        // A circle's half chord at height dy, or 0 beyond its apex: the crossing of the
        // row's top or bottom by an arc that turns within the row is its apex.
        auto const chord = [] [[gnu::always_inline]] (float r2, float dy) {
            auto const t = r2 - (dy * dy);
            return t > 0.0f ? cx::sqrt(t) : 0.0f;
        };

        // The edges a span end can be, and their crossings at the row's top, centre and
        // bottom.
        // A plain enum: signed array indices, -1 is "none".
        enum : int { outerL = 0, outerR, innerL, innerR, rayA, rayB, edgeCount };

        // Plain arrays, indexed by signed edge ids with -1 as "none": std::array here is
        // a sign-conversion cast on every index (tried 2026-09-05).
        float      xT[edgeCount]{};
        float      xC[edgeCount]{};
        float      xB[edgeCount]{};
        auto const crossings = [&] [[gnu::always_inline]] (float dy, float* x) {
            auto const xo = chord(ro2, dy);
            x[outerL]     = c.x - xo;
            x[outerR]     = c.x + xo;
            if(hole) {
                auto const xi = chord(ri2, dy);
                x[innerL]     = c.x - xi;
                x[innerR]     = c.x + xi;
            }
            x[rayA] = c.x + (s.x * dy * invSy);
            x[rayB] = c.x + (e.x * dy * invEy);
        };

        for(int py = rowFrom; py <= rowTo; ++py) {
            auto dyT = static_cast<float>(py) - c.y - 0.5f;
            auto dyB = static_cast<float>(py) - c.y + 0.5f;
            if(std::min(dyT < 0.0f ? -dyT : dyT, dyB < 0.0f ? -dyB : dyB) >= rOut) {
                if(dyT * dyB > 0.0f) { continue; }
            }
            // A horizontal ray bounds the row from above or below rather than on x: the
            // band the shape occupies is clipped to its side, and the row's coverage
            // scaled by what is left (a wedge along the axis is half its axis row).
            float scale = 1.0f;
            if(!full && !reflex) {
                if(sFlat) {
                    if(s.x > 0.0f) {
                        dyT = std::max(dyT, 0.0f);
                    } else {
                        dyB = std::min(dyB, 0.0f);
                    }
                }
                if(eFlat) {
                    if(-e.x > 0.0f) {
                        dyT = std::max(dyT, 0.0f);
                    } else {
                        dyB = std::min(dyB, 0.0f);
                    }
                }
                if(!(dyB > dyT)) { continue; }
                scale = dyB - dyT;
            }
            auto const dyC = 0.5f * (dyT + dyB);
            crossings(dyT, xT);
            crossings(dyB, xB);
            // The row's structure is decided at its centre, from the mean of the two
            // crossings: a chord's midpoint is within a pixel of the true one and this
            // saves a third of the square roots.
            for(int k = 0; k < edgeCount; ++k) { xC[k] = 0.5f * (xT[k] + xB[k]); }

            // The row's structure at its centre: the ring's one or two spans, cut by the
            // wedge. Ends are edge ids; the ramps come from those edges' crossings.
            int        spanL[4];
            int        spanR[4];
            int        spans = 0;
            auto const adyC  = dyC < 0.0f ? -dyC : dyC;
            if(hole && adyC < rIn) {
                spanL[0] = outerL;
                spanR[0] = innerL;
                spanL[1] = innerR;
                spanR[1] = outerR;
                spans    = 2;
            } else {
                spanL[0] = outerL;
                spanR[0] = outerR;
                spans    = 1;
            }

            if(!full) {
                // Each ray bounds x on one side, or takes the whole row or nothing when
                // it is horizontal. `lo`: inside is right of it; `hi`: left of it.
                int  loA       = -1;
                int  hiA       = -1;
                int  loB       = -1;
                int  hiB       = -1;
                bool rowEmptyA = false;
                bool rowEmptyB = false;
                if(sFlat) {
                    if(reflex && !(s.x * dyC > 0.0f)) { rowEmptyA = true; }   // else: band clip
                } else if(s.y < 0.0f) {
                    loA = rayA;
                } else {
                    hiA = rayA;
                }
                if(eFlat) {
                    if(reflex && !(-e.x * dyC > 0.0f)) { rowEmptyB = true; }
                } else if(e.y > 0.0f) {
                    loB = rayB;
                } else {
                    hiB = rayB;
                }
                if(!reflex) {
                    // The wedge is the intersection of the two half-planes.
                    if(rowEmptyA || rowEmptyB) { continue; }
                    int lo = loA;
                    if(loB >= 0 && (lo < 0 || xC[loB] > xC[lo])) { lo = loB; }
                    int hi = hiA;
                    if(hiB >= 0 && (hi < 0 || xC[hiB] < xC[hi])) { hi = hiB; }
                    int kept = 0;
                    for(int i = 0; i < spans; ++i) {
                        int l = spanL[i];
                        int r = spanR[i];
                        if(lo >= 0 && xC[lo] > xC[l]) { l = lo; }
                        if(hi >= 0 && xC[hi] < xC[r]) { r = hi; }
                        if(xC[l] > xC[r]) { continue; }
                        spanL[kept] = l;
                        spanR[kept] = r;
                        ++kept;
                    }
                    spans = kept;
                } else {
                    // The wedge is everything but the intersection of the complements:
                    // the excluded interval is bounded by the rays the other way round.
                    // A ray that takes the whole row excludes nothing; one that takes
                    // nothing makes the exclusion the other ray's half-plane alone.
                    int  elo            = -1;   // excluded: right of this
                    int  ehi            = -1;   // excluded: left of this
                    bool excludeNothing = false;
                    if(rowEmptyA && rowEmptyB) {
                        continue;   // outside both half-planes: excluded entirely
                    }
                    if(!rowEmptyA) {
                        if(hiA >= 0) { elo = hiA; }   // inside was left of A: excluded is right
                        if(loA >= 0) { ehi = loA; }
                        if(hiA < 0 && loA < 0) { excludeNothing = true; }   // A takes all
                    }
                    if(!rowEmptyB) {
                        if(hiB >= 0 && (elo < 0 || xC[hiB] > xC[elo])) { elo = hiB; }
                        if(loB >= 0 && (ehi < 0 || xC[loB] < xC[ehi])) { ehi = loB; }
                        if(hiB < 0 && loB < 0) { excludeNothing = true; }
                    }
                    // Both rays bound the exclusion the wrong way round when the row
                    // is crossed by the backward extension of one of them: then the
                    // complements do not meet on this row and nothing is excluded (a
                    // second, overlapping span used to be drawn from that crossing).
                    if(elo >= 0 && ehi >= 0 && !(xC[elo] < xC[ehi])) { excludeNothing = true; }
                    if(!excludeNothing && (elo >= 0 || ehi >= 0)) {
                        int kept = 0;
                        int nl[4];
                        int nr[4];
                        for(int i = 0; i < spans; ++i) {
                            int const l = spanL[i];
                            int const r = spanR[i];
                            // Left of the exclusion.
                            if(elo >= 0 && xC[elo] > xC[l]) {
                                nl[kept] = l;
                                nr[kept] = xC[elo] < xC[r] ? elo : r;
                                ++kept;
                            } else if(elo < 0 && ehi >= 0 && xC[ehi] <= xC[l]) {
                                nl[kept] = l;
                                nr[kept] = r;
                                ++kept;
                                continue;
                            }
                            // Right of the exclusion.
                            if(ehi >= 0 && xC[ehi] < xC[r]) {
                                nl[kept] = xC[ehi] > xC[l] ? ehi : l;
                                nr[kept] = r;
                                ++kept;
                            } else if(ehi < 0 && elo >= 0 && xC[elo] >= xC[r]) {
                                // exclusion starts right of the span: kept whole above
                            }
                        }
                        for(int i = 0; i < kept; ++i) {
                            spanL[i] = nl[i];
                            spanR[i] = nr[i];
                        }
                        spans = kept;
                    }
                }
            }

            for(int i = 0; i < spans; ++i) {
                auto const l = spanL[i];
                auto const r = spanR[i];
                emit(py,
                     std::min(xT[l], xB[l]),
                     std::max(xT[l], xB[l]),
                     std::min(xT[r], xB[r]),
                     std::max(xT[r], xB[r]),
                     scale);
            }
        }
    }

    static constexpr std::size_t maxFanBands = 32;

    /// A fan: consecutive angular bands of one ring, drawn in one pass. Bands meet on
    /// hard cuts, with no antialiasing between them; the ring's rim and the fan's two end
    /// rays are antialiased. A radar trail or a stepped gradient: 26 abutting sectors
    /// cost 52 antialiased rays plus their overlaps, a fan costs two (2026-09-05). A fan
    /// of 180 degrees or more, or of more than maxFanBands, is drawn band by band.

public:
    template<Store Self>
    GFX_RAM constexpr void fan(this Self&                                  self,
                               PointF                                      c,
                               float                                       rIn,
                               float                                       rOut,
                               float                                       startDeg,
                               std::span<Band<typename Self::Pixel> const> bands) {
        float total = 0.0f;
        for(auto const& b : bands) { total += std::max(b.sweepDeg, 0.0f); }
        if(bands.empty() || !(total > 0.0f) || rOut <= 0.0f || rIn >= rOut) { return; }
        auto const bandByBand = [&] {
            auto a = startDeg;
            for(auto const& b : bands) {
                if(b.sweepDeg > 0.0f) { self.sector(c, rIn, rOut, a, b.sweepDeg, b.colour); }
                a += std::max(b.sweepDeg, 0.0f);
            }
        };
        if(total >= 175.0f || bands.size() > maxFanBands) {
            bandByBand();
            return;
        }
        if(self.recording()) {
            auto h = hashOf(Op::fan, c, rIn, rOut);
            for(auto const& b : bands) { h = hashOf(h, b.sweepDeg, b.colour); }
            self.recordSectorChunks(c, rIn, rOut, startDeg, total, h);
            return;
        }
        if(c.y + rOut + 0.5f < static_cast<float>(self.top())
           || c.y - rOut - 0.5f > static_cast<float>(self.bottom() - 1))
        {
            return;
        }
        self.fanImpl(c, rIn, rOut, startDeg, total, bands);
    }

protected:
    template<Store Self>
    GFX_HOT constexpr void fanImpl(this Self&                                  self,
                                   PointF                                      c,
                                   float                                       rIn,
                                   float                                       rOut,
                                   float                                       startDeg,
                                   float                                       total,
                                   std::span<Band<typename Self::Pixel> const> bands) {
        using Prepared = typename Self::Prepared;

        auto const n = bands.size();
        // The bands' colours prepared once, and the boundary rays between them: ray k
        // starts band k (k >= 1), with 1 / its y for the row crossing.
        std::array<Prepared, maxFanBands> fgs{};
        std::array<PointF, maxFanBands>   dir{};
        std::array<float, maxFanBands>    invDy{};
        auto                              a = startDeg;
        for(std::size_t k = 0; k < n; ++k) {
            fgs[k] = prepare(bands[k].colour);
            if(k > 0) {
                dir[k]   = self.directionOf(a);
                invDy[k] = (dir[k].y > 1e-4f || dir[k].y < -1e-4f) ? 1.0f / dir[k].y : 0.0f;
            }
            a += std::max(bands[k].sweepDeg, 0.0f);
        }
        auto const s = self.directionOf(startDeg);
        auto const e = self.directionOf(startDeg + total);

        // The band a pixel is in: how many boundary rays it is clockwise of. The fan is
        // under 180 degrees, so that count is monotone along a row and a bisection.
        auto const bandOf = [&] [[gnu::always_inline]] (float dx, float dy) {
            std::size_t lo = 1;
            std::size_t hi = n;
            while(lo < hi) {
                auto const mid = (lo + hi) / 2;
                if((dir[mid].x * dy) - (dir[mid].y * dx) > 0.0f) {
                    lo = mid + 1;
                } else {
                    hi = mid;
                }
            }
            return lo - 1;
        };

        self.sectorRows(
          c,
          rIn,
          rOut,
          startDeg,
          total,
          s,
          e,
          [&] [[gnu::always_inline]] (int py, float l0, float l1, float r0, float r1, float scale) {
              if(!(r1 > l0)) { return; }
              int const first = std::max(self.left(), static_cast<int>(cx::floor(l0 + 0.5f)));
              int const last  = std::min(self.right() - 1, static_cast<int>(cx::ceil(r1 - 0.5f)));
              if(first > last) { return; }
              auto const dy = static_cast<float>(py) - c.y;
              auto const kA = bandOf(static_cast<float>(first) - c.x, dy);
              auto const kB = bandOf(static_cast<float>(last) - c.x, dy);
              if(kA == kB) {
                  self.rowSpan(py, l0, l1, r0, r1, fgs[kA], bands[kA].colour, scale);
                  return;
              }
              // Walk the bands from the row's left end to its right, each cut at its
              // boundary ray's crossing of the row's centre line.
              int const step    = kA < kB ? 1 : -1;
              int       segFrom = first;
              auto      k       = kA;
              while(k != kB) {
                  auto const ray = step > 0 ? k + 1 : k;
                  auto const xk  = c.x + (dir[ray].x * dy * invDy[ray]);
                  auto const segTo
                    = std::min(last, std::max(segFrom - 1, static_cast<int>(cx::ceil(xk)) - 1));
                  if(segTo >= segFrom) {
                      self.rowSpan(py,
                                   l0,
                                   l1,
                                   r0,
                                   r1,
                                   fgs[k],
                                   bands[k].colour,
                                   scale,
                                   segFrom,
                                   segTo);
                  }
                  segFrom = segTo + 1;
                  k       = static_cast<std::size_t>(static_cast<int>(k) + step);
              }
              if(segFrom <= last) {
                  self.rowSpan(py, l0, l1, r0, r1, fgs[kB], bands[kB].colour, scale, segFrom, last);
              }
          });
    }

    /// The shapes as values (Sector, Needle, Circle above).

public:
    template<Store Self>
    constexpr void fill(this Self&           self,
                        Sector const&        sh,
                        typename Self::Pixel colour) {
        self.sector(sh.centre, sh.rIn, sh.rOut, sh.startDeg, sh.sweepDeg, colour);
    }

    template<Store Self>
    constexpr void fill(this Self&           self,
                        Circle const&        sh,
                        typename Self::Pixel colour) {
        self.fillCircle(sh.centre, sh.r, colour);
    }

    template<Store Self>
    constexpr void fill(this Self&           self,
                        Needle const&        n,
                        typename Self::Pixel colour) {
        if(n.rTo < n.rFrom) { return; }
        auto const                  d    = dialDirection(n.deg);
        auto const                  base = dialPoint(n.centre, n.rFrom, n.deg);
        auto const                  tip  = dialPoint(n.centre, n.rTo + 1.0f, n.deg);
        auto const                  px   = -d.y;
        auto const                  py   = d.x;
        std::array<PointF, 4> const quad{
          PointF{base.x + (px * n.baseHalf), base.y + (py * n.baseHalf)},
          PointF{  tip.x + (px * n.tipHalf),   tip.y + (py * n.tipHalf)},
          PointF{  tip.x - (px * n.tipHalf),   tip.y - (py * n.tipHalf)},
          PointF{base.x - (px * n.baseHalf), base.y - (py * n.baseHalf)},
        };
        self.fillConvex(quad, colour);
    }

    /// A full ring with geometric radii.
    template<Store Self>
    GFX_RAM constexpr void ring(this Self&           self,
                                PointF               c,
                                float                rIn,
                                float                rOut,
                                typename Self::Pixel colour) {
        self.sector(c, rIn, rOut, 0.0f, 360.0f, colour);
    }

    /// A filled disc with a geometric radius.
    template<Store Self>
    GFX_HOT constexpr void fillCircle(this Self&           self,
                                      PointF               c,
                                      float                r,
                                      typename Self::Pixel colour) {
        GFX_PROFILE_SCOPE(ProfileCircle);
        self.sector(c, 0.0f, r, 0.0f, 360.0f, colour);
    }

    /// Filled circle on a pixel centre: `2r + 1` pixels across, antialiased. The
    /// integer form takes a Point and an int radius, the geometric one a PointF and a
    /// float, so `fillCircle({x, y}, 5, c)` is eleven pixels wide and
    /// `fillCircle({x, y}, 5.0f, c)` ten; a call that mixes them does not compile.
    template<Store Self>
    GFX_RAM constexpr void fillCircle(this Self&           self,
                                      Point                c,
                                      int                  r,
                                      typename Self::Pixel colour) {
        if(r <= 0) { return; }
        self.fillCircle(PointF{c}, static_cast<float>(r) + 0.5f, colour);
    }

    /// One pixel wide circle outline (midpoint algorithm, mirrored into all eight
    /// octants). Not antialiased: this is the primitive for a crisp hairline.
    template<Store Self>
    GFX_RAM constexpr void circle(this Self&           self,
                                  Point                centre,
                                  int                  r,
                                  typename Self::Pixel c) {
        auto const cx = centre.x;
        auto const cy = centre.y;
        if(self.recordOr(Op::circle,
                         Rect{cx - r - 1, cy - r - 1, (2 * r) + 3, (2 * r) + 3},
                         cx,
                         cy,
                         r,
                         c))
        {
            return;
        }
        if(r <= 0) { return; }
        int x = r;
        int y = 0;
        int e = 1 - r;
        while(x >= y) {
            self.pixel(cx + x, cy + y, c);
            self.pixel(cx + y, cy + x, c);
            self.pixel(cx - y, cy + x, c);
            self.pixel(cx - x, cy + y, c);
            self.pixel(cx - x, cy - y, c);
            self.pixel(cx - y, cy - x, c);
            self.pixel(cx + y, cy - x, c);
            self.pixel(cx + x, cy - y, c);
            ++y;
            if(e <= 0) {
                e += 2 * y + 1;
            } else {
                --x;
                e += 2 * (y - x) + 1;
            }
        }
    }

    /// Outline of the circle inscribed in a square box, `thickness` pixels thick.
    ///
    /// Taken from the box rather than from a centre and a radius because a round panel
    /// with an *even* pixel count has its centre between pixels, which an integer centre
    /// cannot express. The circle's outer edge is the box's edge, so
    /// `circleInBox(0, 0, 466, ...)` lands exactly on the rim of a 466 px panel: a
    /// geometry check you can read off the glass -- if the ring is not concentric with
    /// the bezel, the column or row offset is wrong.
    template<Store Self>
    GFX_RAM constexpr void circleInBox(this Self&           self,
                                       int                  bx,
                                       int                  by,
                                       int                  size,
                                       typename Self::Pixel c,
                                       int                  thickness = 1) {
        if(size < 2 || thickness < 1) { return; }
        auto const   half = static_cast<float>(size) * 0.5f;
        PointF const centre{static_cast<float>(bx) + half - 0.5f,
                            static_cast<float>(by) + half - 0.5f};
        self.ring(centre, half - static_cast<float>(thickness), half, c);
    }

    /// Annular sector on integer radii, inclusive: the ring covers pixel distances
    /// `rInner` to `rOuter`, so it is `rOuter - rInner + 1` pixels thick. Dial angles.
    template<Store Self>
    GFX_RAM constexpr void arc(this Self&           self,
                               Point                centre,
                               int                  rInner,
                               int                  rOuter,
                               float                startDeg,
                               float                sweepDeg,
                               typename Self::Pixel c) {
        if(rOuter < rInner || rInner < 0) { return; }
        self.sector(PointF{centre},
                    static_cast<float>(rInner) - 0.5f,
                    static_cast<float>(rOuter) + 0.5f,
                    startDeg,
                    sweepDeg,
                    c);
    }

    /// A convex polygon, antialiased. Vertices in either winding; at most
    /// `T::maxPolygonVertices` of them, which this overload checks at compile time.
    /// Coverage is the pixel's distance to the nearest edge, which is exact for a pixel
    /// touched by one edge and a fair approximation at a corner.
    template<Store       Self,
             std::size_t N>
    GFX_RAM constexpr void fillConvex(this Self&           self,
                                      std::array<PointF,
                                                 N> const& pts,
                                      typename Self::Pixel colour) {
        using T = typename Self::TraitsType;

        static_assert(N >= 3, "a polygon needs at least three vertices");
        static_assert(N <= T::maxPolygonVertices,
                      "more vertices than this canvas's Traits::maxPolygonVertices allows");
        self.fillConvex(std::span<PointF const>{pts}, colour);
    }

    /// The same for a run-time vertex count: fewer than three vertices draw nothing,
    /// more than the traits allow is a GFX_ASSERT (and draws nothing without one).
    template<Store Self>
    GFX_RAM constexpr void fillConvex(this Self&              self,
                                      std::span<PointF const> pts,
                                      typename Self::Pixel    colour) {
#ifdef GFX_PROFILE
        if !consteval {
            GFX_PROFILE_SCOPE(ProfileConvex);
            self.fillConvexImpl(pts, colour);
            return;
        }
#endif
        self.fillConvexImpl(pts, colour);
    }

protected:
    template<Store Self>
    GFX_HOT constexpr void fillConvexImpl(this Self&              self,
                                          std::span<PointF const> pts,
                                          typename Self::Pixel    colour) {
        using T = typename Self::TraitsType;

        if(self.recording()) {
            self.recordCommand(pointsBox(pts), Detail::hashPoints(hashOf(Op::convex, colour), pts));
            return;
        }
        constexpr std::size_t maxEdges = T::maxPolygonVertices;
        auto const            n        = pts.size();
        GFX_ASSERT(n <= maxEdges);
        if(n < 3 || n > maxEdges) { return; }

        float minY = pts[0].y;
        float maxY = pts[0].y;
        for(std::size_t i = 1; i < n; ++i) {
            minY = std::min(minY, pts[i].y);
            maxY = std::max(maxY, pts[i].y);
        }
        auto const rowFrom = std::max(self.top(), static_cast<int>(cx::floor(minY - 0.5f)));
        auto const rowTo   = std::min(self.bottom() - 1, static_cast<int>(cx::ceil(maxY + 0.5f)));
        if(rowFrom > rowTo) { return; }

        auto const fg = prepare(colour);

        // Per edge: its rows and 1 / dy, once. The row tests below are integer: a
        // float compare is a VMRS round trip on the Cortex-M33, and this scan made
        // sixteen of them a row (2026-09-05). A horizontal edge is its two vertices.
        struct Edge {
            float ya, yb, xa, xb, slope;   // slope: dx per unit y
            int   rowA, rowB;              // rows whose top or bottom line can cross it
            bool  horizontal;
        };

        std::array<Edge, maxEdges> edges{};
        for(std::size_t i = 0; i < n; ++i) {
            auto const& p0 = pts[i];
            auto const& p1 = pts[(i + 1) % n];
            auto const& a  = p0.y <= p1.y ? p0 : p1;
            auto const& b  = p0.y <= p1.y ? p1 : p0;
            auto const  dy = b.y - a.y;
            edges[i]       = Edge{a.y,
                                  b.y,
                                  a.x,
                                  b.x,
                                  dy > 1e-6f ? (b.x - a.x) / dy : 0.0f,
                                  static_cast<int>(cx::floor(a.y - 0.5f)),
                                  static_cast<int>(cx::ceil(b.y + 0.5f)),
                                  !(dy > 1e-6f)};
        }
        std::array<int, maxEdges> vertexRow{};
        for(std::size_t i = 0; i < n; ++i) {
            vertexRow[i] = static_cast<int>(cx::floor(pts[i].y + 0.5f));
        }

        // The polygon's extent on the horizontal line y (a row's top or bottom): the
        // least and greatest crossing. `py` is the row, for the integer pre-test.
        auto const extent = [&] [[gnu::always_inline]] (int py, float y, float& lo, float& hi) {
            bool any = false;
            for(std::size_t i = 0; i < n; ++i) {
                auto const& ed = edges[i];
                if(py < ed.rowA || py > ed.rowB) { continue; }
                if(y < ed.ya || y > ed.yb) { continue; }
                if(ed.horizontal) {   // spans its two vertices
                    lo = __builtin_fminf(lo, __builtin_fminf(ed.xa, ed.xb));
                    hi = __builtin_fmaxf(hi, __builtin_fmaxf(ed.xa, ed.xb));
                } else {
                    auto const x = ed.xa + ((y - ed.ya) * ed.slope);
                    lo           = __builtin_fminf(lo, x);
                    hi           = __builtin_fmaxf(hi, x);
                }
                any = true;
            }
            return any;
        };

        for(int py = rowFrom; py <= rowTo; ++py) {
            auto const fy   = static_cast<float>(py);
            float      lT   = 1e30f;
            float      hT   = -1e30f;
            float      lB   = 1e30f;
            float      hB   = -1e30f;
            bool const anyT = extent(py, fy - 0.5f, lT, hT);
            bool const anyB = extent(py, fy + 0.5f, lB, hB);
            // Vertices inside the row band bend the boundary between the two crossings.
            float lV   = 1e30f;
            float hV   = -1e30f;
            bool  anyV = false;
            for(std::size_t i = 0; i < n; ++i) {
                if(vertexRow[i] == py) {
                    lV   = __builtin_fminf(lV, pts[i].x);
                    hV   = __builtin_fmaxf(hV, pts[i].x);
                    anyV = true;
                }
            }
            if(!anyT && !anyB && !anyV) { continue; }
            float l0 = 1e30f;
            float l1 = -1e30f;
            float r0 = 1e30f;
            float r1 = -1e30f;
            if(anyT) {
                l0 = std::min(l0, lT);
                l1 = std::max(l1, lT);
                r0 = std::min(r0, hT);
                r1 = std::max(r1, hT);
            }
            if(anyB) {
                l0 = std::min(l0, lB);
                l1 = std::max(l1, lB);
                r0 = std::min(r0, hB);
                r1 = std::max(r1, hB);
            }
            if(anyV) {
                // A vertex belongs to the side it is nearer: a corner on the left bends
                // the left ramp, not the right one (a corner of a ten pixel wedge used
                // to dim the whole row). One at the apex, as far from both, bends both.
                auto const lo = std::min(l0, lV);
                auto const hi = std::max(r1, hV);
                for(std::size_t i = 0; i < n; ++i) {
                    if(vertexRow[i] != py) { continue; }
                    auto const x = pts[i].x;
                    if(x - lo <= hi - x) {
                        l0 = std::min(l0, x);
                        l1 = std::max(l1, x);
                    }
                    if(hi - x <= x - lo) {
                        r0 = std::min(r0, x);
                        r1 = std::max(r1, x);
                    }
                }
            }
            self.rowSpan(py, l0, l1, r0, r1, fg, colour);
        }
    }

    /// A line of geometric width `width` between two points, antialiased, with flat
    /// ends. The primitive behind thickLine() and radialTick().

public:
    template<Store Self>
    GFX_HOT constexpr void thickLine(this Self&           self,
                                     PointF               a,
                                     PointF               b,
                                     float                width,
                                     typename Self::Pixel colour) {
        // The rows this line can touch, before the square root: see fillConvex.
        auto const half = 0.5f * width;
        if(static_cast<int>(cx::ceil(std::max(a.y, b.y) + half + 0.5f)) < self.top()
           || static_cast<int>(cx::floor(std::min(a.y, b.y) - half - 0.5f)) > self.bottom() - 1)
        {
            return;
        }
        auto const ex  = b.x - a.x;
        auto const ey  = b.y - a.y;
        auto const len = cx::sqrt((ex * ex) + (ey * ey));
        if(len < 1e-6f || width <= 0.0f) { return; }
        auto const                  hw = 0.5f * width / len;
        auto const                  px = -ey * hw;
        auto const                  py = ex * hw;
        std::array<PointF, 4> const quad{
          PointF{a.x + px, a.y + py},
          PointF{b.x + px, b.y + py},
          PointF{b.x - px, b.y - py},
          PointF{a.x - px, a.y - py},
        };
        self.fillConvex(quad, colour);
    }

    /// A line `thickness` pixels wide on integer endpoints, antialiased. For plots and
    /// schematics; it does not mitre, so polylines show a notch at sharp corners.
    template<Store Self>
    GFX_RAM constexpr void thickLine(this Self&           self,
                                     int                  x0,
                                     int                  y0,
                                     int                  x1,
                                     int                  y1,
                                     int                  thickness,
                                     typename Self::Pixel c) {
        self.thickLine(PointF{static_cast<float>(x0), static_cast<float>(y0)},
                       PointF{static_cast<float>(x1), static_cast<float>(y1)},
                       static_cast<float>(std::max(thickness, 1)),
                       c);
    }

    /// A radial tick from `rInner` to `rOuter` at one dial angle, `thickness` pixels
    /// wide all along, antialiased.
    template<Store Self>
    GFX_RAM constexpr void radialTick(this Self&           self,
                                      Point                at,
                                      int                  rInner,
                                      int                  rOuter,
                                      float                deg,
                                      int                  thickness,
                                      typename Self::Pixel c) {
        PointF const centre{at};
        self.thickLine(dialPoint(centre, static_cast<float>(rInner), deg),
                       dialPoint(centre, static_cast<float>(rOuter) + 1.0f, deg),
                       static_cast<float>(std::max(thickness, 1)),
                       c);
    }

    /// A tapered instrument needle from `rFrom` to `rTo` at one dial angle, `baseHalf`
    /// pixels wide either side of the centre line at the hub and `tipHalf` at the point,
    /// antialiased.
    ///
    /// The width is specified in pixels rather than degrees because that is what makes
    /// a needle look right -- a constant angular width would make the tip fat and the
    /// hub a spike.
    template<Store Self>
    GFX_RAM constexpr void needle(this Self&           self,
                                  Point                at,
                                  int                  rFrom,
                                  int                  rTo,
                                  float                deg,
                                  float                baseHalf,
                                  float                tipHalf,
                                  typename Self::Pixel c) {
        self.fill(Needle{.centre   = PointF{at},
                         .rFrom    = static_cast<float>(rFrom),
                         .rTo      = static_cast<float>(rTo),
                         .deg      = deg,
                         .baseHalf = baseHalf,
                         .tipHalf  = tipHalf},
                  c);
    }

    /// Bresenham line, one pixel wide, not antialiased: the hairline primitive.
    template<Store Self>
    GFX_RAM constexpr void line(this Self&           self,
                                int                  x0,
                                int                  y0,
                                int                  x1,
                                int                  y1,
                                typename Self::Pixel c) {
        if(self.recordOr(Op::line,
                         Rect{std::min(x0, x1),
                              std::min(y0, y1),
                              (x1 > x0 ? x1 - x0 : x0 - x1) + 1,
                              (y1 > y0 ? y1 - y0 : y0 - y1) + 1},
                         x0,
                         y0,
                         x1,
                         y1,
                         c))
        {
            return;
        }
        // The rows first: a page is drawn once per strip, and a line that misses this
        // one is not worth walking (a 200 px radial line was walked ten times a frame).
        // Then the bounds once, rather than through self.contains() at every pixel.
        if(std::max(y0, y1) < self.top() || std::min(y0, y1) >= self.bottom()) { return; }
        if(std::max(x0, x1) < self.left() || std::min(x0, x1) >= self.right()) { return; }
        int const l = self.left();
        int const r = self.right();
        int const t = self.top();
        int const b = self.bottom();
        Detail::bresenham(x0, y0, x1, y1, [&] [[gnu::always_inline]] (int px, int py) {
            if(px >= l && px < r && py >= t && py < b) { self.writePixel(px, py, c); }
        });
    }

    // ------------------------------------------------------------------ more shapes

    /// Antialiased hairline between two points. line(int...) is the exact, aliased one.
    template<Store Self>
    GFX_RAM constexpr void line(this Self&           self,
                                PointF               a,
                                PointF               b,
                                typename Self::Pixel c) {
        self.thickLine(a, b, 1.0f, c);
    }

    /// Bresenham line drawn `on` pixels, skipped `off` pixels, and so on. For plot
    /// grids and reference lines that have to read as "not the data".
    template<Store Self>
    GFX_RAM constexpr void dashedLine(this Self&           self,
                                      int                  x0,
                                      int                  y0,
                                      int                  x1,
                                      int                  y1,
                                      int                  on,
                                      int                  off,
                                      typename Self::Pixel c) {
        if(self.recordOr(Op::dashedLine,
                         Rect{std::min(x0, x1),
                              std::min(y0, y1),
                              (x1 > x0 ? x1 - x0 : x0 - x1) + 1,
                              (y1 > y0 ? y1 - y0 : y0 - y1) + 1},
                         x0,
                         y0,
                         x1,
                         y1,
                         on,
                         off,
                         c))
        {
            return;
        }
        if(on <= 0) { return; }
        if(std::max(y0, y1) < self.top() || std::min(y0, y1) >= self.bottom()) { return; }
        if(std::max(x0, x1) < self.left() || std::min(x0, x1) >= self.right()) { return; }
        auto const period = on + std::max(off, 0);
        int        n      = 0;
        Detail::bresenham(x0, y0, x1, y1, [&] [[gnu::always_inline]] (int px, int py) {
            if(n % period < on) { self.pixel(px, py, c); }
            ++n;
        });
    }

    template<Store Self>
    GFX_RAM constexpr void fillTriangle(this Self&           self,
                                        PointF               a,
                                        PointF               b,
                                        PointF               c,
                                        typename Self::Pixel colour) {
        std::array<PointF, 3> const tri{a, b, c};
        self.fillConvex(tri, colour);
    }

    /// A polyline of geometric width with round joins, drawn as one shape: the union of
    /// its segments' quads and a disc at every interior vertex, filled with the nonzero
    /// rule in chunks (Path.hpp), so nothing is blended twice where they overlap and a
    /// 300-segment trace costs its pixels rather than 300 set-ups. Width 1 or less draws
    /// hairlines.
    template<Store Self>
    GFX_RAM constexpr void polyline(this Self&              self,
                                    std::span<PointF const> pts,
                                    float                   width,
                                    typename Self::Pixel    colour) {
        if(pts.size() < 2) { return; }
        if(self.recording()) {
            auto const box = pointsBox(pts);
            auto const g   = static_cast<int>(width) + 1;
            self.recordCommand(Rect{box.x - g, box.y - g, box.w + (2 * g), box.h + (2 * g)},
                               Detail::hashPoints(hashOf(Op::polyline, width, colour), pts));
            return;
        }
        if(width <= 1.5f) {
            for(std::size_t i = 0; i + 1 < pts.size(); ++i) {
                self.thickLine(pts[i], pts[i + 1], width, colour);
            }
            return;
        }
        // A trace - x advancing by at most two pixels a point, the plot's one point per
        // column - is drawn a column at a time: the line's extent in that column, `width`
        // thick, as one vertical span with antialiased ends. That is what a plot of that
        // thickness looks like, and it costs the pixels the trace covers; the same trace
        // as 360 stroked segments and their joint discs cost 53 us a segment on the
        // Cortex-M33, every disc and quad crossing the same rows.
        bool trace = true;
        for(std::size_t i = 0; i + 1 < pts.size(); ++i) {
            auto const dx = pts[i + 1].x - pts[i].x;
            if(dx < 0.0f || dx > 2.0f) {
                trace = false;
                break;
            }
        }
        if(trace) {
            self.traceColumns(pts, width, colour);
            return;
        }
        // Rows first: the whole line's, then per chunk.
        float minY = pts[0].y;
        float maxY = pts[0].y;
        for(auto const& p : pts) {
            minY = std::min(minY, p.y);
            maxY = std::max(maxY, p.y);
        }
        auto const hw = 0.5f * width;
        if(maxY + hw + 1.0f < static_cast<float>(self.top())
           || minY - hw - 1.0f > static_cast<float>(self.bottom()))
        {
            return;
        }

        constexpr std::size_t                                             segmentsPerChunk = 16;
        constexpr int                                                     discSides        = 8;
        Path<(segmentsPerChunk * 4) + (segmentsPerChunk * discSides) + 8> path{};
        auto const                                                        fg = prepare(colour);
        for(std::size_t first = 0; first + 1 < pts.size(); first += segmentsPerChunk) {
            path.clear();
            auto const last = std::min(pts.size() - 1, first + segmentsPerChunk);
            for(std::size_t i = first; i < last; ++i) {
                auto const& a   = pts[i];
                auto const& b   = pts[i + 1];
                auto const  ex  = b.x - a.x;
                auto const  ey  = b.y - a.y;
                auto const  len = cx::sqrt((ex * ex) + (ey * ey));
                // A segment outside this canvas's rows adds nothing.
                if(std::max(a.y, b.y) + hw + 1.0f < static_cast<float>(self.top())
                   || std::min(a.y, b.y) - hw - 1.0f > static_cast<float>(self.bottom()))
                {
                    continue;
                }
                if(len > 1e-6f) {
                    auto const px = -ey * hw / len;
                    auto const py = ex * hw / len;
                    path.moveTo({a.x + px, a.y + py});
                    path.lineTo({b.x + px, b.y + py});
                    path.lineTo({b.x - px, b.y - py});
                    path.lineTo({a.x - px, a.y - py});
                    path.close();
                }
                // The joint at this segment's end, when it is an interior vertex.
                if(i + 1 < pts.size() - 1) { path.polygonCircle(b, hw, discSides); }
            }
            self.fillPathImpl(path.points(), path.subpaths(), fg, colour);
        }
    }

    /// The column renderer behind polyline() for a trace: per column, the union of the
    /// extents of the segments crossing it, plus half the width above and below.

protected:
    template<Store Self>
    GFX_HOT constexpr void traceColumns(this Self&              self,
                                        std::span<PointF const> pts,
                                        float                   width,
                                        typename Self::Pixel    colour) {
        auto const fg = prepare(colour);
        auto const hw = 0.5f * width;
        auto const n  = pts.size();
        int const  c0 = std::max(self.left(), static_cast<int>(cx::ceil(pts[0].x - 0.5f)));
        int const c1 = std::min(self.right() - 1, static_cast<int>(cx::floor(pts[n - 1].x + 0.5f)));
        std::size_t seg = 0;
        for(int c = c0; c <= c1; ++c) {
            auto const xa = static_cast<float>(c) - 0.5f;
            auto const xb = static_cast<float>(c) + 0.5f;
            while(seg + 1 < n - 1 && pts[seg + 1].x < xa) { ++seg; }
            float yTop = 1e30f;
            float yBot = -1e30f;
            for(std::size_t j = seg; j + 1 < n && pts[j].x <= xb; ++j) {
                auto const& a  = pts[j];
                auto const& b  = pts[j + 1];
                auto const  lo = std::max(a.x, xa);
                auto const  hi = std::min(b.x, xb);
                if(hi < lo) { continue; }
                auto const yAt = [&] [[gnu::always_inline]] (float x) {
                    auto const t = b.x - a.x > 1e-6f ? (x - a.x) / (b.x - a.x) : 0.0f;
                    return a.y + (t * (b.y - a.y));
                };
                auto const ya = yAt(lo);
                auto const yb = yAt(hi);
                yTop          = std::min(yTop, std::min(ya, yb));
                yBot          = std::max(yBot, std::max(ya, yb));
                if(b.x - a.x <= 1e-6f) {   // a vertical step: both ends
                    yTop = std::min(yTop, std::min(a.y, b.y));
                    yBot = std::max(yBot, std::max(a.y, b.y));
                }
            }
            if(yTop > yBot) { continue; }
            yTop -= hw;
            yBot += hw;
            int const r0 = std::max(self.top(), static_cast<int>(cx::floor(yTop + 0.5f)));
            int const r1 = std::min(self.bottom() - 1, static_cast<int>(cx::ceil(yBot - 0.5f)));
            for(int r = r0; r <= r1; ++r) {
                auto const cov = std::min(yBot, static_cast<float>(r) + 0.5f)
                               - std::max(yTop, static_cast<float>(r) - 0.5f);
                if(cov >= 0.998f) {
                    self.writePixel(c, r, colour);
                } else if(cov > 0.0f) {
                    self.coverPixel(c, r, fg, cov);
                }
            }
        }
    }

    /// Fill any polygon, or several, with the nonzero winding rule (Path.hpp): concave
    /// outlines, shapes with holes (wind the hole the other way), unions of overlapping
    /// pieces (wind them the same way). Antialiased like everything else.

public:
    template<Store       Self,
             std::size_t N>
    GFX_RAM constexpr void fillPath(this Self&           self,
                                    Path<N> const&       path,
                                    typename Self::Pixel colour) {
        if(self.recording()) {
            self.recordCommand(pointsBox(path.points()),
                               Detail::hashPoints(hashOf(Op::path, colour), path.points()));
            return;
        }
        self.fillPathImpl(path.points(), path.subpaths(), prepare(colour), colour);
    }

    /// The scanline over a path's edges: per row, the crossings of the row's centre line
    /// sorted by x, walked with the winding count; each interval between the count
    /// leaving and returning to zero is a rowSpan whose ramps are the two edges'
    /// crossings at the row's top and bottom.

protected:
    template<Store Self>
    GFX_HOT constexpr void fillPathImpl(this Self&                     self,
                                        std::span<PointF const>        pts,
                                        std::span<std::uint16_t const> starts,
                                        typename Self::Prepared const& fg,
                                        typename Self::Pixel           colour) {
        // Stack, not heap, and a strip renderer's core has 24 KB of it: 512 edges are
        // 2 KB of edge table and 2 KB of order and active lists; self.polyline() keeps its
        // chunks well inside that.
        constexpr std::size_t maxEdges     = 512;
        constexpr int         maxCrossings = 48;
        if(pts.size() < 3 || pts.size() > maxEdges || starts.empty()) { return; }

        // Edges: (from, to) as point indices, upward-normalised, with the winding sign.
        struct Edge {
            std::uint16_t a, b;   // a is the upper point
            std::int8_t   dir;
        };

        std::array<Edge, maxEdges> edges{};
        std::size_t                edgeCount = 0;
        float                      minY      = 1e30f;
        float                      maxY      = -1e30f;
        for(std::size_t sp = 0; sp < starts.size(); ++sp) {
            std::size_t const s0 = starts[sp];
            std::size_t const s1 = sp + 1 < starts.size() ? starts[sp + 1] : pts.size();
            if(s1 - s0 < 3) { continue; }
            for(std::size_t i = s0; i < s1; ++i) {
                auto const  j  = i + 1 < s1 ? i + 1 : s0;
                auto const& p0 = pts[i];
                auto const& p1 = pts[j];
                if(p0.y == p1.y) { continue; }
                minY = std::min(minY, std::min(p0.y, p1.y));
                maxY = std::max(maxY, std::max(p0.y, p1.y));
                if(edgeCount == maxEdges) { return; }
                edges[edgeCount++]
                  = p0.y < p1.y
                    ? Edge{static_cast<std::uint16_t>(i), static_cast<std::uint16_t>(j), 1}
                    : Edge{static_cast<std::uint16_t>(j), static_cast<std::uint16_t>(i), -1};
            }
        }
        if(edgeCount == 0) { return; }
        auto const rowFrom = std::max(self.top(), static_cast<int>(cx::floor(minY - 0.5f)));
        auto const rowTo   = std::min(self.bottom() - 1, static_cast<int>(cx::ceil(maxY + 0.5f)));
        if(rowFrom > rowTo) { return; }

        auto const xAt = [&] [[gnu::always_inline]] (Edge const& ed, float y) {
            auto const& a = pts[ed.a];
            auto const& b = pts[ed.b];
            auto const  t = std::clamp((y - a.y) / (b.y - a.y), 0.0f, 1.0f);
            return a.x + (t * (b.x - a.x));
        };

        struct Crossing {
            float         x;
            std::uint16_t edge;
            std::int8_t   dir;
        };

        // Edges by their first row (a bucket per row, filled in index order, so the order
        // is the same whether the path was built whole or without the segments outside
        // this canvas), and an active set walked down the rows: a row costs the edges
        // that cross it, not every edge of the path (a stroked 300-point trace is 5,000
        // edges; a row of it sees a dozen).
        int const bucketRows = rowTo - rowFrom + 2;
        std::array<std::uint16_t, static_cast<std::size_t>(Self::height) + 3> bucketStart{};
        auto const bucketOf = [&] [[gnu::always_inline]] (std::size_t e) {
            auto const r
              = static_cast<int>(cx::floor(pts[edges[e].a].y)) - rowFrom + 1;   // 0: above
            return static_cast<std::size_t>(std::clamp(r, 0, bucketRows - 1));
        };
        for(std::size_t e = 0; e < edgeCount; ++e) { ++bucketStart[bucketOf(e) + 1]; }
        for(std::size_t b = 1; b <= static_cast<std::size_t>(bucketRows); ++b) {
            bucketStart[b] += bucketStart[b - 1];
        }
        std::array<std::uint16_t, maxEdges> order{};
        {
            std::array<std::uint16_t, static_cast<std::size_t>(Self::height) + 3> fill
              = bucketStart;
            for(std::size_t e = 0; e < edgeCount; ++e) {
                order[fill[bucketOf(e)]++] = static_cast<std::uint16_t>(e);
            }
        }
        std::array<std::uint16_t, maxEdges> active{};
        std::size_t                         activeCount = 0;
        std::size_t                         nextEdge    = 0;

        for(int py = rowFrom; py <= rowTo; ++py) {
            auto const fy = static_cast<float>(py);
            // Take in the edges whose bucket is this row's or above (an edge starting in
            // this row but below its centre is active and simply does not cross yet),
            // drop those that ended.
            auto const bucketNow = static_cast<std::size_t>(py - rowFrom + 1);
            while(nextEdge < edgeCount && bucketOf(order[nextEdge]) <= bucketNow) {
                active[activeCount++] = order[nextEdge++];
            }
            std::size_t kept = 0;
            for(std::size_t k = 0; k < activeCount; ++k) {
                if(pts[edges[active[k]].b].y > fy) { active[kept++] = active[k]; }
            }
            activeCount = kept;

            Crossing cr[maxCrossings];
            int      cn = 0;
            for(std::size_t k = 0; k < activeCount; ++k) {
                auto const& ed = edges[active[k]];
                if(fy < pts[ed.a].y) { continue; }
                if(cn == maxCrossings) { break; }
                auto const x = xAt(ed, fy);
                int        m = cn++;
                while(m > 0
                      && (cr[m - 1].x > x || (cr[m - 1].x == x && cr[m - 1].edge > active[k])))
                {
                    cr[m] = cr[m - 1];
                    --m;
                }
                cr[m] = Crossing{x, active[k], ed.dir};
            }
            int winding = 0;
            int openAt  = -1;
            for(int k = 0; k < cn; ++k) {
                auto const was = winding;
                winding += cr[k].dir;
                if(was == 0 && winding != 0) {
                    openAt = k;
                } else if(was != 0 && winding == 0 && openAt >= 0) {
                    auto const& le = edges[cr[openAt].edge];
                    auto const& re = edges[cr[k].edge];
                    auto const  lT = xAt(le, fy - 0.5f);
                    auto const  lB = xAt(le, fy + 0.5f);
                    auto const  rT = xAt(re, fy - 0.5f);
                    auto const  rB = xAt(re, fy + 0.5f);
                    self.rowSpan(py,
                                 std::min(lT, lB),
                                 std::max(lT, lB),
                                 std::min(rT, rB),
                                 std::max(rT, rB),
                                 fg,
                                 colour);
                    openAt = -1;
                }
            }
        }
    }

    /// An arc stroked along radius `r` with round caps: the "phone app" ring.

public:
    template<Store Self>
    GFX_RAM constexpr void arcRound(this Self&           self,
                                    PointF               c,
                                    float                r,
                                    float                startDeg,
                                    float                sweepDeg,
                                    float                width,
                                    typename Self::Pixel colour) {
        if(width <= 0.0f || sweepDeg <= 0.0f) { return; }
        auto const hw = width * 0.5f;
        self.sector(c, r - hw, r + hw, startDeg, sweepDeg, colour);
        if(sweepDeg < 360.0f) {
            self.fillCircle(dialPoint(c, r, startDeg), hw, colour);
            self.fillCircle(dialPoint(c, r, startDeg + sweepDeg), hw, colour);
        }
    }

    /// Filled ellipse with geometric radii, antialiased: one span a row.
    template<Store Self>
    GFX_RAM constexpr void fillEllipse(this Self&           self,
                                       PointF               c,
                                       float                rx,
                                       float                ry,
                                       typename Self::Pixel colour) {
        if(self.recordOr(Op::ellipse, circleBox(c, std::max(rx, ry)), c, rx, ry, colour)) {
            return;
        }
        if(rx <= 0.0f || ry <= 0.0f) { return; }
        auto const rowFrom = std::max(self.top(), static_cast<int>(cx::floor(c.y - ry - 1.0f)));
        auto const rowTo = std::min(self.bottom() - 1, static_cast<int>(cx::ceil(c.y + ry + 1.0f)));
        auto const fg    = prepare(colour);
        auto const half  = [&] [[gnu::always_inline]] (float dy) {
            auto const t = 1.0f - ((dy / ry) * (dy / ry));
            return t > 0.0f ? rx * cx::sqrt(t) : 0.0f;
        };
        for(int py = rowFrom; py <= rowTo; ++py) {
            auto const dy = static_cast<float>(py) - c.y;
            if(dy - 0.5f > ry || dy + 0.5f < -ry) { continue; }
            auto const hT = half(dy - 0.5f);
            auto const hB = half(dy + 0.5f);
            self.rowSpan(py,
                         c.x - std::max(hT, hB),
                         c.x - std::min(hT, hB),
                         c.x + std::min(hT, hB),
                         c.x + std::max(hT, hB),
                         fg,
                         colour);
        }
    }

    /// The left and right crossings of a rounded box's outline on the horizontal line at
    /// `dy` from the box's centre: straight sides between the corner zones, the corner
    /// circles within them, the corner's apex beyond.

protected:
    static constexpr void roundBoxCrossings(PointF centre,
                                            PointF half,
                                            float  r,
                                            float  dy,
                                            float& xl,
                                            float& xr) {
        auto const ady   = dy < 0.0f ? -dy : dy;
        auto const q     = ady - (half.y - r);
        auto const t     = (r * r) - (q * q);
        auto const inset = q <= 0.0f ? 0.0f : r - (t > 0.0f ? cx::sqrt(t) : 0.0f);
        xl               = centre.x - half.x + inset;
        xr               = centre.x + half.x - inset;
    }

    /// A filled rectangle with rounded corners, antialiased. Covers pixels x..x+w-1 and
    /// y..y+h-1 like fillRect(); `r` is clamped to half the shorter side. One span a row.

public:
    template<Store Self>
    GFX_HOT constexpr void fillRoundRect(this Self&           self,
                                         int                  x,
                                         int                  y,
                                         int                  w,
                                         int                  h,
                                         float                r,
                                         typename Self::Pixel colour) {
        if(self.recordOr(Op::roundRect, Rect{x, y, w, h}, r, colour)) { return; }
        if(w <= 0 || h <= 0) { return; }
        PointF const half{static_cast<float>(w) * 0.5f, static_cast<float>(h) * 0.5f};
        r                  = std::clamp(r, 0.0f, std::min(half.x, half.y));
        auto const rowFrom = std::max(self.top(), y);
        auto const rowTo   = std::min(self.bottom() - 1, y + h - 1);
        if(rowFrom > rowTo) { return; }
        if(r < 0.5f) {
            auto const x0 = std::max(self.left(), x);
            auto const x1 = std::min(self.right() - 1, x + w - 1);
            if(x0 > x1) { return; }
            for(int py = rowFrom; py <= rowTo; ++py) { self.fillSpan(x0, py, x1 - x0 + 1, colour); }
            return;
        }
        PointF const centre{static_cast<float>(x) - 0.5f + half.x,
                            static_cast<float>(y) - 0.5f + half.y};
        auto const   fg = prepare(colour);
        for(int py = rowFrom; py <= rowTo; ++py) {
            auto const dy = static_cast<float>(py) - centre.y;
            float      lT{};
            float      rT{};
            float      lB{};
            float      rB{};
            roundBoxCrossings(centre, half, r, dy - 0.5f, lT, rT);
            roundBoxCrossings(centre, half, r, dy + 0.5f, lB, rB);
            self.rowSpan(py,
                         std::min(lT, lB),
                         std::max(lT, lB),
                         std::min(rT, rB),
                         std::max(rT, rB),
                         fg,
                         colour);
        }
    }

    template<Store Self>
    constexpr void fillRoundRect(this Self&           self,
                                 Rect const&          box,
                                 float                r,
                                 typename Self::Pixel colour) {
        self.fillRoundRect(box.x, box.y, box.w, box.h, r, colour);
    }

    /// Outline of a rounded rectangle, `thickness` pixels wide inside the box, antialiased:
    /// two spans a row beside the hole, one above and below it.
    template<Store Self>
    GFX_RAM constexpr void roundRect(this Self&           self,
                                     int                  x,
                                     int                  y,
                                     int                  w,
                                     int                  h,
                                     float                r,
                                     float                thickness,
                                     typename Self::Pixel colour) {
        if(self.recordOr(Op::roundRectOutline, Rect{x, y, w, h}, r, thickness, colour)) { return; }
        if(w <= 0 || h <= 0 || thickness <= 0.0f) { return; }
        PointF const half{static_cast<float>(w) * 0.5f, static_cast<float>(h) * 0.5f};
        r = std::clamp(r, 0.0f, std::min(half.x, half.y));
        PointF const centre{static_cast<float>(x) - 0.5f + half.x,
                            static_cast<float>(y) - 0.5f + half.y};
        PointF const innerHalf{half.x - thickness, half.y - thickness};
        auto const   innerR = std::max(r - thickness, 0.0f);
        bool const   hollow = innerHalf.x > 0.0f && innerHalf.y > 0.0f;
        if(!hollow) {
            self.fillRoundRect(x, y, w, h, r, colour);
            return;
        }
        auto const rowFrom = std::max(self.top(), y);
        auto const rowTo   = std::min(self.bottom() - 1, y + h - 1);
        auto const fg      = prepare(colour);
        for(int py = rowFrom; py <= rowTo; ++py) {
            auto const dy  = static_cast<float>(py) - centre.y;
            auto const ady = dy < 0.0f ? -dy : dy;
            float      lT{};
            float      rT{};
            float      lB{};
            float      rB{};
            roundBoxCrossings(centre, half, r, dy - 0.5f, lT, rT);
            roundBoxCrossings(centre, half, r, dy + 0.5f, lB, rB);
            if(ady < innerHalf.y) {
                float ilT{};
                float irT{};
                float ilB{};
                float irB{};
                roundBoxCrossings(centre, innerHalf, innerR, dy - 0.5f, ilT, irT);
                roundBoxCrossings(centre, innerHalf, innerR, dy + 0.5f, ilB, irB);
                self.rowSpan(py,
                             std::min(lT, lB),
                             std::max(lT, lB),
                             std::min(ilT, ilB),
                             std::max(ilT, ilB),
                             fg,
                             colour);
                self.rowSpan(py,
                             std::min(irT, irB),
                             std::max(irT, irB),
                             std::min(rT, rB),
                             std::max(rT, rB),
                             fg,
                             colour);
            } else {
                self.rowSpan(py,
                             std::min(lT, lB),
                             std::max(lT, lB),
                             std::min(rT, rB),
                             std::max(rT, rB),
                             fg,
                             colour);
            }
        }
    }

    template<Store Self>
    constexpr void roundRect(this Self&           self,
                             Rect const&          box,
                             float                r,
                             float                thickness,
                             typename Self::Pixel colour) {
        self.roundRect(box.x, box.y, box.w, box.h, r, thickness, colour);
    }

    /// Outline of the circle inscribed in `box` (a square: its width is the size).
    template<Store Self>
    constexpr void circleInBox(this Self&           self,
                               Rect const&          box,
                               typename Self::Pixel c,
                               int                  thickness = 1) {
        self.circleInBox(box.x, box.y, box.w, c, thickness);
    }

    /// A rectangle shaded from `from` at the top to `to` at the bottom (vertical), or
    /// from the left to the right (horizontal). The interpolation follows the canvas
    /// traits: in linear light by default, so a black-to-white ramp looks even.
    template<Store Self>
    GFX_RAM constexpr void fillRectGradient(this Self&           self,
                                            int                  x,
                                            int                  y,
                                            int                  w,
                                            int                  h,
                                            typename Self::Pixel from,
                                            typename Self::Pixel to,
                                            bool                 vertical = true) {
        using T = typename Self::TraitsType;

        if(self.recordOr(Op::gradient, Rect{x, y, w, h}, from, to, vertical)) { return; }
        if(w <= 0 || h <= 0) { return; }
        auto const rowFrom = std::max(self.top(), y);
        auto const rowTo   = std::min(self.bottom(), y + h);
        auto const colFrom = std::max(self.left(), x);
        auto const colTo   = std::min(self.right(), x + w);
        auto const fg      = prepare(to);
        if constexpr(T::dither) {
            for(int row = rowFrom; row < rowTo; ++row) {
                for(int col = colFrom; col < colTo; ++col) {
                    auto const t = vertical ? (h > 1 ? (255 * (row - y)) / (h - 1) : 0)
                                            : (w > 1 ? (255 * (col - x)) / (w - 1) : 0);
                    self.writePixel(
                      col,
                      row,
                      self.compositeAt(col, row, fg, from, static_cast<std::uint8_t>(t)));
                }
            }
        } else if(vertical) {
            for(int row = rowFrom; row < rowTo; ++row) {
                auto const t = h > 1 ? (255 * (row - y)) / (h - 1) : 0;
                self.hLine(x, row, w, self.composite(fg, from, static_cast<std::uint8_t>(t)));
            }
        } else {
            for(int col = colFrom; col < colTo; ++col) {
                auto const t = w > 1 ? (255 * (col - x)) / (w - 1) : 0;
                auto const c = self.composite(fg, from, static_cast<std::uint8_t>(t));
                for(int row = rowFrom; row < rowTo; ++row) { self.writePixel(col, row, c); }
            }
        }
    }

    template<Store Self>
    constexpr void fillRectGradient(this Self&           self,
                                    Rect const&          box,
                                    typename Self::Pixel from,
                                    typename Self::Pixel to,
                                    bool                 vertical = true) {
        self.fillRectGradient(box.x, box.y, box.w, box.h, from, to, vertical);
    }
};

}   // namespace gfx
