/// The drawing library's pixel-exact tests. Almost all of them are static_asserts: every
/// primitive is constexpr, so a shape is drawn into a small canvas by the compiler and its
/// pixels are compared there, and a failed test is a failed build rather than a failed
/// run. The few that need a tolerance or the run-time paths (the kerning cache, the
/// missing-glyph counter, the BMP file) are checked in main().
///
///   gfx_tests            exit status 0 when the run-time checks pass; the rest passed
///                        if it linked at all
#include "Fonts.hpp"
#include "gfx/Canvas.hpp"
#include "gfx/Color.hpp"
#include "gfx/Controls.hpp"
#include "gfx/Display.hpp"
#include "gfx/Geometry.hpp"
#include "gfx/Text.hpp"
#include "gfx/host/Bmp.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace {
using namespace gfx;

// ------------------------------------------------------------------- colour and pixels

static_assert(Rgb565::blend(Colors::white,
                            Colors::black,
                            128)
                  .r5()
                == Linear::to5[512],
              "half coverage of white on black is the linear-light half, not the code half");
static_assert(Rgb565::blend(Colors::white,
                            Colors::black,
                            255)
              == Colors::white);
static_assert(Rgb565::blend(Colors::white,
                            Colors::black,
                            0)
              == Colors::black);
static_assert(Rgb565::mix(Colors::white,
                          Colors::black,
                          128)
                  .r5()
                == 16,
              "the code-space crossfade is what it says");
static_assert(Alpha::blend(Alpha::solid(),
                           Alpha::clear(),
                           128)
                .a
              == 128);
static_assert(Mono{Colors::grey}.on
              && !Mono{Rgb565::fromRgb888(0x40,
                                          0x40,
                                          0x40)}
                    .on);

// ----------------------------------------------------------------- the constexpr math

static_assert(cx::sqrt(16.0f) == 4.0f && cx::sqrt(0.0f) == 0.0f);
static_assert(cx::floor(-0.5f) == -1.0f && cx::ceil(-0.5f) == 0.0f && cx::floor(3.0f) == 3.0f);
static_assert(cx::sin(0.0f) == 0.0f && cx::cos(0.0f) == 1.0f);
static_assert(cx::sin(90.0f * degToRad) > 0.99999f && cx::cos(180.0f * degToRad) < -0.99999f);
static_assert(dialDirection(90.0f).x > 0.99999f && dialDirection(0.0f).y < -0.99999f,
              "dial angles: 0 is up, 90 is right");

// --------------------------------------------------------------- exact primitives

constexpr Canvas<8, 8> filled = [] {
    Canvas<8, 8> c{};
    c.clear(Colors::black);
    c.fillRect(-4, -4, 100, 5, Colors::green);   // clipped: row 0 only
    c.fillRect(2, 3, 3, 2, Colors::white);       // columns 2..4, rows 3..4
    c.hLine(0, 7, 8, Colors::red);
    c.vLine(7, 0, 8, Colors::blue);
    c.fillRect(20, 20, 5, 5, Colors::cyan);   // off the canvas: nothing
    c.pixel(-1, 0, Colors::cyan);
    c.pixel(8, 8, Colors::cyan);
    return c;
}();

constexpr int count(auto const& c,
                    Rgb565      colour) {
    int        n{};
    auto const o = c.origin();
    for(int y = o.y; y < o.y + c.height; ++y) {
        for(int x = o.x; x < o.x + c.width; ++x) {
            if(c.at(x, y) == colour) { ++n; }
        }
    }
    return n;
}

static_assert(count(filled,
                    Colors::white)
                  == 6
                && filled.at(2,
                             3)
                     == Colors::white
                && filled.at(4,
                             4)
                     == Colors::white
                && filled.at(5,
                             4)
                     == Colors::black
                && filled.at(2,
                             2)
                     == Colors::black,
              "fillRect covers x..x+w-1, y..y+h-1");
static_assert(count(filled,
                    Colors::red)
                  == 7
                && count(filled,
                         Colors::blue)
                     == 8,
              "hLine and vLine, the blue column drawn last wins the corner");
static_assert(count(filled,
                    Colors::green)
                == 7,
              "a clipped fill draws its visible part");
static_assert(count(filled,
                    Colors::cyan)
                == 0,
              "off-canvas draws are no-ops");

constexpr Canvas<9, 9> ringed = [] {
    Canvas<9, 9> c{};
    c.clear(Colors::black);
    c.circle({4, 4}, 3, Colors::white);
    return c;
}();

static_assert(ringed.at(4,
                        1)
                  == Colors::white
                && ringed.at(4,
                             7)
                     == Colors::white
                && ringed.at(1,
                             4)
                     == Colors::white
                && ringed.at(7,
                             4)
                     == Colors::white
                && ringed.at(4,
                             4)
                     == Colors::black
                && ringed.at(4,
                             0)
                     == Colors::black,
              "the midpoint circle passes through the four axis points and nowhere else on them");
static_assert(count(ringed,
                    Colors::white)
                == 16,
              "a radius-3 midpoint circle is 16 pixels");

/// Pixels that are not `background` outside the box [x0, x1] x [y0, y1].
constexpr int litOutside(auto const& c,
                         Rgb565      background,
                         int         x0,
                         int         y0,
                         int         x1,
                         int         y1) {
    int n{};
    for(int y = 0; y < c.height; ++y) {
        for(int x = 0; x < c.width; ++x) {
            bool const inside = x >= x0 && x <= x1 && y >= y0 && y <= y1;
            if(!inside && c.at(x, y) != background) { ++n; }
        }
    }
    return n;
}

// A sector draws inside its wedge and nowhere else. The coverage is defined on the rays'
// whole lines, so before the wedge clip a thin sector leaked a tail behind its apex and a
// near-zero sweep (a dial at 0 %) a hairline through the whole face.
constexpr Canvas<32, 32> thinWedge = [] {
    Canvas<32, 32> c{};
    c.clear(Colors::black);
    // An integer centre, like a dial's: the tail behind the apex needs pixel centres on
    // the wedge's axis, and with a half-pixel centre there are none.
    c.sector({15.0f, 15.0f}, 2.0f, 14.0f, 90.0f, 3.0f, Colors::white);   // to the right
    return c;
}();
static_assert(litOutside(thinWedge,
                         Colors::black,
                         15,
                         12,
                         31,
                         18)
                == 0,
              "a 3 degree sector pointing right lights nothing left of, above or below its wedge");
static_assert(litOutside(thinWedge,
                         Colors::black,
                         0,
                         0,
                         0,
                         0)
                > 0,
              "and it does draw something");

constexpr Canvas<32, 32> hairline = [] {
    Canvas<32, 32> c{};
    c.clear(Colors::black);
    c.sector({15.5f, 15.5f}, 8.0f, 14.0f, 225.0f, 0.05f, Colors::white);   // lower left
    return c;
}();
static_assert(
  litOutside(hairline,
             Colors::black,
             0,
             16,
             10,
             31)
    == 0,
  "a near-zero sweep at 225 degrees draws nothing outside its own corner, in particular "
  "no hairline through the centre to the 45 degree side");

