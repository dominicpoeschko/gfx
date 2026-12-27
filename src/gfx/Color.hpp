#pragma once

#include "Config.hpp"

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <numbers>

/// gfx: a small, chip-independent 2D drawing library.
///
/// Nothing in `gfx/` depends on a microcontroller SDK, a panel or a bus. It is the pixel
/// format, a drawing surface with primitives, text on top of mcufont, and the contract a
/// display driver has to meet to be fed by it. The same headers compile on the target and
/// on the host, which is what makes the host renderer (`host/`) a faithful check of what
/// the panel will show.
namespace gfx {

/// A 16 bit colour, stored in the byte order an RGB565 panel reads off the wire.
///
/// The obvious representation would be a std::uint16_t, but every SPI/QSPI panel wants
/// the high byte first (big-endian RGB565 on the wire) while the usual MCU is
/// little-endian and the DMA path is byte-wise. Storing the wire format directly means the
/// swap has no place left to live: there is no runtime conversion between a Canvas and
/// the bus, and no way to get the endianness wrong in one path but not the other. The
/// cost is paid once, at compile time, inside these constructors.
struct Rgb565Prepared;

struct Rgb565 {
    std::byte hi{};
    std::byte lo{};

    constexpr Rgb565() = default;

    /// From 8 bit per channel. The truncation is a plain right shift rather than a
    /// rounding one: rounding would make pure white (255,255,255) still white but would
    /// need a clamp, and every caller here starts from values that are already quantised.
    static constexpr Rgb565 fromRgb888(std::uint8_t r,
                                       std::uint8_t g,
                                       std::uint8_t b) {
        auto const v = static_cast<std::uint16_t>(((static_cast<std::uint16_t>(r) & 0xF8U) << 8U)
                                                  | ((static_cast<std::uint16_t>(g) & 0xFCU) << 3U)
                                                  | (static_cast<std::uint16_t>(b) >> 3U));
        return fromRaw(v);
    }

    /// From the 24 bit web colour: `Rgb565::fromHex(0xFF8000)` is orange.
    static constexpr Rgb565 fromHex(std::uint32_t rgb) {
        return fromRgb888(static_cast<std::uint8_t>((rgb >> 16U) & 0xFFU),
                          static_cast<std::uint8_t>((rgb >> 8U) & 0xFFU),
                          static_cast<std::uint8_t>(rgb & 0xFFU));
    }

    /// From the packed 16 bit value as it is usually written down (RRRRRGGG GGGBBBBB).
    static constexpr Rgb565 fromRaw(std::uint16_t v) {
        Rgb565 c{};
        c.hi = static_cast<std::byte>((v >> 8U) & 0xFFU);
        c.lo = static_cast<std::byte>(v & 0xFFU);
        return c;
    }

    /// hue in [0, 360), saturation and value in [0, 1].
    static constexpr Rgb565 fromHsv(float h,
                                    float s,
                                    float v) {
        h = h - (360.0f * static_cast<float>(static_cast<int>(h / 360.0f)));
        if(h < 0.0f) { h += 360.0f; }

        auto const sector = static_cast<int>(h / 60.0f);
        auto const offset = (h / 60.0f) - static_cast<float>(sector);
        auto const c      = v * s;
        auto const x      = c * (1.0f - ((sector & 1) != 0 ? offset : (1.0f - offset)));
        auto const m      = v - c;

        auto const [rf, gf, bf] = [&]() -> std::array<float, 3> {
            switch(sector) {
            case 0:  return {c, x, 0.0f};
            case 1:  return {x, c, 0.0f};
            case 2:  return {0.0f, c, x};
            case 3:  return {0.0f, x, c};
            case 4:  return {x, 0.0f, c};
            default: return {c, 0.0f, x};
            }
        }();

        auto const quantise
          = [](float f) { return static_cast<std::uint8_t>(std::clamp(f, 0.0f, 1.0f) * 255.0f); };
        return fromRgb888(quantise(rf + m), quantise(gf + m), quantise(bf + m));
    }

