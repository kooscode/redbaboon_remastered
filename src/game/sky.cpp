// The sky over Isla Platano (docs/design.md §5): a field of cumulus clusters lit by the low sun (bright warm tops
// toward the sun, cool grey shadowed sides and flat dark bases), banks of cloud along the horizon, high cirrus, and
// what the camera sees of them: the whiteout and wisps of flying through a cloud, the sun's glare, light shafts where
// cloud or the island partly hides the sun, and a restrained lens flare.
#include "game/world.h"

namespace game {

namespace {

constexpr int MAX_PUFFS = 640;
constexpr int CLOUD_CLUSTERS = 30;
constexpr float CLOUD_DRAW_RANGE = 6800.0f;
constexpr int HORIZON_BANKS = 22;
constexpr float HORIZON_DISTANCE = 5600.0f;
constexpr float SEA_EDGE = 16000.0f; // the sea mesh reaches this far (content/terrain.cpp, SEA_EXTENT)
constexpr int CIRRUS_SHEETS = 10;
constexpr float CIRRUS_HEIGHT = 3600.0f;
constexpr int MAX_WISPS = 40;
constexpr int SUN_SAMPLES = 16;     // occlusion samples around the sun for the light shafts
constexpr float SUN_SAMPLE_ANGLE = 0.08f; // radians: how far around the sun the samples look
constexpr int SHAFTS = 18;

struct Puff {
    Vec3 position;
    float size;
    int frame;
    uint32_t color;   // lit colour, alpha = density
    int cluster;
};

struct Cluster {
    Vec3 center;
    float radius;
    Vec3 color;       // the cloud's mean lit colour (for the whiteout inside it)
};

struct Bank {
    float azimuth;    // radians around the camera
    float lift;       // metres the bank's middle stands above the horizon line at HORIZON_DISTANCE
    float size;
    int frame;
};

// The field, the horizon banks and the cirrus sheets (fixed at loading).
Puff puffs[MAX_PUFFS];
int puffCount = 0;
Cluster clusters[CLOUD_CLUSTERS];
Bank banks[HORIZON_BANKS];
Vec3 cirrus[CIRRUS_SHEETS];
float cirrusSize[CIRRUS_SHEETS];

// Draw buffers.
render::Billboard boards[MAX_PUFFS];
render::Billboard cirrusBoards[CIRRUS_SHEETS];
render::Streak wisps[MAX_WISPS];

// The camera's cloud state: how deep in cloud (0..1, smoothed), the cloud's colour there, and the flare's and the
// shafts' visibility.
float inCloud = 0.0f;
Vec3 cloudColor(0.8f, 0.8f, 0.8f);
float flareVisible = 0.0f;
float shaftStrength = 0.0f;
// Random numbers for the fly-through (stepped with the game, restarted with each world) and for drawing the wisps.
constexpr uint32_t SKY_SEED = 0x5C1E5u;
Rng skyRng(SKY_SEED);
Rng wispRng(SKY_SEED);

// The clouds are lit once, at loading, by the golden-hour sun (the renderer's default); the time of day and the
// weather tint them as they are drawn (SkyLight.cloudLight).
Vec3 BakedSun()
{
    return Normalize(render::Environment().sunDirection);
}

// The sun's disc as the sky shows it now (glare, shafts and flare follow it, not the light, which turns to the moon).
Vec3 SunDirection()
{
    return Normalize(CurrentSky().sunDiscDirection);
}

// Multiplies a packed colour's rgb by a light (alpha kept).
uint32_t Lit(uint32_t color, const Vec3& light)
{
    float r = ((color >> 16) & 0xFF) / 255.0f * light.x;
    float g = ((color >> 8) & 0xFF) / 255.0f * light.y;
    float b = (color & 0xFF) / 255.0f * light.z;
    uint32_t packed = PackARGB(Clamp(r, 0.0f, 1.0f), Clamp(g, 0.0f, 1.0f), Clamp(b, 0.0f, 1.0f));
    return (packed & 0x00FFFFFFu) | (color & 0xFF000000u);
}

// True when a cluster shows under the weather's cover (0..1 of the field); the bank the zeppelin comes out of is
// always there.
bool ClusterShown(int cluster, float cover)
{
    if (cluster >= CLOUD_CLUSTERS - 6)
        return true;
    return static_cast<float>((cluster * 7) % 24) < cover * 24.0f;
}

// The colour of a cloud surface facing `normal` (unit), at relative height `up` in its cloud (0 base .. 1 top):
// warm and bright toward the sun, cool grey away from it, darker toward the flat base.
Vec3 CloudLight(const Vec3& normal, float up)
{
    float facing = Dot(normal, BakedSun()) * 0.5f + 0.5f;
    Vec3 shadow = Vec3(0.42f, 0.45f, 0.52f);
    Vec3 lit = Vec3(1.0f, 0.90f, 0.76f);
    Vec3 color = Lerp(shadow, lit, facing * facing);
    float base = Clamp(up * 1.6f, 0.0f, 1.0f);
    return color * (0.62f + 0.38f * base);
}

// Sphere test for the sun's line of sight through the puffs: how much cloud it crosses (0 clear .. 1 opaque).
float CloudOnRay(const Vec3& from, const Vec3& direction)
{
    float density = 0.0f;
    for (int i = 0; i < puffCount && density < 1.0f; i++) {
        Vec3 to = puffs[i].position - from;
        float along = Dot(to, direction);
        if (along < 0.0f)
            continue;
        float radius = puffs[i].size * 0.32f;
        float aside = LengthSq(to - direction * along);
        if (aside < radius * radius)
            density += 0.35f;
    }
    return Clamp(density, 0.0f, 1.0f);
}

// True when the island or the zeppelin stands in the line from the camera toward the sun.
bool SolidOnRay(const Vec3& from, const Vec3& direction)
{
    for (int i = 1; i <= 24; i++) {
        Vec3 p = from + direction * (i * 120.0f);
        if (p.y < GroundHeight(p.x, p.z))
            return true;
        if (InsideHull(p, 1.0f))
            return true;
    }
    return false;
}

uint32_t WithAlpha(uint32_t color, float alpha)
{
    uint32_t a = static_cast<uint32_t>(Clamp(alpha, 0.0f, 1.0f) * ((color >> 24) & 0xFF));
    return (color & 0x00FFFFFFu) | (a << 24);
}

uint32_t ColorOf(const Vec3& c, float alpha)
{
    return PackARGB(Clamp(c.x, 0.0f, 1.0f), Clamp(c.y, 0.0f, 1.0f), Clamp(c.z, 0.0f, 1.0f), Clamp(alpha, 0.0f, 1.0f));
}

} // namespace

// --- Building

void BuildClouds()
{
    Rng rng(0xC0FFEEu);
    puffCount = 0;
    Vec3 sun = BakedSun();
    for (int c = 0; c < CLOUD_CLUSTERS; c++) {
        Cluster& cluster = clusters[c];
        cluster.center = Vec3(rng.Range(-5000.0f, 5000.0f), rng.Range(640.0f, 1050.0f), rng.Range(-5000.0f, 5000.0f));
        // The cloud bank the zeppelin comes out of: the last clusters gather to the north-east, lower.
        if (c >= CLOUD_CLUSTERS - 6) {
            Vec3 bank = Normalize(Vec3(assets.pirateBase.x, 0.0f, assets.pirateBase.z));
            if (LengthSq(bank) < 0.01f)
                bank = Normalize(Vec3(1.0f, 0.0f, -1.0f));
            cluster.center = bank * rng.Range(2700.0f, 3300.0f) + Vec3(rng.Range(-500, 500), 0.0f, rng.Range(-500, 500));
            cluster.center.y = rng.Range(480.0f, 640.0f);
        }
        // A cumulus: a flat base, a heaped crown, wider than tall.
        float width = rng.Range(160.0f, 340.0f);
        float height = width * rng.Range(0.45f, 0.8f);
        cluster.radius = width;
        int count = 14 + static_cast<int>(rng.Uniform() * 12.0f);
        Vec3 sum;
        for (int i = 0; i < count && puffCount < MAX_PUFFS; i++) {
            Puff& p = puffs[puffCount++];
            float a = rng.Range(0.0f, 2.0f * PI);
            float r = sqrtf(rng.Uniform());
            float up = rng.Uniform();
            // Higher puffs gather toward the middle (the crown).
            float spread = width * r * (1.0f - 0.55f * up);
            p.position = cluster.center + Vec3(cosf(a) * spread, up * height, sinf(a) * spread * 0.7f);
            p.size = rng.Range(80.0f, 150.0f) * (1.0f - 0.3f * up) * (width / 250.0f + 0.4f);
            p.frame = static_cast<int>(rng.Uniform() * 3.99f);
            p.cluster = c;
            Vec3 normal = Normalize(p.position - (cluster.center + Vec3(0.0f, height * 0.3f, 0.0f)));
            Vec3 color = CloudLight(normal, up);
            // Puffs on the sun's side of the crown glow a little through (silver lining).
            float rim = Clamp(Dot(normal, sun), 0.0f, 1.0f);
            color = color + Vec3(0.12f, 0.08f, 0.03f) * (rim * rim * up);
            p.color = ColorOf(color, 0.62f + 0.3f * (1.0f - r));
            sum = sum + color;
        }
        cluster.color = sum * (1.0f / std::max(count, 1));
    }
    // The horizon banks: distant cumulus walls all round, heavier toward the north-east and south.
    for (int i = 0; i < HORIZON_BANKS; i++) {
        Bank& b = banks[i];
        b.azimuth = (i + rng.Range(-0.3f, 0.3f)) * (2.0f * PI / HORIZON_BANKS);
        b.size = rng.Range(900.0f, 1700.0f);
        b.lift = b.size * rng.Range(0.18f, 0.32f);
        b.frame = static_cast<int>(rng.Uniform() * 3.99f);
    }
    for (int i = 0; i < CIRRUS_SHEETS; i++) {
        cirrus[i] = Vec3(rng.Range(-9000.0f, 9000.0f), CIRRUS_HEIGHT + rng.Range(-300.0f, 300.0f),
                         rng.Range(-9000.0f, 9000.0f));
        cirrusSize[i] = rng.Range(3500.0f, 5500.0f);
    }
}

// --- Fly-through

void UpdateClouds(float dt)
{
    const Plane& p = Player();
    float target = 0.0f;
    Vec3 color = cloudColor;
    if (!world.titleMode && p.alive) {
        float cover = CurrentWeather().cover;
        for (int i = 0; i < puffCount; i++) {
            if (!ClusterShown(puffs[i].cluster, cover))
                continue;
            float radius = puffs[i].size * 0.45f;
            float distanceSq = LengthSq(p.flight.position - puffs[i].position);
            if (distanceSq > radius * radius)
                continue;
            float depth = 1.0f - sqrtf(distanceSq) / radius;
            depth = depth * depth * (3.0f - 2.0f * depth);
            if (depth > target) {
                target = depth;
                color = clusters[puffs[i].cluster].color;
            }
        }
    }
    // Into cloud quickly, out of it a little slower.
    float rate = target > inCloud ? 5.0f : 2.2f;
    inCloud = Approach(inCloud, target, rate, dt);
    cloudColor = Lerp(cloudColor, color, Clamp(dt * 4.0f, 0.0f, 1.0f));
    if (inCloud > 0.2f && skyRng.Uniform() < inCloud * 0.5f)
        CloudWisp(p.flight.position, p.flight.velocity);
}

void ResetClouds()
{
    inCloud = 0.0f;
    skyRng = Rng(SKY_SEED);
}

// --- Drawing

// The horizon banks: standing upright on the horizon however the camera banks, their feet dissolving into the haze over
// the sea (cut by the sea they would end in a hard line). They keep their distance from the camera wherever it flies.
static void DrawBanks(const render::Camera& camera)
{
    constexpr int ROWS = 3;
    constexpr int VERTICES = ROWS * 2;
    constexpr int INDICES = (ROWS - 1) * 6;
    constexpr float HAZE_SHARE = 0.34f; // of a bank's size, the height its feet fade in over
    static Vertex vertices[HORIZON_BANKS * VERTICES];
    static uint16_t indices[HORIZON_BANKS * INDICES];
    const SkyLight& sky = CurrentSky();
    Vec3 sun = SunDirection();
    Vec3 sunFlat = Normalize(Vec3(sun.x, 0.0f, sun.z));
    // At night the far clouds sink into the blue of the sky behind them (their texture is the golden hour's).
    Vec3 tint = Mul(sky.cloudLight, Lerp(Vec3(1.0f, 1.0f, 1.0f), Vec3(0.62f, 0.78f, 1.12f), sky.night));
    float alpha = Lerp(0.85f, 0.60f, sky.night);
    // Where the sea's far edge shows at the banks' distance: they stand on it. (From high up that is near the camera's
    // own height, and a bank standing at the sea's level would be covered by it.)
    float horizon = std::max(camera.position.y, 0.0f) * (1.0f - HORIZON_DISTANCE / SEA_EDGE);
    int vertexCount = 0;
    int indexCount = 0;
    for (const Bank& b : banks) {
        Vec3 direction(sinf(b.azimuth), 0.0f, cosf(b.azimuth));
        Vec3 middle = camera.position + direction * HORIZON_DISTANCE;
        middle.y = horizon + b.lift;
        if (!SphereVisible(camera, middle, b.size))
            continue;
        // Toward the sun the banks are backlit (dark cores, bright rims in the texture), away from it they catch
        // the warm light.
        float toward = Dot(direction, sunFlat);
        Vec3 color = Lerp(Vec3(0.86f, 0.78f, 0.70f), Vec3(0.70f, 0.60f, 0.52f), Clamp(toward, 0.0f, 1.0f));
        uint32_t whole = ColorOf(Mul(color, tint), alpha);
        float top = b.lift + b.size * 0.5f;
        const float heights[ROWS] = {top, b.size * HAZE_SHARE, 0.0f};
        Vec3 right = Vec3(-direction.z, 0.0f, direction.x) * (b.size * 0.5f);
        float u = static_cast<float>(b.frame % 2) * 0.5f;
        float v = static_cast<float>(b.frame / 2) * 0.5f;
        int first = vertexCount;
        for (int row = 0; row < ROWS; row++) {
            for (int side = 0; side < 2; side++) {
                Vertex& vertex = vertices[vertexCount++];
                Vec3 at = side == 0 ? middle - right : middle + right;
                vertex = {at.x, horizon + heights[row], at.z, 0.0f, 1.0f, 0.0f, u + side * 0.5f,
                          v + (top - heights[row]) / b.size * 0.5f, row == ROWS - 1 ? whole & 0x00FFFFFFu : whole};
            }
        }
        for (int row = 0; row < ROWS - 1; row++) {
            for (int corner : {0, 1, 3, 0, 3, 2})
                indices[indexCount++] = static_cast<uint16_t>(first + row * 2 + corner);
        }
    }
    if (indexCount == 0)
        return;
    render::Material material;
    material.texture = assets.clouds;
    material.unlit = true;
    material.blend = render::Blend::ALPHA;
    material.cullBackFaces = false;
    material.fog = false;
    material.environmentLight = false;
    render::DrawDynamicMesh(vertices, vertexCount, indices, indexCount, MatIdentity(), material);
}

void DrawSkyLayers(const render::Camera& camera)
{
    // Horizon banks, kept at their distance from the camera wherever it flies (as far as the sky), and the cirrus,
    // fixed in the world high above. Neither is fogged: the fog colour is the sky they stand in. Both take the time
    // of day's cloud light; the overcast hides the cirrus.
    const SkyLight& sky = CurrentSky();
    int count = 0;
    DrawBanks(camera);
    float cirrusAlpha = 1.0f - CurrentWeather().overcast;
    if (assets.cirrus == render::NO_TEXTURE || cirrusAlpha < 0.05f)
        return;
    count = 0;
    for (int i = 0; i < CIRRUS_SHEETS; i++) {
        render::Billboard& board = cirrusBoards[count++];
        board.position = cirrus[i];
        board.size = cirrusSize[i];
        board.rotation = i * 0.7f;
        board.frame = 0;
        board.color = WithAlpha(Lit(0x48FFF2E0, sky.cloudLight), cirrusAlpha);
    }
    render::DrawBillboards(assets.cirrus, 1, 1, cirrusBoards, count, render::Blend::ALPHA, 0.0f, false);
}

void DrawClouds(const render::Camera& camera)
{
    const Vec3& light = CurrentSky().cloudLight;
    float cover = CurrentWeather().cover;
    int count = 0;
    for (int i = 0; i < puffCount; i++) {
        const Puff& p = puffs[i];
        if (!ClusterShown(p.cluster, cover))
            continue;
        float distance = Length(p.position - camera.position);
        if (distance > CLOUD_DRAW_RANGE || !SphereVisible(camera, p.position, p.size))
            continue;
        // A puff thins out as the camera comes into it (the whiteout takes over), so no hard intersection with the
        // camera and no screen-filling overdraw.
        float nearFade = Clamp((distance - p.size * 0.25f) / (p.size * 0.9f), 0.0f, 1.0f);
        uint32_t alpha = static_cast<uint32_t>(((p.color >> 24) & 0xFF) * nearFade);
        if (alpha < 4)
            continue;
        render::Billboard& b = boards[count++];
        b.position = p.position;
        b.size = p.size;
        b.rotation = (i % 7) * 0.9f;
        b.color = (Lit(p.color, light) & 0x00FFFFFF) | (alpha << 24);
        b.frame = p.frame;
    }
    // Clouds take half the fog: aerial perspective, but still there against the far sky.
    if (count > 0)
        render::DrawBillboards(assets.clouds, 2, 2, boards, count, render::Blend::ALPHA, 0.5f, false);
}

// Sun glare, light shafts and the lens flare, all faded by how much of the sun the island, the zeppelin and the
// clouds hide.
static void DrawSun(const render::Camera& camera)
{
    Vec3 sun = SunDirection();
    float sx = 0.0f;
    float sy = 0.0f;
    bool front = Dot(QuatForward(camera.rotation), sun) > 0.1f && render::Project(camera.position + sun * 5000.0f,
                                                                                   sx, sy);
    float w = static_cast<float>(render::ScreenWidth());
    float h = static_cast<float>(render::ScreenHeight());
    bool onScreen = front && sx > -120.0f && sx < w + 120.0f && sy > -120.0f && sy < h + 120.0f;
    // Occlusion: the sun's own line, and samples on a ring around it for the shafts.
    float clear = 0.0f;
    float blockedSamples = 0.0f;
    if (onScreen) {
        clear = SolidOnRay(camera.position, sun) ? 0.0f : 1.0f - CloudOnRay(camera.position, sun);
        Vec3 side = Normalize(Cross(sun, WORLD_UP));
        Vec3 up = Cross(side, sun);
        for (int i = 0; i < SUN_SAMPLES; i++) {
            float a = i * (2.0f * PI / SUN_SAMPLES);
            Vec3 direction = Normalize(sun + (side * cosf(a) + up * sinf(a)) * SUN_SAMPLE_ANGLE);
            float blocked = SolidOnRay(camera.position, direction) ? 1.0f : CloudOnRay(camera.position, direction);
            blockedSamples += blocked;
        }
        blockedSamples /= SUN_SAMPLES;
    }
    // Under cloud or below the horizon the sun has no glare, shafts or flare.
    float visible = CurrentSky().sunVisible;
    clear *= visible;
    flareVisible = Approach(flareVisible, onScreen ? clear : 0.0f, 1.0f / 0.15f, 1.0f / 60.0f);
    // Shafts are strongest when the sun is half hidden (its rays fan out past an edge).
    float shafts = onScreen ? Clamp(blockedSamples * (1.0f - blockedSamples) * 4.0f, 0.0f, 1.0f) * 0.8f + 0.2f : 0.0f;
    shaftStrength = Approach(shaftStrength, shafts * (0.4f + 0.6f * clear) * visible, 3.0f, 1.0f / 60.0f);
    if (!front || (flareVisible < 0.02f && shaftStrength < 0.02f))
        return;

    // The glow and shafts take the sun's colour as it sinks.
    Vec3 tint = CurrentSky().environment.sunDisc;
    // The glow frame of the particle atlas (frame 11: column 3, row 2).
    constexpr float U0 = 0.75f;
    constexpr float V0 = 0.5f;
    constexpr float FRAME = 0.25f;
    float glare = 340.0f * (0.6f + 0.4f * flareVisible);
    render::DrawImage(assets.particles, sx - glare * 0.5f, sy - glare * 0.5f, glare, glare, U0, V0, U0 + FRAME,
                      V0 + FRAME, ColorOf(Mul(Vec3(1.0f, 0.82f, 0.60f), tint), 0.55f * flareVisible),
                      render::Blend::ADDITIVE);
    // Light shafts: long soft rays fanning out from the sun, turning slowly, their lengths flickering a little.
    float time = world.time + 100.0f;
    for (int i = 0; i < SHAFTS; i++) {
        float seed = i * 12.9898f;
        float angle = i * (2.0f * PI / SHAFTS) + sinf(seed) * 0.25f + time * 0.01f;
        float length = h * (0.55f + 0.45f * fabsf(sinf(seed * 3.1f))) * (0.9f + 0.1f * sinf(time * 0.7f + seed));
        float width = 18.0f + 30.0f * fabsf(sinf(seed * 1.7f));
        float strength = shaftStrength * (0.35f + 0.65f * fabsf(sinf(seed * 5.3f + time * 0.05f)));
        float cx = sx + cosf(angle) * length * 0.5f;
        float cy = sy + sinf(angle) * length * 0.5f;
        render::DrawImageRotated(assets.streak, cx, cy, width, length, angle - PI * 0.5f, 0.0f, 0.0f, 1.0f, 1.0f,
                                 ColorOf(Mul(Vec3(1.0f, 0.86f, 0.66f), tint), 0.13f * strength),
                                 render::Blend::ADDITIVE);
    }
    if (flareVisible < 0.02f)
        return;
    // A restrained flare: a few faint ghosts along the line through the screen's centre.
    constexpr int GHOSTS = 5;
    static const float POSITIONS[GHOSTS] = {0.55f, 0.25f, -0.2f, -0.5f, -0.85f};
    static const float SIZES[GHOSTS] = {22.0f, 46.0f, 16.0f, 70.0f, 34.0f};
    static const uint32_t COLORS[GHOSTS] = {0x28FFD8A0, 0x18A0C0FF, 0x20FFC080, 0x10C0FFC0, 0x18FFB060};
    float cx = w * 0.5f;
    float cy = h * 0.5f;
    for (int i = 0; i < GHOSTS; i++) {
        float gx = cx + (sx - cx) * POSITIONS[i];
        float gy = cy + (sy - cy) * POSITIONS[i];
        render::DrawImage(assets.particles, gx - SIZES[i] * 0.5f, gy - SIZES[i] * 0.5f, SIZES[i], SIZES[i], U0, V0,
                          U0 + FRAME, V0 + FRAME, WithAlpha(COLORS[i], flareVisible), render::Blend::ADDITIVE);
    }
}

// Wisps of cloud streaking past the canopy while the plane is in or near cloud.
static void DrawWisps(const render::Camera& camera)
{
    const Plane& p = Player();
    if (inCloud < 0.05f || !p.alive)
        return;
    Vec3 direction = Normalize(p.flight.velocity);
    Vec3 forward = QuatForward(camera.rotation);
    Vec3 right = QuatRight(camera.rotation);
    Vec3 up = QuatUp(camera.rotation);
    int count = static_cast<int>(MAX_WISPS * inCloud);
    for (int i = 0; i < count; i++) {
        float depth = wispRng.Range(6.0f, 40.0f);
        Vec3 at = camera.position + forward * depth + right * wispRng.Range(-14.0f, 14.0f) +
                  up * wispRng.Range(-9.0f, 9.0f);
        render::Streak& s = wisps[i];
        s.from = at - direction * wispRng.Range(14.0f, 34.0f);
        s.to = at;
        s.width = wispRng.Range(0.6f, 2.4f);
        s.color = ColorOf(Mul(cloudColor, CurrentSky().cloudLight) * 1.1f, 0.18f * inCloud);
    }
    render::TextureId texture = assets.cloudWisp != render::NO_TEXTURE ? assets.cloudWisp : assets.streak;
    render::DrawStreaks(texture, wisps, count, render::Blend::ALPHA);
}

void DrawScreenEffects(const render::Camera& camera)
{
    render::SetStage(render::Stage::SKY);
    DrawSun(camera);
    render::SetStage(render::Stage::CLOUDS);
    DrawWisps(camera);
    if (inCloud > 0.01f) {
        // The whiteout: the cloud's own lit colour, never pure white.
        Vec3 color = Mul(cloudColor, CurrentSky().cloudLight) * 1.05f;
        render::DrawRect(0.0f, 0.0f, static_cast<float>(render::ScreenWidth()),
                         static_cast<float>(render::ScreenHeight()), ColorOf(color, inCloud * 0.88f));
    }
    render::SetStage(render::Stage::WEATHER);
    DrawWeatherScreen();
}

} // namespace game
