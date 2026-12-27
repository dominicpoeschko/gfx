#pragma once

#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <type_traits>

namespace gfx {

/// Integer pixel coordinates. x grows to the right, y grows downward.
struct Point {
    int x{};
    int y{};

    friend constexpr bool operator==(Point const&,
                                     Point const&) = default;

    friend constexpr Point operator+(Point a,
                                     Point b) {
        return {a.x + b.x, a.y + b.y};
    }

    friend constexpr Point operator-(Point a,
                                     Point b) {
        return {a.x - b.x, a.y - b.y};
    }
};

/// A point with sub-pixel precision, for the antialiased primitives. Pixel (x, y) is the
/// unit square centred on (x, y): a shape edge passing through integer coordinates
/// covers that pixel by exactly one half. A Point converts implicitly: the geometric
/// primitives take a PointF, and a page's constants are ints.
struct PointF {
    float x{};
    float y{};

    constexpr PointF() = default;

    constexpr PointF(float px,
                     float py)
      : x{px}
      , y{py} {}

    /// From integers, or an integer and a float: `{cx, cy}` with `int` variables picks
    /// this exact match instead of the float constructor's narrowing conversion, which
    /// was an error a newcomer could not decode (2026-09-05). A pair of floats still
    /// takes the constructor above.
    template<typename X,
             typename Y>
        requires(std::is_arithmetic_v<X> && std::is_arithmetic_v<Y>
                 && (std::integral<X> || std::integral<Y>))
    constexpr PointF(X px,
                     Y py)
      : x{static_cast<float>(px)}
      , y{static_cast<float>(py)} {}

    constexpr PointF(Point p)
      : x{static_cast<float>(p.x)}
      , y{static_cast<float>(p.y)} {}

    friend constexpr PointF operator+(PointF a,
                                      PointF b) {
        return {a.x + b.x, a.y + b.y};
    }

    friend constexpr PointF operator-(PointF a,
                                      PointF b) {
        return {a.x - b.x, a.y - b.y};
    }

    friend constexpr PointF operator*(PointF a,
                                      float  k) {
        return {a.x * k, a.y * k};
    }

    /// The nearest pixel.
    [[nodiscard]] constexpr Point rounded() const {
        return {static_cast<int>(x + (x < 0.0f ? -0.5f : 0.5f)),
                static_cast<int>(y + (y < 0.0f ? -0.5f : 0.5f))};
    }
};

/// An axis-aligned rectangle: origin plus size, in pixels. `w` and `h` may be zero, in
/// which case the rectangle is empty and every primitive given it draws nothing.
struct Rect {
    int x{};
    int y{};
    int w{};
    int h{};

    [[nodiscard]] constexpr bool empty() const { return w <= 0 || h <= 0; }

    [[nodiscard]] constexpr std::size_t pixelCount() const {
        return empty() ? std::size_t{0} : static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    }

    [[nodiscard]] constexpr int right() const { return x + w; }   ///< one past the last column

    [[nodiscard]] constexpr int bottom() const { return y + h; }   ///< one past the last row

    [[nodiscard]] constexpr bool contains(Point p) const {
        return p.x >= x && p.y >= y && p.x < right() && p.y < bottom();
    }

    /// The centre pixel (rounded down for an even side).
    [[nodiscard]] constexpr Point centre() const { return {x + (w / 2), y + (h / 2)}; }

    /// This rectangle intersected with `o`; empty if they do not overlap.
    [[nodiscard]] constexpr Rect intersect(Rect const& o) const {
        auto const x0 = x > o.x ? x : o.x;
        auto const y0 = y > o.y ? y : o.y;
        auto const x1 = right() < o.right() ? right() : o.right();
        auto const y1 = bottom() < o.bottom() ? bottom() : o.bottom();
        return x1 > x0 && y1 > y0 ? Rect{x0, y0, x1 - x0, y1 - y0} : Rect{x0, y0, 0, 0};
    }

    /// The rectangle `d` pixels smaller on every side (negative grows it).
    [[nodiscard]] constexpr Rect inset(int d) const {
        return {x + d, y + d, w - (2 * d), h - (2 * d)};
    }

    [[nodiscard]] constexpr Rect translated(int dx,
                                            int dy) const {
        return {x + dx, y + dy, w, h};
    }

    /// Does this rectangle share no pixel with `o`?
    [[nodiscard]] constexpr bool disjoint(Rect const& o) const { return intersect(o).empty(); }

    /// Is `o` entirely inside this rectangle?
    [[nodiscard]] constexpr bool contains(Rect const& o) const {
        return !o.empty() && o.x >= x && o.y >= y && o.right() <= right() && o.bottom() <= bottom();
    }

    /// Column `i` of `n` equal columns (the last takes the remainder).
    [[nodiscard]] constexpr Rect column(int i,
                                        int n) const {
        auto const cw = w / n;
        return {x + (i * cw), y, i == n - 1 ? w - (i * cw) : cw, h};
    }

