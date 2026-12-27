#pragma once

#include "Color.hpp"
#include "Config.hpp"
#include "Geometry.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <type_traits>

namespace gfx {

/// What a page draws, as a list of commands: for every primitive its screen bounding box
/// and a hash of its arguments. A canvas in recording mode (Painter::record()) fills one
/// instead of painting; the renderer diffs it against the previous frame's to find the
/// strips that can have changed (Display.hpp, StripRenderer TrackDamage). Twelve bytes a
/// command; a page that records more than `Capacity` marks itself as changed everywhere.
struct Command {
    std::uint32_t hash;
    std::int16_t  x0;   ///< inclusive
    std::int16_t  y0;
    std::int16_t  x1;   ///< exclusive
    std::int16_t  y1;
};

template<std::size_t Capacity = 1024>
struct CommandList {
    std::array<Command, Capacity> commands{};
    std::uint32_t                 count{};
    bool                          overflow{};

    GFX_RAM constexpr void clear() {
        count    = 0;
        overflow = false;
    }

    constexpr void push(Command const& c) {
        if(count < Capacity) {
            commands[count++] = c;
        } else {
            overflow = true;
        }
    }
};

/// Every primitive that records a command, by name: the op the command's hash starts
/// from, so two primitives with the same arguments never look alike to the damage diff.
/// Add a primitive here, not as a literal at its call site.
enum class Op : std::uint8_t {
    pixel            = 1,
    blendPixel       = 2,
    blendRun         = 3,
    clear            = 4,
    hLine            = 5,
    vLine            = 6,
    fillRect         = 7,
    rect             = 8,
    sector           = 9,
    circle           = 10,
    convex           = 11,
    line             = 12,
    dashedLine       = 13,
    ellipse          = 14,
    roundRect        = 15,
    roundRectOutline = 16,
    gradient         = 17,
    image            = 18,
    imageKeyed       = 19,
    mask             = 20,
    alphaMask        = 21,
    rle              = 22,
    alphaMaskRotated = 23,
    polyline         = 24,
    path             = 25,
    fan              = 27,
    text             = 100,
    arcText          = 101,
};

namespace Detail {
    /// A small mixing hash over the bytes of trivially copyable arguments: what tells one
    /// frame's command from the last frame's. Not for constant evaluation of floats'
    /// bytes, but nothing records at compile time.
    constexpr std::uint32_t hashMix(std::uint32_t h,
                                    std::uint32_t v) {
        h ^= v + 0x9E3779B9U + (h << 6U) + (h >> 2U);
        return h;
    }

    inline std::uint32_t hashBytes(std::uint32_t                 h,
                                   std::span<std::uint8_t const> v);

    // Every byte of a T belongs to its value, so a hash of the bytes is a hash of the value: padding bytes have no
    // value to hash ([basic.types.general]) - a strip redrawn without need, or not redrawn. Integers, enums and
    // structs of them say it through std::has_unique_object_representations; a float has no padding either (its two
    // zeros and its NaNs hash differently, which costs a redraw at most), and a struct of floats is named here.
    template<typename T>
    inline constexpr bool hashedByItsBytes
      = std::has_unique_object_representations_v<T> || std::is_floating_point_v<T>;
    template<>
    inline constexpr bool hashedByItsBytes<PointF> = sizeof(PointF) == 2 * sizeof(float);

    template<typename T>
        requires std::is_trivially_copyable_v<T>
    std::uint32_t hashValue(std::uint32_t h,
                            T const&      v) {
        static_assert(
          hashedByItsBytes<T>,
          "a hashed argument has no padding: hash its members, or name it in hashedByItsBytes");
        auto const bytes = std::bit_cast<std::array<std::uint8_t, sizeof(T)>>(v);
        return hashBytes(h, bytes);
    }

    template<typename T>
    std::uint32_t hashValue(std::uint32_t      h,
                            std::span<T const> v) {
        // A span's identity: images and tables are constants, so what they are is where
        // they are. A vertex list is hashed by value below.
        h = hashMix(h, static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(v.data())));
        return hashMix(h, static_cast<std::uint32_t>(v.size()));
    }

