# gfx

A small 2D drawing library for microcontroller displays that also compiles, unchanged, on
your PC. Its own repository since September 2026; it came out of `defender_display`, and the
display driver that was written with it came along (`src/display`, `src/common`; those
are Kvasir SDK drivers, the library itself is not). Antialiased shapes from geometry, text from compressed fonts, one coordinate
system whether you draw into a whole framebuffer or into strips, and everything
`constexpr`, so the compiler can render icons and dial faces and the tests are
`static_assert`s. Nothing here depends on an SDK, a panel or a bus.

## Twelve lines

```cpp
#include "gfx/Canvas.hpp"
#include "gfx/host/Bmp.hpp"
#include <array>

int main() {
    using namespace gfx;
    Canvas<200, 120> c{};
    c.clear(Colors::black);
    c.fillCircle({60, 60}, 40.0f, Colors::red);          // geometric radius: 80 px across
    c.ring({60, 60}, 44.0f, 48.0f, Colors::white);
    c.fillRoundRect(120, 20, 60, 30, 8.0f, Colors::blue);
    c.thickLine({120, 70}, {180, 110}, 3.0f, Colors::yellow);
    c.fillConvex(std::array{PointF{130, 60}, PointF{170, 60}, PointF{150, 95}}, Colors::green);
    c.sector({60, 60}, 20.0f, 30.0f, 225.0f, 135.0f, Colors::cyan);   // dial degrees: 0 up, clockwise
    c.line(5, 115, 195, 115, Colors::grey);                           // aliased hairline
    host::writeBmp("hello.bmp", c);
}
```

```
clang++ -std=c++26 -I<repo>/src -I<repo>/mcufont/decoder/include hello.cpp && ./a.out && open hello.bmp
```

or, in CMake, `add_subdirectory(path/to/gfx)` and `target_link_libraries(app PRIVATE gfx::gfx)`,
which brings the include path and mcufont's decoder along; `mcufont_generate()` and
`mcufont_add_library()` (mcufont/CMakeLists.txt, `test/fonts.cmake` for the calls) turn a TTF
into a face at build time. The submodule needs `git submodule update --init --recursive`.

About a second to compile. `Canvas<W, H>` owns its pixels (`Rgb565`, in the byte order an
RGB565 panel reads off the wire), sized in the type, and every primitive clips to it:
drawing off the edge is a no-op. The picture is antialiased and blended in linear light
by default; there is nothing to switch on.

## Text

A face is an `mcufont` table. One is in the tree, so a label needs no tools:

```cpp
#include "gfx/Text.hpp"
#include "gfx/fonts/Sans14.hpp"

using Sans = gfx::Typeface<mcufont::fonts::Sans14>;         // a face is a type

// ...
Text::draw(c, {100, 60}, Sans::lit<"hello">, Colors::white, Anchor::centre());   // checked at compile time

std::string_view reading = "12.4";                          // run-time text: with its face
Text::draw(c, {100, 90}, Sans{}, reading, Colors::yellow, Anchor::top());
```

`Text::draw(canvas, at, text, colour, anchor)` is the entry point; `Anchor::centre()`,
`topLeft()`, `baseline()` and the other nine name where the point sits on the text. A
string literal handed straight to `draw` is a compile error that says to check it
first, and a checked literal with a glyph the face lacks is

```
error: static assertion failed: glyph U+2603 is not in Sans 14 (from DejaVu Sans Book) (in "hi☃")
```

`Sans::Line` composes a reading at run time from checked fragments and numbers
(`pushInt`, `pushFixed`, `Sans::Line::number(v, decimals)`); `Sans::Checked` is the type of
a checked literal, for a parameter; `Text::drawIn(canvas, box, text, colour)` anchors
text in a rectangle; `Text::drawArc` lays it along a circle. More faces: `mcufont_generate()`
(`test/fonts.cmake` has the calls) turns any TTF into a header like `Sans14.hpp`.

## Shapes

Two families, told apart by their arguments:

- **Geometric**, antialiased, `PointF` centre and `float` sizes: `fillCircle`, `ring`,
  `sector` (the core every arc and disc is drawn by), `arcRound`, `fillEllipse`,
  `fillConvex`, `fillTriangle`, `thickLine`, `line(PointF, PointF)`, `polyline`,
  `fillPath` (any polygon, holes, the nonzero rule), `fillRoundRect`, `roundRect`, `fan`.
  A pixel is the unit square about its centre; an edge through integer coordinates
  covers a pixel by half.
- **Pixel**, `Point` centre and `int` sizes, for hairlines and things that must land on
  a pixel: `line`, `dashedLine`, `hLine`, `vLine`, `rect`, `fillRect`, `circle` (aliased),
  `fillCircle(Point, int r)` (`2r + 1` across), `arc(Point, int rIn, int rOut, ...)`
  (inclusive radii), `radialTick`, `needle`.

A call that mixes them does not compile. Shapes also exist as values, which is the form
to keep in a page: `Sector{.centre = {233, 233}, .rIn = 182, .rOut = 214, .startDeg = 225,
.sweepDeg = 270}`, drawn with `c.fill(track, colour)` and cut with `track.sweep(frac)`.
Angles are dial angles: 0 at twelve o'clock, clockwise.

