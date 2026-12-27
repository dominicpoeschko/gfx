#pragma once

#include "Canvas.hpp"
#include "Color.hpp"
#include "Config.hpp"
#include "Geometry.hpp"
#include "TextCache.hpp"
#include "Typeface.hpp"

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>
#include <utility>

#ifdef GFX_GLYPH_USAGE
    #include <vector>
#endif

#include <mcufont/Mcufont.hpp>

namespace gfx {

/// Text rendering into a canvas, on top of mcufont.
///
/// mcufont hands back a coverage value per pixel rather than a bit, so glyphs are
/// composited against whatever is already in the canvas instead of being stamped on as
/// solid pixels, and the compositing happens in linear light (Rgb565::blend): the
/// half-covered edge of white text on black is half the *light*, not half the code
/// value, which is the difference between text that reads as crisp and text that reads
/// as thin.
///
/// The pixel sink is a lambda passed by value, so the blend loop inlines into the decoder
/// rather than being reached through a function pointer.
///
/// Every coordinate is a screen coordinate and everything clips at the canvas edge, like
/// the other primitives. `y` is the top of the glyph box; the baseline sits
/// baseline(font) below it.
///
/// The entry point is `draw(canvas, at, text, colour, Anchor)`. What a draw function
/// accepts as text (the `Run` concept), and what each one proves:
///   Checked<F>        a literal checked against face F at compile time (Face::lit<"...">)
///   Line<F>           text composed at run time from Checked<F> fragments and numbers
///   Prerendered       a literal rendered by the compiler (Prerender.hpp)
///   std::string_view  run-time text, unchecked, with its Typeface: the escape hatch,
///                     counted by missing()
///   char const*       refused: a literal has to go through Face::lit<"..."> first
namespace Text {

    /// A line of text composed at run time -- a reading, a label with a number in it --
    /// that can only be made of pieces the face `F` is known to have: `Checked<F>`
    /// fragments and the digits, sign and point the number formatters emit (which the
    /// face is static_asserted to carry). The draw functions take it with the face
    /// implied, like a `Checked<F>`, so composed text is as checked as a literal.
    ///
    /// `pushUnchecked` is the one way in for text of unknown provenance; a glyph it
    /// brings that the face lacks is counted by missing() when drawn.
    ///
    /// Fixed capacity, no heap: a 48 character line is wider than any panel this is
    /// for, and one that overflows is a GFX_ASSERT (truncated without one).
    template<typename F, std::size_t Capacity>
    struct Line {
        using Font = F;

        static_assert(F::covers("0123456789-."),
                      "Text::Line needs the digits, '-' and '.' in its face for pushInt/pushFixed");

        std::array<char, Capacity> data{};
        std::size_t                len{};

        [[nodiscard]] constexpr std::string_view view() const { return {data.data(), len}; }

        [[nodiscard]] constexpr bool empty() const { return len == 0; }

        constexpr void clear() { len = 0; }

        /// A fragment checked against this line's face.
        constexpr void push(Checked<F> t) {
            for(auto const c : t.view()) { put(c); }
        }

        template<typename G>
        void push(Checked<G>)
          = delete("this fragment was checked against a different typeface than the line's");

        void push(char const*) = delete(
          "a string literal must be checked against its face first: write push(Fonts::X(\"...\"))");

        /// Another line of the same face.
        template<std::size_t N>
        constexpr void push(Line<F,
                                 N> const& other) {
            for(auto const c : other.view()) { put(c); }
        }

        /// Run-time text, unchecked.
        constexpr void pushUnchecked(std::string_view s) {
            for(auto const c : s) { put(c); }
        }

        /// One number as a line: `Fonts::Big::Line::number(v.speedKph, 0)` is the reading
        /// every gauge page draws.
        [[nodiscard]] static constexpr Line number(float v,
                                                   int   decimals) {
            Line l{};
            l.pushFixed(v, decimals);
            return l;
        }

        [[nodiscard]] static constexpr Line integer(int v) {
            Line l{};
            l.pushInt(v);
            return l;
        }