    /// The packed value as it is usually written down (RRRRRGGG GGGBBBBB).
    [[nodiscard]] constexpr std::uint16_t toRaw() const {
        return static_cast<std::uint16_t>((static_cast<std::uint16_t>(hi) << 8U)
                                          | static_cast<std::uint16_t>(lo));
    }

    [[nodiscard]] constexpr std::uint8_t r5() const {
        return static_cast<std::uint8_t>((toRaw() >> 11U) & 0x1FU);
    }

    [[nodiscard]] constexpr std::uint8_t g6() const {
        return static_cast<std::uint8_t>((toRaw() >> 5U) & 0x3FU);
    }

    [[nodiscard]] constexpr std::uint8_t b5() const {
        return static_cast<std::uint8_t>(toRaw() & 0x1FU);
    }

    /// 8 bit per channel, with the low bits replicated so that full scale maps to 255.
    [[nodiscard]] constexpr std::uint8_t r8() const {
        return static_cast<std::uint8_t>((r5() << 3U) | (r5() >> 2U));
    }

    [[nodiscard]] constexpr std::uint8_t g8() const {
        return static_cast<std::uint8_t>((g6() << 2U) | (g6() >> 4U));
    }

    [[nodiscard]] constexpr std::uint8_t b8() const {
        return static_cast<std::uint8_t>((b5() << 3U) | (b5() >> 2U));
    }

    static constexpr Rgb565 fromChannels(std::uint8_t r,
                                         std::uint8_t g,
                                         std::uint8_t b) {
        return fromRaw(static_cast<std::uint16_t>((static_cast<std::uint16_t>(r) << 11U)
                                                  | (static_cast<std::uint16_t>(g) << 5U)
                                                  | static_cast<std::uint16_t>(b)));
    }

    /// Composite `fg` over `bg` at coverage `alpha` (0 = bg, 255 = fg), mixing the
    /// stored (gamma-encoded) channel values directly.
    ///
    /// This is the cheap blend, and it is the wrong one for antialiasing: a half-covered
    /// edge of a bright shape on black comes out at half the *code value*, which is about
    /// a fifth of the *light*, so edges look thin and dark. It is kept for callers that
    /// want a plain crossfade of two colours, where "half way in code space" is what a
    /// designer usually means. Rounding is +half-divisor so alpha 255 reproduces `fg`
    /// exactly and alpha 0 reproduces `bg` exactly.
    static constexpr Rgb565 mix(Rgb565       fg,
                                Rgb565       bg,
                                std::uint8_t alpha) {
        auto const lerp = [alpha](std::uint8_t f, std::uint8_t b) {
            auto const v = static_cast<unsigned>(f) * static_cast<unsigned>(alpha)
                         + static_cast<unsigned>(b) * (255U - static_cast<unsigned>(alpha));
            return static_cast<std::uint8_t>((v + 127U) / 255U);
        };
        return fromChannels(lerp(fg.r5(), bg.r5()), lerp(fg.g6(), bg.g6()), lerp(fg.b5(), bg.b5()));
    }

    /// Composite `fg` over `bg` at coverage `alpha`, in linear light. Defined below,
    /// after the transfer tables it needs.
    static constexpr Rgb565 blend(Rgb565       fg,
                                  Rgb565       bg,
                                  std::uint8_t alpha);

    /// A primitive's colour, linearised once: what blend() needs of the foreground for
    /// every pixel it touches, three lookups and three unpackings otherwise repeated per
    /// edge pixel. prepare() once per primitive, blend(Prepared, ...) per pixel; the
    /// result is the same as blend(colour, ...).
    using Prepared = Rgb565Prepared;   // defined right after this struct

    static constexpr Prepared prepare(Rgb565 c);

    static constexpr Rgb565 blend(Prepared const& fg,
                                  Rgb565          bg,
                                  std::uint8_t    alpha);

