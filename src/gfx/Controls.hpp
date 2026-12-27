#pragma once

#include "Canvas.hpp"
#include "Text.hpp"
#include "Theme.hpp"
#include "Touch.hpp"

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>
#include <utility>

/// Interactive controls: buttons, switches, sliders, a stepper, a segmented choice.
///
/// A control is a value that knows its geometry and its limits and nothing else, so a
/// page keeps it in a constant next to the page function. The page's state lives in the
/// page's own model struct; one `Session` in that model says which control the finger is
/// on. Every control has the same two halves:
///
///   handle(session, event, state...) -> Outcome     the input side, per event
///   look(session, ...) -> Look                       what the session says about it
///   draw(canvas, theme, state..., Look)              the picture, per strip
///
/// Both read the same constant, so the hit box and the picture cannot disagree. `handle`
/// runs once per event wherever the touch lives (core 0 here); `draw` runs on every strip
/// of every frame and takes everything it draws as arguments, which is what lets the
/// renderer's damage tracking redraw a pressed button's strips and nothing else. Every
/// control's `Look` is a small struct of its own (pressed, enabled, the hold's progress,
/// the stepper's side...) and `look()` builds it from the session, so a page line is
/// `X.draw(c, th, value, X.look(ss))` whatever X is, and a special case is a designated
/// initialiser: `Off.draw(c, th, true, {.enabled = false})`.
///
/// The identity of a control is its bounds: the session remembers the `Rect` it was
/// pressed on and compares. Two controls on one page with the same box would be one
/// control, which is no loss; there is no id to allocate and no registry.
namespace gfx::ui {

/// The one control the finger is on, from press to release.
///
/// Every control's touch target is its box grown by `slack` on each side (Slider and
/// ArcSlider have their own), because a finger lands a few pixels off the picture it
/// aims at: on the glass (2026-09-05) presses landed 1 to 8 px below a toggle, a
/// segment or a button and 20 px past a slider's end, and each one, claimed by nothing,
/// became a page gesture instead.
///
/// Grown targets overlap, and where they do the press goes to the control whose
/// picture is nearest the finger, whatever order the page offers them in: a `probe`
/// event at the press's point (PageInput sends one before every press) asks every
/// control for its `distance`, the nearest is remembered here as `wanted`, and the
/// press that follows is that control's alone. On the glass (2026-09-06) the CLIMATE
/// page's AUTO and RECIRC buttons sat inside the temperature ring's 60 px reach, so
/// every tap on them turned the ring, and set the temperature. A press with no probe
/// before it goes to the first control offered, as before.
struct Session {
    Rect         active{};   ///< its bounds; empty when the finger is on nothing
    Point        at{};       ///< the finger now
    Point        from{};     ///< where it went down
    std::int64_t downUs{};
    bool         inside{};   ///< the finger is over the control right now
    bool         done{};     ///< it already fired for this press (a hold button)
    float        grab{};     ///< what the control kept at the press (ArcSlider: the value)
    float        turn{};     ///< ... and since (ArcSlider: degrees turned, unwrapped)
    Rect         wanted{};   ///< the probe's answer: the nearest control's bounds
    float        wantedDist{};
    std::int64_t wantedUs{};     ///< ... for the press at this time; a later one starts over
    Rect         released{};     ///< the control released last, when and where: one that
    std::int64_t releasedUs{};   ///< is grabbed again right away, near there, may carry
    Point        releasedAt{};   ///< on (ArcSlider)

    [[nodiscard]] constexpr bool idle() const { return active.empty(); }

    /// Is `bounds` the control being pressed? For the pressed look.
    [[nodiscard]] constexpr bool pressing(Rect const& bounds) const {
        return !active.empty() && active == bounds;
    }

    /// ... and is the finger over it right now?
    [[nodiscard]] constexpr bool on(Rect const& bounds) const { return pressing(bounds) && inside; }

    friend constexpr bool operator==(Session const&,
                                     Session const&) = default;
};

/// What an event meant to a control: `mine` says the event was for this control (a page
/// that steps on a swipe leaves those alone), `fired` says act on it -- the button was
/// released over itself, the value changed.
struct Outcome {
    bool mine{};
    bool fired{};
};

namespace Detail {
    /// The press / move / release / hold bookkeeping every control shares. A probe on an
    /// idle session records the control if it is the nearest so far; a press on an idle
    /// session takes it, unless the probe named another; move, hold and release are the
    /// control's while the session is on it; everything while another control is active
    /// is not. `hit` says the point is on the control's target, `dist` how far it is from
    /// the picture. A probe or a press from a newer finger than the active session's (its
    /// release went elsewhere: the host changed the page under the finger) starts over,
    /// so a session cannot stay stuck on a control and refuse every press after it.
    struct Track {
        bool mine{};
        bool pressed{};   ///< this event was the press
        bool moved{};
        bool held{};
        bool released{};
        bool inside{};   ///< the finger is (or, released: was) over the control
    };

