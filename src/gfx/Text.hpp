#pragma once

/// Text on a canvas, in five parts. Include this for all of them, or a part on its own:
///
///   Typeface.hpp   Typeface<face, emoji, kerning>, the checked literal (Checked,
///                  Text::literal), Align / VAlign / Anchor / Facing
///   TextCache.hpp  the glyph and icon run caches (Traits::glyphCacheRuns / iconCacheRuns)
///   TextDraw.hpp   Text::draw and drawIn, Text::Line, width / bounds / height, missing()
///   ArcText.hpp    Text::drawArc: a line along a circle
///   Prerender.hpp  Text::prerender / prerenderIcon: text and emoji rendered by the compiler
#include "ArcText.hpp"
#include "Prerender.hpp"
#include "TextCache.hpp"
#include "TextDraw.hpp"
#include "Typeface.hpp"