constexpr Canvas<9, 9> lined = [] {
    Canvas<9, 9> c{};
    c.clear(Colors::black);
    c.line(0, 0, 8, 8, Colors::red);
    c.dashedLine(0, 8, 8, 8, 2, 1, Colors::blue);
    return c;
}();
static_assert(count(lined,
                    Colors::red)
                  == 9
                && lined.at(4,
                            4)
                     == Colors::red,
              "the diagonal");
static_assert(lined.at(0,
                       8)
                  == Colors::blue
                && lined.at(1,
                            8)
                     == Colors::blue
                && lined.at(2,
                            8)
                     == Colors::black
                && lined.at(3,
                            8)
                     == Colors::blue,
              "dashedLine: two on, one off");

// ------------------------------------------------------------------- clipping

constexpr bool clipping = [] {
    Canvas<8, 8> c{};
    c.clear(Colors::black);
    {
        auto const g = c.clipped(Rect{2, 2, 4, 4});
        c.fillRect(0, 0, 8, 8, Colors::white);
        {
            auto const inner = c.clipped(Rect{4, 4, 10, 10});   // intersects to 4..5
            c.clear(Colors::red);
        }
        if(c.left() != 2 || c.right() != 6 || !c.isClipped()) { return false; }
    }
    if(c.isClipped() || c.left() != 0 || c.right() != 8) { return false; }
    return c.at(1, 1) == Colors::black && c.at(2, 2) == Colors::white && c.at(3, 3) == Colors::white
        && c.at(4, 4) == Colors::red && c.at(5, 5) == Colors::red && c.at(6, 6) == Colors::black;
}();
static_assert(clipping,
              "a clip confines every primitive, nests by intersection, and the guard restores it");

constexpr bool clipMovesWithOrigin = [] {
    Canvas<8, 4> strip{};
    strip.origin(0, 4);
    strip.clear(Colors::black);
    strip.clip(Rect{3, 2, 2, 4});   // screen rows 2..5: this strip sees rows 4 and 5
    strip.fillRect(0, 0, 8, 8, Colors::white);
    return strip.at(3, 4) == Colors::white && strip.at(4, 5) == Colors::white
        && strip.at(3, 6) == Colors::black && strip.at(2, 4) == Colors::black
        && count(strip, Colors::white) == 4;
}();
static_assert(clipMovesWithOrigin,
              "a clip is in screen coordinates: a strip draws its share of it");

// ------------------------------------------------------------ antialiased shapes

/// The same drawing into one canvas and into strips of `StripH` rows must agree pixel for
/// pixel: the property StripRenderer depends on, here for the antialiased primitives.
template<int StripH>
constexpr bool stripIndependent(auto draw) {
    Canvas<24, 24> whole{};
    draw(whole);
    Canvas<24, StripH> strip{};
    for(int y0 = 0; y0 < 24; y0 += StripH) {
        strip.origin(0, y0);
        draw(strip);
        for(int y = 0; y < StripH && y0 + y < 24; ++y) {
            for(int x = 0; x < 24; ++x) {
                if(strip.at(x, y0 + y) != whole.at(x, y0 + y)) { return false; }
            }
        }
    }
    return true;
}

// A run-length image: a 4 x 3 picture - an opaque red row, a row with a transparent hole
// and a half-covered white pixel, and a row that is all transparent. Opaque runs land as
// spans, transparent ones leave the ground, coverage composites in linear light, and a
// layer's offset places it inside the base. Strip independence is checked below with the
// other primitives.
constexpr RleImage<6, 3> rlePicture{
  4,
  3,
  {0, 1, 5, 6},
  {{{4, 255, 0xF8, 0x00},   // row 0: four red
    {1, 255, 0xF8, 0x00},   // row 1: red, hole, half white, red
    {1, 0, 0, 0},
    {1, 128, 0xFF, 0xFF},
    {1, 255, 0xF8, 0x00},
    {4, 0, 0, 0}}}  // row 2: nothing
};
static_assert(rlePicture.view().complete());

constexpr Canvas<8, 6> rleDrawn = [] {
    Canvas<8, 6> c{};
    c.clear(Colors::black);
    c.drawRle(1, 1, rlePicture.view());
    c.drawRle(0,
              0,
              RleLayer{4, 4, rlePicture.view()});   // a layer: the picture again at (4, 4), clipped
    return c;
}();
static_assert(count(rleDrawn,
                    Colors::red)
                == (4 + 2) * 2,
              "opaque runs: row 0 and the two of row 1, in the base and in the layer");
static_assert(rleDrawn.at(2,
                          2)
                == Colors::black,
              "a transparent run leaves the ground");
static_assert(rleDrawn.at(1,
                          3)
                  == Colors::black
                && rleDrawn.at(4,
                               3)
                     == Colors::black,
              "an all-transparent row draws nothing");
static_assert(rleDrawn.at(3,
                          2)
                == Rgb565::blend(Colors::white,
                                 Colors::black,
                                 128),
              "coverage composites like a mask pixel does");
static_assert(rleDrawn.at(4,
                          4)
                  == Colors::red
                && rleDrawn.at(7,
                               4)
                     == Colors::red
                && rleDrawn.at(4,
                               5)
                     == Colors::red
                && rleDrawn.at(5,
                               5)
                     == Colors::black,
              "the layer's offset is added to the base's");

constexpr auto shapes = [](auto& c) {
    c.clear(Colors::black);
    c.sector({11.5f, 11.5f}, 4.0f, 10.0f, 30.0f, 200.0f, Colors::yellow);
    c.needle({12, 12}, 0, 10, 45.0f, 2.0f, 0.5f, Colors::white);
    c.fillEllipse({6.0f, 18.0f}, 5.0f, 3.0f, Colors::red);
    c.fillRoundRect(14, 14, 9, 8, 3.0f, Colors::blue);
    c.roundRect(1, 1, 10, 8, 2.0f, 1.5f, Colors::green);
    c.drawRle(3, 15, rlePicture.view());
    c.thickLine({2.0f, 22.0f}, {22.0f, 2.0f}, 1.5f, Colors::cyan);
    c.fillRectGradient(16, 2, 6, 6, Colors::black, Colors::white);
    c.arcRound({12.0f, 12.0f}, 7.0f, 0.0f, 90.0f, 2.0f, Colors::magenta);
};
static_assert(stripIndependent<8>(shapes) && stripIndependent<5>(shapes),
              "every antialiased primitive draws the same pixels whatever the strip height");

constexpr Canvas<16, 16> disc = [] {
    Canvas<16, 16> c{};
    c.clear(Colors::black);
    c.fillCircle(PointF{7.5f, 7.5f}, 6.0f, Colors::white);
    return c;
}();