    static constexpr Rgb565 overBlackComposite(Prepared const& fg,
                                               std::uint8_t    alpha);

    /// Every pixel type converts from Rgb565: it is what fonts and images carry.
    static constexpr Rgb565 fromRgb565(Rgb565 c) { return c; }

    /// Perceived brightness, 0..255, from the usual Rec. 601 weights.
    [[nodiscard]] constexpr std::uint8_t luma() const {
        return static_cast<std::uint8_t>(((77U * r8()) + (151U * g8()) + (28U * b8())) >> 8U);
    }

    friend constexpr bool operator==(Rgb565 const&,
                                     Rgb565 const&) = default;
};

/// Rgb565::Prepared: the colour, its three linear channels, and - at run time - the
/// colour's table of composites over black by coverage (Color.hpp, prepare()).
namespace Linear { struct OverBlackTable; }

struct Rgb565Prepared {
    Rgb565                  colour;
    unsigned                r;
    unsigned                g;
    unsigned                b;
    Linear::OverBlackTable* overBlack;   ///< the colour's slot, or null (constant evaluation)
};

static_assert(sizeof(Rgb565) == 2,
              "Rgb565 is DMA'd straight to the panel - it must be exactly the two "
              "wire bytes with no padding");

/// A one-bit pixel, for monochrome OLEDs and LCDs.
///
/// `on` is the lit state whatever the panel's polarity (a controller's inverse-display
/// command is the driver's business). Blending has no middle: the composite of two
/// states at coverage `alpha` is whichever side of one half `alpha` falls -- or, in a
/// canvas whose traits ask for it, ordered dithering, which turns an antialiased edge
/// or a grey fill into a pattern the eye averages (Painter::compositeAt).
struct Mono {
    bool on{};

    constexpr Mono() = default;

    constexpr explicit Mono(bool litArg) : on{litArg} {}

    /// A colour is lit if it is brighter than mid grey. Implicit, so that a page written
    /// against the Rgb565 palette draws unchanged on a one-bit canvas: `Colors::white`
    /// is on, `Colors::black` off, and a dark grey ground disappears -- which is the
    /// right reading of "draw this on an OLED".
    constexpr Mono(Rgb565 c) : on{c.luma() >= 128} {}

    static constexpr Mono lit() { return Mono{true}; }

    static constexpr Mono unlit() { return Mono{false}; }

    static constexpr Mono blend(Mono         fg,
                                Mono         bg,
                                std::uint8_t alpha) {
        return alpha >= 128 ? fg : bg;
    }

    static constexpr Mono fromRgb565(Rgb565 c) { return Mono{c}; }

    friend constexpr bool operator==(Mono const&,
                                     Mono const&) = default;
};

/// A coverage pixel: eight bits of "how much of this pixel is ink", no colour. The pixel
/// type of an AlphaCanvas, which is how a shape or a string is rendered into an AlphaMask
/// -- at compile time, for an icon or a label kept in flash -- and later composited in any
/// colour with drawAlphaMask(). Coverage is linear by nature, so blending is a plain lerp
/// whatever the canvas traits say about gamma; a colour converts by its brightness, so
/// drawing `Colors::white` on one paints full coverage and `Colors::black` erases.
struct Alpha {
    std::uint8_t a{};

    constexpr Alpha() = default;

    constexpr explicit Alpha(std::uint8_t coverage) : a{coverage} {}

    constexpr Alpha(Rgb565 c) : a{c.luma()} {}

    static constexpr Alpha solid() { return Alpha{std::uint8_t{255}}; }

    static constexpr Alpha clear() { return Alpha{std::uint8_t{0}}; }

    static constexpr Alpha blend(Alpha        fg,
                                 Alpha        bg,
                                 std::uint8_t alpha) {
        auto const v
          = (static_cast<unsigned>(fg.a) * alpha) + (static_cast<unsigned>(bg.a) * (255U - alpha));
        return Alpha{static_cast<std::uint8_t>((v + 127U) / 255U)};
    }