    constexpr Track track(Session&     s,
                          Event const& e,
                          Rect const&  bounds,
                          bool         hit,
                          float        dist) {
        if((e.kind == Kind::probe || e.kind == Kind::press) && !s.idle() && s.downUs != e.downUs) {
            s = Session{};
        }
        switch(e.kind) {
        case Kind::probe:
            if(s.idle() && hit && (s.wanted.empty() || s.wantedUs != e.tUs || dist < s.wantedDist))
            {
                s.wanted     = bounds;
                s.wantedDist = dist;
                s.wantedUs   = e.tUs;
            }
            return {};
        case Kind::press:
            if(!s.idle() || !hit) { return {}; }
            if(!s.wanted.empty() && s.wantedUs == e.tUs && s.wanted != bounds) { return {}; }
            s = Session{bounds, e.at, e.from, e.downUs, true, false, 0.0f, 0.0f};
            return {.mine = true, .pressed = true, .inside = true};
        case Kind::move:
            if(!s.pressing(bounds)) { return {}; }
            s.at     = e.at;
            s.inside = hit;
            return {.mine = true, .moved = true, .inside = hit};
        case Kind::hold:
            if(!s.pressing(bounds)) { return {}; }
            return {.mine = true, .held = true, .inside = s.inside};
        case Kind::release:
            {
                if(!s.pressing(bounds)) { return {}; }
                auto const inside = hit;
                s                 = Session{};
                s.released        = bounds;
                s.releasedUs      = e.tUs;
                s.releasedAt      = e.at;
                return {.mine = true, .released = true, .inside = inside};
            }
        }
        return {};
    }

    /// `v` to the nearest multiple of `step` (0: as is), clamped to [lo, hi].
    constexpr float quantise(float v,
                             float lo,
                             float hi,
                             float step) {
        if(step > 0.0f) { v = lo + (cx::floor(((v - lo) / step) + 0.5f) * step); }
        return v < lo ? lo : v > hi ? hi : v;
    }

    /// Assign a float value to an int or float variable; true if it changed.
    template<typename V>
        requires std::is_arithmetic_v<V>
    constexpr bool assign(V&    v,
                          float nv) {
        V const rounded
          = std::integral<V> ? static_cast<V>(cx::floor(nv + 0.5f)) : static_cast<V>(nv);
        if(rounded == v) { return false; }
        v = rounded;
        return true;
    }

    /// The pressed body colour of a filled control: the accent pulled towards the text
    /// colour, which is lighter on a dark theme and darker on a light one.
    constexpr Rgb565 pressedAccent(Theme const& th) { return Rgb565::mix(th.text, th.accent, 72); }

    /// A control's touch target: its own `hit` rectangle when the page gave it one (a
    /// switch and the label beside it), otherwise its box grown by `slack`.
    constexpr Rect targetOf(Rect const& box,
                            int         slack,
                            Rect const& hit) {
        return hit.empty() ? box.inset(-slack) : hit;
    }

    /// `deg` folded into [-180, 180): the short way round between two dial angles.
    constexpr float wrapDeg(float deg) {
        while(deg >= 180.0f) { deg -= 360.0f; }
        while(deg < -180.0f) { deg += 360.0f; }
        return deg;
    }

    /// A control's body: a rounded box in `fill`, with a 1.5 px border in `border`
    /// when one is given. What every boxed control is drawn with.
    template<typename C>
    constexpr void body(C&                          c,
                        Rect const&                 box,
                        float                       radius,
                        Rgb565                      fill,
                        std::optional<Rgb565> const border = std::nullopt) {
        c.fillRoundRect(box, radius, fill);
        if(border) { c.roundRect(box, radius, 1.5f, *border); }
    }

    /// The switch and the checkbox: a release over the target flips `on`.
    constexpr Outcome tapToggle(Session&     s,
                                Event const& e,
                                Rect const&  box,
                                Rect const&  target,
                                bool&        on) {
        auto const t = track(s, e, box, target.contains(e.at), gfx::distance(box, e.at));
        if(t.released && t.inside) {
            on = !on;
            return {true, true};
        }
        return {t.mine, false};
    }