/// Coverage of a pixel, read back through the linear-light table: the blend put
/// `From5[white] * cov` in linear light, so the red channel's linear value is cov * 1023.
constexpr int coverageOf(Rgb565 p) {
    return static_cast<int>(Linear::from5[p.r5()]);   // 0..1023
}

// The row-span rasteriser is exact along a row and approximates across it (the arc
// between a row's top and bottom crossing is taken as straight), so the mirror across
// the diagonal is close rather than identical: within a quarter of full coverage on
// the row at a circle's apex, where the chord changes most.
constexpr bool discSymmetric = [] {
    for(int y = 0; y < 16; ++y) {
        for(int x = 0; x < 16; ++x) {
            auto const p = coverageOf(disc.at(x, y));
            if(p != coverageOf(disc.at(15 - x, y)) || p != coverageOf(disc.at(x, 15 - y))) {
                return false;
            }
            auto const d = p - coverageOf(disc.at(y, x));
            if(d > 256 || d < -256) { return false; }
        }
    }
    return true;
}();
static_assert(discSymmetric,
              "a disc on a half-pixel centre mirrors exactly across both axes and closely "
              "across the diagonal");

constexpr long discArea = [] {
    long a{};
    for(int y = 0; y < 16; ++y) {
        for(int x = 0; x < 16; ++x) { a += coverageOf(disc.at(x, y)); }
    }
    return a;
}();
// pi * 6^2 = 113.1 pixels; in 10 bit coverage units that is 115 770.
static_assert(discArea > 115770 * 97 / 100 && discArea < 115770 * 103 / 100,
              "the coverage of a disc sums to its area within three percent");

constexpr Canvas<8, 8> halfEdge = [] {
    Canvas<8, 8> c{};
    c.clear(Colors::black);
    // A pixel whose centre lies exactly on the edge: column 4 of a rect whose right edge
    // passes through x = 4 in geometric coordinates.
    std::array<PointF, 4> const q{
      PointF{0.0f, 0.0f},
      PointF{4.0f, 0.0f},
      PointF{4.0f, 8.0f},
      PointF{0.0f, 8.0f}
    };
    c.fillConvex(q, Colors::white);
    return c;
}();
static_assert(halfEdge.at(2,
                          4)
                  == Colors::white
                && halfEdge.at(6,
                               4)
                     == Colors::black
                && halfEdge
                       .at(4,
                           4)
                       .r5()
                     == Linear::to5[512],
              "an edge through a pixel centre covers it by one half, composited in linear light");

// ------------------------------------------------------------- one-bit canvases

constexpr bool monoPacking = [] {
    MonoCanvas<8, 16> m{};
    m.clear(Mono::unlit());
    m.put(0, 0, Mono::lit());
    m.put(3, 9, Mono::lit());
    return m.bytes[0] == 0x01 && m.bytes[8 + 3] == 0x02 && m.load(3, 9).on && !m.load(3, 8).on
        && m.page(1)[3] == 0x02;
}();
static_assert(monoPacking,
              "MonoCanvas packs eight vertical pixels per byte, bit 0 on top, page by page");

constexpr bool monoViewPacking = [] {
    std::array<std::array<std::uint8_t, 8>, 2> ram{};
    MonoCanvasView<8, 16>                      v{ram};
    v.clear(Mono::unlit());
    v.put(0, 0, Mono::lit());
    v.put(3, 9, Mono::lit());
    return ram[0][0] == 0x01 && ram[1][3] == 0x02 && v.load(3, 9).on && !v.load(3, 8).on
        && v.page(1)[3] == 0x02;
}();
static_assert(monoViewPacking,
              "MonoCanvasView packs its borrowed pages exactly as MonoCanvas packs its own");

/// The reason the view exists: a driver is told which pages moved, and sends only those.
constexpr bool monoViewDirty = [] {
    std::array<std::array<std::uint8_t, 8>, 4> ram{};
    MonoCanvasView<8, 32>                      v{ram};
    if(v.takeDirty() != 0) { return false; }   // nothing drawn yet
    v.put(0, 9, Mono::lit());                  // page 1
    v.put(7, 30, Mono::lit());                 // page 3
    auto const some = v.takeDirty();
    if(some != ((1U << 1) | (1U << 3))) { return false; }
    if(v.takeDirty() != 0) { return false; }   // taken once
    v.clear(Mono::unlit());                    // unclipped: every page
    return v.takeDirty() == v.allPages;
}();
static_assert(monoViewDirty,
              "MonoCanvasView records a bit per page written, and forgets it when taken");

constexpr bool dithered = [] {
    MonoCanvas<8, 8, MonoTraits> m{};
    m.clear(Mono::unlit());
    m.fillRectGradient(0, 0, 8, 8, Colors::black, Colors::white);
    int lit{};
    for(int y = 0; y < 8; ++y) {
        for(int x = 0; x < 8; ++x) { lit += m.load(x, y).on ? 1 : 0; }
    }
    return lit > 20 && lit < 44;
}();
static_assert(dithered,
              "a gradient on a dithered canvas is a halftone, about half lit");

// --------------------------------------------------------------- images and masks

constexpr Image<2, 2> checker{
  {Colors::white, Colors::black, Colors::black, Colors::white}
};
constexpr Mask<8, 2> bar{
  {0xF0, 0x0F}
};
constexpr AlphaMask<2, 1> soft{
  {255, 128}
};

constexpr Canvas<8, 4> blitted = [] {
    Canvas<8, 4> c{};
    c.clear(Colors::blue);
    c.drawImage(0, 0, checker);
    c.drawImage(2, 0, checker, Colors::black);            // keyed: black stays blue
    c.drawImage(4, 0, ImageView{4, 4, checker.pixels});   // too short: draws nothing
    c.drawMask(0, 2, bar, Colors::red);
    c.drawAlphaMask(6, 0, soft, Colors::white);
    return c;
}();
static_assert(
  blitted.at(0,
             0)
      == Colors::white
    && blitted.at(1,
                  0)
         == Colors::black
    && blitted.at(3,
                  0)
         == Colors::blue
    && blitted.at(2,
                  0)
         == Colors::white
    && blitted.at(4,
                  0)
         == Colors::blue
    && blitted.at(0,
                  2)
         == Colors::red
    && blitted.at(4,
                  2)
         == Colors::blue
    && blitted.at(4,
                  3)
         == Colors::red
    && blitted.at(6,
                  0)
         == Colors::white
    && blitted.at(7,
                  0)
         == Rgb565::blend(Colors::white,
                          Colors::blue,
                          128),
  "images copy, keys leave the key colour, short views draw nothing, masks paint set bits");

constexpr auto tri = renderMask<12, 12>(
  [](auto& c) { c.fillTriangle({6.0f, 0.0f}, {12.0f, 12.0f}, {0.0f, 12.0f}, Colors::white); });
static_assert(tri.alpha[(6 * 12) + 6] == 255 && tri.alpha[0] == 0 && tri.alpha[11] == 0,
              "a mask rendered at compile time is solid inside and clear outside");

