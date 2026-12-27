#pragma once

#include "Config.hpp"
#include "Geometry.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace gfx {

/// A path: one or more closed polygons of line segments, built the way vector drawing
/// APIs build one - moveTo, lineTo, an arc or a Bezier flattened at the pixel size,
/// close - and filled by Painter::fillPath with the nonzero winding rule. Fixed
/// capacity, no heap; a point past the capacity is a GFX_ASSERT, and without one it is
/// dropped and `overflowed()` says so.
///
///     gfx::Path<64> p;
///     p.moveTo({10, 10}); p.lineTo({60, 12}); p.arcTo({60, 40}, 28, 90, 180); p.close();
///     canvas.fillPath(p, Colors::white);
template<std::size_t Capacity>
class Path {
public:
    static constexpr std::size_t maxSubpaths = 64;

    constexpr void clear() {
        count_    = 0;
        subpaths_ = 0;
        overflow_ = false;
    }

    /// Start a new closed polygon at `p`.
    constexpr void moveTo(PointF p) {
        GFX_ASSERT(subpaths_ < maxSubpaths);
        if(subpaths_ == maxSubpaths) {
            overflow_ = true;
            return;
        }
        starts_[subpaths_++] = static_cast<std::uint16_t>(count_);
        push(p);
    }

    constexpr void lineTo(PointF p) { push(p); }

    /// An arc of the circle of `r` about `c`, from dial angle `fromDeg` sweeping
    /// `sweepDeg` (clockwise when positive), flattened to segments about two pixels long.
    constexpr void arcTo(PointF c,
                         float  r,
                         float  fromDeg,
                         float  sweepDeg) {
        auto const len  = r * (sweepDeg < 0.0f ? -sweepDeg : sweepDeg) * degToRad;
        int const  segs = std::max(1, static_cast<int>(len / 2.0f) + 1);
        for(int i = 1; i <= segs; ++i) {
            auto const deg
              = fromDeg + (sweepDeg * static_cast<float>(i) / static_cast<float>(segs));
            push(dialPoint(c, r, deg));
        }
    }

    /// A quadratic Bezier from the current point through `c` to `p`.
    constexpr void quadTo(PointF c,
                          PointF p) {
        auto const from = last();
        int const  segs = flattenCount(from, c, p);
        for(int i = 1; i <= segs; ++i) {
            auto const t = static_cast<float>(i) / static_cast<float>(segs);
            auto const u = 1.0f - t;
            push({(u * u * from.x) + (2.0f * u * t * c.x) + (t * t * p.x),
                  (u * u * from.y) + (2.0f * u * t * c.y) + (t * t * p.y)});
        }
    }

    /// A cubic Bezier from the current point with controls `c1`, `c2` to `p`.
    constexpr void cubicTo(PointF c1,
                           PointF c2,
                           PointF p) {
        auto const from = last();
        int const  segs = std::max(flattenCount(from, c1, c2), flattenCount(c1, c2, p));
        for(int i = 1; i <= segs; ++i) {
            auto const t  = static_cast<float>(i) / static_cast<float>(segs);
            auto const u  = 1.0f - t;
            auto const b0 = u * u * u;
            auto const b1 = 3.0f * u * u * t;
            auto const b2 = 3.0f * u * t * t;
            auto const b3 = t * t * t;
            push({(b0 * from.x) + (b1 * c1.x) + (b2 * c2.x) + (b3 * p.x),
                  (b0 * from.y) + (b1 * c1.y) + (b2 * c2.y) + (b3 * p.y)});
        }
    }

    /// Closing is implicit (every subpath is a closed polygon); this only ends it.
    constexpr void close() {}

    /// A whole circle as a regular polygon of `sides`, its own subpath, wound clockwise.
    constexpr void polygonCircle(PointF c,
                                 float  r,
                                 int    sides) {
        moveTo(dialPoint(c, r, 0.0f));
        for(int i = 1; i < sides; ++i) {
            push(dialPoint(c, r, 360.0f * static_cast<float>(i) / static_cast<float>(sides)));
        }
    }

    [[nodiscard]] constexpr std::span<PointF const> points() const { return {pts_.data(), count_}; }

    [[nodiscard]] constexpr std::span<std::uint16_t const> subpaths() const {
        return {starts_.data(), subpaths_};
    }

    [[nodiscard]] constexpr bool overflowed() const { return overflow_; }

    [[nodiscard]] constexpr std::size_t size() const { return count_; }

private:
    constexpr void push(PointF p) {
        GFX_ASSERT(count_ < Capacity);
        if(count_ < Capacity) {
            pts_[count_++] = p;
        } else {
            overflow_ = true;
        }
    }

    [[nodiscard]] constexpr PointF last() const { return count_ > 0 ? pts_[count_ - 1] : PointF{}; }

    static constexpr int flattenCount(PointF a,
                                      PointF b,
                                      PointF c) {
        auto const dx
          = (b.x - a.x < 0.0f ? a.x - b.x : b.x - a.x) + (c.x - b.x < 0.0f ? b.x - c.x : c.x - b.x);
        auto const dy
          = (b.y - a.y < 0.0f ? a.y - b.y : b.y - a.y) + (c.y - b.y < 0.0f ? b.y - c.y : c.y - b.y);
        auto const len = dx + dy;
        return std::max(2, std::min(64, static_cast<int>(len / 3.0f) + 2));
    }

    std::array<PointF, Capacity>           pts_{};
    std::array<std::uint16_t, maxSubpaths> starts_{};
    std::size_t                            count_{};
    std::size_t                            subpaths_{};
    bool                                   overflow_{};
};

}   // namespace gfx