    /// Row `i` of `n` equal rows.
    [[nodiscard]] constexpr Rect row(int i,
                                     int n) const {
        auto const rh = h / n;
        return {x, y + (i * rh), w, i == n - 1 ? h - (i * rh) : rh};
    }

    /// The `hTop` rows at the top, and what is left below them.
    [[nodiscard]] constexpr Rect top(int hTop) const { return {x, y, w, hTop}; }

    [[nodiscard]] constexpr Rect below(int hTop) const { return {x, y + hTop, w, h - hTop}; }

    friend constexpr bool operator==(Rect const&,
                                     Rect const&) = default;
};

/// A disc: the round glass of a round panel, as a compile-time check that a layout stays
/// on it. `contains(rect)` is true when all four corners are inside the circle.
///     static_assert(Dash::Glass.contains(TileBox), "the tile's corners are off the glass");
struct Disc {
    float cx{};
    float cy{};
    float r{};

    [[nodiscard]] constexpr bool contains(PointF p) const {
        auto const dx = p.x - cx;
        auto const dy = p.y - cy;
        return (dx * dx) + (dy * dy) <= r * r;
    }

    [[nodiscard]] constexpr bool contains(Rect const& b) const {
        return contains(PointF{static_cast<float>(b.x), static_cast<float>(b.y)})
            && contains(PointF{static_cast<float>(b.right() - 1), static_cast<float>(b.y)})
            && contains(PointF{static_cast<float>(b.x), static_cast<float>(b.bottom() - 1)})
            && contains(
                 PointF{static_cast<float>(b.right() - 1), static_cast<float>(b.bottom() - 1)});
    }
};

/// Integer square root, rounding down. std::sqrt would work, but this keeps the primitives
/// that use it usable in a constant expression and off the FPU, and pages that fill their
/// own round shapes need the same row extents the circle primitives compute.
constexpr int isqrt(int v) {
    if(v <= 0) { return 0; }
    int x = v;
    int y = (x + 1) / 2;
    while(y < x) {
        x = y;
        y = (x + (v / x)) / 2;
    }
    return x;
}

inline constexpr float pi       = std::numbers::pi_v<float>;
inline constexpr float degToRad = 0.0174532925199f;
inline constexpr float radToDeg = 57.2957795131f;

/// The <cmath> pieces the primitives need, usable in a constant expression.
///
/// libc++ does not make sqrt, sin, cos, floor or ceil constexpr at this standard level,
/// and they are what stood between the antialiased primitives and compile-time
/// rendering. Each function is the library call at run time -- `if consteval` picks the
/// software version only inside a constant evaluation, so the target's code is exactly
/// what it was -- and a short series or iteration at compile time, where precision far
/// beyond a pixel's coverage is cheap and speed is not the point.
namespace cx {
    [[nodiscard]] constexpr float sqrt(float v) {
        if consteval {
            if(v <= 0.0f) { return 0.0f; }
            double const x = static_cast<double>(v);
            // Newton's iteration from a crude power-of-two guess.
            double g = 1.0;
            while(g * g < x) { g *= 2.0; }
            while(g * g > 4.0 * x) { g *= 0.5; }
            double r = g;
            for(int i = 0; i < 40; ++i) { r = 0.5 * (r + (x / r)); }
            return static_cast<float>(r);
        } else {
            return std::sqrt(v);
        }
    }

    [[nodiscard]] constexpr float floor(float v) {
        if consteval {
            auto const t = static_cast<float>(static_cast<long long>(v));
            return t > v ? t - 1.0f : t;
        } else {
            return std::floor(v);
        }
    }

    [[nodiscard]] constexpr float ceil(float v) {
        if consteval {
            auto const t = static_cast<float>(static_cast<long long>(v));
            return t < v ? t + 1.0f : t;
        } else {
            return std::ceil(v);
        }
    }

    namespace Detail {
        /// sin(x) for |x| <= pi/4 by its Taylor series in double.
        constexpr double sinSmall(double x) {
            double const x2   = x * x;
            double       term = x;
            double       sum  = x;
            for(int n = 1; n < 12; ++n) {
                term *= -x2 / static_cast<double>((2 * n) * ((2 * n) + 1));
                sum += term;
            }
            return sum;
        }

        constexpr double cosSmall(double x) {
            double const x2   = x * x;
            double       term = 1.0;
            double       sum  = 1.0;
            for(int n = 1; n < 12; ++n) {
                term *= -x2 / static_cast<double>(((2 * n) - 1) * (2 * n));
                sum += term;
            }
            return sum;
        }