constexpr bool rotatedZeroIsPlain = [] {
    Canvas<20, 20> a{};
    Canvas<20, 20> b{};
    a.clear(Colors::black);
    b.clear(Colors::black);
    a.drawAlphaMask(4, 4, tri, Colors::orange);
    b.drawAlphaMaskRotated(4 + 6, 4 + 6, tri, PointF{6.0f, 6.0f}, 0.0f, Colors::orange);
    for(int y = 0; y < 20; ++y) {
        for(int x = 0; x < 20; ++x) {
            if(a.at(x, y) != b.at(x, y)) { return false; }
        }
    }
    return true;
}();
static_assert(rotatedZeroIsPlain,
              "a mask turned by zero degrees on an integer anchor is the plain blit");

constexpr bool rotatedQuarterTurns = [] {
    // A 3 x 1 bar rotated a quarter turn clockwise about its centre stands up.
    constexpr AlphaMask<3, 1> dash{
      {255, 255, 255}
    };
    Canvas<7, 7> c{};
    c.clear(Colors::black);
    c.drawAlphaMaskRotated(3, 3, dash, PointF{1.0f, 0.0f}, 90.0f, Colors::white);
    return c.at(3, 2) == Colors::white && c.at(3, 3) == Colors::white && c.at(3, 4) == Colors::white
        && c.at(2, 3) == Colors::black && c.at(4, 3) == Colors::black;
}();
static_assert(rotatedQuarterTurns,
              "rotation is clockwise on screen, like dial angles");

// -------------------------------------------------------------------------- text

inline constexpr auto one     = Fonts::Big::check("1");
inline constexpr auto oneMask = Text::prerender<one>();
static_assert(oneMask.width == Fonts::Big::measure("1")
                && oneMask.height == Text::height(Fonts::Big{}) && oneMask.inkW <= oneMask.width + 2
                && oneMask.offset >= -2,
              "a prerendered digit keeps its advance for alignment and its ink for drawing");

constexpr bool oneHasInkOnlyAboveBaseline = [] {
    auto const  baseline = Text::baseline(Fonts::Big{});
    bool        ink{};
    std::size_t i = 0;   // row by row: the next alpha is the next index
    for(int y = 0; y < oneMask.height; ++y) {
        for(int x = 0; x < oneMask.inkW; ++x) {
            auto const a = oneMask.mask.alpha[i++];
            if(a != 0) {
                if(y >= baseline) { return false; }
                ink = true;
            }
        }
    }
    return ink;
}();
static_assert(oneHasInkOnlyAboveBaseline,
              "a digit sits on the baseline and has ink");

inline constexpr auto twoLines = Fonts::Small::check("A\nBBB");
static_assert(twoLines.lines == 2 && twoLines.maxWidth > twoLines.width
                && twoLines.height()
                     == Text::height(Fonts::Small{}) + Text::lineHeight(Fonts::Small{}),
              "a multi-line literal knows its line count, widest line and block height");
static_assert(Text::bounds(twoLines,
                           {100,
                            10},
                           Align::centre)
                .w
              == twoLines.maxWidth);

constexpr bool anchors = [] {
    Canvas<64, 64> c{};
    c.clear(Colors::black);
    constexpr auto lbl = Fonts::Small::check("Hg");
    auto const     top = Text::bounds(lbl, {32, 32}, Align::centre);
    // With VAlign::baseline the glyph box top is `baseline` above the anchor.
    Text::draw(c, {32, 32}, lbl, Colors::white, Anchor::baseline());
    Canvas<64, 64> d{};
    d.clear(Colors::black);
    Text::draw(d, {32, 32 - Text::baseline(Fonts::Small{})}, lbl, Colors::white, Anchor::top());
    for(int y = 0; y < 64; ++y) {
        for(int x = 0; x < 64; ++x) {
            if(c.at(x, y) != d.at(x, y)) { return false; }
        }
    }
    // drawIn middle: the block's middle at the box's middle.
    Canvas<64, 64> e{};
    e.clear(Colors::black);
    Text::drawIn(e, Rect{0, 0, 64, 64}, lbl, Colors::white);
    Canvas<64, 64> f{};
    f.clear(Colors::black);
    Text::draw(f, {32, 32 - (Text::height(Fonts::Small{}) / 2)}, lbl, Colors::white, Anchor::top());
    for(int y = 0; y < 64; ++y) {
        for(int x = 0; x < 64; ++x) {
            if(e.at(x, y) != f.at(x, y)) { return false; }
        }
    }
    return top.w == lbl.width;
}();
static_assert(anchors,
              "VAlign::baseline and drawIn(middle) place the box where they say");

constexpr bool textStripIndependent = [] {
    constexpr auto lbl = Fonts::Bold::check("Ag");
    Canvas<48, 32> whole{};
    whole.clear(Colors::black);
    Text::draw(whole, {24, 2}, lbl, Colors::white, Anchor::top());
    Canvas<48, 8> strip{};
    for(int y0 = 0; y0 < 32; y0 += 8) {
        strip.origin(0, y0);
        strip.clear(Colors::black);
        Text::draw(strip, {24, 2}, lbl, Colors::white, Anchor::top());
        for(int y = 0; y < 8; ++y) {
            for(int x = 0; x < 48; ++x) {
                if(strip.at(x, y0 + y) != whole.at(x, y0 + y)) { return false; }
            }
        }
    }
    return true;
}();
static_assert(textStripIndependent,
              "text draws the same pixels whatever the strip height");

// ------------------------------------------------------------------ touch and controls

namespace controls {
    using namespace gfx::ui;

    constexpr Button b{
      {10, 10, 80, 40}
    };
    constexpr HoldButton hb{
      {10, 60, 80, 40},
      500'000
    };
    constexpr Toggle t{
      {100, 10, 60, 30}
    };
    constexpr Slider sl{
      {10, 120, 180, 30},
      0.0f,
      100.0f,
      5.0f
    };
    constexpr Slider sv{
      {170, 10, 24, 100},
      0.0f,
      1.0f
    };
    constexpr ArcSlider as{
      {100, 100},
      90.0f,
      14.0f,
      225.0f,
      270.0f,
      16.0f,
      30.0f,
      0.5f
    };
    constexpr Stepper st{
      {10, 160, 140, 34},
      0.0f,
      5.0f,
      1.0f
    };
    constexpr Segmented<3> sg{
      {20, 100, 150, 28}
    };

    constexpr Event press(int          x,
                          int          y,
                          std::int64_t tArg = 0) {
        return {
          Kind::press,
          {x, y},
          {x, y},
          tArg,
          tArg
        };
    }

    constexpr Event move(Event const& p,
                         int          x,
                         int          y,
                         std::int64_t tArg) {
        return {
          Kind::move,
          {x, y},
          p.from,
          tArg,
          p.downUs
        };
    }

    constexpr Event release(Event const& p,
                            std::int64_t tArg) {
        return {Kind::release, p.at, p.from, tArg, p.downUs};
    }