    static constexpr Alpha fromRgb565(Rgb565 c) { return Alpha{c}; }

    friend constexpr bool operator==(Alpha const&,
                                     Alpha const&) = default;
};

/// What a canvas pixel type provides: compositing and conversion from Rgb565.
template<typename P>
concept Pixel = requires(P a, P b, std::uint8_t alpha, Rgb565 c) {
    { P::blend(a, b, alpha) } -> std::same_as<P>;
    { P::fromRgb565(c) } -> std::same_as<P>;
    { a == b } -> std::convertible_to<bool>;
};

namespace Colors {
    inline constexpr auto black   = Rgb565::fromRgb888(0x00, 0x00, 0x00);
    inline constexpr auto white   = Rgb565::fromRgb888(0xFF, 0xFF, 0xFF);
    inline constexpr auto red     = Rgb565::fromRgb888(0xFF, 0x00, 0x00);
    inline constexpr auto green   = Rgb565::fromRgb888(0x00, 0xFF, 0x00);
    inline constexpr auto blue    = Rgb565::fromRgb888(0x00, 0x00, 0xFF);
    inline constexpr auto cyan    = Rgb565::fromRgb888(0x00, 0xFF, 0xFF);
    inline constexpr auto magenta = Rgb565::fromRgb888(0xFF, 0x00, 0xFF);
    inline constexpr auto yellow  = Rgb565::fromRgb888(0xFF, 0xFF, 0x00);
    inline constexpr auto orange  = Rgb565::fromRgb888(0xFF, 0x80, 0x00);
    inline constexpr auto grey    = Rgb565::fromRgb888(0x80, 0x80, 0x80);
}   // namespace Colors

/// The sRGB transfer function as lookup tables, so that blending can happen in linear
/// light without a pow() per pixel.
///
/// Why bother: a panel's code values are gamma-encoded, roughly light = code^2.2, and
/// antialiasing coverage is a fraction of *light*. Mixing code values makes every
/// partially covered pixel of a bright shape on a dark ground too dark, which is why
/// non-gamma-aware text looks spindly and antialiased edges look like they have a dark
/// halo. Converting both sides to linear, mixing there and converting back fixes it, and
/// with 5 and 6 bit channels the tables are tiny: 96 entries in, 2 x 1024 entries out.
///
/// The linear scale is 10 bit. That is enough resolution to reproduce every 5 and 6 bit
/// code exactly on the way back (the static_asserts below check the round trip), and it
/// keeps the inverse tables at a kilobyte each.
namespace Linear {
    inline constexpr unsigned scale = 1023;

    namespace Detail {
        // constexpr replacements for the <cmath> pieces the tables need. Precision is
        // far beyond what a 10 bit table can show; they only ever run at compile time.
        constexpr double ln(double x) {
            int k = 0;
            while(x < 0.5) {
                x *= 2.0;
                --k;
            }
            while(x > 1.0) {
                x *= 0.5;
                ++k;
            }
            // ln(x) = 2 atanh(z), z = (x - 1) / (x + 1); |z| <= 1/3 after the reduction.
            double const z   = (x - 1.0) / (x + 1.0);
            double const zz  = z * z;
            double       sum = 0.0;
            double       pw  = z;
            for(int n = 1; n < 40; n += 2) {
                sum += pw / static_cast<double>(n);
                pw *= zz;
            }
            return (2.0 * sum) + (static_cast<double>(k) * std::numbers::ln2);
        }

        constexpr double exp(double t) {
            int const    n    = static_cast<int>(t / std::numbers::ln2) + (t < 0.0 ? -1 : 0);
            double const r    = t - (static_cast<double>(n) * std::numbers::ln2);
            double       sum  = 1.0;
            double       term = 1.0;
            for(int i = 1; i < 30; ++i) {
                term *= r / static_cast<double>(i);
                sum += term;
            }
            double scaleHere = 1.0;
            for(int i = 0; i < (n < 0 ? -n : n); ++i) { scaleHere *= 2.0; }
            return n < 0 ? sum / scaleHere : sum * scaleHere;
        }