        /// Any int, INT_MIN included: the magnitude is taken unsigned.
        constexpr void pushInt(int v) {
            if(v < 0) { put('-'); }
            auto u = v < 0 ? 0U - static_cast<unsigned>(v) : static_cast<unsigned>(v);
            std::array<char, 12> tmp{};
            std::size_t          n{};
            do {
                tmp[n++] = static_cast<char>('0' + (u % 10U));
                u /= 10U;
            } while(u != 0U);
            while(n != 0) { put(tmp[--n]); }
        }

        /// `v` rounded to `decimals` places, e.g. pushFixed(2.456f, 1) -> "2.5". A
        /// magnitude past what fits an int at that scale is clamped there rather than
        /// wrapped (a reading is never that large; a bug that makes one should not print
        /// a wrong sign).
        constexpr void pushFixed(float v,
                                 int   decimals) {
            if(v < 0.0f) {
                put('-');
                v = -v;
            }
            auto scale = 1;
            for(int i = 0; i < decimals; ++i) { scale *= 10; }
            constexpr float max = 2147483520.0f;   // the largest float below INT_MAX
            auto const      scaled
              = static_cast<int>(std::min((v * static_cast<float>(scale)) + 0.5f, max));
            pushInt(scaled / scale);
            if(decimals > 0) {
                put('.');
                auto const rem = scaled % scale;
                for(int i = decimals - 1; i >= 0; --i) {
                    auto p = 1;
                    for(int k = 0; k < i; ++k) { p *= 10; }
                    put(static_cast<char>('0' + ((rem / p) % 10)));
                }
            }
        }

    private:
        constexpr void put(char c) {
            GFX_ASSERT(len < data.size());
            if(len < data.size()) { data[len++] = c; }
        }
    };

    /// Glyphs that fell back to the face's substitute because the text asked for one the
    /// face lacks: the run-time safety net under the compile-time check, for text that
    /// reaches draw() as a std::string_view. The host renderer fails its check on a
    /// non-zero count; the target logs it.
    struct Missing {
        std::uint32_t           count{};
        std::array<char32_t, 8> last{};   ///< the first eight code points seen missing
        /// Glyphs the face has but the call could not draw (an emoji in arc text): not
        /// missing, and not drawn.
        std::uint32_t skipped{};

        [[nodiscard]] std::size_t recorded() const {
            return count < last.size() ? count : last.size();
        }
    };

    inline Missing missing_{};

    [[nodiscard]] inline Missing const& missing() { return missing_; }

    inline void resetMissing() { missing_ = {}; }

#ifdef GFX_GLYPH_USAGE
    /// Host only (GFX_GLYPH_USAGE): every code point drawn, per face and per emoji font,
    /// keyed by the font's short name. What `render_pages --glyphs` reports, so that a
    /// commissioned panel can trim its faces to the glyphs its pages draw.
    struct GlyphUsage {
        struct Font {
            std::string_view      name;
            std::vector<char32_t> used;   ///< sorted, unique
        };

        std::vector<Font> fonts;

        void note(std::string_view name,
                  char32_t         c) {
            auto it = std::ranges::find(fonts, name, &Font::name);
            if(it == fonts.end()) { it = fonts.insert(fonts.end(), Font{name, {}}); }
            auto const pos = std::ranges::lower_bound(it->used, c);
            if(pos == it->used.end() || *pos != c) { it->used.insert(pos, c); }
        }

        [[nodiscard]] Font const* find(std::string_view name) const {
            auto const it = std::ranges::find(fonts, name, &Font::name);
            return it == fonts.end() ? nullptr : &*it;
        }
    };

    inline GlyphUsage& glyphUsage() {
        static GlyphUsage u{};
        return u;
    }
#endif

    namespace Detail {
        /// The two side effects of drawing, skipped inside a constant evaluation (where
        /// a missing glyph has already been refused at the literal).
        constexpr void noteMissing(char32_t c) {
            if !consteval {
                if(missing_.count < missing_.last.size()) { missing_.last[missing_.count] = c; }
                ++missing_.count;
            }
        }