    /// An index as an int, from an int or an enum (a page's model keeps the choice as
    /// an enum; the segmented control counts).
    template<typename S>
        requires std::integral<S> || std::is_enum_v<S>
    constexpr int indexOf(S v) {
        if constexpr(std::is_enum_v<S>) {
            return static_cast<int>(std::to_underlying(v));
        } else {
            return static_cast<int>(v);
        }
    }
}   // namespace Detail

/// One event offered to several controls: the fold every page wrote by hand.
///     ui::Offer o{ui.session, e};
///     o(Brightness, ui.brightness);        // the value the control changes
///     if(o(LampTest)) { ... }              // true when the control fired
///     return o.mine;                       // some control took the event
struct Offer {
    Session&     s;
    Event const& e;
    bool         mine{};

    template<typename Control,
             typename... State>
    constexpr bool operator()(Control const& c,
                              State&... st) {
        auto const o = c.handle(s, e, st...);
        mine |= o.mine;
        return o.fired;
    }
};

/// The tolerance every control's box gets on each side, in pixels, unless it says
/// otherwise: about a third of a fingertip on a 266 dpi glass.
inline constexpr int defaultSlack = 16;

// ------------------------------------------------------------------------------ Button

/// What a button looks like this frame.
struct ButtonLook {
    bool pressed{};
    bool on{};
    bool enabled{true};
};

/// A push button: fires on release over itself; a release elsewhere cancels.
struct Button {
    Rect  box{};
    float radius{10.0f};
    int   slack{defaultSlack};
    Rect  hit{};   ///< the touch target, when it is not the box grown by `slack`

    enum class Style : std::uint8_t {
        filled,    ///< accent body: the one action on the page
        outline,   ///< surface body with a border: the ordinary one
        plain,     ///< text only, a body appears when pressed
    };

    using Look = ButtonLook;

    [[nodiscard]] constexpr Rect target() const { return Detail::targetOf(box, slack, hit); }

    /// How far `p` is from the picture: 0 on it. Decides between overlapping targets.
    [[nodiscard]] constexpr float distance(Point p) const { return gfx::distance(box, p); }

    [[nodiscard]] constexpr Outcome handle(Session&     s,
                                           Event const& e) const {
        auto const t = Detail::track(s, e, box, target().contains(e.at), distance(e.at));
        return {t.mine, t.released && t.inside};
    }

    /// The look for this frame from the session and the control's own state.
    [[nodiscard]] constexpr Look look(Session const& s,
                                      bool           on      = false,
                                      bool           enabled = true) const {
        return {.pressed = enabled && s.on(box), .on = on, .enabled = enabled};
    }

    template<typename C,
             typename Txt>
    constexpr void draw(C&           c,
                        Theme const& th,
                        Txt const&   label,
                        Look         look  = {},
                        Style        style = Style::outline) const {
        auto const pressed = look.pressed;
        auto const on      = look.on;
        auto const off     = !look.enabled;
        Rgb565     fill    = th.surface;
        Rgb565     ink     = th.text;
        bool       border  = false;
        switch(style) {
        case Style::filled:
            fill = off ? th.surface : pressed ? Detail::pressedAccent(th) : th.accent;
            ink  = off ? th.textDim : th.onAccent;
            break;
        case Style::outline:
            fill   = pressed ? th.raised : on ? th.accent : th.surface;
            ink    = off ? th.textDim : on ? th.onAccent : th.text;
            border = !on && !off;
            break;
        case Style::plain:
            fill = pressed ? th.surface : on ? th.accent : th.background;
            ink  = off ? th.textDim : on ? th.onAccent : th.accent;
            break;
        }
        if(fill != th.background) { c.fillRoundRect(box, radius, fill); }
        if(border) { c.roundRect(box, radius, 1.5f, th.outline); }
        Text::drawIn(c, box, label, ink);
    }
};

/// How far a hold button has been held: 0 idle, 1 fired.
struct HoldLook {
    float progress{};
};

/// A button that fires once the finger has rested on it for `holdUs`: for a reset, a
/// thing a tap must not do. Its look is the fraction held, for the picture.
struct HoldButton {
    Rect         box{};
    std::int64_t holdUs{1'000'000};
    float        radius{12.0f};
    int          slack{defaultSlack};
    Rect         hit{};

    using Look = HoldLook;

    [[nodiscard]] constexpr Rect target() const { return Detail::targetOf(box, slack, hit); }

    [[nodiscard]] constexpr float distance(Point p) const { return gfx::distance(box, p); }

    [[nodiscard]] constexpr Outcome handle(Session&     s,
                                           Event const& e) const {
        auto const t = Detail::track(s, e, box, target().contains(e.at), distance(e.at));
        if(t.mine && (t.held || t.moved) && t.inside && !s.done && e.heldUs() >= holdUs) {
            s.done = true;
            return {true, true};
        }
        return {t.mine, false};
    }

