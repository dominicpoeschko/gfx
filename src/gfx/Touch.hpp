#pragma once

#include "Geometry.hpp"

#include <cstdint>
#include <cstdlib>
#include <optional>

/// Touch input, independent of any controller: a `Pointer` is one report (down or not,
/// where, when), a `Tracker` turns a run of them into press / move / release / hold
/// events, and `classify` names what a release amounted to (a tap, a swipe, a long
/// press). Controls.hpp consumes the events; a page's own gestures come from `classify`.
/// One finger: a second one is the caller's to drop or to track with a second Tracker.
namespace gfx::ui {

/// One report from a touch controller.
struct Pointer {
    bool         down{};
    Point        at{};
    std::int64_t tUs{};
};

enum class Kind : std::uint8_t {
    press,     ///< the finger went down at `at`
    move,      ///< it moved to `at` (only when the point changed)
    release,   ///< it lifted; `at` is where it was last seen
    hold,      ///< time passed with it down: after HoldAfterUs, then every HoldEveryUs
    probe,     ///< a press is coming at `at`: a control says how near it is (PageInput sends
               ///< one before every press, so overlapping targets go to the nearest control)
};

struct Event {
    Kind         kind{};
    Point        at{};       ///< the finger now (release: where it was last)
    Point        from{};     ///< where it went down
    std::int64_t tUs{};      ///< this sample
    std::int64_t downUs{};   ///< the press

    [[nodiscard]] constexpr int dx() const { return at.x - from.x; }

    [[nodiscard]] constexpr int dy() const { return at.y - from.y; }

    /// How long the finger has been down at this event.
    [[nodiscard]] constexpr std::int64_t heldUs() const { return tUs - downUs; }
};

/// When a resting finger produces `hold` events: the first after `afterUs`, then one
/// every `everyUs` (a stepper's repeat rate).
struct HoldRules {
    std::int64_t afterUs = 400'000;
    std::int64_t everyUs = 120'000;
};

/// Reports in, events out. `feed` one report at a time; `tick` whenever time passes, so
/// a finger that rests produces `hold` events for a stepper's repeat or a hold-to-confirm
/// button. Both return the event they produced, if any.
///
/// `releaseGraceUs`: a "no finger" report ends the press only once this long has passed
/// without the finger coming back, and the release then comes from `tick`, stamped at
/// the lift. For a controller that really does drop a finger mid-drag, which would
/// otherwise turn one drag into a run of release / press pairs. It also merges taps that
/// come faster than the grace into one press (on the glass, 2026-09-06, 120 ms turned
/// five quick taps into a hold), so it is a last resort: the CST9217's "blink" turned out
/// to be a frame its decoder misread, and is fixed there. 0, the default, releases at
/// once.
class Tracker {
public:
    HoldRules    hold{};
    std::int64_t releaseGraceUs{};

    constexpr Tracker() = default;

    constexpr explicit Tracker(HoldRules rules) : hold{rules} {}

    constexpr std::optional<Event> feed(Pointer const& p) {
        if(p.down && !down_) {
            down_   = true;
            from_   = p.at;
            last_   = p.at;
            downUs_ = p.tUs;
            holdUs_ = p.tUs;
            holds_  = 0;
            return Event{Kind::press, p.at, p.at, p.tUs, p.tUs};
        }
        if(p.down) {
            lifted_ = false;   // back within the grace, or never gone
            if(p.at == last_) { return std::nullopt; }
            last_ = p.at;
            return Event{Kind::move, p.at, from_, p.tUs, downUs_};
        }
        if(down_) {
            if(releaseGraceUs > 0) {
                if(!lifted_) {
                    lifted_ = true;
                    liftUs_ = p.tUs;
                }
                return std::nullopt;   // tick() releases once the grace has passed
            }
            down_ = false;
            return Event{Kind::release, last_, from_, p.tUs, downUs_};
        }
        return std::nullopt;
    }

    constexpr std::optional<Event> tick(std::int64_t nowUs) {
        if(!down_) { return std::nullopt; }
        if(lifted_) {
            if(nowUs - liftUs_ < releaseGraceUs) { return std::nullopt; }
            down_   = false;
            lifted_ = false;
            return Event{Kind::release, last_, from_, liftUs_, downUs_};
        }
        auto const due = holdUs_ + (holds_ == 0 ? hold.afterUs : hold.everyUs);
        if(nowUs < due) { return std::nullopt; }
        holdUs_ = nowUs;
        ++holds_;
        return Event{Kind::hold, last_, from_, nowUs, downUs_};
    }