        constexpr void noteSkipped() {
            if !consteval { ++missing_.skipped; }
        }

        constexpr void noteUsed([[maybe_unused]] char const* font,
                                [[maybe_unused]] char32_t    c) {
            if !consteval {
#ifdef GFX_GLYPH_USAGE
                glyphUsage().note(font, c);
#endif
            }
        }

        /// mcufont::characterWidth (the face's fallback for a missing glyph) with the glyph looked up
        /// once, noted as used, or as missing. Looking it up a second time for the width also let
        /// g++ -O3 warn (-Warray-bounds) about the guarded glyph offset of a missing one.
        template<typename F>
        constexpr int noteWidth(F const& face,
                                char32_t c) {
            std::uint8_t width = face.width(c);
            if(width == 0) {
                noteMissing(c);
                width = face.width(face.metrics.fallback);
            }
            noteUsed(face.metrics.shortName, c);
            return width;
        }

        template<typename T,
                 typename F>
        constexpr void sameFace() {
            static_assert(std::same_as<std::remove_cvref_t<T>, F>,
                          "this text was checked against a different typeface");
        }

        /// The number of lines in `text`: one more than its newlines.
        constexpr int lineCount(std::string_view text) {
            return forEachLine(text, [](std::string_view, int) {});
        }

        /// The y of the glyph-box top for a block of `lines` lines anchored at `y` with
        /// `valign`.
        template<typename T>
        constexpr int topFor(T const&,
                             int    y,
                             int    lines,
                             VAlign valign) {
            auto const h = T::blockHeight(lines);
            switch(valign) {
            case VAlign::top:      return y;
            case VAlign::middle:   return y - (h / 2);
            case VAlign::baseline: return y - T::baseline();
            case VAlign::bottom:   return y - h;
            }
            return y;
        }

        /// The x the drawing routine starts from for a run of `w` pixels.
        constexpr int leftFor(int   x,
                              int   w,
                              Align align) {
            return align == Align::left ? x : align == Align::centre ? x - (w / 2) : x - w;
        }

    }   // namespace Detail

    /// Vertical advance between baselines.
    template<typename T>
    constexpr int lineHeight(T const&) {
        return T::lineHeight();
    }

    /// Height of the glyph box.
    template<typename T>
    constexpr int height(T const&) {
        return T::height();
    }

    /// The baseline, measured down from the top of the glyph box.
    template<typename T>
    constexpr int baseline(T const&) {
        return T::baseline();
    }

    /// Width of one line of `text` in pixels, without drawing it (Typeface::measure).
    /// Stops at the first '\n'.
    template<typename T>
    constexpr int width(T const&,
                        std::string_view text) {
        return T::measure(text);
    }

    template<typename T>
    constexpr int width(T const&,
                        char const*)
      = delete("a string literal must be checked against its face first: write Face::lit<\"...\">");

    /// The rectangle a draw() of `text` at `at` with `align` covers (defined with the
    /// other measures below; the drawing routine records it).
    template<typename T>
    constexpr Rect bounds(T const&         font,
                          std::string_view text,
                          Point            at,
                          Align            align = Align::left);

    namespace Detail {
        /// The one drawing routine. `firstWidth` is the first line's width when the
        /// caller already knows it (a Checked literal), or -1 to measure.
        template<typename Canvas,
                 typename T>
        constexpr int drawLinesImpl(Canvas&                canvas,
                                    int                    x,
                                    int                    y,
                                    T const&               font,
                                    std::string_view       text,
                                    typename Canvas::Pixel colour,
                                    Align                  align,
                                    int                    firstWidth,
                                    VAlign                 valign,
                                    int                    lines);