    /// 0 when idle, 1 when it fired.
    [[nodiscard]] constexpr float progress(Session const& s,
                                           std::int64_t   nowUs) const {
        if(!s.on(box)) { return 0.0f; }
        if(s.done) { return 1.0f; }
        auto const f = static_cast<float>(nowUs - s.downUs) / static_cast<float>(holdUs);
        return f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
    }

    [[nodiscard]] constexpr Look look(Session const& s,
                                      std::int64_t   nowUs) const {
        return {progress(s, nowUs)};
    }

    /// The body fills from the left as the hold progresses.
    template<typename C,
             typename Txt>
    constexpr void draw(C&           c,
                        Theme const& th,
                        Txt const&   label,
                        Look         look = {}) const {
        auto const progress = look.progress;
        auto const held     = progress > 0.0f;
        c.fillRoundRect(box, radius, held ? th.raised : th.surface);
        if(held) {
            auto const g = c.clipped(
              Rect{box.x, box.y, static_cast<int>(static_cast<float>(box.w) * progress), box.h});
            c.fillRoundRect(box, radius, progress >= 1.0f ? th.good : th.accent);
        }
        c.roundRect(box, radius, 1.5f, held ? th.accent : th.outline);
        Text::drawIn(c, box, label, progress >= 1.0f ? th.onAccent : th.text);
    }
};

// ----------------------------------------------------------------------------- switches

/// The look a switch, a box, a slider or a knob has: the finger is on it, and it is
/// enabled at all.
struct ActiveLook {
    bool pressed{};
    bool enabled{true};
};

/// A pill switch: the knob slides to the right when on. `box.h` is the knob's diameter.
/// `hit`, when set, is the row the switch answers for: the label beside it too, since a
/// finger on "AUTO CYCLE" means the switch next to it.
struct Toggle {
    Rect box{};
    int  slack{defaultSlack};
    Rect hit{};

    using Look = ActiveLook;

    [[nodiscard]] constexpr Rect target() const { return Detail::targetOf(box, slack, hit); }

    [[nodiscard]] constexpr float distance(Point p) const { return gfx::distance(box, p); }

    [[nodiscard]] constexpr Outcome handle(Session&     s,
                                           Event const& e,
                                           bool&        on) const {
        return Detail::tapToggle(s, e, box, target(), on);
    }

    [[nodiscard]] constexpr Look look(Session const& s,
                                      bool           enabled = true) const {
        return {.pressed = enabled && s.on(box), .enabled = enabled};
    }

    template<typename C>
    constexpr void draw(C&           c,
                        Theme const& th,
                        bool         on,
                        Look         look = {}) const {
        auto const r    = static_cast<float>(box.h) * 0.5f;
        auto const fill = !look.enabled ? th.surface
                        : on            ? th.accent
                        : look.pressed  ? th.raised
                                        : th.surface;
        Detail::body(c,
                     box,
                     r,
                     fill,
                     !on && look.enabled ? std::optional{look.pressed ? th.accent : th.outline}
                                         : std::nullopt);
        auto const kx = on ? static_cast<float>(box.right()) - r : static_cast<float>(box.x) + r;
        auto const ky = static_cast<float>(box.y) + r;
        c.fillCircle(PointF{kx, ky},
                     r - 4.0f,
                     !look.enabled ? th.textDim
                     : on          ? th.onAccent
                                   : th.text);
    }
};

/// A box with a tick in it.
struct Checkbox {
    Rect  box{};
    float radius{6.0f};
    int   slack{defaultSlack};
    Rect  hit{};

    using Look = ActiveLook;

    [[nodiscard]] constexpr Rect target() const { return Detail::targetOf(box, slack, hit); }

    [[nodiscard]] constexpr float distance(Point p) const { return gfx::distance(box, p); }

    [[nodiscard]] constexpr Outcome handle(Session&     s,
                                           Event const& e,
                                           bool&        on) const {
        return Detail::tapToggle(s, e, box, target(), on);
    }

    [[nodiscard]] constexpr Look look(Session const& s,
                                      bool           enabled = true) const {
        return {.pressed = enabled && s.on(box), .enabled = enabled};
    }