    constexpr Event hold(Event const& p,
                         std::int64_t tArg) {
        return {Kind::hold, p.at, p.from, tArg, p.downUs};
    }

    /// The probe PageInput sends before `p`.
    constexpr Event probe(Event const& p) { return {Kind::probe, p.at, p.from, p.tUs, p.downUs}; }

    /// A second button below B, near enough that their grown targets overlap (y 46..65).
    constexpr Button b2{
      {10, 62, 80, 40}
    };
    /// A button inside AS's reach, the CLIMATE page's shape: its centre is 45 px from the
    /// ring's centre, on the band's target (23..111), 38 px from the band itself.
    constexpr Button inner{
      {70, 130, 60, 30}
    };

    // The dial angle from a point is the inverse of the point from an angle.
    static_assert(gfx::dialAngle({100,
                                  100},
                                 {100,
                                  10})
                  == 0.0f);
    static_assert(gfx::dialAngle({100,
                                  100},
                                 {190,
                                  100})
                    > 89.99f
                  && gfx::dialAngle({100,
                                     100},
                                    {190,
                                     100})
                       < 90.01f);
    static_assert(gfx::dialAngle({100,
                                  100},
                                 {100,
                                  190})
                    > 179.99f
                  && gfx::dialAngle({100,
                                     100},
                                    {100,
                                     190})
                       < 180.01f);
    static_assert(gfx::dialAngle({100,
                                  100},
                                 {10,
                                  100})
                    > 269.99f
                  && gfx::dialAngle({100,
                                     100},
                                    {10,
                                     100})
                       < 270.01f);
    static_assert(gfx::cx::atan2(1.0f,
                                 1.0f)
                    > 0.785f
                  && gfx::cx::atan2(1.0f,
                                    1.0f)
                       < 0.786f);
    static_assert(gfx::cx::atan2(-1.0f,
                                 -1.0f)
                    < -2.356f
                  && gfx::cx::atan2(-1.0f,
                                    -1.0f)
                       > -2.357f);