        template<typename Canvas,
                 typename T>
        constexpr int drawLines(Canvas&                canvas,
                                int                    x,
                                int                    y,
                                T const&               font,
                                std::string_view       text,
                                typename Canvas::Pixel colour,
                                Align                  align,
                                int                    firstWidth,
                                VAlign                 valign = VAlign::top,
                                int                    lines  = 0) {
#ifdef GFX_PROFILE
            if !consteval {
                GFX_PROFILE_SCOPE(ProfileText);
                return drawLinesImpl(canvas,
                                     x,
                                     y,
                                     font,
                                     text,
                                     colour,
                                     align,
                                     firstWidth,
                                     valign,
                                     lines);
            }
#endif
            return drawLinesImpl(canvas,
                                 x,
                                 y,
                                 font,
                                 text,
                                 colour,
                                 align,
                                 firstWidth,
                                 valign,
                                 lines);
        }

        template<typename Canvas,
                 typename T>
        GFX_HOT constexpr int drawLinesImpl(Canvas&                canvas,
                                            int                    x,
                                            int                    y,
                                            T const&               font,
                                            std::string_view       text,
                                            typename Canvas::Pixel colour,
                                            Align                  align,
                                            int                    firstWidth,
                                            VAlign                 valign,
                                            int                    lines) {
            auto const& face  = T::face();
            auto const* emoji = T::emoji();
            // Asked of the type, not as `emoji != nullptr`: this function runs at compile time too (prerender), and
            // gcc's null checks cannot constant-evaluate an object's address compared with null (Typeface::hasEmoji).
            constexpr bool hasEmoji = T::hasEmoji;
            auto const     fh       = static_cast<int>(face.metrics.height);

            if(valign != VAlign::top) {
                y = topFor(font, y, lines > 0 ? lines : lineCount(text), valign);
            }

            if !consteval {
                if(canvas.recording()) {
                    // The whole block as one command: its box (emoji can reach above the
                    // glyph box, so a cell's height of slack on top), the text's bytes,
                    // the face and the colour.
                    auto const box = bounds(font, text, Point{x, y}, align);
                    auto const up  = hasEmoji ? static_cast<int>(emoji->metrics.height) : 0;
                    auto const h   = Canvas::hashOf(Op::text,
                                                    static_cast<void const*>(&face),
                                                    x,
                                                    y,
                                                    colour,
                                                    align,
                                                    valign);
                    canvas.recordCommand(
                      Rect{box.x - 1, box.y - up, box.w + 2, box.h + up},
                      ::gfx::Detail::hashBytes(h,
                                               std::span<std::uint8_t const>{
                                                 reinterpret_cast<std::uint8_t const*>(text.data()),
                                                 text.size()}));
                    return box.x + (align == Align::left ? box.w : 0)
                         + (align == Align::centre ? box.w / 2 : 0);
                }
            }

            // The pixel sinks are named types rather than lambdas so they can carry
            // GFX_HOT: the decoder calls them per run, and a lambda the decoder did not
            // inline was the one piece of the text path left executing from flash.
            struct Sink {
                Canvas&                   canvas;
                typename Canvas::Prepared fg;   // the text colour, linearised once

                GFX_HOT constexpr void operator()(std::int16_t px0,
                                                  std::int16_t py,
                                                  std::uint8_t count,
                                                  std::uint8_t alpha) const {
                    if(alpha == 0) { return; }
                    canvas.blendRun(static_cast<int>(px0), static_cast<int>(py), count, fg, alpha);
                }
            } sink{canvas, Canvas::prepare(colour)};

            /// Emoji carry their own colour per run, so the glyph's palette wins over the
            /// text colour.
            struct ColourSink {
                Canvas& canvas;

                GFX_HOT constexpr void operator()(std::int16_t  px0,
                                                  std::int16_t  py,
                                                  std::uint8_t  count,
                                                  std::uint8_t  alpha,
                                                  std::uint16_t rgb) const {
                    if(alpha == 0) { return; }
                    auto const c = Canvas::Pixel::fromRgb565(Rgb565::fromRaw(rgb));
                    canvas.blendRun(static_cast<int>(px0), static_cast<int>(py), count, c, alpha);
                }
            } colourSink{canvas};

            int penX = x;
            while(true) {
                auto const line = firstLine(text);

                if(align != Align::left) {
                    auto const w = firstWidth >= 0 ? firstWidth : width(font, line);
                    penX         = align == Align::centre ? x - (w / 2) : x - w;
                } else {
                    penX = x;
                }
                firstWidth = -1;

                // A line that misses the canvas entirely only contributes its width (the
                // return value), which is one measure, not a walk of its glyphs: a page is
                // drawn once per strip, and a line is in one or two of them.
                bool const visible = canvas.coversRows(y, fh);
                // An emoji cell sits on the baseline and can reach above the text box.
                bool const emojiVisible
                  = hasEmoji
                 && canvas.coversRows(y + static_cast<int>(face.metrics.baselineY)
                                        - static_cast<int>(emoji->metrics.height),
                                      static_cast<int>(emoji->metrics.height));
                if(!visible && !emojiVisible) {
                    penX += width(font, line);
                } else {
                    char32_t prev = noKern;
                    for(char32_t const c : mcufont::Utf8View{line}) {
                        if(hasEmoji && emoji->contains(c)) {
                            noteUsed(emoji->metrics.shortName, c);
                            // Sit the emoji cell on the text baseline rather than at the text
                            // box's top, so it lines up with the glyphs around it.
                            auto const eh = static_cast<int>(emoji->metrics.height);
                            auto const ey = y + static_cast<int>(face.metrics.baselineY) - eh;
                            auto const cw = static_cast<int>(emoji->width(c));
                            if(canvas.coversRows(ey, eh) && penX + cw > canvas.left()
                               && penX < canvas.right())
                            {
                                using IconCache = IconRunCache<typename Canvas::Pixel,
                                                               typename Canvas::TraitsType>;
                                bool drawn      = false;
                                if constexpr(IconCache::enabled) {
                                    if !consteval {
                                        if(!IconCache::replay(emoji, c, penX, ey, colourSink)) {
                                            IconCache::record(*emoji, c, penX, ey, colourSink);
                                        }
                                        drawn = true;
                                    }
                                }
                                if(!drawn) {
                                    emoji->render(static_cast<std::int16_t>(penX),
                                                  static_cast<std::int16_t>(ey),
                                                  c,
                                                  colourSink);
                                }
                            }
                            penX += cw;
                            prev = noKern;
                            continue;
                        }

                        if(prev != noKern) { penX += T::kerning(prev, c); }

                        // Skipping glyphs that fall entirely outside saves the decoder work; the
                        // sink clips the partially visible ones.
                        int const cw = noteWidth(face, c);
                        if(visible && penX + cw > canvas.left() && penX < canvas.right()) {
                            using Cache
                              = GlyphRunCache<typename Canvas::Pixel, typename Canvas::TraitsType>;
                            bool drawn = false;
                            if constexpr(Cache::enabled) {
                                if !consteval {
                                    if(!Cache::replay(&face, c, penX, y, sink)) {
                                        Cache::record(face, c, penX, y, sink);
                                    }
                                    drawn = true;
                                }
                            }
                            if(!drawn) {
                                mcufont::renderCharacter(face,
                                                         static_cast<std::int16_t>(penX),
                                                         static_cast<std::int16_t>(y),
                                                         c,
                                                         sink);
                            }
                        }
                        penX += cw;
                        prev = c;
                    }
                }

                if(line.size() == text.size()) { break; }
                text.remove_prefix(line.size() + 1);
                y += static_cast<int>(face.metrics.lineHeight);
            }
            return penX;
        }
    }   // namespace Detail