        /// Reduce to a quadrant: returns sin(x) via the octant it falls in.
        constexpr double sinReduced(double x) {
            constexpr double halfPi = 1.5707963267948966;
            constexpr double twoPi  = 6.283185307179586;
            // Bring into [0, 2 pi).
            auto const k = static_cast<long long>(x / twoPi) - (x < 0.0 ? 1 : 0);
            x -= static_cast<double>(k) * twoPi;
            // Quadrant q in 0..3, remainder r in [0, pi/2).
            auto const q = static_cast<int>(x / halfPi);
            auto const r = x - (static_cast<double>(q) * halfPi);
            // sin on [0, pi/2): use sin for the lower half, cos of the complement above.
            auto const s = r <= (halfPi * 0.5) ? sinSmall(r) : cosSmall(halfPi - r);
            switch(q & 3) {
            case 0:  return s;
            case 1:  return r <= (halfPi * 0.5) ? cosSmall(r) : sinSmall(halfPi - r);
            case 2:  return -s;
            default: return -(r <= (halfPi * 0.5) ? cosSmall(r) : sinSmall(halfPi - r));
            }
        }
    }   // namespace Detail

    [[nodiscard]] constexpr float sin(float v) {
        if consteval {
            return static_cast<float>(Detail::sinReduced(static_cast<double>(v)));
        } else {
            return std::sin(v);
        }
    }

    [[nodiscard]] constexpr float cos(float v) {
        if consteval {
            return static_cast<float>(
              Detail::sinReduced(static_cast<double>(v) + 1.5707963267948966));
        } else {
            return std::cos(v);
        }
    }

    namespace Detail {
        /// atan(z) for 0 <= z <= 1: a minimax polynomial, within 1e-5 rad (0.0006 degrees)
        /// over the range, which is a hundredth of a pixel on any ring this library draws.
        constexpr float atanUnit(float z) {
            auto const z2 = z * z;
            return z
                 * (0.99997726f
                    + (z2
                       * (-0.33262347f
                          + (z2
                             * (0.19354346f
                                + (z2
                                   * (-0.11643287f
                                      + (z2 * (0.05265332f + (z2 * -0.01172120f))))))))));
        }
    }   // namespace Detail

    /// atan2(y, x) in radians, in (-pi, pi], the <cmath> convention. The same code at
    /// compile time and at run time, and not <cmath>'s: on the RP2350 with llvm-libc
    /// (2026-09-06) atan2f returned the angle of the point opposite for x > 0 and
    /// |y| > |x|, so a press on the temperature ring in those two octants set the value
    /// for the other side of the dial. The polynomial is a few multiplies and needs no
    /// libm at all.
    [[nodiscard]] constexpr float atan2(float y,
                                        float x) {
        constexpr float halfPi = 1.5707963267948966f;
        auto const      ay     = y < 0.0f ? -y : y;
        auto const      ax     = x < 0.0f ? -x : x;
        if(ax == 0.0f && ay == 0.0f) { return 0.0f; }
        // The angle in the first quadrant, from the smaller ratio.
        auto const a = ax >= ay ? Detail::atanUnit(ay / ax) : halfPi - Detail::atanUnit(ax / ay);
        auto const r = x >= 0.0f ? a : pi - a;
        return y >= 0.0f ? r : -r;
    }
}   // namespace cx

/// Dial angles, used by every radial primitive: 0 is twelve o'clock and angles increase
/// clockwise, because that is how anyone reading a gauge thinks about it. A classic
/// 270-degree instrument starts at 225 and sweeps 270.
///
/// The unit vector for a dial angle, in screen coordinates (y down): 0 degrees points up,
/// 90 points right.
constexpr PointF dialDirection(float deg) {
    auto const rad = deg * degToRad;
    return {cx::sin(rad), -cx::cos(rad)};
}

/// The point at `radius` along dial angle `deg` from `centre`.
constexpr PointF dialPoint(PointF centre,
                           float  radius,
                           float  deg) {
    auto const d = dialDirection(deg);
    return {centre.x + (radius * d.x), centre.y + (radius * d.y)};
}

/// The dial angle of `p` seen from `centre`, in [0, 360): the inverse of dialPoint. The
/// centre itself is 0.
constexpr float dialAngle(PointF centre,
                          PointF p) {
    auto const dx  = p.x - centre.x;
    auto const dy  = p.y - centre.y;
    auto const deg = cx::atan2(dx, -dy) * radToDeg;
    return deg < 0.0f ? deg + 360.0f : deg;
}

/// The distance between two points.
constexpr float distance(PointF a,
                         PointF b) {
    auto const dx = a.x - b.x;
    auto const dy = a.y - b.y;
    return cx::sqrt((dx * dx) + (dy * dy));
}

/// How far `p` is from the nearest pixel of `r`: 0 on it, the gap beside it, the diagonal
/// past a corner. An empty rectangle is out of reach. What a control's touch resolution
/// measures (Controls.hpp).
constexpr float distance(Rect const& r,
                         Point       p) {
    if(r.empty()) { return 1.0e30f; }
    auto const dx = p.x < r.x ? r.x - p.x : p.x >= r.right() ? p.x - (r.right() - 1) : 0;
    auto const dy = p.y < r.y ? r.y - p.y : p.y >= r.bottom() ? p.y - (r.bottom() - 1) : 0;
    return cx::sqrt(static_cast<float>((dx * dx) + (dy * dy)));
}

}   // namespace gfx