    [[nodiscard]] constexpr bool down() const { return down_; }

    [[nodiscard]] constexpr Point at() const { return last_; }

private:
    bool          down_{};
    bool          lifted_{};   ///< a "no finger" report came; the grace is running
    Point         from_{};
    Point         last_{};
    std::int64_t  downUs_{};
    std::int64_t  holdUs_{};
    std::int64_t  liftUs_{};
    std::uint32_t holds_{};
};

enum class Gesture : std::uint8_t {
    none,
    tap,
    swipeLeft,
    swipeRight,
    swipeUp,
    swipeDown,
    longPress
};

/// The thresholds: a swipe is at least `swipePx` along its axis, at least twice that
/// across, and quick; a tap barely moves and is quicker; a long press barely moves and is
/// slow. Anything else (a slow drag, a diagonal) is nothing.
struct GestureRules {
    int          swipePx     = 60;
    int          tapPx       = 20;
    std::int64_t swipeMaxUs  = 600'000;
    std::int64_t tapMaxUs    = 300'000;
    std::int64_t longPressUs = 700'000;
};

/// What a release amounted to.
constexpr Gesture classify(Event const&        release,
                           GestureRules const& r = {}) {
    if(release.kind != Kind::release) { return Gesture::none; }
    auto const dx  = release.dx();
    auto const dy  = release.dy();
    auto const adx = dx < 0 ? -dx : dx;
    auto const ady = dy < 0 ? -dy : dy;
    auto const dt  = release.heldUs();
    if(adx >= r.swipePx && adx >= 2 * ady && dt <= r.swipeMaxUs) {
        return dx < 0 ? Gesture::swipeLeft : Gesture::swipeRight;
    }
    if(ady >= r.swipePx && ady >= 2 * adx && dt <= r.swipeMaxUs) {
        return dy < 0 ? Gesture::swipeUp : Gesture::swipeDown;
    }
    if(adx < r.tapPx && ady < r.tapPx) {
        if(dt <= r.tapMaxUs) { return Gesture::tap; }
        if(dt >= r.longPressUs) { return Gesture::longPress; }
    }
    return Gesture::none;
}

/// The policy above the tracker, for a page with controls and gestures of its own: a
/// press goes to the page's controls, after a `probe` at the same point so that, where
/// their targets overlap, the one nearest the finger takes it (Controls.hpp, Session);
/// while one of them holds the finger every event goes there too, and that release is
/// not a gesture; a release nobody claimed is classified. `interact(Event const&) -> bool`
/// is the page's, true when a control took the event. Both `feed` and `tick` return the
/// gesture of an unclaimed release, if any.
///
///     gfx::ui::PageInput input{};
///     if(auto g = input.feed(pointer, [&](auto const& e) { return interact(page, e); })) { ... }
///     if(auto g = input.tick(nowUs, ...)) { ... }
struct PageInput {
    Tracker      tracker{};
    GestureRules rules{};
    bool         claimed{};   ///< a control holds the finger

    template<typename Interact>
    constexpr std::optional<Gesture> feed(Pointer const& p,
                                          Interact&&     interact) {
        if(auto const e = tracker.feed(p)) { return offer(*e, interact); }
        return std::nullopt;
    }

    template<typename Interact>
    constexpr std::optional<Gesture> tick(std::int64_t nowUs,
                                          Interact&&   interact) {
        if(auto const e = tracker.tick(nowUs)) { return offer(*e, interact); }
        return std::nullopt;
    }

    template<typename Interact>
    constexpr std::optional<Gesture> offer(Event const& e,
                                           Interact&&   interact) {
        if(e.kind == Kind::press) {
            auto probe = e;
            probe.kind = Kind::probe;
            static_cast<void>(interact(probe));
            claimed = static_cast<bool>(interact(e));
            return std::nullopt;
        }
        if(claimed) {
            static_cast<void>(interact(e));
            if(e.kind == Kind::release) { claimed = false; }
            return std::nullopt;
        }
        if(e.kind != Kind::release) { return std::nullopt; }
        return classify(e, rules);
    }
};

}   // namespace gfx::ui