    inline std::uint32_t hashPoints(std::uint32_t           h,
                                    std::span<PointF const> v) {
        for(auto const& pt : v) { h = hashValue(h, pt); }
        return h;
    }

    inline std::uint32_t hashBytes(std::uint32_t                 h,
                                   std::span<std::uint8_t const> v) {
        std::uint32_t w = 0;
        for(std::size_t i = 0; i < v.size(); ++i) {
            w = (w << 8U) | v[i];
            if((i & 3U) == 3U || i + 1 == v.size()) {
                h = hashMix(h, w);
                w = 0;
            }
        }
        return hashMix(h, static_cast<std::uint32_t>(v.size()));
    }

    template<typename... A>
    GFX_RAM std::uint32_t hashArgs(std::uint32_t op,
                                   A const&... a) {
        std::uint32_t h = hashMix(0x811C9DC5U, op);
        ((h = hashValue(h, a)), ...);
        return h;
    }

    template<typename... A>
    GFX_RAM std::uint32_t hashArgs(Op op,
                                   A const&... a) {
        return hashArgs(static_cast<std::uint32_t>(op), a...);
    }
}   // namespace Detail

/// What a pixel store provides to the painter layers: its pixel type and traits, its
/// size, and load / put at local coordinates (and fillAll). A store may add `store()`
/// (a reference to a whole pixel), `fillRow()` (a contiguous row fill) and
/// `rowPointer()`; the rasterisers use them when they are there.
template<typename S>
concept Store = Pixel<typename S::Pixel> && Traits<typename S::TraitsType>
             && requires(S& s, S const& cs, int x, int y, typename S::Pixel p) {
                    { S::width } -> std::convertible_to<int>;
                    { S::height } -> std::convertible_to<int>;
                    { cs.load(x, y) } -> std::same_as<typename S::Pixel>;
                    s.put(x, y, p);
                    s.fillAll(p);
                };

/// The drawing primitives, as three mix-in layers over any pixel store: PainterBase
/// (this file: origin, clip, recording, pixels, spans, compositing), Shapes (Shapes.hpp:
/// the rasterisers) and Images (Images.hpp: images, masks, run-length pictures). A store
/// derives from `Painter` (Canvas.hpp) and provides `Pixel`, `TraitsType`, `width`,
/// `height`, `load(lx, ly)` and `put(lx, ly, p)` at *local* coordinates, and `fillAll(p)`
/// (the `Store` concept). Every primitive takes the store as an explicit object parameter
/// (`this Self& self`), so the layers are plain classes: no CRTP, no `Pixel` handed down
/// because the derived class is incomplete, and a canvas type is one struct with three
/// aliases.
///
/// Everything a caller sees works in *screen* coordinates: the canvas has an origin, and
/// a canvas of 48 rows whose origin is (0, 240) is rows 240..287 of the screen. Pages
/// therefore draw in one coordinate system whatever the renderer is doing behind them --
/// one full-screen buffer, strips of 48, strips of 8 -- and a page that draws differently
/// depending on how it was stripped is a bug the host renderer can catch.
///
/// Every primitive clips. Drawing off the edge is a no-op, not undefined behaviour:
/// animation code that has to bounds-check every call before making it tends to grow
/// bugs in the bounds checks instead.
///
/// The pixel type (Rgb565, Mono or Alpha) and the traits (Config.hpp: antialiasing,
/// linear-light blending, dithering, the polygon vertex limit) are the store's, decided
/// at compile time per canvas type.
class PainterBase {
protected:
    // The state, written through the store by every layer (`self.originX_`): protected
    // rather than private so that Shapes and Images reach it the same way this class does.
    int originX_{};
    int originY_{};

    // The clip rectangle, in screen coordinates, and whether one is set.
    Rect clip_{};
    bool clipped_{};

    // How far the clip pulls each edge of the canvas in, in pixels, never negative:
    // what every primitive draws within is the canvas less these. Cached so that the
    // per-pixel tests cost what they did without a clip, and kept as insets rather than
    // as absolute edges so that a canvas's zero-initialised state is "unclipped" -- a
    // static strip buffer with a non-zero member is copied out of flash at boot, all
    // 44 KB of it. Set by origin() and clip().
    int insetL_{};
    int insetT_{};
    int insetR_{};
    int insetB_{};