    template<typename C>
    constexpr void draw(C&           c,
                        Theme const& th,
                        bool         on,
                        Look         look = {}) const {
        Detail::body(c,
                     box,
                     radius,
                     on             ? th.accent
                     : look.pressed ? th.raised
                                    : th.surface,
                     on ? std::nullopt : std::optional{look.pressed ? th.accent : th.outline});
        if(on) {
            auto const x = static_cast<float>(box.x);
            auto const y = static_cast<float>(box.y);
            auto const w = static_cast<float>(box.w);
            auto const h = static_cast<float>(box.h);
            auto const t = w * 0.11f;
            c.thickLine(PointF{x + (w * 0.24f), y + (h * 0.52f)},
                        PointF{x + (w * 0.43f), y + (h * 0.72f)},
                        t,
                        th.onAccent);
            c.thickLine(PointF{x + (w * 0.43f), y + (h * 0.72f)},
                        PointF{x + (w * 0.78f), y + (h * 0.30f)},
                        t,
                        th.onAccent);
        }
    }
};

// ------------------------------------------------------------------------------ sliders

/// A straight slider, horizontal, or vertical when the box is taller than wide. A press
/// jumps to the point, a drag follows it; `step` quantises (0: continuous). `box.h` (or
/// `box.w`) is the thumb's diameter; the touch target is the box grown by `slack`.
struct Slider {
    Rect  box{};
    float lo{};
    float hi{1.0f};
    float step{};
    int   slack{20};   ///< a press 20 px past the end still means "all the way"

    using Look = ActiveLook;

    [[nodiscard]] constexpr bool vertical() const { return box.h > box.w; }

    [[nodiscard]] constexpr Rect target() const { return box.inset(-slack); }

    [[nodiscard]] constexpr float distance(Point p) const { return gfx::distance(box, p); }

    /// The track: its length between the thumb's two extreme centres, and the thumb's
    /// radius.
    struct Geometry {
        float len;
        float half;
    };

    [[nodiscard]] constexpr Geometry geometry() const {
        return {static_cast<float>(box.w < box.h ? box.h - box.w : box.w - box.h),
                static_cast<float>(vertical() ? box.w : box.h) * 0.5f};
    }

    /// The value the point stands for, along the track between the thumb's extremes.
    [[nodiscard]] constexpr float valueAt(Point p) const {
        auto const [len, half] = geometry();
        auto const pos         = vertical() ? static_cast<float>(box.bottom() - 1 - p.y)
                                            : static_cast<float>(p.x - box.x);
        auto const f           = len > 0.0f ? (pos - half) / len : 0.0f;
        auto const fc          = f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
        return Detail::quantise(lo + (fc * (hi - lo)), lo, hi, step);
    }

    /// Where the thumb sits for `v`.
    [[nodiscard]] constexpr PointF thumbAt(float v) const {
        auto const f           = hi > lo ? (v - lo) / (hi - lo) : 0.0f;
        auto const fc          = f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
        auto const [len, half] = geometry();
        if(vertical()) {
            return {static_cast<float>(box.x) + half,
                    static_cast<float>(box.bottom()) - half - (fc * len)};
        }
        return {static_cast<float>(box.x) + half + (fc * len), static_cast<float>(box.y) + half};
    }

    template<typename V>
    [[nodiscard]] constexpr Outcome handle(Session&     s,
                                           Event const& e,
                                           V&           v) const {
        auto const t = Detail::track(s, e, box, target().contains(e.at), distance(e.at));
        if(t.pressed || t.moved) { return {true, Detail::assign(v, valueAt(e.at))}; }
        return {t.mine, false};
    }

    [[nodiscard]] constexpr Look look(Session const& s,
                                      bool           enabled = true) const {
        return {.pressed = enabled && s.on(box), .enabled = enabled};
    }

    template<typename C>
    constexpr void draw(C&           c,
                        Theme const& th,
                        float        v,
                        Look         look = {}) const {
        auto const   thumb   = thumbAt(v);
        auto const   half    = geometry().half;
        auto const   tw      = half * 0.5f;   // the track's half thickness
        auto const   active  = look.pressed;
        auto const   enabled = look.enabled;
        PointF const a       = vertical() ? PointF{thumb.x, static_cast<float>(box.bottom()) - half}
                                          : PointF{static_cast<float>(box.x) + half, thumb.y};
        PointF const b       = vertical() ? PointF{thumb.x, static_cast<float>(box.y) + half}
                                          : PointF{static_cast<float>(box.right()) - half, thumb.y};
        c.thickLine(a, b, tw * 2.0f, th.surface);
        c.thickLine(a, thumb, tw * 2.0f, enabled ? th.accent : th.textDim);
        c.fillCircle(thumb, active ? half : half - 2.0f, th.background);
        c.fillCircle(thumb, active ? half - 2.0f : half - 4.0f, enabled ? th.text : th.textDim);
    }
};

/// A slider round an arc: the natural control on a round glass. `r` is the track's
/// middle radius, `width` its thickness (the thumb is a little wider); the track runs
/// `sweepDeg` clockwise from dial angle `startDeg`.
///
/// The touch target is the band grown by `slack` outward and by `reach` inward: a ring
/// on the rim is aimed at from the glass edge and the finger lands well inside it (on
/// the glass, 2026-09-05, presses meant for a ring at radius 200 landed at 118 to 172,
/// and every one of them was a page swipe instead). A press on the thumb (within
/// `thumbDeg` of it) grabs it where it is; a press anywhere else on the band jumps the
/// value to the finger's angle first, so the thumb is under the finger from the start
/// (a grab elsewhere that only turned from the old value was awkward on the glass,
/// 2026-09-06). From there dragging is relative: the value moves by the angle the finger
/// turns through, the ends clamp, and the gap in the ring is just more travel. A press
/// within `regrabUs` of the ring's own release and within `regrabDeg` of where the
/// finger was lost carries the drag on without a jump: on the rim the CST9217 loses a
/// finger and finds it again every 150 to 200 ms (the same frames as a real lift,
/// 2026-09-06), and each find used to be a fresh grab. A quick second tap elsewhere is
/// not that, and jumps (it did not, at first). `absolute` makes every move a jump too,
/// for a ring that is a dial rather than a knob.
struct ArcSlider {
    PointF centre{};
    float  r{};
    float  width{};
    float  startDeg{225.0f};
    float  sweepDeg{270.0f};
    float  lo{};
    float  hi{1.0f};
    float  step{};
    float  slack{14.0f};
    float  reach{60.0f};
    bool   absolute{false};