        constexpr double pow(double x,
                             double y) {
            return x <= 0.0 ? 0.0 : exp(y * ln(x));
        }

        constexpr double toLinear(double c) {
            return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
        }

        constexpr double fromLinear(double l) {
            return l <= 0.0031308 ? l * 12.92 : (1.055 * pow(l, 1.0 / 2.4)) - 0.055;
        }

        constexpr unsigned roundTo(double   v,
                                   unsigned max) {
            auto const r = roundNonNegative<unsigned>(v * static_cast<double>(max));
            return r > max ? max : r;
        }

        template<unsigned Bits>
        constexpr auto makeToLinear() {
            std::array<std::uint16_t, (1U << Bits)> t{};
            for(unsigned i = 0; i < t.size(); ++i) {
                double const code = static_cast<double>(i) / static_cast<double>(t.size() - 1);
                t[i]              = static_cast<std::uint16_t>(roundTo(toLinear(code), scale));
            }
            return t;
        }

        template<unsigned Bits>
        constexpr auto makeFromLinear() {
            std::array<std::uint8_t, scale + 1> t{};
            for(unsigned i = 0; i <= scale; ++i) {
                double const l = static_cast<double>(i) / static_cast<double>(scale);
                t[i] = static_cast<std::uint8_t>(roundTo(fromLinear(l), (1U << Bits) - 1));
            }
            return t;
        }

        template<unsigned Bits>
        constexpr bool roundTrips(auto const& to,
                                  auto const& from) {
            for(unsigned i = 0; i < (1U << Bits); ++i) {
                if(from[to[i]] != i) { return false; }
            }
            return true;
        }
    }   // namespace Detail

    inline constexpr auto from5 = Detail::makeToLinear<5>();
    inline constexpr auto from6 = Detail::makeToLinear<6>();
    inline constexpr auto to5   = Detail::makeFromLinear<5>();
    inline constexpr auto to6   = Detail::makeFromLinear<6>();

    static_assert(Detail::roundTrips<5>(from5,
                                        to5),
                  "every 5 bit code must survive a trip through linear light unchanged");
    static_assert(Detail::roundTrips<6>(from6,
                                        to6),
                  "every 6 bit code must survive a trip through linear light unchanged");

    /// Mix two 10 bit linear values at coverage `alpha` (0 = b, 255 = a).
    /// lerp() with b = 0 and the same rounding: what blending over black reduces to.
    constexpr unsigned scaleBy(unsigned     a,
                               std::uint8_t alpha) {
        return ((a * alpha) + 127U) / 255U;
    }

    constexpr unsigned lerp(unsigned     a,
                            unsigned     b,
                            std::uint8_t alpha) {
        return ((a * alpha) + (b * (255U - alpha)) + 127U) / 255U;
    }
}   // namespace Linear

#ifdef GFX_CODE_IN_RAM
namespace Linear {
    // RAM copies for the per-pixel path (Config.hpp, GFX_CODE_IN_RAM); the constexpr
    // tables above stay the truth for constant evaluation. Volatile, and in their own
    // data section: a plain copy is never written, so a whole-program optimiser folded
    // every read back into the flash constants (measured: the copies landed in .text).
    namespace Detail {
        template<std::size_t N>
        struct Table16 {
            std::uint16_t v[N];
        };

        template<std::size_t N>
        struct Table8 {
            std::uint8_t v[N];
        };

        template<std::size_t N>
        constexpr Table16<N> table16(std::array<std::uint16_t,
                                                N> const& a) {
            Table16<N> t{};
            for(std::size_t i = 0; i < N; ++i) { t.v[i] = a[i]; }
            return t;
        }

