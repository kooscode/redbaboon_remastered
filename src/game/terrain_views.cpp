// Still views of the island for judging the terrain (autoplay.txt `terrainviews=1`, docs/design.md §9): the camera
// leaves the game and holds each of a fixed list of views for VIEW_SECONDS in turn, some with the sun low so the
// ground's relief shows. The mission goes on behind them; each view's name is logged when it starts.
#include "game/world.h"

#include <chrono>

namespace game {

// How long each view is held.
constexpr float VIEW_SECONDS = 6.0f;

// A view: the camera's ground position and height above the ground, what it looks at (height above the ground
// there), and the sun's height in degrees (0 keeps the game's sun).
struct TerrainViewPose {
    const char* name;
    float x;
    float z;
    float height;
    float targetX;
    float targetZ;
    float targetHeight;
    float sunDegrees;
};

constexpr TerrainViewPose VIEWS[] = {
    {"jungle_low", -1500.0f, -150.0f, 45.0f, -1150.0f, -450.0f, 0.0f, 0.0f},
    {"canyon_close", 0.0f, 770.0f, 70.0f, 0.0f, 600.0f, 140.0f, 0.0f},
    {"canyon_close_low_sun", 0.0f, 770.0f, 70.0f, 0.0f, 600.0f, 140.0f, 7.0f},
    {"canyon_mid", 250.0f, 1350.0f, 160.0f, 0.0f, 560.0f, 60.0f, 0.0f},
    {"volcano", 650.0f, 250.0f, 120.0f, -300.0f, -650.0f, 0.0f, 0.0f},
    {"plain_low_sun", 1640.0f, 1560.0f, 20.0f, 1900.0f, 1250.0f, 0.0f, 6.0f},
    {"plain_low", 1640.0f, 1560.0f, 20.0f, 1900.0f, 1250.0f, 0.0f, 0.0f},
    {"shore_harbour", 250.0f, 1700.0f, 35.0f, 900.0f, 1450.0f, 0.0f, 0.0f},
    {"shore_low_sun", 1300.0f, 1500.0f, 25.0f, 700.0f, 1650.0f, 0.0f, 5.0f},
    {"high_altitude", 600.0f, 3200.0f, 1700.0f, 0.0f, 0.0f, 0.0f, 0.0f},
    {"harbour", 700.0f, 2750.0f, 45.0f, 700.0f, 1900.0f, 0.0f, 0.0f},
    {"open_sea", 800.0f, 3600.0f, 40.0f, 2500.0f, 5600.0f, 0.0f, 0.0f},
};
constexpr int VIEW_COUNT = static_cast<int>(sizeof(VIEWS) / sizeof(VIEWS[0]));

// Whether the views are on, when the first one started, and the one last logged.
static bool viewsOn = false;
static bool started = false;
static std::chrono::steady_clock::time_point startTime;
static int loggedView = -1;

void SetTerrainViews(bool on)
{
    viewsOn = on;
}

// The view showing now, or -1 when the views are off or have all been shown.
static int CurrentView()
{
    if (!viewsOn || world.titleMode)
        return -1;
    auto now = std::chrono::steady_clock::now();
    if (!started) {
        started = true;
        startTime = now;
    }
    float seconds = std::chrono::duration<float>(now - startTime).count();
    int view = static_cast<int>(seconds / VIEW_SECONDS);
    if (view >= VIEW_COUNT)
        return -1;
    if (view != loggedView) {
        loggedView = view;
        LogEvent("terrain view %d %s", view, VIEWS[view].name);
    }
    return view;
}

bool TerrainView(render::Camera& camera, render::Environment& environment)
{
    int index = CurrentView();
    if (index < 0)
        return false;
    const TerrainViewPose& v = VIEWS[index];
    Vec3 eye(v.x, GroundHeight(v.x, v.z) + v.height, v.z);
    Vec3 target(v.targetX, GroundHeight(v.targetX, v.targetZ) + v.targetHeight, v.targetZ);
    Vec3 back = Normalize(eye - target);
    Vec3 right = Normalize(Cross(Vec3(0.0f, 1.0f, 0.0f), back));
    Vec3 up = Cross(back, right);
    camera.position = eye;
    camera.rotation = QuatFromBasis(right, up, back);
    camera.fovY = 60.0f * DEG;
    if (v.sunDegrees > 0.0f) {
        Vec3 flat = Normalize(Vec3(environment.sunDirection.x, 0.0f, environment.sunDirection.z));
        float elevation = v.sunDegrees * DEG;
        environment.sunDirection = flat * cosf(elevation) + Vec3(0.0f, sinf(elevation), 0.0f);
    }
    return true;
}

} // namespace game
