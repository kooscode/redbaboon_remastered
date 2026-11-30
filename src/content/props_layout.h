// Layout of the props texture atlas (MakePropsTexture, 512 x 512), shared by the props, the pickups and the painter.
// Rectangles in atlas pixels; on a card the rectangle's top row (v0) is the card's top. Internal to src/content
// (docs/design.md §7).
#pragma once

#include "content/content.h"
#include "content/mesh_builder.h"

namespace content {

constexpr int PROPS_TEX = 512;

// Vegetation (cut-outs: alpha 0 outside the shape).
constexpr AtlasRect PX_FROND = {0, 0, 64, 128};        // one palm frond from above: rachis up the middle, base at v1
constexpr AtlasRect PX_BANANA_LEAF = {64, 0, 64, 128}; // banana plant leaf card, base at the bottom
constexpr AtlasRect PX_TRUNK = {128, 0, 32, 128};      // palm bark rings: u around, v from the top down to the base
constexpr AtlasRect PX_VINES = {0, 128, 64, 128};      // hanging creepers, top at v0
constexpr AtlasRect PX_CANOPY = {0, 384, 256, 128};    // jungle tree crown from the side (leafy dome), bottom at v1
constexpr AtlasRect PX_CANOPY_TOP = {256, 384, 128, 128}; // the crown from above
// Buildings and materials (opaque; most tile within their rectangle).
constexpr AtlasRect PX_ROOF = {160, 0, 96, 64};        // weathered clay roof tiles (rows across v), light: tint it
constexpr AtlasRect PX_WALL = {160, 64, 96, 64};       // lime plaster wall, door on the left half, window on the right
constexpr AtlasRect PX_CRATE = {64, 128, 64, 64};      // supply crate face, stencilled
constexpr AtlasRect PX_PLANKS = {128, 128, 64, 64};    // weathered planks (decks, boats, platforms)
constexpr AtlasRect PX_ROCK = {192, 128, 64, 64};      // rock
constexpr AtlasRect PX_FLAG = {64, 192, 64, 64};       // the pirates' flag
constexpr AtlasRect PX_BANANA_SKIN = {128, 192, 64, 64}; // banana skin: u around, v from stem to tip
constexpr AtlasRect PX_TOWN_FLAG = {192, 224, 64, 32}; // the harbour's ensign
constexpr AtlasRect PX_STRATA = {256, 0, 128, 256};    // canyon wall beds: one 96 m slab, wraps in u and v
constexpr AtlasRect PX_STONE = {384, 0, 128, 128};     // coursed masonry blocks with moss in the joints, wraps
constexpr AtlasRect PX_CARVED = {384, 128, 128, 128};  // weathered carved frieze of angular glyphs, wraps in u
constexpr AtlasRect PX_TIMBER = {0, 256, 128, 128};    // silvered board wall, door on the left half, window right
constexpr AtlasRect PX_BANNER = {128, 256, 64, 128};   // ape-made war banner, tattered (cut-out), top at v0
constexpr AtlasRect PX_CORRUGATED = {192, 256, 64, 128}; // rusty corrugated iron, ribs along v
constexpr AtlasRect PX_IDOL_FACE = {256, 256, 128, 128}; // carved stone ape face (brow, sockets, muzzle, fangs)
constexpr AtlasRect PX_IRON = {384, 256, 128, 128};    // rusted riveted iron plates, wraps
constexpr AtlasRect PX_PAINTED = {384, 384, 128, 128}; // pale painted steel with rust streaks (tint it), wraps
constexpr int PX_SWATCH_X = 192;
constexpr int PX_SWATCH_Y = 192;

enum PropSwatch {
    PS_WHITE,
    PS_INK,
    PS_DARK_WOOD,
    PS_METAL,
    PS_RED,
    PS_YELLOW,
    PS_LAMP,
    PS_ROPE,
    PS_COUNT,
};

inline UvRect PropRect(const AtlasRect& r)
{
    return AtlasUv(r.x, r.y, r.w, r.h, PROPS_TEX);
}

inline UvRect PropSwatchUv(int s)
{
    return AtlasSwatch(PX_SWATCH_X + (s % 4) * 16 + 4, PX_SWATCH_Y + (s / 4) * 16 + 4, 8, 8, PROPS_TEX);
}

} // namespace content