    /// A press this close to the thumb, in degrees, grabs it without moving it: the
    /// thumb's own size plus a little on a ring of radius 200. Wider, and a press near
    /// the thumb visibly fails to jump to the finger (12 degrees did, 2026-09-06).
    static constexpr float thumbDeg = 8.0f;

    /// A press this soon after the ring's own release, and this close in angle to where
    /// the finger was lost, is the same drag going on.
    static constexpr std::int64_t regrabUs  = 300'000;
    static constexpr float        regrabDeg = 20.0f;

    using Look = ActiveLook;

    /// The bounding box, which is the control's identity.
    [[nodiscard]] constexpr Rect bounds() const {
        auto const outer = r + (width * 0.5f) + slack;
        return {static_cast<int>(cx::floor(centre.x - outer)),
                static_cast<int>(cx::floor(centre.y - outer)),
                static_cast<int>(cx::ceil(2.0f * outer)) + 1,
                static_cast<int>(cx::ceil(2.0f * outer)) + 1};
    }

    /// Degrees from the start, folded so the gap maps onto the nearer end.
    [[nodiscard]] constexpr float relativeDeg(Point p) const {
        auto rel = dialAngle(centre, p) - startDeg;
        while(rel < 0.0f) { rel += 360.0f; }
        while(rel >= 360.0f) { rel -= 360.0f; }
        if(rel > sweepDeg) { rel = (rel - sweepDeg) < (360.0f - rel) ? sweepDeg : 0.0f; }
        return rel;
    }

    /// Are two points within `deg` of each other, seen from the centre?
    [[nodiscard]] constexpr bool nearDeg(Point a,
                                         Point b,
                                         float deg) const {
        auto const d = Detail::wrapDeg(dialAngle(centre, a) - dialAngle(centre, b));
        return d > -deg && d < deg;
    }

    /// Is `p` on the touch target: the band, `reach` inside it and `slack` outside?
    [[nodiscard]] constexpr bool onBand(Point p) const {
        auto const d = gfx::distance(centre, p);
        return d >= r - (width * 0.5f) - reach && d <= r + (width * 0.5f) + slack;
    }

    /// How far `p` is from the band itself: 0 on it, otherwise the radial gap. A button
    /// inside the ring's reach is nearer to a finger on it than the band is.
    [[nodiscard]] constexpr float distance(Point p) const {
        auto const d = gfx::distance(centre, p) - r;
        auto const g = (d < 0.0f ? -d : d) - (width * 0.5f);
        return g < 0.0f ? 0.0f : g;
    }

    [[nodiscard]] constexpr float valueAt(Point p) const {
        auto const f = sweepDeg > 0.0f ? relativeDeg(p) / sweepDeg : 0.0f;
        return Detail::quantise(lo + (f * (hi - lo)), lo, hi, step);
    }

    /// The value `deg` degrees of turn away from `from`.
    [[nodiscard]] constexpr float valueTurned(float from,
                                              float deg) const {
        auto const f = sweepDeg > 0.0f ? deg / sweepDeg : 0.0f;
        return Detail::quantise(from + (f * (hi - lo)), lo, hi, step);
    }

    [[nodiscard]] constexpr float degreeOf(float v) const {
        auto const f  = hi > lo ? (v - lo) / (hi - lo) : 0.0f;
        auto const fc = f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
        return startDeg + (fc * sweepDeg);
    }