`Rect` has the layout algebra (`inset`, `column`, `row`, `centre`, `contains`,
`disjoint`), `Disc` checks that a box is on a round glass, `dialPoint` turns a radius
and an angle into a point. `c.clip(rect)` confines drawing; `auto const g =
c.clipped(rect);` does it for a scope.

## Images and the compiler as the asset tool

`Image<W, H>`, `Mask<W, H>` (1 bpp) and `AlphaMask<W, H>` (coverage) are tables sized by
their type; `drawImage`, `drawMask`, `drawAlphaMask`, `drawAlphaMaskRotated` put them on
the canvas. Because every primitive is `constexpr`:

```cpp
constexpr auto Arrow = gfx::renderMask<24, 24>([](auto& c) {
    c.fillTriangle({12, 2}, {22, 20}, {2, 20}, gfx::Colors::white);
});                                                   // an antialiased icon, in flash
c.drawAlphaMask(100, 40, Arrow, Colors::cyan);
```

`gfx::bake<W, H, draw>()` renders a whole static layer into a run-length image
(`drawRle`), `Text::prerender<Lit>()` a label, `Text::prerenderIcon<Lit>()` an emoji. A
layer the compiler would render at every build can instead be rendered once by a host
tool and `#embed`ded (`Embed.hpp`; `defender_display/host/bake_assets.cpp` does that).


## Controls and themes

A control is a value that knows its geometry, kept in a constant next to the page; the
page's state is a struct of your own, and one `ui::Session` in it says which control the
finger is on. Touch reports go through a `Tracker` and come out as events; the page
offers each event to its controls (`handle`), which update the state; the page draws the
controls from the state (`draw`). Both halves read the same constant, so the hit box and
the picture cannot disagree, and `draw` takes everything it shows as arguments, which is
what lets a stripped, damage-tracked renderer redraw only the strips a pressed button
touches.

```cpp
#include "gfx/Controls.hpp"

struct Model { bool lights{}; int level{40}; gfx::ui::Session session{}; };

constexpr gfx::ui::Toggle Lights{{60, 40, 80, 40}};
constexpr gfx::ui::Slider Level{{20, 100, 160, 36}, 0, 100, 5};

bool interact(Model& m, gfx::ui::Event const& e) {                 // per event
    gfx::ui::Offer o{m.session, e};
    o(Lights, m.lights);
    o(Level, m.level);
    return o.mine;                                                   // false: not a control's
}

void draw(auto& c, Model const& m, gfx::Theme const& th) {          // per frame (or strip)
    c.clear(th.background);
    Lights.draw(c, th, m.lights, Lights.look(m.session));
    Level.draw(c, th, m.level, Level.look(m.session));
}

gfx::ui::PageInput input;                                            // reports in, gestures out
auto page = [&](auto const& e) { return interact(model, e); };
if(auto g = input.feed({finger.down, {finger.x, finger.y}, nowUs}, page)) { /* a swipe, a tap */ }
if(auto g = input.tick(nowUs, page)) { }                             // holds, for repeats
```

`Button` (filled, outline or plain; fires on release over itself), `HoldButton` (fires
after a rest, its look is the progress), `Toggle`, `Checkbox`, `Slider` (horizontal or
vertical, `step` quantises), `ArcSlider` (a knob round a dial, the control a round glass
is for: a press off the thumb jumps the value to the finger, a drag turns it from there), `Stepper` (`-` and `+`, repeats on hold),
`Segmented<N>` (an int or an enum). Every control has `handle(session, event, state...)`
for the input side and `look(session, ...)` plus `draw(canvas, theme, state, look)` for
the picture; every touch target is the box grown by `slack` (16 px), or a `hit` rectangle
the page gives it (a switch and its label), and where targets overlap the press goes to
the control whose picture is nearest the finger, whatever order the page offers them in.
`Offer` folds several controls' outcomes for one event; `PageInput` is the policy above
the tracker (a probe before every press, so the nearest control takes it; a claimed press
keeps the finger; an unclaimed release is `classify`d: tap, swipe in four directions,
long press). All of
it is `constexpr`: the tests drive controls with made-up events inside `static_assert`s.

A `Theme` is eleven colours by role (`background`, `surface`, `raised`, `outline`,
`text`, `textDim`, `accent`, `onAccent`, `good`, `warn`, `bad`); the controls and any
page written against it change palette by being handed a different constant.
`Themes::dark` and `Themes::light` are the two here; an application adds its own,
typically with a few more roles of its own on top (`struct Theme : gfx::Theme`).

## Driving a display

A display driver is a static class meeting the `Display` concept (`width`, `height`,
`ready()`, `failed()`, `turn()`, `blit(rect, pixels)`, `fill(rect, colour)`), and
`StripRenderer<Display, StripH>` draws the screen in strips through it, double-buffered:

```cpp
static gfx::StripRenderer<MyPanel, 48> renderer{};
renderer.frame([&](auto& strip) { drawPage(strip); });   // strip is a Canvas<466, 48>
```