    // Recording mode: the canvas stands in for the whole screen (`recordH_` rows from
    // origin 0) and every primitive appends to `record_` instead of painting.
    CommandList<>* record_{};
    int            recordH_{};

    /// The height this canvas answers for: its own, or the screen's while recording.
    template<typename Self>
    [[nodiscard]] constexpr int canvasHeight(this Self const& self) {
        return self.record_ != nullptr ? self.recordH_ : Self::height;
    }

    template<Store Self>
    constexpr void recompute(this Self& self) {
        if(!self.clipped_) {
            self.insetL_ = self.insetT_ = self.insetR_ = self.insetB_ = 0;
            return;
        }
        constexpr int w = Self::width;
        int const     h = self.canvasHeight();
        self.insetL_    = std::clamp(self.clip_.x - self.originX_, 0, w);
        self.insetT_    = std::clamp(self.clip_.y - self.originY_, 0, h);
        self.insetR_    = std::clamp(self.originX_ + w - self.clip_.right(), 0, w - self.insetL_);
        self.insetB_    = std::clamp(self.originY_ + h - self.clip_.bottom(), 0, h - self.insetT_);
    }

    /// Where this canvas sits on the screen: the screen coordinate of its pixel (0, 0).

public:
    template<Store Self>
    constexpr void origin(this Self& self,
                          int        x,
                          int        y) {
        self.originX_ = x;
        self.originY_ = y;
        self.recompute();
    }

    template<Store Self>
    constexpr void origin(this Self& self,
                          Point      p) {
        self.origin(p.x, p.y);
    }

    template<typename Self>
    [[nodiscard]] constexpr Point origin(this Self const& self) {
        return {self.originX_, self.originY_};
    }

    /// The screen rectangle this canvas covers, clip or no clip.
    template<typename Self>
    [[nodiscard]] constexpr Rect bounds(this Self const& self) {
        return {self.originX_, self.originY_, Self::width, self.canvasHeight()};
    }

    // ------------------------------------------------------------------ recording
    //
    // Damage tracking. The renderer draws a page once into a canvas in recording mode:
    // nothing is painted, every primitive appends its screen bounding box and a hash of
    // its arguments to a CommandList. Diffed against the previous frame's list, the
    // commands that changed say which strips need drawing and sending; the rest of the
    // panel keeps what it shows. A page needs no change for this: it draws in screen
    // coordinates as always, and while recording the canvas answers for the whole screen.

    /// Record into `list` on behalf of a screen of `screenH` rows (this canvas's width).
    template<Store Self>
    constexpr void record(this Self&     self,
                          CommandList<>* list,
                          int            screenH) {
        self.record_  = list;
        self.recordH_ = screenH;
        self.originX_ = 0;
        self.originY_ = 0;
        self.clipped_ = false;
        self.recompute();
    }

    /// Back to painting.
    template<Store Self>
    constexpr void stopRecording(this Self& self) {
        self.record_  = nullptr;
        self.recordH_ = 0;
        self.recompute();
    }

    template<typename Self>
    [[nodiscard]] constexpr bool recording(this Self const& self) {
        return self.record_ != nullptr;
    }

    /// Append a command: `r` in screen coordinates (clipped to what is drawable), with
    /// the hash of what would be drawn. A primitive calls this and returns.
    template<Store Self>
    GFX_RAM constexpr void recordCommand(this Self&    self,
                                         Rect const&   r,
                                         std::uint32_t hash) {
        if(self.record_ == nullptr) { return; }
        auto const c = r.intersect(
          Rect{self.left(), self.top(), self.right() - self.left(), self.bottom() - self.top()});
        if(c.empty()) { return; }
        self.record_->push(Command{hash,
                                   static_cast<std::int16_t>(c.x),
                                   static_cast<std::int16_t>(c.y),
                                   static_cast<std::int16_t>(c.right()),
                                   static_cast<std::int16_t>(c.bottom())});
    }

