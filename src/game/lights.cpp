// Lights at dusk and at night (docs/design.md §5): a halo on every lamp and flame of the world (the ruins' torches, the
// lighthouse, the harbour town's windows and the wharf's lamps, the pirate fortress, the planes' exhausts and
// navigation lights, burning wrecks, the zeppelin's engines, gondolas, lamps and searchlights, rockets), sized by
// distance so a far lamp stays a point of light; the lighthouse's turning beams and the searchlights sweeping the sky
// as soft additive cones; rockets' glowing trails; and the lightning bolts. All halos are one draw and all beams
// another, whatever their number. By day only the lighthouse lamp, the exhausts and the rockets show.
#include "game/world.h"

namespace game {

namespace {

constexpr int MAX_HALOS = 512;
constexpr int MAX_BEAMS = 128;
constexpr int MAX_LIGHTS = 160;
constexpr int GLOW_FRAME = 11;          // the particle atlas's soft glow dot
constexpr float HALO_FOG = 0.35f;       // halos and beams fade with the fog only this much (they are light)
constexpr float LIGHT_RANGE = 5000.0f;  // the town's and the fortress's lamps show this far
constexpr float TORCH_RANGE = 3500.0f;
constexpr float PLANE_LIGHT_RANGE = 2500.0f;
constexpr float WING_TIP = 5.2f;        // the navigation lights' distance from the plane's middle (m)
// The lighthouse's beams: their turn rate (rad/s), length and widths (m).
constexpr float LIGHTHOUSE_TURN = 0.5f;
constexpr float LIGHTHOUSE_REACH = 1100.0f;
// Searchlights: length and the width at their far end (m).
constexpr float SEARCHLIGHT_REACH = 1200.0f;
constexpr float SEARCHLIGHT_WIDTH = 110.0f;
// A rocket's glowing trail behind it (m).
constexpr float ROCKET_TRAIL = 35.0f;
constexpr int MAX_ROCKET_GLOWS = 16;

// Draw buffers and the town's lights (copied from content once).
render::Billboard halos[MAX_HALOS];
render::Beam beams[MAX_BEAMS];
content::NightLight lights[MAX_LIGHTS];
int lightCount = -1;

int haloCount = 0;
int beamCount = 0;

uint32_t ColorOf(const Vec3& c, float alpha)
{
    return PackARGB(Clamp(c.x, 0.0f, 1.0f), Clamp(c.y, 0.0f, 1.0f), Clamp(c.z, 0.0f, 1.0f), Clamp(alpha, 0.0f, 1.0f));
}

uint32_t Scaled(uint32_t color, float alpha)
{
    uint32_t a = static_cast<uint32_t>(Clamp(alpha, 0.0f, 1.0f) * static_cast<float>(color >> 24));
    return (color & 0x00FFFFFFu) | (a << 24);
}

void AddHalo(const render::Camera& camera, const Vec3& position, float size, float minPixels, uint32_t color)
{
    if (haloCount >= MAX_HALOS)
        return;
    if (LightHalo(camera, position, size, minPixels, color, halos[haloCount]))
        haloCount++;
}

// A soft cone of light from `from` along `direction` (unit), fading out toward its end.
void AddBeam(const Vec3& from, const Vec3& direction, float reach, float startWidth, float endWidth, const Vec3& color,
             float alpha)
{
    if (beamCount >= MAX_BEAMS || alpha < 0.01f)
        return;
    render::Beam& b = beams[beamCount++];
    b.from = from;
    b.to = from + direction * reach;
    b.fromWidth = startWidth;
    b.toWidth = endWidth;
    b.fromColor = ColorOf(color, alpha);
    b.toColor = ColorOf(color, 0.0f);
}

void LoadLights()
{
    if (lightCount >= 0)
        return;
    lightCount = std::min(content::NightLightCount(), MAX_LIGHTS);
    for (int i = 0; i < lightCount; i++)
        lights[i] = content::NightLightAt(i);
}

void TownLights(const render::Camera& camera, float night)
{
    if (night < 0.05f)
        return;
    LoadLights();
    for (int i = 0; i < lightCount; i++) {
        const content::NightLight& l = lights[i];
        if (LengthSq(l.position - camera.position) > LIGHT_RANGE * LIGHT_RANGE)
            continue;
        AddHalo(camera, l.position, l.size * 1.6f, 3.0f, Scaled(l.color | 0xFF000000u, 0.85f * night));
    }
}

void TorchLights(const render::Camera& camera, float night)
{
    if (night < 0.05f)
        return;
    for (int i = 0; i < assets.torchCount; i++) {
        const Vec3& at = assets.torches[i];
        if (LengthSq(at - camera.position) > TORCH_RANGE * TORCH_RANGE)
            continue;
        float flicker = 0.8f + 0.2f * sinf(world.time * 13.0f + i * 2.3f) * sinf(world.time * 5.1f + i);
        AddHalo(camera, at + Vec3(0.0f, 0.8f, 0.0f), 16.0f * flicker, 5.0f,
                ColorOf(Vec3(1.0f, 0.55f, 0.22f), 0.55f * night * flicker));
    }
}

// The lighthouse: a pulsing lamp by day, a bright halo and two beams turning over the sea at night.
void Lighthouse(const render::Camera& camera, float night)
{
    const Vec3& lamp = assets.lighthouseLamp;
    float pulse = sinf(world.time * 2.0f);
    AddHalo(camera, lamp, Lerp(14.0f + 4.0f * pulse, 30.0f, night), Lerp(0.0f, 9.0f, night),
            ColorOf(Vec3(1.0f, 0.91f, 0.63f), Lerp(0.75f, 0.95f, night)));
    if (night < 0.15f)
        return;
    float turn = world.time * LIGHTHOUSE_TURN;
    for (int side = 0; side < 2; side++) {
        float a = turn + side * PI;
        Vec3 direction = Normalize(Vec3(cosf(a), -0.035f, sinf(a)));
        AddBeam(lamp, direction, LIGHTHOUSE_REACH, 2.0f, 90.0f, Vec3(1.0f, 0.93f, 0.75f), 0.24f * night);
    }
}

// The fortress's searchlights: sweeping the sky over the pirates' tower.
void FortressBeams(float night)
{
    if (night < 0.15f)
        return;
    for (int i = 0; i < content::FORTRESS_SEARCHLIGHTS; i++) {
        Vec3 facing = content::FortressSearchlightFacing(i);
        float yaw = sinf(world.time * 0.23f + i * 1.7f) * 0.9f;
        float rise = (28.0f + 18.0f * sinf(world.time * 0.31f + i * 2.4f)) * DEG;
        Vec3 flat = Rotate(QuatAxisAngle(WORLD_UP, yaw), facing);
        Vec3 direction = flat * cosf(rise) + WORLD_UP * sinf(rise);
        AddBeam(content::FortressSearchlight(i), direction, SEARCHLIGHT_REACH, 3.0f, SEARCHLIGHT_WIDTH,
                Vec3(0.85f, 0.9f, 1.0f), 0.2f * night);
    }
}

void PlaneLights(const render::Camera& camera, float night)
{
    for (int i = 0; i < MAX_PLANES; i++) {
        const Plane& p = world.planes[i];
        if (!p.active)
            continue;
        Vec3 position = Lerp(p.prevPosition, p.flight.position, world.drawAlpha);
        if (LengthSq(position - camera.position) > PLANE_LIGHT_RANGE * PLANE_LIGHT_RANGE)
            continue;
        if (!SphereVisible(camera, position, 12.0f))
            continue;
        Quat rotation = QuatSlerp(p.prevRotation, p.flight.rotation, world.drawAlpha);
        if (!p.alive) {
            // A burning wreck lights up the dark it falls through.
            AddHalo(camera, position, 10.0f, 4.0f, ColorOf(Vec3(1.0f, 0.5f, 0.18f), 0.25f + 0.45f * night));
            continue;
        }
        content::Livery livery = p.kind == PlaneKind::PLAYER ? content::Livery::PLAYER_RED :
                                 (p.kind == PlaneKind::ACE ? content::Livery::PIRATE_PURPLE :
                                                             content::Livery::PIRATE_GREEN);
        // Exhaust flames: a faint blue-orange flicker by day, a glow at night (brighter at full throttle).
        float flame = (0.12f + 0.5f * night) * (0.5f + 0.5f * p.flight.throttle);
        Vec3 color = p.kind == PlaneKind::PLAYER ? Vec3(1.0f, 0.62f, 0.32f) : Vec3(1.0f, 0.5f, 0.22f);
        int exhausts = content::ExhaustCount(livery);
        for (int k = 0; k < exhausts; k++) {
            float flicker = 0.8f + 0.2f * sinf(world.time * 41.0f + k * 1.9f + i);
            Vec3 at = position + Rotate(rotation, content::ExhaustPoint(livery, k));
            AddHalo(camera, at, 1.4f * flicker, 2.0f, ColorOf(color, flame * flicker));
        }
        if (night < 0.1f)
            continue;
        // Navigation lights: red on the left wingtip, green on the right, white on the tail.
        AddHalo(camera, position + Rotate(rotation, Vec3(-WING_TIP, 0.3f, 0.4f)), 0.9f, 3.0f,
                ColorOf(Vec3(1.0f, 0.15f, 0.08f), night));
        AddHalo(camera, position + Rotate(rotation, Vec3(WING_TIP, 0.3f, 0.4f)), 0.9f, 3.0f,
                ColorOf(Vec3(0.2f, 1.0f, 0.3f), night));
        AddHalo(camera, position + Rotate(rotation, Vec3(0.0f, 1.2f, 4.6f)), 0.35f, 2.0f,
                ColorOf(Vec3(1.0f, 0.95f, 0.85f), 0.55f * night));
    }
}

// The zeppelin's own lights (hull-local): the control and rear gondolas' windows and a row of cabin windows along
// her keel corridor, floodlamps on the gondolas' roofs and on outriggers along her flanks with the warm pools of
// light they throw on the fabric, rows of red and green running lights down her flanks, a white tail light and a
// slow red beacon on her back.
constexpr int ZEPPELIN_WINDOWS = 14;
constexpr int KEEL_WINDOWS = 18;
constexpr int ZEPPELIN_FLOODS = 6;
constexpr int FLANK_FLOODS = 8;
constexpr int RUNNING_LIGHTS = 4;

Vec3 ZeppelinWindow(int index)
{
    // Seven a side: five along the control gondola, two along the rear one.
    float side = index % 2 == 0 ? 1.0f : -1.0f;
    int k = index / 2;
    if (k < 5)
        return Vec3(5.15f * side, -23.0f, -49.0f + k * 8.5f);
    return Vec3(3.55f * side, -21.4f, 26.0f + (k - 5) * 10.0f);
}

// The keel corridor's windows: nine a side under the hull's middle.
Vec3 KeelWindow(int index)
{
    float side = index % 2 == 0 ? 1.0f : -1.0f;
    return Vec3(6.5f * side, -20.6f, -62.0f + (index / 2) * 15.0f);
}

// Floodlamps on outriggers along her flanks, low, lighting the fabric above them.
Vec3 FlankFlood(int index, Vec3& pool)
{
    static const float ZS[4] = {-58.0f, -22.0f, 14.0f, 52.0f};
    float side = index % 2 == 0 ? 1.0f : -1.0f;
    float z = ZS[index / 2];
    pool = Vec3(20.5f * side, -4.0f, z);
    return Vec3(19.5f * side, -12.5f, z);
}

Vec3 ZeppelinFlood(int index, Vec3& pool)
{
    static const float ZS[3] = {-44.0f, -20.0f, 30.0f};
    float side = index % 2 == 0 ? 1.0f : -1.0f;
    float z = ZS[index / 2];
    pool = Vec3(12.5f * side, -17.8f, z);
    return Vec3(4.0f * side, z > 0.0f ? -18.4f : -19.2f, z);
}

void ZeppelinLights(const render::Camera& camera, float night)
{
    const Zeppelin& z = world.zeppelin;
    if (z.state == ZeppelinState::ABSENT || z.state == ZeppelinState::SUNK)
        return;
    Vec3 position = Lerp(z.prevPosition, z.position, world.drawAlpha);
    Quat rotation = QuatSlerp(z.prevRotation, z.rotation, world.drawAlpha);
    bool crashing = z.state == ZeppelinState::CRASHING;
    // Her lamps fail as she burns: each lost engine makes them flicker more; going down they flicker for two
    // seconds, then go out.
    int lost = z.engineCount - EnginesLeft();
    float power = crashing ? (z.crashTime < 2.0f && sinf(z.crashTime * 37.0f) > -0.2f ? 1.0f : 0.0f) : 1.0f;
    for (int e = 0; e < z.engineCount; e++) {
        if (z.engineGone[e] || z.engineHealth[e] <= 0.0f)
            continue;
        Vec3 at = position + Rotate(rotation, content::ZeppelinEngine(e));
        AddHalo(camera, at, 7.0f, 3.0f, ColorOf(Vec3(1.0f, 0.55f, 0.25f), 0.15f + 0.5f * night));
    }
    if (night < 0.1f || power <= 0.0f)
        return;
    auto lamp = [&](int index) {
        // A lamp on a damaged ship stutters now and then.
        float stutter = sinf(world.time * 23.0f + index * 4.7f) * sinf(world.time * 3.1f + index);
        return stutter > 0.95f - 0.2f * lost ? 0.25f : 1.0f;
    };
    const Vec3 amber(1.0f, 0.68f, 0.32f);
    for (int w = 0; w < ZEPPELIN_WINDOWS; w++) {
        Vec3 at = position + Rotate(rotation, ZeppelinWindow(w));
        AddHalo(camera, at, 3.8f, 2.5f, ColorOf(amber, night * lamp(w)));
    }
    for (int w = 0; w < KEEL_WINDOWS; w++) {
        Vec3 at = position + Rotate(rotation, KeelWindow(w));
        AddHalo(camera, at, 3.0f, 2.0f, ColorOf(amber, 0.85f * night * lamp(w + 60)));
    }
    // Floodlamps on the gondolas' roofs and on the flanks' outriggers, and the warm pools they throw on the fabric:
    // big soft sprites against the hull, so she glows as a lit target against the night sky.
    const Vec3 lampColor(1.0f, 0.88f, 0.64f);
    const Vec3 poolColor(1.0f, 0.62f, 0.3f);
    for (int f = 0; f < ZEPPELIN_FLOODS; f++) {
        Vec3 pool;
        Vec3 at = position + Rotate(rotation, ZeppelinFlood(f, pool));
        float on = night * lamp(f + 20);
        AddHalo(camera, at, 3.5f, 3.5f, ColorOf(lampColor, on));
        AddHalo(camera, position + Rotate(rotation, pool), 44.0f, 0.0f, ColorOf(poolColor, 0.34f * on));
    }
    for (int f = 0; f < FLANK_FLOODS; f++) {
        Vec3 pool;
        Vec3 at = position + Rotate(rotation, FlankFlood(f, pool));
        float on = night * lamp(f + 30);
        AddHalo(camera, at, 3.5f, 3.5f, ColorOf(lampColor, on));
        AddHalo(camera, position + Rotate(rotation, pool), 38.0f, 0.0f, ColorOf(poolColor, 0.28f * on));
    }
    // Running lights: green down her right flank, red down her left, white at the tail, the beacon on her back.
    for (int k = 0; k < RUNNING_LIGHTS; k++) {
        float z = -60.0f + k * 38.0f;
        float x = HULL_RADII.x * 0.99f * sqrtf(fmaxf(1.0f - (z * z) / (HULL_RADII.z * HULL_RADII.z), 0.1f));
        AddHalo(camera, position + Rotate(rotation, Vec3(x, 1.0f, z)), 2.6f, 4.0f,
                ColorOf(Vec3(0.2f, 1.0f, 0.3f), night));
        AddHalo(camera, position + Rotate(rotation, Vec3(-x, 1.0f, z)), 2.6f, 4.0f,
                ColorOf(Vec3(1.0f, 0.15f, 0.08f), night));
    }
    AddHalo(camera, position + Rotate(rotation, Vec3(0.0f, 2.0f, HULL_RADII.z)), 2.6f, 4.0f,
            ColorOf(Vec3(1.0f, 0.95f, 0.85f), night));
    float beacon = fmodf(world.time, 2.4f) < 0.5f ? 1.0f : 0.08f;
    AddHalo(camera, position + Rotate(rotation, Vec3(0.0f, HULL_RADII.y + 1.0f, -12.0f)), 6.0f, 5.0f,
            ColorOf(Vec3(1.0f, 0.12f, 0.06f), night * beacon));
    // Her searchlights sweep the sky and the sea around her, hunting.
    int lamps = content::ZeppelinSearchlightCount();
    for (int i = 0; i < lamps; i++) {
        Vec3 lens = position + Rotate(rotation, content::ZeppelinSearchlight(i));
        AddHalo(camera, lens, 6.0f, 6.0f, ColorOf(Vec3(0.9f, 0.95f, 1.0f), night));
        Vec3 base = Rotate(rotation, content::ZeppelinSearchlightDirection(i));
        float yaw = sinf(world.time * 0.4f + i * 2.1f) * 0.75f;
        float tilt = sinf(world.time * 0.27f + i * 1.3f) * 0.35f;
        Vec3 direction = Normalize(Rotate(QuatAxisAngle(WORLD_UP, yaw), base) + WORLD_UP * tilt);
        AddBeam(lens, direction, SEARCHLIGHT_REACH * 0.8f, 2.5f, SEARCHLIGHT_WIDTH * 0.7f, Vec3(0.88f, 0.93f, 1.0f),
                0.24f * night * lamp(i + 40));
    }
}

// The crates' red strobes: a big flash once a second, kept a good size far off so a crate is easy to spot, and a
// small dim red lamp between flashes.
void CrateLights(const render::Camera& camera, float night)
{
    Vec3 positions[MAX_CRATES];
    float flashes[MAX_CRATES];
    int count = CrateStrobes(positions, flashes, MAX_CRATES);
    const Vec3 red(1.0f, 0.12f, 0.06f);
    for (int i = 0; i < count; i++) {
        if (flashes[i] > 0.0f) {
            AddHalo(camera, positions[i], 14.0f, 22.0f, ColorOf(red, night));
            AddHalo(camera, positions[i], 2.5f, 5.0f, ColorOf(Vec3(1.0f, 0.75f, 0.7f), night));
        } else {
            AddHalo(camera, positions[i], 0.8f, 2.0f, ColorOf(red, 0.35f * night));
        }
    }
}

// Rockets: a hot halo, and a glowing trail behind them that shows best at night.
void RocketLights(const render::Camera& camera, float night)
{
    Vec3 positions[MAX_ROCKET_GLOWS];
    Vec3 velocities[MAX_ROCKET_GLOWS];
    int count = ActiveRockets(positions, velocities, MAX_ROCKET_GLOWS);
    for (int i = 0; i < count; i++) {
        Vec3 back = -Normalize(velocities[i]);
        Vec3 tail = positions[i] + back * 1.3f;
        AddHalo(camera, tail, 7.0f, 4.0f, ColorOf(Vec3(1.0f, 0.72f, 0.38f), 0.45f + 0.4f * night));
        if (beamCount >= MAX_BEAMS)
            continue;
        render::Beam& b = beams[beamCount++];
        b.from = tail;
        b.to = tail + back * ROCKET_TRAIL;
        b.fromWidth = 0.9f;
        b.toWidth = 3.5f;
        b.fromColor = ColorOf(Vec3(1.0f, 0.66f, 0.28f), 0.3f + 0.55f * night);
        b.toColor = ColorOf(Vec3(0.8f, 0.2f, 0.05f), 0.0f);
    }
}

} // namespace

bool LightHalo(const render::Camera& camera, const Vec3& position, float size, float minPixels, uint32_t color,
               render::Billboard& halo)
{
    if ((color >> 24) < 3)
        return false;
    Vec3 forward = QuatForward(camera.rotation);
    float depth = Dot(position - camera.position, forward);
    if (depth < 1.0f)
        return false;
    // At least minPixels big: a far lamp is a small bright point, not nothing.
    float pixel = 2.0f * tanf(camera.fovY * 0.5f) / 480.0f;
    float least = depth * pixel * minPixels;
    float drawn = fmaxf(size, least);
    if (!SphereVisible(camera, position, drawn))
        return false;
    halo.position = position;
    halo.size = drawn;
    halo.rotation = 0.0f;
    halo.frame = GLOW_FRAME;
    // A light kept at its smallest size is dimmed a little, so far lamps do not outshine near ones.
    halo.color = Scaled(color, 0.6f + 0.4f * size / drawn);
    return true;
}

void DrawLights(const render::Camera& camera)
{
    float night = CurrentSky().night;
    haloCount = 0;
    beamCount = 0;
    TownLights(camera, night);
    TorchLights(camera, night);
    Lighthouse(camera, night);
    FortressBeams(night);
    PlaneLights(camera, night);
    ZeppelinLights(camera, night);
    RocketLights(camera, night);
    CrateLights(camera, night);
    beamCount += LightningBeams(beams + beamCount, MAX_BEAMS - beamCount);
    if (haloCount > 0)
        render::DrawBillboards(assets.particles, 4, 4, halos, haloCount, render::Blend::ADDITIVE, HALO_FOG);
    if (beamCount > 0)
        render::DrawBeams(assets.streak, beams, beamCount, render::Blend::ADDITIVE, HALO_FOG);
}

} // namespace game