The page draws in screen coordinates and never knows it is being stripped: the strip's
origin is set before the call and everything clips. `gfx::host::BmpDisplay<W, H>` is a
display that is a block of memory, so the same renderer produces a BMP on the host; a
page that draws the same pixels whatever the strip height is what the double-buffered
renderer depends on, and `render_pages --check` in this repository proves it for every
page. `MonoCanvas<W, H>` and `FrameRenderer<MonoDisplay>` are the one-bit OLED
versions; a page written against the colour palette draws on one unchanged. Drivers that
meet the concepts live in `kvasir_devices` since 2026-09-26 (they were in `src/display/` and
`src/common/` here): `kvasir/Devices/Display/` -- `DcsPanel.hpp` with the CO5300, ST77916/22
and ST7789 chip policies, over the PIO QSPI bus (`chip_rp_common/pio/PioQspi.hpp`) or a plain
4-wire SPI one (`SpiDcsBus.hpp`), and `Ssd1680.hpp`, a black/white e-paper panel over SPI: a
`MonoPanel` that owns its frame and refreshes only when a drawn frame differs from the one on
the glass -- with the line policies beside them (`kvasir/Devices/ResetLine.hpp`, `GpioReset.hpp`,
`Lines.hpp`, `GpioLines.hpp`); the I2C parts -- the SSD1306-family OLED and the touch
controllers -- are chip descriptions there too (`kvasir/Devices/I2C/Adapters/MonoPanel.hpp`,
`TouchController.hpp`). They meet the concepts structurally: neither repository includes the
other, and their tests are kvasir_devices' (`test/display/`).

## Traits, and what you do not need

`Canvas<W, H, Traits>`: `DefaultTraits` (antialiased, linear light) is the quality
setting and the default. `FastTraits` turns antialiasing and gamma off for a slow core
or a canvas that only draws boxes and text; `MonoTraits` dithers coverage for a one-bit
panel. The performance machinery of this repository -- code placed in RAM
(`GFX_CODE_IN_RAM`), the profile (`GFX_PROFILE`), damage tracking and the glyph caches
inside `StripRenderer` -- is opt-in or invisible; none of it is needed to draw.

`GFX_ASSERT` (Config.hpp) traps where a page would otherwise draw the wrong thing in
silence: a `Path` past its capacity, a polygon over the traits' vertex limit, a
`Text::Line` that truncates. On unless `NDEBUG`, or as the build says (`GFX_ASSERTS=1`
or `0`).

## Tests

`test/gfx_tests.cpp` passes if it compiles: the suite is `static_assert`s over compile-time
renderings, plus a `main()` for the two run-time paths (`cmake -S . -B build && cmake --build
build && ctest --test-dir build`). It needs the DejaVu fonts on the host for the generated
faces.

## Files

```
Color.hpp      Rgb565 (wire order, fromHex / fromRgb888 / fromHsv, linear-light blend), Mono, Alpha
Geometry.hpp   Point, PointF, Rect, Disc, dial angles, the constexpr maths (cx::)
Config.hpp     Traits, GFX_ASSERT, placement and profiling macros
Painter.hpp    PainterBase: origin, clip, recording, pixels, spans, compositing
Shapes.hpp     Shapes: every rasteriser; Sector / Needle / Circle values
Images.hpp     Images: Image / Mask / AlphaMask and their draw functions, run-length pictures
Canvas.hpp     Painter, Canvas, MonoCanvas, AlphaCanvas, render / renderMask
Path.hpp       Path: moveTo / lineTo / arcTo / quadTo / cubicTo for fillPath
Rle.hpp        run-length images (RleRun / RleView / RleImage / RleLayer)
Bake.hpp       bake<W, H, draw>() and trim<>(): a static layer rendered by the compiler
Embed.hpp      rleHeader / rleFromBytes: run-length images from #embed
Text.hpp       everything below in one include
Typeface.hpp   Typeface<face, emoji, kerning>, Text::literal, Checked, Align / VAlign / Anchor
TextDraw.hpp   Text::draw, drawIn, Line, width / bounds
ArcText.hpp    Text::drawArc
Prerender.hpp  Text::prerender, prerenderIcon
TextCache.hpp  the glyph and icon run caches
Display.hpp    Display / MonoDisplay concepts, StripRenderer, FrameRenderer
Widgets.hpp    dial, ticks, legend, hBar
Theme.hpp      Theme: a palette by role; Themes::dark, Themes::light
Touch.hpp      Pointer, Event, Tracker (reports to events), classify (tap / swipe / long press)
Controls.hpp   Session and the controls: Button, HoldButton, Toggle, Checkbox, Slider, ArcSlider, Stepper, Segmented
fonts/         Sans14.hpp, a 14 px face to start with (src/gfx/fonts)
host/          BmpDisplay, writeBmp, writeRle: the PC side
```

A store of pixels is anything meeting the `Store` concept (`Pixel`, `TraitsType`,
`Width`, `Height`, `load`, `put`, `fillAll`) that derives from `Painter`; the three
canvases are the ones here.
