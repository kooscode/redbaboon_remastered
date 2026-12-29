// What the island hides (render/occlusion.h) against rays marched over the same height field: whatever the horizon
// calls hidden, seen straight or in the sea, no ray reaches; and it does hide what stands behind a ridge. The eye flies
// a path, so sectors kept from an earlier place are tested too.
#include "render/occlusion.h"

#include <math.h>
#include <stdio.h>

#include <algorithm>
#include <random>
#include <vector>

namespace {

constexpr int RESOLUTION = 257;
constexpr float SIZE = 6000.0f;
constexpr float CELL = SIZE / (RESOLUTION - 1);
constexpr float FARTHEST = 5000.0f;

int failures = 0;
std::vector<float> heights;

void Check(bool ok, const char* what)
{
    printf("  %-60s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok)
        failures++;
}

// Hills, a sea round them, and a high ridge along x = 0 with a gap.
void BuildHeights()
{
    heights.resize(RESOLUTION * RESOLUTION);
    for (int j = 0; j < RESOLUTION; j++) {
        for (int i = 0; i < RESOLUTION; i++) {
            float x = i * CELL - SIZE * 0.5f;
            float z = j * CELL - SIZE * 0.5f;
            float hills = 60.0f * sinf(x * 0.004f) * cosf(z * 0.005f) + 25.0f * sinf(x * 0.013f + z * 0.011f);
            float ridge = fabsf(z) < 150.0f ? 0.0f : 420.0f * std::max(1.0f - fabsf(x) / 260.0f, 0.0f);
            float shore = std::min((SIZE * 0.45f - std::max(fabsf(x), fabsf(z))) * 0.2f, 0.0f);
            heights[j * RESOLUTION + i] = hills + ridge + shore;
        }
    }
}

// The surface's height; far below everything off the field.
float Ground(float x, float z)
{
    float fx = (x + SIZE * 0.5f) / CELL;
    float fz = (z + SIZE * 0.5f) / CELL;
    int i = static_cast<int>(floorf(fx));
    int j = static_cast<int>(floorf(fz));
    if (i < 0 || j < 0 || i >= RESOLUTION - 1 || j >= RESOLUTION - 1)
        return -1e9f;
    fx -= i;
    fz -= j;
    const float* row = &heights[j * RESOLUTION + i];
    return (row[0] * (1.0f - fx) + row[1] * fx) * (1.0f - fz) +
           (row[RESOLUTION] * (1.0f - fx) + row[RESOLUTION + 1] * fx) * fz;
}

// Whether a ray from the eye reaches a point; mirrored: by way of the sea, straight from the eye's mirror image.
bool Reaches(const Vec3& eye, const Vec3& point, bool mirrored)
{
    Vec3 from = mirrored ? Vec3(eye.x, -eye.y, eye.z) : eye;
    int steps = static_cast<int>(Length(point - from) / 4.0f) + 1;
    for (int i = 1; i < steps; i++) {
        Vec3 at = Lerp(from, point, static_cast<float>(i) / steps);
        if (Ground(at.x, at.z) > (mirrored ? fabsf(at.y) : at.y))
            return false;
    }
    return true;
}

// Whether any of the points tried on an upright cylinder is reached.
bool Seen(const Vec3& eye, float x, float z, float radius, float bottom, float top, bool mirrored)
{
    for (int side = 0; side < 8; side++) {
        float angle = side * (2.0f * PI / 8.0f);
        for (float height : {bottom, (bottom + top) * 0.5f, top}) {
            if (mirrored && height < 0.0f)
                continue;
            if (Reaches(eye, Vec3(x + cosf(angle) * radius, height, z + sinf(angle) * radius), mirrored))
                return true;
        }
    }
    return false;
}

} // namespace

int main()
{
    printf("what the island hides\n");
    BuildHeights();
    static render::Horizon horizon;
    Check(!horizon.Hides(100.0f, 0.0f, 10.0f, 10.0f), "nothing is hidden before the terrain is there");
    render::TerrainOccluder terrain;
    terrain.heights = heights.data();
    terrain.resolution = RESOLUTION;
    terrain.size = SIZE;
    terrain.halfDistance = 700.0f;
    terrain.quarterDistance = 1500.0f;
    terrain.push = 4.5f;
    horizon.SetTerrain(terrain);

    std::mt19937 random(7);
    auto range = [&](float lo, float hi) {
        return std::uniform_real_distribution<float>(lo, hi)(random);
    };
    int hidden = 0;
    int hiddenInSea = 0;
    int wrong = 0;
    int wrongInSea = 0;
    int wrongDirections = 0;
    for (int flight = 0; flight < 12; flight++) {
        Vec3 eye(range(-2000.0f, 2000.0f), 0.0f, range(-2000.0f, 2000.0f));
        float heading = range(0.0f, 2.0f * PI);
        for (int frame = 0; frame < 60; frame++) {
            eye.x += cosf(heading) * 2.5f;
            eye.z += sinf(heading) * 2.5f;
            eye.y = std::max(Ground(eye.x, eye.z), 0.0f) + 30.0f + 25.0f * sinf(frame * 0.1f);
            horizon.Begin(eye, FARTHEST);
            for (int i = 0; i < 40; i++) {
                float x = range(-3500.0f, 3500.0f);
                float z = range(-3500.0f, 3500.0f);
                float radius = range(1.0f, 120.0f);
                float bottom = std::max(Ground(x, z), -20.0f);
                float top = bottom + range(1.0f, 80.0f);
                if (horizon.Hides(x, z, radius, top)) {
                    hidden++;
                    wrong += Seen(eye, x, z, radius, bottom, top, false) ? 1 : 0;
                }
                if (horizon.HidesReflection(x, z, radius, bottom, top, 0.02f)) {
                    hiddenInSea++;
                    wrongInSea += Seen(eye, x, z, radius, bottom, top, true) ? 1 : 0;
                }
            }
            float azimuth = range(0.0f, 2.0f * PI);
            Vec3 sun(cosf(azimuth), range(0.02f, 0.5f), sinf(azimuth));
            if (horizon.HidesDirection(sun) && Reaches(eye, eye + sun * 6000.0f, false))
                wrongDirections++;
        }
    }
    printf("  %d hidden, %d hidden in the sea of 28800 tried\n", hidden, hiddenInSea);
    Check(wrong == 0, "nothing called hidden is seen");
    Check(wrongInSea == 0, "nothing called hidden in the sea is seen in it");
    Check(wrongDirections == 0, "no direction called hidden is open");
    Check(hidden > 2000 && hiddenInSea > 2000, "a good part is hidden");

    Vec3 eye(-900.0f, 90.0f, 800.0f);
    horizon.Begin(eye, FARTHEST);
    Check(horizon.Hides(900.0f, 800.0f, 40.0f, 120.0f), "a hut behind the ridge is hidden");
    Check(!horizon.Hides(900.0f, 800.0f, 40.0f, 900.0f), "a tower over the ridge is not");
    Check(!horizon.Hides(-850.0f, 800.0f, 60.0f, 90.0f), "what surrounds the eye is not");
    horizon.End();
    Check(!horizon.Hides(900.0f, 800.0f, 40.0f, 120.0f), "nothing is hidden after End");

    printf(failures == 0 ? "PASSED (0 failed)\n" : "FAILED (%d failed)\n", failures);
    return failures == 0 ? 0 : 1;
}