        template<std::size_t N>
        constexpr Table8<N> table8(std::array<std::uint8_t,
                                              N> const& a) {
            Table8<N> t{};
            for(std::size_t i = 0; i < N; ++i) { t.v[i] = a[i]; }
            return t;
        }
    }   // namespace Detail

    [[gnu::section(".data.gfx")]] inline auto volatile from5Ram = Detail::table16(from5);
    [[gnu::section(".data.gfx")]] inline auto volatile from6Ram = Detail::table16(from6);
    [[gnu::section(".data.gfx")]] inline auto volatile to5Ram   = Detail::table8(to5);
    [[gnu::section(".data.gfx")]] inline auto volatile to6Ram   = Detail::table8(to6);
}   // namespace Linear
#endif

namespace Linear {
    /// Composites over black, by coverage, per foreground colour. Black is the ground of
    /// nearly everything these pages draw, and over it a composite is a function of the
    /// colour and the coverage alone: a table of 256 pixels per colour turns three
    /// lookups and three multiplies per edge pixel into one load. The entries are filled
    /// one at a time on first use (`have` says which), so a colour that covers two pixels
    /// costs two composites and a colour that covers a dial costs one per coverage
    /// level; the store is small and direct-mapped, and taking a slot for another colour
    /// is a key write and a bitmap clear, not a rebuild. (Building all 256 entries on a
    /// miss cost 6,000 cycles, and the run-length pictures' antialiased edges pass
    /// through dozens of colours a row.) The entries are exactly what blend() computes,
    /// so the pixels are the same. Not for constant evaluation.
    /// A slot can be taken for another colour while an earlier Prepared still points at
    /// it (an emoji run prepares its own colour in the middle of a text call), so a user
    /// checks `key` against its colour before reading, and falls back to the arithmetic
    /// when they differ.
    struct OverBlackTable {
        std::uint16_t                key{0xFFFFU};   ///< the colour's raw value
        std::array<std::uint32_t, 8> have{};         ///< one bit per filled entry
        std::array<Rgb565, 256>      lut{};
    };

    inline constexpr std::size_t overBlackTablesValue = 16;
    inline OverBlackTable        overBlackTables[overBlackTablesValue]{};

    constexpr std::uint16_t rawOf(Rgb565 c) {
        return static_cast<std::uint16_t>((static_cast<unsigned>(c.hi) << 8U)
                                          | static_cast<unsigned>(c.lo));
    }

    inline OverBlackTable* overBlackTableFor(Rgb565 c) {
        auto const raw = rawOf(c);
        auto& t = overBlackTables[(raw ^ (raw >> 4) ^ (raw >> 9)) & (overBlackTablesValue - 1)];
        if(t.key != raw) {
            t.have = {};
            t.key  = raw;
        }
        return &t;
    }
}   // namespace Linear

GFX_RAM constexpr Rgb565Prepared Rgb565::prepare(Rgb565 c) {
    auto const r = Linear::from5[c.r5()];
    auto const g = Linear::from6[c.g6()];
    auto const b = Linear::from5[c.b5()];
    if consteval {
        return Rgb565Prepared{c, r, g, b, nullptr};
    } else {
        return Rgb565Prepared{c, r, g, b, Linear::overBlackTableFor(c)};
    }
}

namespace Linear {
    /// The blend's arithmetic, once: `fg` (linearised) over `bg` at `alpha`, through
    /// whichever table set the caller hands in (the constexpr tables, or their RAM
    /// copies at run time on the target). Over black each channel is one scale and
    /// one lookup; otherwise a lookup of the ground, a lerp and a lookup back.
    template<typename F5,
             typename F6,
             typename T5,
             typename T6>
    [[gnu::always_inline]] constexpr Rgb565 mixChannels(Rgb565Prepared const& fg,
                                                        Rgb565                bg,
                                                        std::uint8_t          alpha,
                                                        bool                  overBlack,
                                                        F5 const&             from5Arg,
                                                        F6 const&             from6Arg,
                                                        T5 const&             to5Arg,
                                                        T6 const&             to6Arg) {
        if(overBlack) {
            return Rgb565::fromChannels(to5Arg[scaleBy(fg.r, alpha)],
                                        to6Arg[scaleBy(fg.g, alpha)],
                                        to5Arg[scaleBy(fg.b, alpha)]);
        }
        return Rgb565::fromChannels(to5Arg[lerp(fg.r, from5Arg[bg.r5()], alpha)],
                                    to6Arg[lerp(fg.g, from6Arg[bg.g6()], alpha)],
                                    to5Arg[lerp(fg.b, from5Arg[bg.b5()], alpha)]);
    }