    /// The hash of a primitive's arguments, for recordCommand(): the op it is, then
    /// what it was given.
    template<typename... A>
    [[nodiscard]] static std::uint32_t hashOf(std::uint32_t op,
                                              A const&... a) {
        return Detail::hashArgs(op, a...);
    }

    template<typename... A>
    [[nodiscard]] static std::uint32_t hashOf(Op op,
                                              A const&... a) {
        return Detail::hashArgs(op, a...);
    }

    /// The prologue of every primitive: while recording, append the command (`box` in
    /// screen coordinates, the hash of `op` and the arguments) and say so, and the
    /// primitive returns; otherwise false, and it paints.
    template<Store Self,
             typename... A>
    GFX_RAM constexpr bool recordOr(this Self&  self,
                                    Op          op,
                                    Rect const& box,
                                    A const&... a) {
        if(!self.recording()) { return false; }
        self.recordCommand(box, hashOf(op, a...));
        return true;
    }

    /// The box of a circle of `r` about `c`, one pixel of slack for the soft edge.
    [[nodiscard]] static constexpr Rect circleBox(PointF c,
                                                  float  r) {
        auto const x0 = static_cast<int>(cx::floor(c.x - r)) - 1;
        auto const y0 = static_cast<int>(cx::floor(c.y - r)) - 1;
        auto const x1 = static_cast<int>(cx::ceil(c.x + r)) + 2;
        auto const y1 = static_cast<int>(cx::ceil(c.y + r)) + 2;
        return {x0, y0, x1 - x0, y1 - y0};
    }

    [[nodiscard]] static constexpr Rect pointsBox(std::span<PointF const> pts) {
        if(pts.empty()) { return {}; }
        float x0 = pts[0].x;
        float x1 = x0;
        float y0 = pts[0].y;
        float y1 = y0;
        for(auto const& p : pts) {
            x0 = std::min(x0, p.x);
            x1 = std::max(x1, p.x);
            y0 = std::min(y0, p.y);
            y1 = std::max(y1, p.y);
        }
        auto const ix0 = static_cast<int>(cx::floor(x0)) - 1;
        auto const iy0 = static_cast<int>(cx::floor(y0)) - 1;
        auto const ix1 = static_cast<int>(cx::ceil(x1)) + 2;
        auto const iy1 = static_cast<int>(cx::ceil(y1)) + 2;
        return {ix0, iy0, ix1 - ix0, iy1 - iy0};
    }

    // ------------------------------------------------------------------------ clipping
    //
    // A clip rectangle confines every primitive to a box: a list that must not run past
    // its panel, a plot that must not leave its axes, a sub-gauge drawn by code that
    // knows nothing about the page around it. It is given in screen coordinates like
    // everything else, so it survives stripping: a strip that misses the box draws
    // nothing, one that crosses it draws its share. Clips nest by intersection. The
    // renderer clears the clip before each strip, so a page that forgets cannot leak
    // one into the next.

    /// Confine drawing to `r`, intersected with any clip already in force.
    template<Store Self>
    constexpr void clip(this Self&  self,
                        Rect const& r) {
        self.clip_    = self.clipped_ ? self.clip_.intersect(r) : r;
        self.clipped_ = true;
        self.recompute();
    }

    /// Remove the clip: the whole canvas draws again.
    template<Store Self>
    constexpr void unclip(this Self& self) {
        self.clipped_ = false;
        self.recompute();
    }

    /// The clip in force, or the canvas bounds when there is none.
    template<typename Self>
    [[nodiscard]] constexpr Rect clip(this Self const& self) {
        return self.clipped_ ? self.clip_ : self.bounds();
    }

    template<typename Self>
    [[nodiscard]] constexpr bool isClipped(this Self const& self) {
        return self.clipped_;
    }

    /// Restores the clip that was in force when it was made. What clipped() returns.
    template<typename Self>
    class ClipGuard {
    public:
        constexpr ClipGuard(Self&       p,
                            Rect const& r)
          : painter_{p}
          , previous_{p.clip_}
          , wasClipped_{p.clipped_} {
            p.clip(r);
        }

