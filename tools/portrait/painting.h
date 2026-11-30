// The procedural portrait of Captain "Red" Baboon (painting.cpp): a mandrill-faced pilot seen from the front, sculpted
// as a relief and painted at build time. docs/design.md §8.
#pragma once

#include "core/vmath.h"

#include <vector>

namespace portrait {

// The picture the game gets, square.
constexpr int SIZE = 512;

// A finished picture: colour 0..1 and coverage (alpha, 0 where the background shows), SIZE x SIZE, rows from the top.
struct Picture {
    std::vector<Vec3> colour;
    std::vector<float> alpha;
};

// How to paint it: the finished painting, or for checking, the forms in plain grey (clay) or each material in a flat
// colour.
enum class PaintMode {
    FINISHED,
    CLAY,
    MATERIALS,
};

Picture Paint(PaintMode mode);

} // namespace portrait
