#pragma once

#include "Canvas.hpp"
#include "Color.hpp"
#include "Config.hpp"
#include "Geometry.hpp"

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>

namespace gfx {

/// What a display driver has to provide to be fed by a StripRenderer.
///
/// A display is a static class, the way a peripheral driver on a microcontroller usually
/// is: one panel, one bus, no instances. It is asynchronous -- blit() and fill() start a
/// transfer and return, `ready()` says when the next one may start, and `turn()` has
/// to be polled for the transfer to complete -- because that is what lets the renderer
/// draw strip N+1 while strip N is on the wire. A driver whose bus is synchronous simply
/// finishes inside blit() and is always ready.
///
/// The span handed to blit() must stay alive and unmodified until ready() is true again.
///
///   width, height       the active area in pixels
///   ready()             bring-up complete and the bus free: a draw call may start
///   failed()            the panel or the bus gave up; the renderer stops
///   turn()              advance bring-up and transfer completion; poll from the loop (the
///                       main-loop step, kvasir/Port/Extends.hpp)
///   blit(rect, pixels)  send `rect.pixelCount()` pixels, row-major, to `rect`
///   fill(rect, colour)  flood `rect` with one colour, without a buffer
template<typename D>
concept Display = requires(Rect const& r, std::span<Rgb565 const> px, Rgb565 c) {
    { D::width } -> std::convertible_to<int>;
    { D::height } -> std::convertible_to<int>;
    { D::ready() } -> std::same_as<bool>;
    { D::failed() } -> std::same_as<bool>;
    { D::turn() };
    { D::blit(r, px) };
    { D::fill(r, c) };
};

namespace Detail {
    /// A display may declare `static constexpr int windowAlign`: every rectangle it is
    /// given must start and end on a multiple of it in both axes (a CO5300 wants even
    /// CASET/RASET values). A display that says nothing takes any rectangle.
    template<typename D>
    constexpr int windowAlignOf() {
        if constexpr(requires {
                         { D::windowAlign } -> std::convertible_to<int>;
                     })
        {
            return static_cast<int>(D::windowAlign);
        } else {
            return 1;
        }
    }
}   // namespace Detail

/// Renders a full screen as horizontal strips through a Display, double-buffered.
///
/// The screen is drawn in strips of `StripH` rows because a whole frame does not fit in
/// memory on the targets this is for. Two strip buffers: the page draws strip N+1 while
/// the DMA is still reading strip N. Each step() draws one strip -- by calling `draw`
/// with a canvas whose origin is that strip's place on the screen, so the page draws in
/// screen coordinates and never knows it is being stripped -- then waits for the bus,
/// sends it, and reports whether that completed a frame.
///
/// step() is one strip rather than one frame so that the caller's loop gets control
/// between strips: to poll other work, to notice the other core, to pick up a new page.
///
/// The same renderer runs against the panel on the target and against a framebuffer on
/// the host (host/BmpDisplay.hpp), which is what makes a host frame a faithful copy of
/// what the panel receives, strip boundaries included.
///
/// `Buffers` is 2 for the pipelining described above, or 1 to halve the RAM: then each
/// strip waits for the previous one to leave the wire before it is drawn, and the bus
/// idles while the page draws. `StripH` trades RAM for per-strip overhead the same way;
/// both are compile-time so the strip buffers are plain static arrays. `T` is the
/// canvas traits (Config.hpp).
template<Display D,
         int     StripH,
         int     Buffers       = 2,
         Traits  T             = DefaultTraits,
         bool    SkipUnchanged = false,
         bool    TrackDamage   = false>
class StripRenderer {
public:
    static constexpr int width      = static_cast<int>(D::width);
    static constexpr int height     = static_cast<int>(D::height);
    static constexpr int stripCount = (height + StripH - 1) / StripH;

    static constexpr int align = Detail::windowAlignOf<D>();

    static_assert(StripH > 0 && StripH <= height,
                  "strip height must be positive and no taller than the screen");
    static_assert(Buffers == 1 || Buffers == 2,
                  "one buffer (draw, wait, send) or two (draw while sending)");
    static_assert(align > 0 && StripH % align == 0 && height % align == 0 && width % align == 0,
                  "this display needs every window aligned to its windowAlign: the strip "
                  "height, and the screen size so that the last strip is aligned too");

    using Strip = Canvas<width, StripH, T>;

    enum class Result : std::uint8_t {
        stripSent,   ///< one strip is on the wire; call again for the next
        frameDone,   ///< the strip just sent was the last of the frame
        failed,      ///< the display failed; nothing was sent
    };