        constexpr ~ClipGuard() {
            painter_.clip_    = previous_;
            painter_.clipped_ = wasClipped_;
            painter_.recompute();
        }

        ClipGuard(ClipGuard const&)            = delete;
        ClipGuard& operator=(ClipGuard const&) = delete;

    private:
        Self& painter_;
        Rect  previous_;
        bool  wasClipped_;
    };

    /// Clip to `r` for the lifetime of the returned guard:
    ///     { auto const g = s.clipped(plotBox); s.polyline(...); }
    template<Store Self>
    [[nodiscard]] constexpr ClipGuard<Self> clipped(this Self&  self,
                                                    Rect const& r) {
        return ClipGuard<Self>{self, r};
    }

    /// The edges of what is drawable: the canvas, or the clip within it. Every primitive
    /// works between these.
    template<typename Self>
    [[nodiscard]] constexpr int left(this Self const& self) {
        return self.originX_ + self.insetL_;
    }

    template<typename Self>
    [[nodiscard]] constexpr int top(this Self const& self) {
        return self.originY_ + self.insetT_;
    }

    template<typename Self>
    [[nodiscard]] constexpr int right(this Self const& self) {
        return self.originX_ + Self::width - self.insetR_;
    }

    template<typename Self>
    [[nodiscard]] constexpr int bottom(this Self const& self) {
        return self.originY_ + self.canvasHeight() - self.insetB_;
    }

    template<typename Self>
    [[nodiscard]] constexpr bool contains(this Self const& self,
                                          int              x,
                                          int              y) {
        return x >= self.left() && y >= self.top() && x < self.right() && y < self.bottom();
    }

    /// Does any of screen rows [y, y + h) fall on this canvas? The cheap test a page
    /// can make before drawing something expensive.
    template<typename Self>
    [[nodiscard]] constexpr bool coversRows(this Self const& self,
                                            int              y,
                                            int              h) {
        return y < self.bottom() && y + h > self.top();
    }

    /// The pixel at screen coordinates (x, y), unchecked: the caller has established
    /// contains(x, y). Prefer pixel() and blendPixel(), which clip. Only a canvas that
    /// stores whole pixels has this; a packed one-bit canvas has load() and put().
    template<Store Self>
    [[nodiscard]] constexpr typename Self::Pixel& at(this Self& self,
                                                     int        x,
                                                     int        y)
        requires requires(Self& d) { d.store(0, 0); }
    {
        return self.store(x - self.originX_, y - self.originY_);
    }

    template<typename Self>
    [[nodiscard]] constexpr typename Self::Pixel const& at(this Self const& self,
                                                           int              x,
                                                           int              y)
        requires requires(Self const& d) { d.store(0, 0); }
    {
        return self.store(x - self.originX_, y - self.originY_);
    }

    /// Read / write one pixel at screen coordinates, unchecked (the store's own load / put
    /// are at local coordinates).
    template<typename Self>
    [[nodiscard]] constexpr typename Self::Pixel readPixel(this Self const& self,
                                                           int              x,
                                                           int              y) {
        return self.load(x - self.originX_, y - self.originY_);
    }

    template<Store Self>
    GFX_RAM constexpr void writePixel(this Self&           self,
                                      int                  x,
                                      int                  y,
                                      typename Self::Pixel p) {
        self.put(x - self.originX_, y - self.originY_, p);
    }

    template<Store Self>
    GFX_RAM constexpr void pixel(this Self&           self,
                                 int                  x,
                                 int                  y,
                                 typename Self::Pixel c) {
        if(self.recordOr(Op::pixel, Rect{x, y, 1, 1}, c)) { return; }
        if(self.contains(x, y)) { self.writePixel(x, y, c); }
    }

    /// `len` pixels of one colour from (x, y) rightwards, already clipped to the canvas:
    /// the store's contiguous fill where it has one (Canvas: a row is an array), put()
    /// per pixel otherwise (MonoCanvas packs columns). Every flat run - a span of a
    /// sector, a polygon's interior, an opaque image run, hLine - goes through here.

protected:
    template<Store Self>
    [[gnu::always_inline]] GFX_RAM constexpr void fillSpan(this Self&           self,
                                                           int                  x,
                                                           int                  y,
                                                           int                  len,
                                                           typename Self::Pixel c) {
        if(len <= 0) { return; }
        if constexpr(requires(Self& d) { d.fillRow(0, 0, 0, c); }) {
            self.fillRow(x - self.originX_, y - self.originY_, len, c);
        } else {
            for(int i = 0; i < len; ++i) { self.writePixel(x + i, y, c); }
        }
    }

