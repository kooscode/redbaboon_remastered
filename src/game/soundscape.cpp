// What the game tells the audio about the fight and the place: the combat intensity the music's layers follow (how
// many pirates are close and on the player, hits taken, the guns, the zeppelin), and the scene the reverb is set to
// from where the camera is (open sea, the island, the harbour, the canyon; the menus' hall on the title and results).
// docs/design.md §6.
#include "game/world.h"

namespace game {

// Pirates nearer than this (m) count toward the intensity, the nearer the more; one attacking counts double.
constexpr float THREAT_RANGE = 1500.0f;
constexpr float THREAT_PER_PLANE = 0.3f;

// While any pirate is up, a fight is on: the music holds at least this (its ENGAGED layer half in).
constexpr float FIGHT_FLOOR = 0.4f;

// Extra intensity while the player has been hit in the last few seconds, while he fires, and with the zeppelin up.
constexpr float HIT_MEMORY = 3.0f;
constexpr float HIT_INTENSITY = 0.3f;
constexpr float FIRING_INTENSITY = 0.12f;
constexpr float ZEPPELIN_INTENSITY = 0.3f;

// How fast the intensity follows: up within about a second, down over about five.
constexpr float INTENSITY_RISE = 1.5f;
constexpr float INTENSITY_FALL = 0.2f;

// Seconds between two scene checks, and the shapes of the places: the canyon (within this of the ring line, below
// this height), the harbour (within this of the bay, below this height), the island (over land, below this height
// above it).
constexpr float SCENE_INTERVAL = 0.5f;
constexpr float CANYON_WIDTH = 260.0f;
constexpr float CANYON_CEILING = 180.0f;
constexpr float HARBOUR_RADIUS = 650.0f;
constexpr float HARBOUR_CEILING = 260.0f;
constexpr float ISLAND_CEILING = 450.0f;

// The intensity sent last, and the time to the next scene check.
static float intensity = 0.0f;
static float sceneTimer = 0.0f;

// The intensity the fight asks for now.
static float WantedIntensity()
{
    const Plane& player = Player();
    if (!player.alive)
        return 0.6f;
    float threat = 0.0f;
    bool fight = false;
    for (int i = PLAYER_PLANE + 1; i < MAX_PLANES; i++) {
        const Plane& p = world.planes[i];
        if (!p.alive)
            continue;
        fight = true;
        float distance = Length(p.flight.position - player.flight.position);
        if (distance > THREAT_RANGE)
            continue;
        float closeness = 1.0f - distance / THREAT_RANGE;
        threat += closeness * THREAT_PER_PLANE * (p.ai.mode == AiMode::ATTACK ? 2.0f : 1.0f);
    }
    if (player.lastHit < HIT_MEMORY)
        threat += HIT_INTENSITY;
    if (player.trigger)
        threat += FIRING_INTENSITY;
    ZeppelinState zeppelin = world.zeppelin.state;
    if (zeppelin == ZeppelinState::ARRIVING || zeppelin == ZeppelinState::CIRCLING)
        threat += ZEPPELIN_INTENSITY;
    if (fight)
        threat = fmaxf(threat, FIGHT_FLOOR);
    return Clamp(threat, 0.0f, 1.0f);
}

// Distance in the ground plane from p to the segment a-b.
static float FlatDistanceToSegment(const Vec3& p, const Vec3& a, const Vec3& b)
{
    Vec3 flatP(p.x, 0.0f, p.z);
    Vec3 flatA(a.x, 0.0f, a.z);
    Vec3 ab = Vec3(b.x, 0.0f, b.z) - flatA;
    float length = LengthSq(ab);
    float k = length > 0.0f ? Clamp(Dot(flatP - flatA, ab) / length, 0.0f, 1.0f) : 0.0f;
    return Length(flatP - (flatA + ab * k));
}

static bool InCanyon(const Vec3& at)
{
    int rings = content::RingCount();
    for (int i = 0; i + 1 < rings; i++) {
        Vec3 a = content::RingPosition(i);
        Vec3 b = content::RingPosition(i + 1);
        float floor = fminf(a.y, b.y);
        if (at.y < floor + CANYON_CEILING && FlatDistanceToSegment(at, a, b) < CANYON_WIDTH)
            return true;
    }
    return false;
}

static audio::Scene SceneAt(const Vec3& at)
{
    if (world.titleMode)
        return audio::Scene::MENU;
    if (InCanyon(at))
        return audio::Scene::CANYON;
    Vec3 bay = assets.harbour;
    float toBay = Length(Vec3(at.x - bay.x, 0.0f, at.z - bay.z));
    if (toBay < HARBOUR_RADIUS && at.y < HARBOUR_CEILING)
        return audio::Scene::HARBOUR;
    float ground = GroundHeight(at.x, at.z);
    if (ground > 1.0f && at.y - ground < ISLAND_CEILING)
        return audio::Scene::ISLAND;
    return audio::Scene::SEA;
}

void UpdateSoundscape(float dt)
{
    float wanted = world.titleMode ? 0.0f : WantedIntensity();
    float rate = wanted > intensity ? INTENSITY_RISE : INTENSITY_FALL;
    intensity += (wanted - intensity) * Clamp(rate * dt, 0.0f, 1.0f);
    audio::SetCombatIntensity(intensity);
    sceneTimer -= dt;
    if (sceneTimer > 0.0f)
        return;
    sceneTimer = SCENE_INTERVAL;
    audio::SetScene(SceneAt(CurrentCamera().position));
}

void ResetSoundscape()
{
    intensity = 0.0f;
    sceneTimer = 0.0f;
    audio::SetCombatIntensity(0.0f);
}

} // namespace game