    template<typename V>
    [[nodiscard]] constexpr Outcome handle(Session&     s,
                                           Event const& e,
                                           V&           v) const {
        auto const b      = bounds();
        auto const prev   = s.at;   // before track() moves it
        auto const regrab = s.released == b && e.tUs - s.releasedUs <= regrabUs
                         && nearDeg(e.at, s.releasedAt, regrabDeg);   // ditto
        auto const aimed  = e.kind == Kind::press || e.kind == Kind::probe;
        auto const t      = Detail::track(s, e, b, aimed ? onBand(e.at) : true, distance(e.at));
        if(absolute) {
            if(t.pressed || t.moved) { return {true, Detail::assign(v, valueAt(e.at))}; }
            return {t.mine, false};
        }
        if(t.pressed) {
            auto const off
              = Detail::wrapDeg(dialAngle(centre, e.at) - degreeOf(static_cast<float>(v)));
            auto const onThumb = off > -thumbDeg && off < thumbDeg;
            auto const fired   = !onThumb && !regrab && Detail::assign(v, valueAt(e.at));
            s.grab             = static_cast<float>(v);
            s.turn             = 0.0f;
            return {true, fired};
        }
        if(t.moved) {
            // The turn since the last point, the short way round. Reports come a
            // hundred times a second, so a finger on the ring turns a few degrees between
            // two of them; a jump of a third of a turn or more is the finger crossing the
            // centre (close to a half turn), and is not a turn.
            auto const d = Detail::wrapDeg(dialAngle(centre, e.at) - dialAngle(centre, prev));
            if(d > -120.0f && d < 120.0f) { s.turn += d; }
            return {true, Detail::assign(v, valueTurned(s.grab, s.turn))};
        }
        return {t.mine, false};
    }

    [[nodiscard]] constexpr Look look(Session const& s,
                                      bool           enabled = true) const {
        return {.pressed = enabled && s.on(bounds()), .enabled = enabled};
    }

    template<typename C>
    constexpr void draw(C&           c,
                        Theme const& th,
                        float        v,
                        Look         look = {}) const {
        auto const deg = degreeOf(v);
        c.arcRound(centre, r, startDeg, sweepDeg, width, th.surface);
        if(deg > startDeg) {
            c.arcRound(centre,
                       r,
                       startDeg,
                       deg - startDeg,
                       width,
                       look.enabled ? th.accent : th.textDim);
        }
        auto const thumb = dialPoint(centre, r, deg);
        auto const tr    = (width * 0.5f) + (look.pressed ? 6.0f : 4.0f);
        c.fillCircle(thumb, tr, th.background);
        c.fillCircle(thumb, tr - 2.0f, look.enabled ? th.text : th.textDim);
    }
};

// ------------------------------------------------------------------------------ stepper

/// Which of a stepper's keys is pressed: -1, 0 or +1.
struct StepperLook {
    int  side{};
    bool enabled{true};
};

/// `-` and `+` at the two ends of the box, the value drawn between them by the page (it
/// knows the unit and the face). A press steps once, a held finger repeats on every
/// `hold` event.
struct Stepper {
    Rect  box{};
    float lo{};
    float hi{1.0f};
    float step{1.0f};
    float radius{10.0f};
    int   slack{defaultSlack};

    using Look = StepperLook;

    [[nodiscard]] constexpr Rect minus() const { return {box.x, box.y, box.h, box.h}; }

    [[nodiscard]] constexpr Rect plus() const { return {box.right() - box.h, box.y, box.h, box.h}; }

    /// The room between the two buttons, for the value.
    [[nodiscard]] constexpr Rect middle() const {
        return {box.x + box.h, box.y, box.w - (2 * box.h), box.h};
    }

    /// The two keys grown by `slack`: a press near either is that key's, the value
    /// between them is nobody's.
    [[nodiscard]] constexpr bool hits(Point p) const {
        return minus().inset(-slack).contains(p) || plus().inset(-slack).contains(p);
    }

    /// Which key a point is nearer: -1 or +1.
    [[nodiscard]] constexpr int keyOf(Point p) const { return p.x < box.x + (box.w / 2) ? -1 : 1; }

    /// How far `p` is from the nearer key: the value between them is not the picture.
    [[nodiscard]] constexpr float distance(Point p) const {
        auto const a = gfx::distance(minus(), p);
        auto const b = gfx::distance(plus(), p);
        return a < b ? a : b;
    }

    /// -1, 0 or +1: the half being pressed, for the picture.
    [[nodiscard]] constexpr int side(Session const& s) const {
        return s.on(box) ? keyOf(s.from) : 0;
    }