    /// Text a draw function takes with the face implied: a checked literal (`Checked<F>`)
    /// or a line composed at run time (`Line<F>`): a `Font`, a `view()`, and, where the
    /// literal was measured at compile time, a `width`.
    template<typename T>
    concept Run = requires(T const& t) {
        typename T::Font;
        { t.view() } -> std::convertible_to<std::string_view>;
    };

    namespace Detail {
        /// The first line's width when the run knows it (a literal), else -1: measure.
        template<Run T>
        constexpr int knownWidth(T const& t) {
            if constexpr(requires { t.width; }) {
                return t.width;
            } else {
                return -1;
            }
        }

        template<Run T>
        constexpr int knownLines(T const& t) {
            if constexpr(requires { t.lines; }) {
                return t.lines;
            } else {
                return 0;
            }
        }
    }   // namespace Detail

    /// The width of a run: a literal's is a constant, a line's is measured.
    template<Run T>
    constexpr int width(T const& t) {
        if constexpr(requires { t.width; }) {
            return t.width;
        } else {
            return T::Font::measure(t.view());
        }
    }

    /// ... with the face named as well, which has to be the run's.
    template<typename F,
             Run T>
    constexpr int width(F const&,
                        T const& t) {
        Detail::sameFace<F, typename T::Font>();
        return width(t);
    }

