#pragma once

#include "Color.hpp"

/// A palette by role. A page that takes a `Theme` draws by role -- the ground, a
/// control's body, the readings, the lit part -- and never by colour, so the whole panel
/// changes palette by being handed a different constant: day, night, a light ground for
/// sun on the glass. Eleven roles are enough for every control in Controls.hpp and for
/// an instrument page; a page that is a specific object (a nixie tube is orange, a radar
/// is green) has nothing to take from a theme and does not.
namespace gfx {

struct Theme {
    Rgb565 background;   ///< the ground
    Rgb565 surface;      ///< a control's body at rest, a tile, a track
    Rgb565 raised;       ///< a control's body pressed, a thumb, a knob
    Rgb565 outline;      ///< borders, separators, faint ticks
    Rgb565 text;         ///< readings
    Rgb565 textDim;      ///< labels, units, disabled text
    Rgb565 accent;       ///< the lit part: a switch on, a slider's fill, the selected segment
    Rgb565 onAccent;     ///< text over accent
    Rgb565 good;
    Rgb565 warn;
    Rgb565 bad;

    friend constexpr bool operator==(Theme const&,
                                     Theme const&) = default;
};

/// Two to start with. An application adds its own next to its pages.
namespace Themes {
    /// White readings and an amber accent on black: an AMOLED in daylight.
    inline constexpr Theme dark{
      .background = Colors::black,
      .surface    = Rgb565::fromHex(0x1E1E1E),
      .raised     = Rgb565::fromHex(0x3A3A3A),
      .outline    = Rgb565::fromHex(0x404040),
      .text       = Colors::white,
      .textDim    = Rgb565::fromHex(0x8C8C8C),
      .accent     = Rgb565::fromHex(0xFFB020),
      .onAccent   = Colors::black,
      .good       = Rgb565::fromHex(0x40D060),
      .warn       = Rgb565::fromHex(0xFFB020),
      .bad        = Rgb565::fromHex(0xFF3020),
    };

    /// Dark text on a warm light ground: sun on the glass.
    inline constexpr Theme light{
      .background = Rgb565::fromHex(0xF2EFE8),
      .surface    = Rgb565::fromHex(0xDDD8CE),
      .raised     = Rgb565::fromHex(0xC4BEB2),
      .outline    = Rgb565::fromHex(0xA8A296),
      .text       = Rgb565::fromHex(0x1A1A1A),
      .textDim    = Rgb565::fromHex(0x5C5852),
      .accent     = Rgb565::fromHex(0xC0620A),
      .onAccent   = Colors::white,
      .good       = Rgb565::fromHex(0x1E8E3E),
      .warn       = Rgb565::fromHex(0xC0620A),
      .bad        = Rgb565::fromHex(0xC81E14),
    };
}   // namespace Themes

}   // namespace gfx