    /// `len` pixels composited at one coverage, already clipped. The ground under a run
    /// is mostly one colour (black, or the flat fill a glow lies on), so the composite is
    /// computed once per distinct ground pixel and reused while the ground repeats:
    /// the same pixels as compositing each, at a fraction of the linear-light work.
    template<Store Self,
             typename Q>
    [[gnu::always_inline]] GFX_RAM constexpr void blendSpan(this Self&   self,
                                                            int          x,
                                                            int          y,
                                                            int          len,
                                                            Q const&     fg,
                                                            std::uint8_t alpha) {
        using Pixel = typename Self::Pixel;
        using T     = typename Self::TraitsType;

        if constexpr(T::dither) {
            for(int px = x; px < x + len; ++px) {
                self.writePixel(px, y, self.compositeAt(px, y, fg, self.readPixel(px, y), alpha));
            }
        } else {
            Pixel lastBg  = self.readPixel(x, y);
            Pixel lastOut = self.composite(fg, lastBg, alpha);
            self.writePixel(x, y, lastOut);
            for(int px = x + 1; px < x + len; ++px) {
                auto const bg = self.readPixel(px, y);
                if(!(bg == lastBg)) {
                    lastBg  = bg;
                    lastOut = self.composite(fg, bg, alpha);
                }
                self.writePixel(px, y, lastOut);
            }
        }
    }

public:
    /// A primitive's colour readied for its pixels: the pixel type's Prepared form when
    /// it has one (Rgb565: the foreground linearised once), the colour itself otherwise.
    /// The rasterisers prepare() once and composite per pixel with it.
    template<Pixel P>
    [[gnu::always_inline]] GFX_RAM static constexpr auto prepare(P c) {
        if constexpr(requires { P::prepare(c); }) {
            return P::prepare(c);
        } else {
            return c;
        }
    }

protected:
    template<typename Q>
    static constexpr auto colourOf(Q const& p) {
        if constexpr(requires { p.colour; }) {
            return p.colour;
        } else {
            return p;
        }
    }

    /// `fg` (prepared: the one currency inside the painter, every rasteriser prepares
    /// once) over `bg` at coverage `alpha`, the way these traits say, position-free.
    template<Store Self>
    [[nodiscard,
      gnu::always_inline]] GFX_RAM constexpr typename Self::Pixel
    composite(this Self&,
              typename Self::Prepared const& fg,
              typename Self::Pixel           bg,
              std::uint8_t                   alpha) {
        using Pixel = typename Self::Pixel;
        using T     = typename Self::TraitsType;

        if constexpr(!T::antialias) {
            return alpha >= 128 ? colourOf(fg) : bg;
        } else if constexpr(!T::linearBlend && requires { Pixel::mix(colourOf(fg), bg, alpha); }) {
            return Pixel::mix(colourOf(fg), bg, alpha);
        } else {
            return Pixel::blend(fg, bg, alpha);
        }
    }