    /// The rectangle a draw() of `text` at `at` with `align` covers: every line's glyph
    /// box, the widest line deciding the width. For touch targets and layout checks; it
    /// draws nothing.
    template<typename T>
    constexpr Rect bounds(T const&         font,
                          std::string_view text,
                          Point            at,
                          Align            align) {
        int        w{};
        auto const lines = Detail::forEachLine(text, [&](std::string_view line, int) {
            w = std::max(w, width(font, line));
        });
        return {Detail::leftFor(at.x, w, align), at.y, w, T::blockHeight(lines)};
    }

    template<Run T>
    constexpr Rect bounds(T const& t,
                          Point    at,
                          Align    align = Align::left) {
        if constexpr(requires { t.maxWidth; }) {
            return {Detail::leftFor(at.x, t.maxWidth, align), at.y, t.maxWidth, t.height()};
        } else {
            return bounds(typename T::Font{}, t.view(), at, align);
        }
    }

    // ------------------------------------------------------------------ at a point

    /// The entry point: `text` at `at`, placed by `anchor`; '\n' starts a new line,
    /// aligned the same way on the same x. Returns the x just past the last glyph of the
    /// last line, so left-aligned calls chain.
    ///
    /// `text` is a run (a checked literal, a composed line) with its face implied, or run-
    /// time text with its face named, or a run with its face named as well (it has to be
    /// the same one). A bare literal is refused: the compiler points at the call and says
    /// why.
    template<typename Canvas,
             Run T>
    constexpr int draw(Canvas&                canvas,
                       Point                  at,
                       T const&               text,
                       typename Canvas::Pixel colour,
                       Anchor                 anchor = Anchor::topLeft()) {
        return Detail::drawLines(canvas,
                                 at.x,
                                 at.y,
                                 typename T::Font{},
                                 text.view(),
                                 colour,
                                 anchor.align,
                                 Detail::knownWidth(text),
                                 anchor.valign,
                                 Detail::knownLines(text));
    }

    /// Run-time text, with its face.
    template<typename Canvas,
             typename F>
    constexpr int draw(Canvas&                canvas,
                       Point                  at,
                       F const&               font,
                       std::string_view       text,
                       typename Canvas::Pixel colour,
                       Anchor                 anchor = Anchor::topLeft()) {
        return Detail::drawLines(canvas,
                                 at.x,
                                 at.y,
                                 font,
                                 text,
                                 colour,
                                 anchor.align,
                                 -1,
                                 anchor.valign);
    }

    /// A run with its face named as well: they have to be the same one.
    template<typename Canvas,
             typename F,
             Run T>
    constexpr int draw(Canvas& canvas,
                       Point   at,
                       F const&,
                       T const&               text,
                       typename Canvas::Pixel colour,
                       Anchor                 anchor = Anchor::topLeft()) {
        Detail::sameFace<F, typename T::Font>();
        return draw(canvas, at, text, colour, anchor);
    }

    template<typename Canvas>
    int draw(Canvas&,
             Point,
             char const*,
             typename Canvas::Pixel,
             Anchor = Anchor::topLeft())
      = delete("a string literal must be checked against its face first: write Face::lit<\"...\">");

