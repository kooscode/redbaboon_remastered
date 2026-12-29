// What the island hides (docs/design.md §5): a horizon around the camera, built from the terrain's height field, that
// tells whether something is wholly behind the ground. It never hides anything of which a pixel would show: every
// height it uses is the lowest the ground can have there, at any level of detail. Independent of the graphics API.
#pragma once

#include "core/vmath.h"

#include <vector>

namespace render {

// The height field: resolution x resolution heights over [-size / 2, size / 2] in X and Z, drawn as triangles between
// its samples, between every second one from halfDistance on and every fourth from quarterDistance on (each blending
// into the next before that, so these are where the blending starts). Vertices may stand up to `push` metres aside.
struct TerrainOccluder {
    const float* heights = nullptr;
    int resolution = 0;
    float size = 0.0f;
    float halfDistance = 0.0f;
    float quarterDistance = 0.0f;
    float push = 0.0f;
};

class Horizon {
public:
    // Keeps the lowest heights of the field's cells (the heights themselves are not kept).
    void SetTerrain(const TerrainOccluder& occluder);

    // Starts a view from `eye`; only ground closer than `farthest` hides anything (what lies beyond may not be drawn).
    void Begin(const Vec3& eye, float farthest);

    // Nothing is hidden until the next Begin.
    void End();

    // Whether an upright cylinder (its axis at x and z, `radius` across, its top at `top`) is behind the ground.
    bool Hides(float x, float z, float radius, float top);

    // Whether the ground stands before everything far away in a direction (the sun).
    bool HidesDirection(const Vec3& direction);

    // Whether the mirror image of an upright cylinder in the sea (y = 0) is out of sight: behind ground that stands
    // before the water it would show in, or before the cylinder itself. The waves move the image about, by up to
    // `wobble` (the tangent of the angle).
    bool HidesReflection(float x, float z, float radius, float bottom, float top, float wobble);

private:
    static constexpr int SECTORS = 256;
    static constexpr int STEPS = 32;
    static constexpr int LEVELS = 7;

    // The sectors a circle on the ground spans (`first` may be negative: the sectors go round).
    void SpanSectors(float dx, float dz, float share, float wobble, int& first, int& last) const;
    int LastStepBefore(float distance) const;
    float LowestAround(float x, float z, float reach, int level) const;
    void BuildSector(int sector);
    void Need(int sector);

    TerrainOccluder terrain;
    std::vector<float> lowest[LEVELS]; // a square cell's lowest height, cells twice as wide at each level
    int cells[LEVELS] = {};
    float cellSize = 0.0f;
    Vec3 eye;
    bool active = false;
    int stepCount = 0;
    float stepDistance[STEPS] = {};
    // Each sector is built around where the eye was, with room for it to move by REACH; a few that are in use are built
    // again each frame, so that few run out of room at once.
    Vec3 builtAt[SECTORS];
    bool built[SECTORS] = {};
    bool used[SECTORS] = {};
    int refreshNext = 0;
    // The lowest height across the sector at each step, less a margin.
    float ground[SECTORS][STEPS] = {};
    // By step first: a test reads one step of neighbouring sectors, which so share cache lines.
    float highest[STEPS][SECTORS] = {}; // the highest `ground` up to each step
    float slope[STEPS][SECTORS] = {};   // the steepest rise (height over distance) the ground hides, up to each step
};

} // namespace render