    /// Damage tracking (TrackDamage): call at a frame's start with the same `draw` the
    /// steps get. The page is recorded once (Painter::record), the command list diffed
    /// against the previous frame's, and only the strips a changed command touches are
    /// drawn and sent by the steps that follow; the panel keeps the rest. A first frame,
    /// a list that overflowed, or a command count that changed is a whole frame.
    template<std::invocable<Strip&> Draw>
    void beginFrame(Draw&& draw) {
        if constexpr(TrackDamage) {
            auto& cur = lists_[static_cast<std::size_t>(current_)];
            cur.clear();
            auto& canvas = strips_[0];
            canvas.record(&cur, height);
            draw(canvas);
            canvas.stopRecording();
            auto const& prev = lists_[static_cast<std::size_t>(current_ ^ 1)];
            dirty_           = 0;
            if(!havePrevious_ || cur.overflow || prev.overflow) {
                dirty_ = allStrips;
            } else {
                auto const n = std::max(cur.count, prev.count);
                for(std::uint32_t i = 0; i < n; ++i) {
                    bool const inCur  = i < cur.count;
                    bool const inPrev = i < prev.count;
                    if(inCur && inPrev && same(cur.commands[i], prev.commands[i])) { continue; }
                    if(inCur) { mark(cur.commands[i]); }
                    if(inPrev) { mark(prev.commands[i]); }
                }
            }
            havePrevious_ = true;
            current_ ^= 1;
        }
    }

    /// The strips this frame draws (TrackDamage), as a bit per strip; all of them otherwise.
    [[nodiscard]] std::uint32_t dirtyStrips() const {
        if constexpr(TrackDamage) {
            return havePrevious_ ? dirty_ : allStrips;
        } else {
            return allStrips;
        }
    }

    /// Draw and send the next strip. `draw(Strip&)` is called with the strip's origin
    /// set; it should draw the whole page and let the canvas clip.
    template<std::invocable<Strip&> Draw>
    Result step(Draw&& draw) {
        if constexpr(TrackDamage) {
            if(havePrevious_ && (dirty_ & (1U << static_cast<unsigned>(step_))) == 0) {
                // Nothing here changed: neither drawn nor sent.
                if(++step_ == stripCount) {
                    step_ = 0;
                    return Result::frameDone;
                }
                return Result::stripSent;
            }
        }
        auto const y0   = step_ * StripH;
        auto const rows = std::min(StripH, height - y0);
        auto&      buf  = strips_[static_cast<std::size_t>(step_ % Buffers)];

        // With one buffer it is still on the wire from the previous step: wait first.
        // With two, draw into the buffer the DMA is not reading -- its previous contents
        // (strip N-2) were sent before strip N-1 was blitted, so it is free.
        if constexpr(Buffers == 1) {
            if(!waitReady()) { return Result::failed; }
        } else if constexpr(SkipUnchanged) {
            // The wait below is skipped with the blit, so after an unchanged strip the
            // transfer in flight can still be reading *this* buffer: wait for it first.
            // In the normal flow the wire holds the other buffer and nothing waits here.
            if(onWire_ == static_cast<int>(step_ % Buffers) + 1 && !waitReady()) {
                return Result::failed;
            }
        }
        buf.origin(0, y0);
        buf.unclip();
        draw(buf);

        // A strip whose pixels are the same as last frame's is not sent again: the panel
        // holds its frame, and on an instrument page most strips do not change (2.4 of 10
        // on average; TYRES went from 56 to 85 fps). The page is still drawn in full; the
        // step after this one is to not draw them either (doc/gfx-analysis-2026-09.md).
        bool send = true;
        if constexpr(SkipUnchanged) {
            auto const h = hashRows(buf, rows);
            send         = h != hashes_[static_cast<std::size_t>(step_)];
            hashes_[static_cast<std::size_t>(step_)] = h;
        }
        if(send) {
            if(!waitReady()) { return Result::failed; }
            D::blit(Rect{0, y0, width, rows}, buf.rows(rows));
            onWire_ = static_cast<int>(step_ % Buffers) + 1;
        }

        if(++step_ == stripCount) {
            step_ = 0;
            return Result::frameDone;
        }
        return Result::stripSent;
    }

    /// Draw and send a whole frame. False if the display failed part way. With damage
    /// tracking the frame begins with the recording pass (beginFrame) itself, so a
    /// caller that only ever calls frame() gets the tracking it asked for; a caller
    /// that steps by hand calls beginFrame() at each frame start.
    template<std::invocable<Strip&> Draw>
    bool frame(Draw&& draw) {
        if constexpr(TrackDamage) {
            if(step_ == 0) { beginFrame(draw); }
        }
        while(true) {
            switch(step(draw)) {
            case Result::stripSent: break;
            case Result::frameDone: return true;
            case Result::failed:    return false;
            }
        }
    }

