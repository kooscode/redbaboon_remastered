// The overlay's font: an art-deco face drawn for RedBaboon Remastered from strokes (font_deco.cpp), tall capitals
// with heavy verticals, hairline horizontals and low waists, rendered with anti-aliasing into a texture big enough
// to stay sharp from small HUD text to the title cards at 1080i. Metrics are in font units: each glyph is 6 units
// wide and 8 high, the pen advances 7 units per character and lines are 10 units apart (render.h's DrawText scale is
// overlay units per font unit). Private to the renderer.
#pragma once

#include "core/geometry.h"

namespace render {

constexpr int GLYPH_WIDTH = 6;
constexpr int GLYPH_HEIGHT = 8;
constexpr int GLYPH_ADVANCE = 7;
constexpr int GLYPH_LINE_HEIGHT = 10;

// The font texture: 16 x 8 cells for ASCII 0..127, FONT_CELL_PIXELS square, FONT_UNIT_PIXELS per font unit. A cell
// holds its glyph with FONT_MARGIN units of room on every side (for the anti-aliased edges); glyph unit (x, y) is at
// cell pixel ((x + FONT_MARGIN) * FONT_UNIT_PIXELS, (y + FONT_MARGIN) * FONT_UNIT_PIXELS). Cell 127 is solid white
// (rectangles).
constexpr int FONT_COLUMNS = 16;
constexpr int FONT_ROWS = 8;
constexpr int FONT_CELL_PIXELS = 64;
constexpr int FONT_UNIT_PIXELS = 6;
constexpr float FONT_MARGIN = 0.5f;
constexpr int FONT_TEXTURE_WIDTH = FONT_COLUMNS * FONT_CELL_PIXELS;
constexpr int FONT_TEXTURE_HEIGHT = FONT_ROWS * FONT_CELL_PIXELS;
constexpr int FONT_SOLID_CELL = 127;

// White glyphs on transparent black, alpha = coverage.
ImageData BuildDecoFont();

} // namespace render