    /// `fg` over `bg` at coverage `alpha` at pixel (x, y): with dithering traits the
    /// position picks the threshold from a 4 x 4 Bayer matrix, so neighbouring pixels
    /// of the same coverage come out in a pattern rather than all alike.
    template<Store Self>
    [[nodiscard,
      gnu::always_inline]] GFX_RAM constexpr typename Self::Pixel
    compositeAt(this Self&                     self,
                int                            x,
                int                            y,
                typename Self::Prepared const& fg,
                typename Self::Pixel           bg,
                std::uint8_t                   alpha) {
        using T = typename Self::TraitsType;

        if constexpr(T::dither) {
            constexpr std::array<std::uint8_t, 16>
                       bayer{0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
            auto const threshold = static_cast<std::uint8_t>(
              (bayer[(static_cast<std::size_t>(y & 3) * 4U) + static_cast<std::size_t>(x & 3)]
               * 16U)
              + 8U);
            return alpha > threshold ? colourOf(fg) : bg;
        } else {
            return self.composite(fg, bg, alpha);
        }
    }

    /// Composite `c` over the pixel at coverage `alpha`.

public:
    template<Store Self>
    GFX_RAM constexpr void blendPixel(this Self&           self,
                                      int                  x,
                                      int                  y,
                                      typename Self::Pixel c,
                                      std::uint8_t         alpha) {
        if(self.recordOr(Op::blendPixel, Rect{x, y, 1, 1}, c, alpha)) { return; }
        if(alpha == 0 || !self.contains(x, y)) { return; }
        self.writePixel(
          x,
          y,
          alpha == 255 ? c : self.compositeAt(x, y, prepare(c), self.readPixel(x, y), alpha));
    }

    /// `count` pixels from (x, y) rightwards at one coverage: what a glyph decoder
    /// emits. Clipped once as a run rather than once per pixel, and a solid run is a
    /// plain fill.
    template<Store Self>
    GFX_RAM constexpr void blendRun(this Self&           self,
                                    int                  x,
                                    int                  y,
                                    int                  count,
                                    typename Self::Pixel c,
                                    std::uint8_t         alpha) {
        // Clip before preparing the colour: an emoji replays every run of the glyph into
        // every strip, and used to prepare its colour for the nine strips it missed.
        if(alpha == 0 || y < self.top() || y >= self.bottom()) { return; }
        self.blendRunImpl(x, y, count, prepare(c), alpha);
    }

    /// The same with a prepared colour (prepare() once per glyph or primitive).
    template<Store Self,
             typename Q>
        requires(!std::same_as<Q,
                               typename Self::Pixel>
                 && std::same_as<Q,
                                 typename Self::Prepared>)
    GFX_RAM constexpr void blendRun(this Self&   self,
                                    int          x,
                                    int          y,
                                    int          count,
                                    Q const&     fg,
                                    std::uint8_t alpha) {
        self.blendRunImpl(x, y, count, fg, alpha);
    }

protected:
    template<Store Self>
    GFX_HOT constexpr void blendRunImpl(this Self&                     self,
                                        int                            x,
                                        int                            y,
                                        int                            count,
                                        typename Self::Prepared const& fg,
                                        std::uint8_t                   alpha) {
        if(self.recordOr(Op::blendRun, Rect{x, y, count, 1}, colourOf(fg), alpha)) { return; }
        if(alpha == 0 || y < self.top() || y >= self.bottom()) { return; }
        GFX_PROFILE_SCOPE(ProfileTextRun);
        auto const x0 = std::max(x, self.left());
        auto const x1 = std::min(x + count, self.right());
        if(x0 >= x1) { return; }
        if(alpha == 255) {
            self.fillSpan(x0, y, x1 - x0, colourOf(fg));
            return;
        }
        self.blendSpan(x0, y, x1 - x0, fg, alpha);
    }

    /// Fill the whole canvas -- or, with a clip in force, just the clip.

public:
    template<Store Self>
    GFX_RAM constexpr void clear(this Self&           self,
                                 typename Self::Pixel c) {
        if(self.recordOr(Op::clear, self.bounds(), c)) { return; }
        GFX_PROFILE_SCOPE(ProfileClear);
        if(self.clipped_) {
            self.fillRect(self.left(),
                          self.top(),
                          self.right() - self.left(),
                          self.bottom() - self.top(),
                          c);
        } else {
            self.fillAll(c);
        }
    }

    template<Store Self>
    GFX_HOT constexpr void hLine(this Self&           self,
                                 int                  x,
                                 int                  y,
                                 int                  len,
                                 typename Self::Pixel c) {
        if(self.recordOr(Op::hLine, Rect{x, y, len, 1}, c)) { return; }
        GFX_PROFILE_SCOPE(ProfileLine);
        if(y < self.top() || y >= self.bottom() || len <= 0) { return; }
        auto const from = std::max(x, self.left());
        auto const to   = std::min(x + len, self.right());
        self.fillSpan(from, y, to - from, c);
    }

    template<Store Self>
    GFX_RAM constexpr void vLine(this Self&           self,
                                 int                  x,
                                 int                  y,
                                 int                  len,
                                 typename Self::Pixel c) {
        if(self.recordOr(Op::vLine, Rect{x, y, 1, len}, c)) { return; }
        GFX_PROFILE_SCOPE(ProfileLine);
        if(x < self.left() || x >= self.right() || len <= 0) { return; }
        auto const from = std::max(y, self.top());
        auto const to   = std::min(y + len, self.bottom());
        for(int i = from; i < to; ++i) { self.writePixel(x, i, c); }
    }

    template<Store Self>
    GFX_HOT constexpr void fillRect(this Self&           self,
                                    int                  x,
                                    int                  y,
                                    int                  w,
                                    int                  h,
                                    typename Self::Pixel c) {
        if(self.recordOr(Op::fillRect, Rect{x, y, w, h}, c)) { return; }
        auto const from = std::max(y, self.top());
        auto const to   = std::min(y + h, self.bottom());
        for(int row = from; row < to; ++row) { self.hLine(x, row, w, c); }
    }

    template<Store Self>
    constexpr void fillRect(this Self&           self,
                            Rect const&          r,
                            typename Self::Pixel c) {
        self.fillRect(r.x, r.y, r.w, r.h, c);
    }

    template<Store Self>
    GFX_RAM constexpr void rect(this Self&           self,
                                int                  x,
                                int                  y,
                                int                  w,
                                int                  h,
                                typename Self::Pixel c) {
        if(self.recordOr(Op::rect, Rect{x, y, w, h}, c)) { return; }
        if(w <= 0 || h <= 0) { return; }
        self.hLine(x, y, w, c);
        self.hLine(x, y + h - 1, w, c);
        self.vLine(x, y, h, c);
        self.vLine(x + w - 1, y, h, c);
    }

    template<Store Self>
    GFX_RAM constexpr void rect(this Self&           self,
                                Rect const&          r,
                                typename Self::Pixel c) {
        self.rect(r.x, r.y, r.w, r.h, c);
    }

    /// Write a pixel at fractional coverage: solid when fully covered, blended
    /// otherwise, through paintAlpha(). Coordinates already known to be on the canvas.

protected:
    template<Store Self>
    GFX_RAM constexpr void coverPixel(this Self&                     self,
                                      int                            x,
                                      int                            y,
                                      typename Self::Prepared const& fg,
                                      float                          cov) {
        using T = typename Self::TraitsType;

        if constexpr(!T::antialias) {
            if(cov >= 0.5f) { self.writePixel(x, y, colourOf(fg)); }
        } else {
            self.paintAlpha(x, y, fg, cov >= 0.998f ? 255 : roundNonNegative<int>(cov * 255.0f));
        }
    }

    /// A pixel at an 8-bit alpha, clamped: solid at 255 or more, nothing at 0 or less,
    /// blended between. Coordinates already known to be on the canvas.
    template<Store Self,
             typename Q>
    [[gnu::always_inline]] GFX_RAM constexpr void paintAlpha(this Self& self,
                                                             int        x,
                                                             int        y,
                                                             Q const&   fg,
                                                             int        alpha) {
        using T = typename Self::TraitsType;

        if constexpr(!T::antialias) {
            if(alpha >= 128) { self.writePixel(x, y, colourOf(fg)); }
            return;
        } else {
            if(alpha >= 255) {
                self.writePixel(x, y, colourOf(fg));
                return;
            }
            if(alpha <= 0) { return; }
            self.writePixel(
              x,
              y,
              self.compositeAt(x, y, fg, self.readPixel(x, y), static_cast<std::uint8_t>(alpha)));
        }
    }

    /// Signed distance from `p` to the edge of a rounded box: negative inside.
    /// `half` is the half size, `r` the corner radius.
};

/// The prepared form of a pixel type (PainterBase::prepare): what a store's `Prepared`
/// alias is.
template<Pixel P>
using PreparedFor = decltype(PainterBase::prepare(P{}));

}   // namespace gfx