    /// Index of the strip the next step() will draw; 0 at a frame boundary.
    [[nodiscard]] int step() const { return step_; }

    /// Screen row of the strip the next step() will draw.
    [[nodiscard]] int nextRow() const { return step_ * StripH; }

    [[nodiscard]] bool atFrameStart() const { return step_ == 0; }

    /// Abandon the frame in progress and start the next step() at the top. The next
    /// frame is drawn in full: what the panel shows is no longer known.
    void restart() {
        step_         = 0;
        havePrevious_ = false;
        hashes_       = {};
    }

private:
    static bool waitReady() {
        while(!D::ready()) {
            D::turn();
            if(D::failed()) { return false; }
        }
        return true;
    }

    /// Word loads through a word-aligned pointer (a Painter's first member is one): a
    /// std::memcpy per word is a library call in a freestanding build, and that made
    /// the first prototype 1.7 ms a strip. In RAM like the rasterisers.
    GFX_HOT static std::uint32_t hashRows(Strip const& s,
                                          int          rows) {
        auto const px = s.rows(rows);
        // a may_alias word through void*: the pixels are read as words (gcc: -Wstrict-aliasing, -Wcast-align)
        using Word [[gnu::may_alias]] = std::uint32_t;
        auto const*   w = static_cast<Word const*>(static_cast<void const*>(px.data()));
        auto const    n = (px.size() * sizeof(Rgb565)) / 16;
        std::uint32_t h = 0x9E3779B9U;
        // NOLINTBEGIN(modernize-use-std-bit) // a RAM function: no library call that could stay in flash
        for(std::size_t i = 0; i < n; ++i) {
            h = ((h << 5) | (h >> 27)) + w[(i * 4)];
            h = ((h << 5) | (h >> 27)) + w[(i * 4) + 1];
            h = ((h << 5) | (h >> 27)) + w[(i * 4) + 2];
            h = ((h << 5) | (h >> 27)) + w[(i * 4) + 3];
        }
        // NOLINTEND(modernize-use-std-bit)
        return h;
    }

    static_assert(stripCount <= 32,
                  "dirty strips are a 32-bit mask");
    static constexpr std::uint32_t allStrips
      = stripCount == 32 ? 0xFFFFFFFFU : (1U << static_cast<unsigned>(stripCount)) - 1U;

    static bool same(Command const& a,
                     Command const& b) {
        return a.hash == b.hash && a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1;
    }

    void mark(Command const& c) {
        auto const from = std::max(0, static_cast<int>(c.y0) / StripH);
        auto const to   = std::min(stripCount - 1, (static_cast<int>(c.y1) - 1) / StripH);
        for(int i = from; i <= to; ++i) { dirty_ |= 1U << static_cast<unsigned>(i); }
    }

    std::array<CommandList<>, TrackDamage ? 2 : 1> lists_{};
    int                                            current_{};
    bool                                           havePrevious_{};
    std::uint32_t                                  dirty_{};   // zero-init: see onWire_

    std::array<Strip, static_cast<std::size_t>(Buffers)>            strips_{};
    std::array<std::uint32_t, static_cast<std::size_t>(stripCount)> hashes_{};
    int                                                             step_{};
    int onWire_{};   ///< 1 + buffer of the last blit; 0 none. Zero-initialised on purpose: a
                     ///< non-zero member puts the strips into .data, 88 KB copied at boot.
};

/// What a one-bit display driver provides. Small enough panels (a 128 x 64 OLED is a
/// kilobyte) that the unit of transfer is the whole frame, page-packed the way
/// MonoCanvas::pageBytes() lays it out.
///
///   width, height       the panel in pixels
///   ready()             bring-up complete and the bus free
///   failed()            the driver gave up
///   turn()              advance bring-up and transfers; poll from the loop
///   blitPages(pages)    send the whole frame, `width * ((height + 7) / 8)` bytes, page 0
///                       first; the span stays alive until ready() is true again
template<typename D>
concept MonoDisplay = requires(std::span<std::uint8_t const> pages) {
    { D::width } -> std::convertible_to<int>;
    { D::height } -> std::convertible_to<int>;
    { D::ready() } -> std::same_as<bool>;
    { D::failed() } -> std::same_as<bool>;
    { D::turn() };
    { D::blitPages(pages) };
};

/// Renders whole frames through a MonoDisplay: one canvas, drawn then sent.
///
/// No strips and no double buffer -- the frame is a kilobyte or two, the bus is I2C at a
/// few hundred kilobits, and the sensible thing is to draw at the rate the bus can carry
/// and not before. frame() returns false without drawing while the previous frame is
/// still on the wire, so a caller can simply try every loop turn.
template<MonoDisplay D, Traits T = MonoTraits>
class FrameRenderer {
public:
    static constexpr int width  = static_cast<int>(D::width);
    static constexpr int height = static_cast<int>(D::height);