    template<typename V>
    [[nodiscard]] constexpr Outcome handle(Session&     s,
                                           Event const& e,
                                           V&           v) const {
        auto const t = Detail::track(s, e, box, hits(e.at), distance(e.at));
        if((t.pressed || t.held) && t.inside) {
            auto const dir = static_cast<float>(keyOf(s.from));
            return {
              true,
              Detail::assign(v,
                             Detail::quantise(static_cast<float>(v) + (dir * step), lo, hi, step))};
        }
        return {t.mine, false};
    }

    [[nodiscard]] constexpr Look look(Session const& s,
                                      bool           enabled = true) const {
        return {.side = enabled ? side(s) : 0, .enabled = enabled};
    }

    template<typename C>
    constexpr void draw(C&           c,
                        Theme const& th,
                        Look         look = {}) const {
        auto const key = [&](Rect const& k, bool pressed, bool plusSign) {
            Detail::body(c,
                         k,
                         radius,
                         pressed ? th.raised : th.surface,
                         std::optional{pressed ? th.accent : th.outline});
            auto const ink = look.enabled ? th.text : th.textDim;
            auto const len = k.w / 2;
            auto const t   = k.h > 30 ? 4 : 3;
            auto const cx  = k.x + (k.w / 2);
            auto const cy  = k.y + (k.h / 2);
            c.fillRect(cx - (len / 2), cy - (t / 2), len, t, ink);
            if(plusSign) { c.fillRect(cx - (t / 2), cy - (len / 2), t, len, ink); }
        };
        key(minus(), look.side < 0, false);
        key(plus(), look.side > 0, true);
    }
};

// ---------------------------------------------------------------------------- segmented

/// The segment under the finger, or -1.
struct SegmentedLook {
    int pressed{-1};
};

/// N choices side by side, one selected. The selection is an int or an enum of the
/// page's own (`ThemeMode`): `handle` writes it back as what it is.
template<std::size_t N>
struct Segmented {
    Rect  box{};
    float radius{8.0f};
    int   slack{defaultSlack};

    using Look = SegmentedLook;

    [[nodiscard]] constexpr Rect target() const { return box.inset(-slack); }

    [[nodiscard]] constexpr float distance(Point p) const { return gfx::distance(box, p); }

    [[nodiscard]] constexpr Rect segment(std::size_t i) const {
        return box.column(static_cast<int>(i), static_cast<int>(N));
    }

    /// The segment under `p`, or the nearest one for a point on the target but off
    /// the box; -1 outside the target.
    [[nodiscard]] constexpr int indexAt(Point p) const {
        if(!target().contains(p) || box.w <= 0) { return -1; }
        auto const i = ((p.x - box.x) * static_cast<int>(N)) / box.w;
        return i < 0 ? 0 : i >= static_cast<int>(N) ? static_cast<int>(N) - 1 : i;
    }

    template<typename S>
        requires std::integral<S> || std::is_enum_v<S>
    [[nodiscard]] constexpr Outcome handle(Session&     s,
                                           Event const& e,
                                           S&           selected) const {
        auto const t = Detail::track(s, e, box, target().contains(e.at), distance(e.at));
        if(t.released && t.inside) {
            auto const i = indexAt(e.at);
            if(i >= 0 && i != Detail::indexOf(selected)) {
                selected = static_cast<S>(i);
                return {true, true};
            }
        }
        return {t.mine, false};
    }

    /// The segment under the finger, or -1.
    [[nodiscard]] constexpr int pressed(Session const& s) const {
        return s.on(box) ? indexAt(s.at) : -1;
    }

    [[nodiscard]] constexpr Look look(Session const& s) const { return {pressed(s)}; }

    template<typename C,
             typename Txt,
             typename S>
    constexpr void draw(C&                   c,
                        Theme const&         th,
                        std::array<Txt,
                                   N> const& labels,
                        S                    selected,
                        Look                 look = {}) const {
        auto const sel = Detail::indexOf(selected);
        c.fillRoundRect(box, radius, th.surface);
        for(std::size_t i = 0; i < N; ++i) {
            auto const seg = segment(i);
            auto const idx = static_cast<int>(i);
            if(idx == sel) {
                c.fillRoundRect(seg, radius, th.accent);
            } else if(idx == look.pressed) {
                c.fillRoundRect(seg, radius, th.raised);
            } else if(i > 0 && static_cast<int>(i) - 1 != sel) {
                c.vLine(seg.x, seg.y + 8, seg.h - 16, th.outline);
            }
            Text::drawIn(c, seg, labels[i], idx == sel ? th.onAccent : th.textDim);
        }
        c.roundRect(box, radius, 1.5f, th.outline);
    }
};

}   // namespace gfx::ui