    template<typename Canvas>
    int draw(Canvas&,
             Point,
             std::string_view,
             typename Canvas::Pixel,
             Anchor = Anchor::topLeft())
      = delete("run-time text needs its face: draw(canvas, at, Face{}, text, colour, anchor)");

    template<typename Canvas,
             typename F>
    int draw(Canvas&,
             Point,
             F const&,
             char const*,
             typename Canvas::Pixel,
             Anchor = Anchor::topLeft())
      = delete("a string literal must be checked against its face first: write Face::lit<\"...\">");

    /// A pictogram centred on a point. An emoji sits on its typeface's baseline, so
    /// drawing one at the y a shape is centred on puts it a whole cell too high; this
    /// takes the emoji cell's height and the face's baseline into account. The typeface
    /// has to carry an emoji font.
    template<typename Canvas,
             typename F>
    constexpr int drawIcon(Canvas&                canvas,
                           Point                  centre,
                           Checked<F>             icon,
                           typename Canvas::Pixel colour) {
        static_assert(F::hasEmoji, "drawIcon needs a typeface that carries an emoji font");
        auto const eh = static_cast<int>(F::emoji()->metrics.height);
        return draw(canvas,
                    Point{centre.x, centre.y + (eh / 2) - F::baseline()},
                    icon,
                    colour,
                    Anchor::top());
    }

    // ------------------------------------------------------------------ anchored in a box

    namespace Detail {
        constexpr int anchorX(Rect const& r,
                              Align       align) {
            return align == Align::left   ? r.x
                 : align == Align::centre ? r.x + (r.w / 2)
                                          : r.right();
        }

        constexpr int anchorY(Rect const& r,
                              VAlign      valign) {
            return valign == VAlign::top    ? r.y
                 : valign == VAlign::middle ? r.y + (r.h / 2)
                                            : r.bottom();
        }
    }   // namespace Detail

    /// Draw `text` anchored in `box`: horizontally at its left edge, centre or right edge,
    /// vertically at its top, middle or bottom (`baseline` puts the baseline on the bottom
    /// edge). Nothing is clipped to the box; use the canvas's clip for that. `text` is
    /// anything draw() takes at a point.
    template<typename Canvas,
             typename Txt>
        requires requires(Canvas&                c,
                          Txt const&             t,
                          typename Canvas::Pixel p) { draw(c, Point{}, t, p, Anchor{}); }
    constexpr int drawIn(Canvas&                canvas,
                         Rect const&            box,
                         Txt const&             text,
                         typename Canvas::Pixel colour,
                         Align                  align  = Align::centre,
                         VAlign                 valign = VAlign::middle) {
        return draw(canvas,
                    Point{Detail::anchorX(box, align), Detail::anchorY(box, valign)},
                    text,
                    colour,
                    Anchor{align, valign});
    }

    /// Run-time text in a box, with its face.
    template<typename Canvas,
             typename F>
    constexpr int drawIn(Canvas&                canvas,
                         Rect const&            box,
                         F const&               font,
                         std::string_view       text,
                         typename Canvas::Pixel colour,
                         Align                  align  = Align::centre,
                         VAlign                 valign = VAlign::middle) {
        return draw(canvas,
                    Point{Detail::anchorX(box, align), Detail::anchorY(box, valign)},
                    font,
                    text,
                    colour,
                    Anchor{align, valign});
    }

    template<typename Canvas>
    int drawIn(Canvas&,
               Rect const&,
               char const*,
               typename Canvas::Pixel,
               Align  = Align::centre,
               VAlign = VAlign::middle)
      = delete("a string literal must be checked against its face first: write Face::lit<\"...\">");

    template<typename Canvas,
             typename F>
    int drawIn(Canvas&,
               Rect const&,
               F const&,
               char const*,
               typename Canvas::Pixel,
               Align  = Align::centre,
               VAlign = VAlign::middle)
      = delete("a string literal must be checked against its face first: write Face::lit<\"...\">");
}   // namespace Text

}   // namespace gfx