    /// A height that is not a multiple of 8 pads the last page; the canvas and the
    /// display agree on that (MonoCanvas::pages), so nothing is asserted here.
    using Canvas = MonoCanvas<width, height, T>;

    /// Draw a frame with `draw(Canvas&)` and send it. False if the display is not ready
    /// (still sending, or not yet up) or has failed; nothing is drawn then.
    template<std::invocable<Canvas&> Draw>
    bool frame(Draw&& draw) {
        if(!D::ready()) { return false; }
        canvas_.origin(0, 0);
        canvas_.unclip();
        draw(canvas_);
        D::blitPages(canvas_.pageBytes());
        ++frames_;
        return true;
    }

    [[nodiscard]] std::uint32_t frames() const { return frames_; }

    /// The frame buffer, for a caller that wants to draw incrementally between frames.
    [[nodiscard]] Canvas& canvas() { return canvas_; }

private:
    Canvas        canvas_{};
    std::uint32_t frames_{};
};

/// What a one-bit display driver provides when it owns the frame itself. The difference
/// from MonoDisplay above is where the pixels live: there the renderer owns a MonoCanvas
/// and hands it over to be copied; here the driver's own page RAM is drawn into, so a
/// 128 x 64 panel costs one kilobyte instead of two, and the driver is told which pages
/// moved instead of resending all of them.
///
///   width, height       the panel in pixels
///   ready()             bring-up complete and the bus free
///   failed()            the driver gave up
///   turn()              advance bring-up and transfers; poll from the loop
///   pageRam()           the frame, `(height + 7) / 8` arrays of `width` bytes, page 0 first
///   pagesChanged(bits)  one bit per page that was drawn into; send those
///
/// The five functions are named on an *object*, which an all-static panel satisfies as well
/// -- a static member may be called through one -- so a panel is free to hold its device by
/// reference instead of naming it as a template argument. That is the difference between a
/// device that must have static storage and one that may be a local in main() or a member of
/// an application object.
template<typename D>
concept MonoPanel = requires(D& d, std::uint32_t pages) {
    { D::width } -> std::convertible_to<int>;
    { D::height } -> std::convertible_to<int>;
    { d.ready() } -> std::same_as<bool>;
    { d.failed() } -> std::same_as<bool>;
    { d.turn() };
    { d.pageRam() };
    { d.pagesChanged(pages) };
};

/// Renders whole frames through a MonoPanel, owning no pixels of its own.
///
/// FrameRenderer's contract, without the framebuffer: frame() returns false without
/// drawing while the previous one is still on the wire, so a caller can try every loop
/// turn. Because the canvas is a view, several of them over one panel cost nothing -- two
/// trait sets on the same glass is two views, not two kilobytes.
///
/// The panel is held by value and is an empty member for an all-static one, so the two
/// forms cost the same:
///
///     gfx::MonoFrame<StaticPanel> screen{};        // the panel names its device
///     gfx::MonoFrame screen{panel};                // the panel holds a reference to it
template<MonoPanel D, Traits T = MonoTraits>
class MonoFrame {
public:
    static constexpr int width  = static_cast<int>(D::width);
    static constexpr int height = static_cast<int>(D::height);

    using Canvas = MonoCanvasView<width, height, T>;

    MonoFrame()
        requires std::default_initializable<D>
    = default;

    constexpr explicit MonoFrame(D panel) : panel_{panel} {}

    /// Draw a frame with `draw(Canvas&)` and send the pages it touched. False if the panel
    /// is not ready (still sending, or not yet up) or has failed; nothing is drawn then.
    template<std::invocable<Canvas&> Draw>
    bool frame(Draw&& draw) {
        if(!panel_.ready()) { return false; }
        Canvas canvas{panel_.pageRam()};
        canvas.origin(0, 0);
        canvas.unclip();
        draw(canvas);
        panel_.pagesChanged(canvas.takeDirty());
        ++frames_;
        return true;
    }

    [[nodiscard]] std::uint32_t frames() const { return frames_; }

private:
    [[no_unique_address]] D panel_{};

    std::uint32_t frames_{};
};

template<typename D>
MonoFrame(D) -> MonoFrame<D>;

}   // namespace gfx