    // A button fires on release over itself...
    static_assert([] {
        Session    s{};
        auto const p = press(20, 20);
        auto       o = b.handle(s, p);
        if(!o.mine || o.fired || !s.pressing(b.box)) { return false; }
        o = b.handle(s, release(p, 100'000));
        return o.mine && o.fired && s.idle();
    }());
    // ... and a release elsewhere cancels.
    static_assert([] {
        Session    s{};
        auto const p = press(20, 20);
        static_cast<void>(b.handle(s, p));
        auto const m = move(p, 200, 200, 50'000);
        static_cast<void>(b.handle(s, m));
        auto const o = b.handle(s, release(m, 100'000));
        return o.mine && !o.fired && s.idle();
    }());
    // A second control cannot take an active session.
    static_assert([] {
        Session s{};
        static_cast<void>(b.handle(s, press(20, 20)));
        bool       on = false;
        auto const o  = t.handle(s, press(110, 20), on);
        return !o.mine && !on;
    }());
    // Where a point is from a control's picture: 0 on it, the gap beside it, the diagonal
    // past a corner; a stepper measures to its keys, a ring to its band.
    static_assert(b.distance({20,
                              20})
                    == 0.0f
                  && b.distance({20,
                                 60})
                       == 11.0f
                  && b.distance({92,
                                 53})
                       == 5.0f
                  && st.distance({60,
                                  177})
                       == 17.0f
                  && st.distance({40,
                                  177})
                       == 0.0f);
    static_assert(as.distance({100,
                               10})
                    < 0.001f
                  && as.distance({100,
                                  50})
                       > 32.999f
                  && as.distance({100,
                                  50})
                       < 33.001f
                  && inner.distance({100,
                                     145})
                       == 0.0f
                  && as.distance({100,
                                  145})
                       > 37.999f
                  && as.distance({100,
                                  145})
                       < 38.001f);
    static_assert(as.onBand({100,
                             145}),
                  "the button's centre is on the ring's target");
    // A probe is nobody's and takes nothing; it only records who is nearest.
    static_assert([] {
        Session    s{};
        auto const p = press(20, 52);
        auto const o = b.handle(s, probe(p));
        return !o.mine && !o.fired && s.idle() && s.wanted == b.box;
    }());
    // Two targets overlap: after the probe the press goes to the nearer picture, whichever
    // control the page offers first. (20, 52) is 3 px below B and 10 above B2...
    static_assert([] {
        Session    s{};
        auto const p = press(20, 52);
        static_cast<void>(b2.handle(s, probe(p)));
        static_cast<void>(b.handle(s, probe(p)));
        if(b2.handle(s, p).mine) { return false; }
        return b.handle(s, p).mine && s.pressing(b.box);
    }());
    // ... and (20, 58) is 9 below B and 4 above B2.
    static_assert([] {
        Session    s{};
        auto const p = press(20, 58);
        static_cast<void>(b.handle(s, probe(p)));
        static_cast<void>(b2.handle(s, probe(p)));
        if(b.handle(s, p).mine) { return false; }
        return b2.handle(s, p).mine && s.pressing(b2.box);
    }());
    // No probe, no resolution: the first control offered takes it, as before...
    static_assert([] {
        Session s{};
        return b2.handle(s, press(20, 52)).mine && s.pressing(b2.box);
    }());
    // ... and a probe's answer holds only for the press at its time.
    static_assert([] {
        Session    s{};
        auto const p = press(20, 52, 0);
        static_cast<void>(b.handle(s, probe(p)));
        auto const q = press(20, 52, 1'000);
        return b2.handle(s, q).mine && s.pressing(b2.box);
    }());
    // The CLIMATE shape: a tap on the button inside the ring's reach is the button's,
    // offered after the ring, and leaves the ring's value alone; a press on the band
    // away from the button is the ring's.
    static_assert([] {
        Session    s{};
        float      v = 20.0f;
        auto const p = press(100, 145);
        static_cast<void>(as.handle(s, probe(p), v));
        static_cast<void>(inner.handle(s, probe(p)));
        if(as.handle(s, p, v).mine) { return false; }
        if(!inner.handle(s, p).mine) { return false; }
        auto const r = release(p, 100'000);
        static_cast<void>(as.handle(s, r, v));
        return inner.handle(s, r).fired && v == 20.0f && s.idle();
    }());
    static_assert([] {
        Session    s{};
        float      v = 20.0f;
        auto const p = press(100, 10);
        static_cast<void>(inner.handle(s, probe(p)));
        static_cast<void>(as.handle(s, probe(p), v));
        return as.handle(s, p, v).mine && s.pressing(as.bounds());
    }());
    // A toggle flips on release inside.
    static_assert([] {
        Session    s{};
        bool       on = false;
        auto const p  = press(110, 20);
        static_cast<void>(t.handle(s, p, on));
        return t.handle(s, release(p, 100), on).fired && on;
    }());
    // A slider jumps to the press, follows a drag, clamps and steps.
    static_assert([] {
        Session    s{};
        float      v = 0;
        auto const o = sl.handle(s, press(100, 135), v);
        return o.mine && o.fired && v == 50.0f;
    }());
    static_assert([] {
        Session    s{};
        int        v = 0;
        auto const p = press(100, 135);
        static_cast<void>(sl.handle(s, p, v));
        auto o = sl.handle(s, move(p, 500, 135, 10), v);
        if(!o.fired || v != 100) { return false; }
        o = sl.handle(s, move(p, 33, 135, 20), v);
        return o.fired && v == 5;
    }());
    static_assert([] {   // vertical: the bottom is lo
        Session s{};
        float   v = 0.5f;
        static_cast<void>(sv.handle(s, press(180, 105), v));
        return v == 0.0f;
    }());
    // An arc slider is a knob. A press off the thumb jumps the value to the finger's
    // angle: the top of a 225 / 270 dial is the middle of 16..30. From there a quarter
    // turn clockwise adds a third of the range (4.67, stepped to 4.5), and the ends clamp
    // however far the finger goes on.
    static_assert([] {
        Session    s{};
        float      v = 20.0f;
        auto const p = press(100, 10);
        auto       o = as.handle(s, p, v);
        if(!o.mine || !o.fired || v != 23.0f) { return false; }
        o = as.handle(s, move(p, 190, 100, 10), v);
        if(!o.fired || v != 27.5f) { return false; }
        o = as.handle(s, move(p, 100, 190, 20), v);   // another quarter: past the end
        if(!o.fired || v != 30.0f) { return false; }
        o = as.handle(s, move(p, 10, 100, 30), v);   // and on: still clamped
        return !o.fired && v == 30.0f;
    }());
    // A press on the thumb (v = 20 sits at 302 degrees, which is (24, 52)) grabs it
    // without moving it, and a quarter turn from there is the same third of the range.
    static_assert([] {
        Session    s{};
        float      v = 20.0f;
        auto const p = press(24, 52);
        auto       o = as.handle(s, p, v);
        if(!o.mine || o.fired || v != 20.0f) { return false; }
        o = as.handle(s, move(p, 148, 24, 10), v);   // 32 degrees: a quarter turn on
        return o.fired && v == 24.5f;
    }());
    // Anticlockwise from the press turns it down, and a step over the centre (a half
    // turn between two points) is not a turn.
    static_assert([] {
        Session    s{};
        float      v = 20.0f;
        auto const p = press(100, 10);
        static_cast<void>(as.handle(s, p, v));                      // jumps to 23
        static_cast<void>(as.handle(s, move(p, 10, 100, 10), v));   // a quarter back
        if(v != 18.5f) { return false; }
        static_cast<void>(as.handle(s, move(p, 190, 100, 20), v));   // across the centre
        return v == 18.5f;
    }());
    // The release changes nothing: a tap is the press's jump, and after a turn the turned
    // value stays.
    static_assert([] {
        Session    s{};
        float      v = 20.0f;
        auto const p = press(100, 10);
        static_cast<void>(as.handle(s, p, v));
        auto o = as.handle(s, release(p, 100'000), v);
        if(!o.mine || o.fired || v != 23.0f) { return false; }
        auto const q = press(100, 10, 200'000);   // now on the thumb: no jump
        if(as.handle(s, q, v).fired) { return false; }
        static_cast<void>(as.handle(s, move(q, 190, 100, 210'000), v));   // a quarter: 27.5
        o = as.handle(s, release(move(q, 190, 100, 210'000), 300'000), v);
        return o.mine && !o.fired && v == 27.5f;
    }());
    // A blink: the controller loses the finger and finds it again near where it was. The
    // release and the press that follows within RegrabUs carry the drag on from the
    // turned value; a press that soon but elsewhere is a new tap, and jumps, and so is
    // one later.
    static_assert([] {
        Session    s{};
        float      v = 20.0f;
        auto const p = press(100, 10);
        static_cast<void>(as.handle(s, p, v));                       // 23
        static_cast<void>(as.handle(s, move(p, 190, 100, 10), v));   // a quarter: 27.5
        static_cast<void>(as.handle(s, release(move(p, 190, 100, 10), 100'000), v));
        auto const q = press(185, 115, 250'000);   // found again, 10 degrees on
        auto       o = as.handle(s, q, v);
        if(!o.mine || o.fired || v != 27.5f || !s.pressing(as.bounds())) { return false; }
        o = as.handle(s, move(q, 100, 190, 260'000), v);   // and on to the bottom: clamped
        if(!o.fired || v != 30.0f) { return false; }
        static_cast<void>(as.handle(s, release(move(q, 100, 190, 260'000), 300'000), v));
        o = as.handle(s, press(10, 100, 400'000), v);   // soon, but the other side: a tap
        if(!o.fired || v != 18.5f) { return false; }
        static_cast<void>(as.handle(s, release(press(10, 100, 400'000), 450'000), v));
        o = as.handle(s, press(100, 10, 1'000'000), v);   // long after: a new grab
        return o.fired && v == 23.0f;
    }());
    // A release that went elsewhere (the page changed under the finger, and the host did
    // not reset the session) does not keep the next press: a newer finger starts over,
    // on the ring and on the button inside it.
    static_assert([] {
        Session s{};
        float   v = 20.0f;
        static_cast<void>(as.handle(s, press(100, 10), v));   // 23, and no release
        auto const p = press(10, 100, 1'000'000);
        static_cast<void>(as.handle(s, probe(p), v));
        auto const o = as.handle(s, p, v);
        if(!o.mine || !o.fired || v != 18.5f || !s.pressing(as.bounds())) { return false; }
        auto const q = press(100, 145, 2'000'000);   // no release again; the button
        static_cast<void>(as.handle(s, probe(q), v));
        static_cast<void>(inner.handle(s, probe(q)));
        if(as.handle(s, q, v).mine) { return false; }
        return inner.handle(s, q).mine && s.pressing(inner.box) && v == 18.5f;
    }());
    // A tap on the button inside the ring, then the ring grabbed right away near it (the
    // finger is still on the button's target, but nearer the band): that release was the
    // button's, so the ring jumps.
    static_assert([] {
        Session    s{};
        float      v = 23.0f;
        auto const p = press(100, 145);
        static_cast<void>(as.handle(s, probe(p), v));
        static_cast<void>(inner.handle(s, probe(p)));
        static_cast<void>(as.handle(s, p, v));
        static_cast<void>(inner.handle(s, p));
        auto const r = release(p, 100'000);
        static_cast<void>(as.handle(s, r, v));
        if(!inner.handle(s, r).fired) { return false; }
        auto const q = press(115, 175, 200'000);   // 12 degrees on, 100 ms later
        static_cast<void>(as.handle(s, probe(q), v));
        static_cast<void>(inner.handle(s, probe(q)));
        auto const o = as.handle(s, q, v);
        return o.mine && o.fired && v == 30.0f && !inner.handle(s, q).mine;
    }());
    // The thumb tolerance is narrower than a step (9.6 degrees on this ring): a press
    // one notch over steps, half a notch over grabs the thumb where it is.
    static_assert([] {
        Session s{};
        float   v = 23.0f;                             // the top
        auto    o = as.handle(s, press(115, 11), v);   // 9.6 degrees clockwise
        if(!o.fired || v != 23.5f) { return false; }
        static_cast<void>(as.handle(s, release(press(115, 11), 100'000), v));
        v = 23.0f;
        o = as.handle(s, press(108, 10, 1'000'000), v);   // 5 degrees
        return o.mine && !o.fired && v == 23.0f;
    }());
    // A press in the gap jumps to the nearer end.
    static_assert([] {
        Session s{};
        float   v = 23.0f;
        if(!as.onBand({115, 175}) || !as.onBand({85, 175})) { return false; }
        auto o = as.handle(s, press(115, 175), v);   // just past the end
        if(!o.fired || v != 30.0f) { return false; }
        static_cast<void>(as.handle(s, release(press(115, 175), 100'000), v));
        o = as.handle(s, press(85, 175, 1'000'000), v);   // just before the start
        return o.fired && v == 16.0f;
    }());
    // The `absolute` form jumps to the finger: the top of a 225 / 270 dial is the
    // middle of the range.
    static_assert([] {
        constexpr ArcSlider abs{
          {100, 100},
          90.0f,
          14.0f,
          225.0f,
          270.0f,
          16.0f,
          30.0f,
          0.5f,
          14.0f,
          60.0f,
          true
        };
        Session    s{};
        float      v = 20.0f;
        auto const o = abs.handle(s, press(100, 10), v);
        return o.mine && o.fired && v == 23.0f;
    }());
    // The target: the band, 60 px inward of it, 14 outward; not the centre, not off
    // the glass.
    static_assert(as.onBand({100,
                             10})
                  && as.onBand({100,
                                50})
                  && !as.onBand({100,
                                 100})
                  && !as.onBand({100,
                                 220}));
    static_assert([] {   // a press off the band is nobody's
        Session s{};
        float   v = 20.0f;
        return !as.handle(s, press(100, 100), v).mine;
    }());
    // A stepper steps on the press, repeats on hold, and stops at its limit.
    static_assert([] {
        Session    s{};
        float      v = 2.0f;
        auto const p = press(20, 170);
        auto       o = st.handle(s, p, v);
        if(!o.fired || v != 1.0f) { return false; }
        o = st.handle(s, hold(p, 500'000), v);
        if(!o.fired || v != 0.0f) { return false; }
        o = st.handle(s, hold(p, 620'000), v);
        return !o.fired && v == 0.0f && st.side(s) == -1;
    }());
    // A segmented control selects on release.
    static_assert([] {
        Session    s{};
        int        sel = 0;
        auto const p   = press(140, 110);
        static_cast<void>(sg.handle(s, p, sel));
        auto const o = sg.handle(s, release(p, 100), sel);
        return o.fired && sel == 2;
    }());
    // A hold button fires once, after its time, and reports its progress.
    static_assert([] {
        Session    s{};
        auto const p = press(20, 70);
        static_cast<void>(hb.handle(s, p));
        if(hb.handle(s, hold(p, 400'000)).fired) { return false; }
        if(hb.progress(s, 250'000) != 0.5f) { return false; }
        if(!hb.handle(s, hold(p, 600'000)).fired) { return false; }
        return !hb.handle(s, hold(p, 700'000)).fired && hb.progress(s, 700'000) == 1.0f;
    }());
    // Offer folds several controls' outcomes; the segmented control takes an enum.
    enum class Choice : std::uint8_t { a, b, c };
    static_assert([] {
        Session    s{};
        Choice     ch = Choice::a;
        bool       on = false;
        auto const p  = press(140, 110);
        Offer      o0{s, probe(p)};
        o0(sg, ch);
        o0(t, on);
        if(o0.mine || s.wanted != sg.box) { return false; }
        Offer o1{s, p};
        o1(sg, ch);
        o1(t, on);
        if(!o1.mine) { return false; }
        Offer o2{s, release(p, 100)};
        return o2(sg, ch) && ch == Choice::c && o2.mine && !on;
    }());
    // PageInput: a claimed press keeps the finger and its release is no gesture; an
    // unclaimed one classifies. The hold rules are the tracker's to set.
    static_assert([] {
        PageInput in{};
        in.tracker = Tracker{
          HoldRules{.afterUs = 100'000, .everyUs = 50'000}
        };
        int        claimedEvents = 0;
        int        probes        = 0;
        auto const interact      = [&](Event const& e) {
            if(e.kind == Kind::probe) {   // one before every press, at the press's point
                probes += e.at == e.from && e.tUs == e.downUs ? 1 : 100;
                return false;
            }
            ++claimedEvents;
            return e.from.x < 50;   // a control on the left half
        };
        auto g = in.feed(
          {
            true,
            {20, 20},
            0
        },
          interact);
        if(g || !in.claimed) { return false; }
        g = in.tick(120'000, interact);   // a hold, delivered to the control
        if(g || claimedEvents != 2) { return false; }
        g = in.feed(
          {
            false,
            {150, 20},
            200'000
        },
          interact);   // released far away: still the control's
        if(g || in.claimed || claimedEvents != 3) { return false; }
        g = in.feed(
          {
            true,
            {100, 20},
            300'000
        },
          interact);   // not a control's
        if(g || in.claimed) { return false; }
        g = in.feed(
          {
            true,
            {200, 20},
            350'000
        },
          interact);   // a move: nothing yet
        if(g) { return false; }
        g = in.feed(
          {
            false,
            {200, 20},
            400'000
        },
          interact);   // 100 px right, quick: a swipe
        return g && *g == Gesture::swipeRight && claimedEvents == 4 && probes == 2;
    }());
    // With a release grace the tracker rides out a controller that blinks: a "no finger"
    // report followed by the finger back within the grace is a move, not a release and a
    // press; one that stays gone is released by tick(), stamped at the lift, and no hold
    // comes while it is gone.
    static_assert([] {
        Tracker tHere{};
        tHere.releaseGraceUs = 120'000;
        tHere.hold           = HoldRules{.afterUs = 100'000, .everyUs = 50'000};
        auto e               = tHere.feed({
          true,
          {5, 5},
          0
        });
        if(!e || e->kind != Kind::press) { return false; }
        if(tHere.feed({
             false,
             {5, 5},
             50'000
        }))
        {
            return false;
        }   // the blink: nothing yet
        if(tHere.tick(150'000)) { return false; }   // no hold while gone
        e = tHere.feed({
          true,
          {40, 5},
          160'000
        });   // back, elsewhere: a move
        if(!e || e->kind != Kind::move || !tHere.down()) { return false; }
        if(!tHere.tick(270'000)) { return false; }   // holds resume
        if(tHere.feed({
             false,
             {40, 5},
             300'000
        }))
        {
            return false;
        }   // lifted for good
        if(tHere.tick(400'000)) { return false; }   // the grace is running
        e = tHere.tick(430'000);
        return e && e->kind == Kind::release && e->tUs == 300'000 && e->at == Point{40, 5}
            && !tHere.down() && !tHere.tick(500'000);
    }());
    // The tracker: press, a move only when the point changed, holds at the right times,
    // then a release that classifies as a swipe.
    static_assert([] {
        Tracker tHere{};
        auto    e = tHere.feed({
          true,
          {5, 5},
          0
        });
        if(!e || e->kind != Kind::press) { return false; }
        if(tHere.feed({
             true,
             {5, 5},
             10
        }))
        {
            return false;
        }
        e = tHere.feed({
          true,
          {80, 6},
          100'000
        });
        if(!e || e->kind != Kind::move) { return false; }
        if(tHere.tick(300'000)) { return false; }
        auto h = tHere.tick(400'000);
        if(!h || h->kind != Kind::hold) { return false; }
        if(tHere.tick(450'000)) { return false; }
        if(!tHere.tick(520'000)) { return false; }
        e = tHere.feed({
          false,
          {0, 0},
          200'000
        });
        return e && e->kind == Kind::release && classify(*e) == Gesture::swipeRight;
    }());
    static_assert(classify({
                    Kind::release,
                    {5,
                               5},
                    {0,
                               0},
                    100'000,
                    0
    })
                  == Gesture::tap);
    static_assert(classify({
                    Kind::release,
                    {5,
                               5},
                    {0,
                               0},
                    900'000,
                    0
    })
                  == Gesture::longPress);
    static_assert(classify({
                    Kind::release,
                    {5,
                               5},
                    {0,
                               0},
                    500'000,
                    0
    })
                  == Gesture::none);
    static_assert(classify({
                    Kind::release,
                    {0,
                               100},
                    {0,
                               0  },
                    100'000,
                    0
    })
                  == Gesture::swipeDown);
    static_assert(classify({
                    Kind::release,
                    {-100,
                               0},
                    {   0,
                               0},
                    100'000,
                    0
    })
                  == Gesture::swipeLeft);
    static_assert(classify({
                    Kind::release,
                    {-100,
                               0},
                    {   0,
                               0},
                    900'000,
                    0
    })
                  == Gesture::none);
    static_assert(classify({
                    Kind::release,
                    {60,
                               40},
                    { 0,
                               0 },
                    100'000,
                    0
    })
                    == Gesture::none,
                  "a diagonal is nothing");

    // Every control draws on every pixel type, at compile time, in both stock themes.
    template<typename Traits>
    constexpr bool drawsAll(gfx::Theme const& th) {
        gfx::Canvas<200, 200, Traits> c{};
        c.clear(th.background);
        constexpr gfx::Typeface<mcufont::fonts::test_font_small> face{};
        constexpr auto                                           lbl = face("OK");
        b.draw(c, th, lbl, {.pressed = true}, Button::Style::filled);
        hb.draw(c, th, lbl, {.progress = 0.4f});
        t.draw(c, th, true);
        sl.draw(c, th, 35.0f);
        sv.draw(c, th, 0.7f, {.pressed = true});
        as.draw(c, th, 21.5f);
        st.draw(c, th, {.side = -1});
        sg.draw(c, th, std::array{lbl, lbl, lbl}, 1, {.pressed = 2});
        return c.at(30, 25) != th.background;   // the filled button's body is there
    }

    static_assert(drawsAll<gfx::DefaultTraits>(gfx::Themes::dark));
    static_assert(drawsAll<gfx::DefaultTraits>(gfx::Themes::light));
    static_assert(drawsAll<gfx::FastTraits>(gfx::Themes::dark));
}   // namespace controls

}   // namespace

int main() {
    // The run-time paths: the kerning cache must agree with the compile-time pair, and
    // the missing counter must count.
    int failures{};
    // cx::atan2 at run time, against <cmath>, all round the circle and on the points
    // from the glass whose angle the RP2350's libm got wrong (2026-09-06).
    {
        float worst = 0.0f;
        for(int y = -50; y <= 50; y += 3) {
            for(int x = -50; x <= 50; x += 3) {
                if(x == 0 && y == 0) { continue; }
                auto const d = gfx::cx::atan2(static_cast<float>(y), static_cast<float>(x))
                             - std::atan2(static_cast<float>(y), static_cast<float>(x));
                worst        = std::max(worst, d < 0.0f ? -d : d);
            }
        }
        auto const glass = gfx::dialAngle({233, 233}, {69, 137});
        if(worst > 2.0e-5f || glass < 300.2f || glass > 300.4f) {
            std::printf("run-time atan2: worst %g rad off <cmath>, (69, 137) at %g degrees\n",
                        static_cast<double>(worst),
                        static_cast<double>(glass));
            ++failures;
        }
    }
    auto const kernFilled = Fonts::Bold::kerning(U'A', U'V');   // fills the cache slot
    auto const kernCached = Fonts::Bold::kerning(U'A', U'V');   // read back from it
    if(kernFilled != Fonts::Bold::kerningPair(U'A', U'V') || kernCached != kernFilled
       || kernCached > 0)
    {
        std::printf("kerning cache disagrees with the pair computation\n");
        ++failures;
    }
    constexpr auto away = Fonts::Bold::check("AWAY");
    if(gfx::Text::width(Fonts::Bold{}, away.view()) != away.width) {
        std::printf("run-time width %d, compile-time %d\n",
                    gfx::Text::width(Fonts::Bold{}, away.view()),
                    away.width);
        ++failures;
    }
    gfx::Canvas<32, 32> c{};
    c.clear(gfx::Colors::black);
    gfx::Text::resetMissing();
    gfx::Text::draw(c, {0, 0}, Fonts::Big{}, std::string_view{"a"}, gfx::Colors::white);
    if(gfx::Text::missing().count != 1 || gfx::Text::missing().last[0] != U'a') {
        std::printf("missing glyphs not counted\n");
        ++failures;
    }
    // a canvas as a BMP file (host/Bmp.hpp), as the README's first program writes it, read back
    {
        constexpr auto    file = "gfx_tests.bmp";
        gfx::Canvas<5, 3> picture{};
        picture.clear(gfx::Colors::blue);
        picture.fillRect(1, 0, 2, 2, gfx::Colors::red);
        int        w{};
        int        h{};
        bool const written = gfx::host::writeBmp(file, picture);
        auto const read    = gfx::host::readBmp(file, w, h);
        std::remove(file);
        if(!written || w != 5 || h != 3 || !std::ranges::equal(read, picture.span())) {
            std::printf("a canvas written as a BMP reads back differently (%d x %d)\n", w, h);
            ++failures;
        }
    }
    std::printf(failures == 0 ? "gfx_tests: all checks passed\n" : "gfx_tests: %d FAILED\n",
                failures);
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
