// What the island hides (occlusion.h). The directions around the camera are cut into sectors; for each, at growing
// distances, the lowest height the ground can have anywhere across the sector gives the rise under which every ray of
// the sector has gone into the ground by then. A sector is built when something first asks for it.
#include "render/occlusion.h"

#include <math.h>
#include <string.h>

#include <algorithm>

namespace render {

namespace {

constexpr float NEAREST_STEP = 24.0f;  // the first distance sampled, and each next one farther by STEP_GROWTH
constexpr float STEP_GROWTH = 1.2f;
constexpr float NOTHING = -1e9f;       // ground this low hides nothing
constexpr float REACH = 8.0f;          // metres the eye may move from where a sector was built
constexpr int REFRESHED = 64;          // sectors looked at each frame to be built again
constexpr float MARGIN = 0.5f;         // metres of height given away to rounding

} // namespace

void Horizon::SetTerrain(const TerrainOccluder& occluder)
{
    terrain = occluder;
    terrain.heights = nullptr;
    active = false;
    memset(built, 0, sizeof(built));
    int side = occluder.resolution - 1;
    cellSize = occluder.size / static_cast<float>(side);
    for (int level = 0; level < LEVELS; level++) {
        int count = side >> level;
        cells[level] = count;
        lowest[level].assign(static_cast<size_t>(count) * count, NOTHING);
        for (int j = 0; j < count; j++) {
            for (int i = 0; i < count; i++) {
                float low = 0.0f;
                if (level == 0) {
                    const float* a = occluder.heights + static_cast<size_t>(j) * occluder.resolution + i;
                    const float* b = a + occluder.resolution;
                    low = std::min(std::min(a[0], a[1]), std::min(b[0], b[1]));
                } else {
                    const float* a = lowest[level - 1].data() + static_cast<size_t>(j) * 2 * cells[level - 1] + i * 2;
                    const float* b = a + cells[level - 1];
                    low = std::min(std::min(a[0], a[1]), std::min(b[0], b[1]));
                }
                lowest[level][static_cast<size_t>(j) * count + i] = low;
            }
        }
    }
}

void Horizon::Begin(const Vec3& from, float farthest)
{
    active = false;
    eye = from;
    if (cells[0] == 0)
        return;
    // From inside the ground (a camera pushed into a cliff) the ground's back faces hide nothing.
    if (LowestAround(eye.x, eye.z, terrain.push, 0) > eye.y - 1.0f)
        return;
    // Distances here are along the ground; the ones the ground is drawn to are from the eye.
    float across = farthest * farthest - eye.y * eye.y;
    if (across <= 0.0f)
        return;
    across = sqrtf(across);
    stepCount = 0;
    float d = NEAREST_STEP;
    for (int k = 0; k < STEPS; k++) {
        stepDistance[k] = d;
        if (d < across)
            stepCount = k + 1;
        d *= STEP_GROWTH;
    }
    active = stepCount > 0;
    for (int i = 0; i < REFRESHED; i++) {
        int sector = refreshNext;
        refreshNext = (refreshNext + 1) & (SECTORS - 1);
        built[sector] = false;
        if (used[sector])
            BuildSector(sector);
        used[sector] = false;
    }
}

void Horizon::End()
{
    active = false;
}

// The lowest height the ground can have within `reach` of a place, from the cells of `level` or a coarser one.
float Horizon::LowestAround(float x, float z, float reach, int level) const
{
    float size = cellSize * static_cast<float>(1 << level);
    while (level + 1 < LEVELS && size < reach * 2.0f) {
        level++;
        size *= 2.0f;
    }
    float half = terrain.size * 0.5f;
    float scale = 1.0f / size;
    float x0 = (x - reach + half) * scale;
    float z0 = (z - reach + half) * scale;
    float x1 = (x + reach + half) * scale;
    float z1 = (z + reach + half) * scale;
    float count = static_cast<float>(cells[level]);
    if (x0 < 0.0f || z0 < 0.0f || x1 >= count || z1 >= count)
        return NOTHING;
    const float* rows = lowest[level].data();
    float low = 1e9f;
    for (int j = static_cast<int>(z0); j <= static_cast<int>(z1); j++) {
        for (int i = static_cast<int>(x0); i <= static_cast<int>(x1); i++)
            low = std::min(low, rows[j * cells[level] + i]);
    }
    return low;
}

void Horizon::BuildSector(int sector)
{
    constexpr float WIDTH = 2.0f * PI / SECTORS;
    float angle = (static_cast<float>(sector) + 0.5f) * WIDTH - PI;
    float dx = cosf(angle);
    float dz = sinf(angle);
    float highestEye = std::max(eye.y, 0.0f) + REACH;
    float steepest = NOTHING;
    float highestSoFar = NOTHING;
    for (int k = 0; k < STEPS; k++) {
        float d = stepDistance[k];
        // The sector's arc at this distance, the room its ground's vertices may have moved by, and the
        // eye's.
        float reach = d * (WIDTH * 0.5f) + terrain.push + REACH;
        // The coarsest level of detail the ground may have here (a cell's far corner included).
        float corner = d + reach + cellSize * 4.0f * 1.5f;
        float slant = sqrtf(corner * corner + highestEye * highestEye);
        int level = slant < terrain.halfDistance ? 0 : (slant < terrain.quarterDistance ? 1 : 2);
        float low = LowestAround(eye.x + dx * d, eye.z + dz * d, reach, level);
        ground[sector][k] = low - MARGIN;
        highestSoFar = std::max(highestSoFar, low - MARGIN);
        highest[k][sector] = highestSoFar;
        // Ground under the sea is no part of what is drawn over it.
        if (low > 0.0f)
            steepest = std::max(steepest, (low - MARGIN - highestEye) / d);
        slope[k][sector] = steepest;
    }
    built[sector] = true;
    builtAt[sector] = eye;
}

// Has a sector's values hold for the eye.
void Horizon::Need(int sector)
{
    used[sector] = true;
    if (!built[sector] || LengthSq(eye - builtAt[sector]) > REACH * REACH)
        BuildSector(sector);
}

void Horizon::SpanSectors(float dx, float dz, float share, float wobble, int& first, int& last) const
{
    // A little more than the arc sine of its share of the distance to each side.
    float spread = share + 0.5708f * share * share * share + 0.001f + wobble;
    constexpr float SCALE = SECTORS / (2.0f * PI);
    float middle = atan2f(dz, dx) + PI;
    first = static_cast<int>(floorf((middle - spread) * SCALE));
    last = static_cast<int>(floorf((middle + spread) * SCALE));
}

int Horizon::LastStepBefore(float distance) const
{
    int step = stepCount - 1;
    while (step > 0 && stepDistance[step] >= distance)
        step--;
    return step;
}

bool Horizon::Hides(float x, float z, float radius, float top)
{
    if (!active)
        return false;
    float dx = x - eye.x;
    float dz = z - eye.z;
    float distance = sqrtf(dx * dx + dz * dz);
    float nearest = distance - radius;
    if (nearest <= stepDistance[0])
        return false;
    // The highest rise at which any of it is seen.
    float height = top - eye.y;
    float rise = height / (height > 0.0f ? nearest : distance + radius);
    int step = LastStepBefore(nearest);
    int first = 0;
    int last = 0;
    SpanSectors(dx, dz, radius / distance, 0.0f, first, last);
    for (int i = first; i <= last; i++) {
        int sector = i & (SECTORS - 1);
        Need(sector);
        if (slope[step][sector] < rise)
            return false;
    }
    return true;
}

bool Horizon::HidesDirection(const Vec3& direction)
{
    if (!active)
        return false;
    float across = sqrtf(direction.x * direction.x + direction.z * direction.z);
    if (across < 0.01f)
        return false;
    int first = 0;
    int last = 0;
    SpanSectors(direction.x, direction.z, 0.0f, 0.0f, first, last);
    int sector = first & (SECTORS - 1);
    Need(sector);
    return slope[stepCount - 1][sector] >= direction.y / across;
}

bool Horizon::HidesReflection(float x, float z, float radius, float bottom, float top, float wobble)
{
    if (!active)
        return false;
    // Only what is above the sea is mirrored.
    bottom = std::max(bottom, 0.0f);
    if (top <= 0.0f)
        return true;
    float dx = x - eye.x;
    float dz = z - eye.z;
    float distance = sqrtf(dx * dx + dz * dz);
    float nearest = distance - radius;
    if (nearest <= stepDistance[0])
        return false;
    // The rays from the eye's mirror image under the sea to it: they rise through the sea, and until then are the
    // mirror images of the rays that go down to the water. Ground that reaches over a ray's height above the sea, or
    // its depth under it, stops it either way.
    float lowest = (bottom + eye.y) / (distance + radius) - wobble;
    float steepest = (top + eye.y) / nearest + wobble;
    int step = LastStepBefore(nearest);
    int first = 0;
    int last = 0;
    SpanSectors(dx, dz, radius / distance, wobble, first, last);
    for (int i = first; i <= last; i++) {
        int sector = i & (SECTORS - 1);
        Need(sector);
        // (Mostly no ground on the way is high enough for the rays' lowest point.)
        bool stopped = false;
        int steps = highest[step][sector] >= eye.y - std::max(lowest, 0.0f) * nearest ? step + 1 : 0;
        for (int k = 0; k < steps && !stopped; k++) {
            float d = stepDistance[k];
            float height = ground[sector][k];
            stopped = height >= steepest * d - eye.y && height >= eye.y - lowest * d;
        }
        if (!stopped)
            return false;
    }
    return true;
}

} // namespace render