    /// mixChannels() on the tables for this evaluation: the RAM copies on the target at
    /// run time, the constexpr ones otherwise.
    [[gnu::always_inline]] GFX_RAM constexpr Rgb565 mix(Rgb565Prepared const& fg,
                                                        Rgb565                bg,
                                                        std::uint8_t          alpha,
                                                        bool                  overBlack) {
#ifdef GFX_CODE_IN_RAM
        if !consteval {
            return mixChannels(fg,
                               bg,
                               alpha,
                               overBlack,
                               from5Ram.v,
                               from6Ram.v,
                               to5Ram.v,
                               to6Ram.v);
        }
#endif
        return mixChannels(fg, bg, alpha, overBlack, from5, from6, to5, to6);
    }
}   // namespace Linear

/// A prepared colour over black at `alpha`: the arithmetic behind the table.
[[gnu::always_inline]] GFX_RAM constexpr Rgb565 Rgb565::overBlackComposite(Prepared const& fg,
                                                                           std::uint8_t    alpha) {
    return Linear::mix(fg, Rgb565{}, alpha, true);
}

[[gnu::always_inline]] GFX_RAM constexpr Rgb565 Rgb565::blend(Prepared const& fg,
                                                              Rgb565          bg,
                                                              std::uint8_t    alpha) {
    if(alpha == 255) { return fg.colour; }
    if(alpha == 0) { return bg; }
    // Over itself the result is itself (the tables round-trip, asserted above), and over
    // black each channel is one lookup, one multiply and one lookup: the ground of every
    // page here, and half of what an edge pixel used to cost.
    if(bg == fg.colour) { return fg.colour; }
    bool const overBlack = bg == Rgb565{};
    if(overBlack && fg.overBlack != nullptr && fg.overBlack->key == Linear::rawOf(fg.colour)) {
        auto&      t   = *fg.overBlack;
        auto const w   = static_cast<std::size_t>(alpha >> 5U);
        auto const bit = 1U << (alpha & 31U);
        if((t.have[w] & bit) != 0) { return t.lut[alpha]; }
        auto const v = overBlackComposite(fg, alpha);
        t.lut[alpha] = v;
        t.have[w] |= bit;
        return v;
    }
    return Linear::mix(fg, bg, alpha, overBlack);
}

/// The unprepared form: the foreground linearised here, without a table slot (this is
/// the odd pixel, not a primitive's run of them).
GFX_RAM constexpr Rgb565 Rgb565::blend(Rgb565       fg,
                                       Rgb565       bg,
                                       std::uint8_t alpha) {
    return blend(
      Prepared{fg, Linear::from5[fg.r5()], Linear::from6[fg.g6()], Linear::from5[fg.b5()], nullptr},
      bg,
      alpha);
}

static_assert(Pixel<Rgb565>);
static_assert(Pixel<Mono>);
static_assert(Pixel<Alpha>);
static_assert(Alpha{Colors::white}.a == 255 && Alpha{Colors::black}.a == 0,
              "white is full coverage and black is none on a coverage canvas");
static_assert(Mono{Colors::white}.on && !Mono{Colors::black}.on && !Mono{Colors::blue}.on,
              "the palette must threshold the way a page expects on a one-bit canvas");

}   // namespace gfx
