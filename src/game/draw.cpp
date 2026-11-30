// Drawing the world (docs/design.md §5, creative brief §1, §3): the light and fog of the time of day and weather,
// terrain tiles culled to the view, props, planes with propellers, the zeppelin, rings and crates; then the
// transparent pass back to front: sea, planar shadows, the overcast deck, propeller discs, the cumulus field, the
// volcano's smoke plume, mist, particles, tracers, wingtip vapour and speed lines, the lights' halos and beams, rain;
// then the lens flare and the cloud fly-through fade over the image.
#include "game/world.h"

namespace game {

constexpr int PLUME_PUFFS = 12;
constexpr float PLUME_CYCLE = 24.0f;       // seconds a plume puff takes to rise and fade
constexpr int MAX_STREAKS = 64;
constexpr float SHADOW_HEIGHT = 320.0f;    // planes' shadows fade out by this height above the ground
constexpr float SHADOW_FADE_FROM = 900.0f; // and between these distances from the camera (a few pixels big there)
constexpr float SHADOW_RANGE = 1200.0f;
constexpr float SHADOW_CASTER_RADIUS = 8.0f; // a plane's shadow fits in this radius around where it falls
constexpr float VAPOUR_LOAD = 3.5f;        // wingtip vapour above this load factor (g-equivalents)
// The props' layers (content::PropLayer) by distance: each fades out (or in) per vertex at these distances, as an
// alpha-tested dissolve, so a layer and its distant version meet at a line, never both drawn: small props to 800 m,
// the trees' trunks to 900 m and crowns to 3000 m, medium props near to 1000 m and distant to 2500 m, landmarks near
// to 1400 m and distant to the fog.
struct PropLayerRange {
    float from;
    float to;
};
constexpr PropLayerRange PROP_LAYER_RANGES[PROP_LAYERS] = {
    {0.0f, 800.0f}, {0.0f, 1000.0f}, {1000.0f, 2500.0f}, {0.0f, 900.0f}, {0.0f, 3000.0f}, {0.0f, 1400.0f},
    {1400.0f, 0.0f},
};
constexpr float PALM_MESH_RANGE = 150.0f;  // palms: the cluster's mesh up to here, a billboard each beyond
constexpr float PALM_RANGE = 600.0f;       // and none beyond this (the terrain is darker under each cluster)
constexpr float DETAIL_RANGE = 400.0f;     // planes' propellers, canopy and scarf are drawn only this close
constexpr float PLANE_MID_DISTANCE = 90.0f;  // planes farther than this draw their middle level of detail
constexpr float PLANE_LOD_DISTANCE = 320.0f; // and farther than this their silhouette, without per-pixel shading
constexpr float ENEMY_RIM_DISTANCE = 250.0f; // the pirates' rim grows by its own size every this many metres
constexpr float PROP_DISC_RPS = 30.0f;     // above this the propeller is drawn as a disc
constexpr Vec3 WIND = Vec3(0.86f, 0.0f, -0.5f); // plume drift direction (unit; to the north-east, downwind)

// Draw buffers.
static render::Streak extraStreaks[MAX_STREAKS];

// Random numbers for drawing only (the simulation's RNG must not depend on the frame rate).
static Rng drawRng(0xC10D5u);

// --- Environment and culling

float ScreenAspect()
{
    return static_cast<float>(render::ScreenWidth()) / static_cast<float>(render::ScreenHeight());
}

static Vec3 Rgb(uint32_t rgb)
{
    return Vec3(((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f);
}

// The light of the moment: the time of day and the weather (weather.cpp).
render::Environment WorldEnvironment()
{
    return CurrentSky().environment;
}

bool SphereVisible(const render::Camera& camera, const Vec3& center, float radius)
{
    Vec3 rel = Rotate(QuatConjugate(camera.rotation), center - camera.position);
    float depth = -rel.z;
    if (depth + radius < camera.nearZ || depth - radius > camera.farZ)
        return false;
    float tanY = tanf(camera.fovY * 0.5f);
    float tanX = tanY * ScreenAspect();
    if (fabsf(rel.x) > depth * tanX + radius * sqrtf(1.0f + tanX * tanX))
        return false;
    return fabsf(rel.y) <= depth * tanY + radius * sqrtf(1.0f + tanY * tanY);
}

// The volcano's smoke plume: a tall column of big smoke puffs that rise and drift downwind on a loop, grey at the
// crater and paler above; seen from anywhere on the map.
static void DrawPlume()
{
    render::Billboard plumePuffs[PLUME_PUFFS];
    float time = world.time + 1000.0f;
    for (int i = 0; i < PLUME_PUFFS; i++) {
        float t = fmodf(time + i * (PLUME_CYCLE / PLUME_PUFFS), PLUME_CYCLE) / PLUME_CYCLE;
        render::Billboard& b = plumePuffs[i];
        b.position = assets.volcano + Vec3(0.0f, 30.0f + t * 520.0f, 0.0f) + WIND * (t * PLUME_CYCLE * 4.0f);
        b.size = 60.0f + t * 70.0f;
        b.rotation = i * 1.7f + t;
        Vec3 color = Lerp(Rgb(0x8A8580), Rgb(0xC9C4BE), t);
        float alpha = Clamp(t * 8.0f, 0.0f, 1.0f) * Clamp((1.0f - t) * 3.0f, 0.0f, 1.0f) * 0.9f;
        b.color = PackARGB(color.x, color.y, color.z, alpha);
        b.frame = i % 4;
    }
    render::DrawBillboards(assets.particles, 4, 4, plumePuffs, PLUME_PUFFS, render::Blend::ALPHA);
}

// Torch flames in the ruins and the caves: a flickering flame and a warm glow each, up to TORCH_RANGE away.
static void DrawTorches(const render::Camera& camera)
{
    constexpr float TORCH_RANGE = 1600.0f;
    static render::Billboard flames[MAX_TORCHES * 2];
    int count = 0;
    for (int i = 0; i < assets.torchCount; i++) {
        const Vec3& at = assets.torches[i];
        if (LengthSq(at - camera.position) > TORCH_RANGE * TORCH_RANGE || !SphereVisible(camera, at, 6.0f))
            continue;
        float flicker = 0.75f + 0.25f * sinf(world.time * 17.0f + i * 3.1f) * sinf(world.time * 7.3f + i);
        render::Billboard& flame = flames[count++];
        flame.position = at + Vec3(0.0f, 0.6f, 0.0f);
        flame.size = 2.4f * flicker;
        flame.rotation = sinf(world.time * 3.0f + i) * 0.2f;
        flame.color = PackARGB(1.0f, 0.85f, 0.6f, flicker);
        flame.frame = 4 + (static_cast<int>(world.time * 12.0f) + i) % 4;
        render::Billboard& glow = flames[count++];
        glow.position = at;
        glow.size = 9.0f * flicker;
        glow.color = PackARGB(1.0f, 0.55f, 0.2f, 0.45f);
        glow.frame = 11;
    }
    if (count > 0)
        render::DrawBillboards(assets.particles, 4, 4, flames, count, render::Blend::ADDITIVE);
}

// Mist rising from the jungle and the canyon: slow pale puffs that swell and thin out on a loop.
static void DrawMist(const render::Camera& camera)
{
    constexpr int PUFFS = 3;
    constexpr float CYCLE = 18.0f;
    constexpr float MIST_RANGE = 2500.0f;
    // Mist weather thickens it into banks lying over the jungle and the canyon.
    float mist = CurrentWeather().mist;
    float thick = 1.0f + 1.6f * mist;
    static render::Billboard puffs[MAX_MIST * PUFFS];
    int count = 0;
    for (int i = 0; i < assets.mistCount; i++) {
        const Vec3& at = assets.mist[i];
        if (LengthSq(at - camera.position) > MIST_RANGE * MIST_RANGE || !SphereVisible(camera, at, 80.0f))
            continue;
        for (int k = 0; k < PUFFS; k++) {
            float t = fmodf(world.time + 1000.0f + i * 5.3f + k * (CYCLE / PUFFS), CYCLE) / CYCLE;
            render::Billboard& b = puffs[count++];
            b.position = at + Vec3(0.0f, 6.0f + t * 45.0f * (1.0f - 0.5f * mist), 0.0f) + WIND * (t * 30.0f);
            b.size = (35.0f + t * 50.0f) * thick;
            b.rotation = i * 1.3f + k;
            float alpha = Clamp(t * 5.0f, 0.0f, 1.0f) * Clamp((1.0f - t) * 2.5f, 0.0f, 1.0f) * 0.32f *
                          (1.0f + 0.6f * mist);
            b.color = PackARGB(0.86f, 0.87f, 0.84f, alpha);
            b.frame = (i + k) % 4;
        }
    }
    if (count > 0)
        render::DrawBillboards(assets.particles, 4, 4, puffs, count, render::Blend::ALPHA);
}

// --- Opaque world

// True when a sphere is in view and not entirely beyond the fog (where it would be sky-coloured anyway).
static bool WorthDrawing(const render::Camera& camera, const Vec3& center, float radius, float range)
{
    if (LengthSq(center - camera.position) > (range + radius) * (range + radius))
        return false;
    return SphereVisible(camera, center, radius);
}

// Palms up close as their cluster's mesh (cut off at PALM_MESH_RANGE per pixel by the renderer), from there to
// PALM_RANGE as one camera-facing billboard each.
static void DrawPalms(const render::Camera& camera, render::Material mesh)
{
    static render::Billboard boards[MAX_PALMS];
    mesh.maxDistance = PALM_MESH_RANGE;
    int count = 0;
    for (int i = 0; i < assets.palmClusterCount; i++) {
        const Vec3& center = assets.palmClusterCenter[i];
        float radius = assets.palmClusterRadius[i];
        float distance = Length(center - camera.position);
        if (distance - radius > PALM_RANGE || !SphereVisible(camera, center, radius))
            continue;
        if (distance - radius < PALM_MESH_RANGE)
            render::DrawMesh(assets.palmCluster[i], MatIdentity(), mesh);
        if (distance + radius < PALM_MESH_RANGE)
            continue;
        int first = assets.palmClusterFirst[i];
        for (int k = 0; k < assets.palmClusterSize[i]; k++) {
            const render::Billboard& palm = assets.palmBoard[first + k];
            float d = Length(palm.position - camera.position);
            if (d >= PALM_MESH_RANGE && d <= PALM_RANGE)
                boards[count++] = palm;
        }
    }
    if (count > 0)
        render::DrawBillboards(assets.palmImpostor, 1, 1, boards, count, render::Blend::ALPHA_TEST);
}

// Terrain tiles, lit per pixel by the sun of the moment, and prop groups with their lighting baked in (unlit: the
// short vertex program).
static void DrawTerrain(const render::Camera& camera)
{
    float fogEnd = WorldEnvironment().fogEnd;
    render::TerrainMaterial ground;
    ground.islandMap = assets.terrainIsland;
    ground.groundDetail = assets.terrainGround;
    ground.rockDetail = assets.terrainRock;
    ground.islandSize = assets.terrain->size;
    // Rain wets the ground: the sun's sheen over all of it, not only at the waterline.
    ground.wetness = 0.6f * CurrentWeather().rain;
    render::SetStage(render::Stage::TERRAIN);
    // The tiles in view, each at full, half or quarter resolution by its distance, as parts of their blocks' meshes
    // (a coarse tile's surface and its skirts, the next part); the sea's small, blurred reflection takes them a level
    // coarser (half resolution near, a quarter beyond TILE_LOD_DISTANCE) and without skirts.
    uint32_t parts[3][MAX_TERRAIN_BLOCKS] = {};
    uint32_t reflected[3][MAX_TERRAIN_BLOCKS] = {};
    for (int i = 0; i < assets.tileCount; i++) {
        if (!WorthDrawing(camera, assets.tileCenter[i], assets.tileRadius[i], fogEnd))
            continue;
        float distance = Length(assets.tileCenter[i] - camera.position) - assets.tileRadius[i];
        int block = assets.tileBlock[i];
        int half = assets.tileHalfPart[i];
        int far = assets.tileFarPart[i];
        if (far >= 0 && distance > TILE_FAR_DISTANCE)
            parts[2][block] |= 3u << far;
        else if (half >= 0 && distance > TILE_LOD_DISTANCE)
            parts[1][block] |= 3u << half;
        else
            parts[0][block] |= 1u << assets.tilePart[i];
        if (far >= 0 && distance > TILE_LOD_DISTANCE)
            reflected[2][block] |= 1u << far;
        else if (half >= 0)
            reflected[1][block] |= 1u << half;
        else
            reflected[0][block] |= 1u << assets.tilePart[i];
    }
    for (int block = 0; block < assets.terrainBlockCount; block++) {
        const render::MeshId meshes[3] = {assets.terrainBlock[block], assets.terrainBlockHalf[block],
                                          assets.terrainBlockFar[block]};
        for (int level = 0; level < 3; level++) {
            if ((parts[level][block] | reflected[level][block]) != 0)
                render::DrawTerrain(meshes[level], ground, parts[level][block], reflected[level][block]);
        }
    }
    render::Material props;
    props.texture = assets.propsTexture;
    props.blend = render::Blend::ALPHA_TEST;
    props.unlit = true;
    props.baked = true;
    props.reflect = render::REFLECT_DETAIL;
    render::SetStage(render::Stage::PROPS);
    uint32_t groups[MAX_PROP_MESHES] = {};
    for (int layer = 0; layer < PROP_LAYERS; layer++) {
        const PropLayerRange& range = PROP_LAYER_RANGES[layer];
        float farthest = range.to > 0.0f ? range.to * 1.05f : fogEnd;
        for (int i = 0; i < assets.propGroupCount; i++) {
            int mesh = assets.propGroupMesh[layer][i];
            if (mesh < 0 || !WorthDrawing(camera, assets.propGroupCenter[i], assets.propGroupRadius[i], farthest))
                continue;
            // A group closer than the layer's start all over is left to the nearer layer.
            float farPoint = Length(assets.propGroupCenter[i] - camera.position) + assets.propGroupRadius[i];
            if (farPoint < range.from * 0.95f)
                continue;
            groups[mesh] |= 1u << assets.propGroupPart[layer][i];
        }
    }
    for (int m = 0; m < assets.propMeshCount; m++) {
        if (groups[m] == 0)
            continue;
        int kind = assets.propMeshLayer[m];
        const PropLayerRange& range = PROP_LAYER_RANGES[kind];
        render::Material layer = props;
        layer.minDistance = range.from;
        layer.maxDistance = range.to;
        // With reflections at HIGH the sea mirrors the landmarks only: the rest is too small in its blurred image.
        bool landmark = kind == static_cast<int>(content::PropLayer::LANDMARKS) ||
                        kind == static_cast<int>(content::PropLayer::LANDMARKS_FAR);
        if (!landmark)
            layer.reflect = render::REFLECT_NEVER;
        render::DrawMesh(assets.propMesh[m], MatIdentity(), layer, groups[m]);
    }
    render::SetStage(render::Stage::PALMS);
    DrawPalms(camera, props);
}

static int LiveryIndex(PlaneKind kind)
{
    if (kind == PlaneKind::PLAYER)
        return 0;
    return kind == PlaneKind::ACE ? 2 : 1;
}

static float PropellerRps(const Plane& p)
{
    if (!p.alive)
        return 6.0f;
    return 12.0f + p.flight.throttle * 40.0f;
}

static Mat4 PlaneModel(const Plane& p)
{
    Vec3 position = Lerp(p.prevPosition, p.flight.position, world.drawAlpha);
    Quat rotation = QuatSlerp(p.prevRotation, p.flight.rotation, world.drawAlpha);
    return MatTRS(position, rotation, Vec3(1, 1, 1));
}

static Mat4 PropellerModel(const Plane& p, int livery)
{
    return MatRotate(QuatAxisAngle(Vec3(0, 0, 1), p.propAngle)) * MatTranslate(assets.propellerHub[livery]);
}

// The player's scarf: segments chained from the anchor, each bent a little more by a travelling sine wave, moved
// into the plane's frame on the CPU and drawn as one mesh.
static void DrawScarf(const Plane& p, const Mat4& model, const render::Material& material)
{
    static std::vector<Vertex> vertices;
    static std::vector<uint16_t> indices;
    vertices.clear();
    indices.clear();
    float speed = Clamp(p.flight.speed / 100.0f, 0.4f, 1.4f);
    Mat4 chain = MatTranslate(assets.scarfAnchor);
    for (int i = 0; i < assets.scarfCount; i++) {
        float phase = world.time * 14.0f * speed - i * 1.3f;
        float bend = sinf(phase) * (0.12f + 0.06f * i);
        float sway = sinf(phase * 0.7f + 1.0f) * 0.08f * i;
        Mat4 local = MatRotate(QuatAxisAngle(Vec3(0, 1, 0), sway) * QuatAxisAngle(Vec3(1, 0, 0), bend));
        if (i > 0)
            local = local * MatTranslate(Vec3(0.0f, 0.0f, assets.scarfLength));
        chain = local * chain;
        const MeshData& segment = assets.scarf[i];
        uint16_t base = static_cast<uint16_t>(vertices.size());
        for (Vertex v : segment.vertices) {
            Vec3 position = TransformPoint(chain, Vec3(v.px, v.py, v.pz));
            Vec3 normal = TransformDir(chain, Vec3(v.nx, v.ny, v.nz));
            v.px = position.x;
            v.py = position.y;
            v.pz = position.z;
            v.nx = normal.x;
            v.ny = normal.y;
            v.nz = normal.z;
            vertices.push_back(v);
        }
        for (uint16_t index : segment.indices)
            indices.push_back(static_cast<uint16_t>(base + index));
    }
    render::DrawDynamicMesh(vertices.data(), static_cast<int>(vertices.size()), indices.data(),
                            static_cast<int>(indices.size()), model, material);
}

static void DrawPlanes(const render::Camera& camera)
{
    const SkyLight& sky = CurrentSky();
    for (int i = 0; i < MAX_PLANES; i++) {
        const Plane& p = world.planes[i];
        if (!p.active || !SphereVisible(camera, p.flight.position, 10.0f))
            continue;
        Mat4 model = PlaneModel(p);
        int livery = LiveryIndex(p.kind);
        render::Material body;
        body.texture = assets.planeTexture[livery];
        body.specular = 0.5f;
        body.shininess = 32.0f;
        body.rim = i == PLAYER_PLANE ? 0.25f : 0.35f; // a warm rim lifts the pirates off the jungle
        // At night the rim is the moon's cool edge light, stronger, so a plane stays a silhouette against the dark.
        body.rimColor = sky.rimColor;
        body.rim *= 1.0f + 0.9f * sky.night;
        // And a cool sky fill of its own (the moonlit sky and the faint sea below), so a plane up close keeps its
        // shape instead of going black.
        if (sky.night > 0.0f) {
            const render::Environment& e = sky.environment;
            body.hemisphere = true;
            Vec3 flash = Vec3(0.78f, 0.82f, 1.0f) * (0.8f * e.lightning);
            body.hemisphereSky = Lerp(e.ambient, Vec3(0.26f, 0.30f, 0.42f), sky.night) + flash;
            body.hemisphereGround = Lerp(e.groundAmbient, Vec3(0.10f, 0.10f, 0.13f), sky.night) + flash * 0.6f;
        }
        if (i != PLAYER_PLANE)
            body.rimDistance = ENEMY_RIM_DISTANCE;     // and grows with distance, so they read far away
        float flash = p.hitFlash;
        body.emissive = Vec3(flash, flash, flash);
        // A burning wreck glows orange as it falls.
        if (!p.alive) {
            body.tint = 0xFF605850;
            float glow = 0.6f * (0.8f + 0.2f * sinf(world.time * 30.0f + i));
            body.emissive = Vec3(glow, glow * 0.42f, glow * 0.1f);
        }
        // Respawn invulnerability blinks.
        if (p.invulnerable > 0.0f && fmodf(p.invulnerable, 0.25f) < 0.08f)
            body.emissive = Vec3(0.4f, 0.4f, 0.4f);
        float distanceSq = LengthSq(p.flight.position - camera.position);
        bool distant = distanceSq > PLANE_LOD_DISTANCE * PLANE_LOD_DISTANCE;
        bool mid = distanceSq > PLANE_MID_DISTANCE * PLANE_MID_DISTANCE;
        // Up close and in the middle distance every pixel is lit through the normal map: panel seams, rivets,
        // fabric ribs, gloss, the sky in the paint, and the damage spreading over the skin as the plane is hurt.
        render::Material skin = body;
        if (!distant) {
            skin.normalMap = assets.planeNormal[livery];
            skin.damageMap = assets.damage;
            skin.damageScale = {2.0f, 2.0f};
            skin.damage = p.alive ? Clamp((1.0f - p.health / p.maxHealth) * 1.1f, 0.0f, 1.0f) : 1.0f;
            skin.reflectivity = i == PLAYER_PLANE ? 0.55f : 0.4f;
        }
        render::MeshId mesh = distant ? assets.planeDistant[livery] : (mid ? assets.planeMid[livery] : assets.plane[livery]);
        render::Stage stage = mid ? render::Stage::PLANES_MID : render::Stage::PLANES_NEAR;
        render::SetStage(distant ? render::Stage::PLANES_FAR : stage);
        render::DrawMesh(mesh, model, skin);
        render::SetStage(render::Stage::PLANE_PARTS);
        // Small parts only near the camera: at range they are a pixel or two and cost a draw each.
        bool near = distanceSq < DETAIL_RANGE * DETAIL_RANGE;
        // The small parts are left out of the sea's blurred reflection unless reflections are at HIGH.
        render::Material part = body;
        part.reflect = render::REFLECT_DETAIL;
        if (i == PLAYER_PLANE && near)
            DrawScarf(p, model, part);
        if (near && PropellerRps(p) < PROP_DISC_RPS) {
            render::Material blades = part;
            blades.specular = 0.8f;
            render::DrawMesh(assets.propeller[livery], PropellerModel(p, livery) * model, blades);
        }
    }
}

// --- Transparent world

static void DrawSea()
{
    render::SeaMaterial sea;
    float t = world.time;
    // Long swells drifting one way, short ripples another; the wind is from the south-west.
    sea.wavesOffset = {fmodf(t * 0.011f, 1.0f), fmodf(t * -0.007f, 1.0f)};
    sea.waves = assets.seaWaves;
    sea.wavesScale = {1.0f / 64.0f, 1.0f / 64.0f};
    sea.ripplesOffset = {fmodf(t * -0.019f, 1.0f), fmodf(t * -0.026f, 1.0f)};
    // Rain darkens the water and puts a sheen of reflection over it.
    float rain = CurrentWeather().rain;
    sea.tint = PackARGB(0.9f - 0.2f * rain, 0.95f - 0.2f * rain, 0.9f - 0.15f * rain);
    sea.wetness = 0.3f * rain;
    sea.fogDensity = 1.3f;
    sea.time = t;
    render::DrawSea(assets.sea, sea);
    render::DrawSeaGlints(world.time, 28);
}

// The ground (or sea) height where the sun's ray through `position` lands, refined twice for sloping ground.
static float ShadowGround(const Vec3& position, const Vec3& sun)
{
    float ground = GroundHeight(position.x, position.z);
    for (int i = 0; i < 2; i++) {
        Vec3 at = position - sun * (fmaxf(position.y - ground, 0.0f) / sun.y);
        ground = GroundHeight(at.x, at.z);
    }
    return ground;
}

// A matrix that flattens the world onto the plane y = ground along the sun's rays.
static Mat4 FlattenOnto(float ground, const Vec3& sun)
{
    Mat4 m = MatIdentity();
    m.m[1][0] = -sun.x / sun.y;
    m.m[1][1] = 0.0f;
    m.m[1][2] = -sun.z / sun.y;
    m.m[3][0] = ground * sun.x / sun.y;
    m.m[3][1] = ground;
    m.m[3][2] = ground * sun.z / sun.y;
    return m;
}

// A mesh's planar shadow on the ground or sea below it: the mesh itself flattened along the sun, dark and soft
// edged by its own fade with height; each pixel darkens once (Blend::SHADOW). radius > 0: the caster is that small,
// so a shadow off the screen is skipped.
static void DrawMeshShadow(const render::Camera& camera, render::MeshId mesh, const Mat4& model,
                           const Vec3& position, float fadeHeight, float strength, float radius = 0.0f)
{
    Vec3 sun = Normalize(WorldEnvironment().sunDirection);
    float ground = ShadowGround(position, sun);
    float height = position.y - ground;
    float alpha = strength * Clamp(1.0f - height / fadeHeight, 0.0f, 1.0f);
    if (alpha <= 0.02f || mesh == render::NO_MESH)
        return;
    if (radius > 0.0f) {
        Vec3 fallsAt = position - sun * (fmaxf(height, 0.0f) / sun.y);
        if (!SphereVisible(camera, Vec3(fallsAt.x, ground, fallsAt.z), radius))
            return;
    }
    render::Material m;
    m.unlit = true;
    m.blend = render::Blend::SHADOW;
    m.cullBackFaces = false;
    m.tint = PackARGB(0.10f, 0.11f, 0.14f, alpha);
    m.depthBias = 0.35f;
    m.reflect = render::REFLECT_NEVER;
    render::DrawMesh(mesh, model * FlattenOnto(ground + 0.15f, sun), m);
}

static void DrawShadows(const render::Camera& camera)
{
    float strength = CurrentSky().shadow;
    if (CurrentSettings().shadows == platform::Quality::OFF || strength < 0.05f)
        return;
    for (int i = 0; i < MAX_PLANES; i++) {
        const Plane& p = world.planes[i];
        if (!p.active)
            continue;
        // Far planes' shadows are a few pixels: they fade out with distance, and take the silhouette mesh.
        float distance = Length(p.flight.position - camera.position);
        float fade = Clamp((SHADOW_RANGE - distance) / (SHADOW_RANGE - SHADOW_FADE_FROM), 0.0f, 1.0f);
        if (fade <= 0.0f)
            continue;
        int livery = LiveryIndex(p.kind);
        render::MeshId mesh = distance > PLANE_LOD_DISTANCE ? assets.planeDistant[livery] : assets.planeMid[livery];
        DrawMeshShadow(camera, mesh, PlaneModel(p), p.flight.position, SHADOW_HEIGHT, 0.6f * strength * fade,
                       SHADOW_CASTER_RADIUS);
    }
    const Zeppelin& z = world.zeppelin;
    if (z.state == ZeppelinState::ABSENT || z.state == ZeppelinState::SUNK)
        return;
    Vec3 position = Lerp(z.prevPosition, z.position, world.drawAlpha);
    Quat rotation = QuatSlerp(z.prevRotation, z.rotation, world.drawAlpha);
    DrawMeshShadow(camera, assets.zeppelinDistant, MatTRS(position, rotation, Vec3(1, 1, 1)), position, 1400.0f,
                   0.5f * strength);
}

// Canopy glass and spinning propeller discs (translucent, after the opaque world).
static void DrawPlaneGlass(const render::Camera& camera)
{
    render::Material disc;
    disc.texture = assets.propellerTexture;
    disc.blend = render::Blend::ALPHA;
    disc.reflect = render::REFLECT_DETAIL;
    render::Material glass;
    glass.blend = render::Blend::ALPHA;
    glass.reflect = render::REFLECT_DETAIL;
    glass.specular = 0.9f;
    glass.shininess = 60.0f;
    for (int i = 0; i < MAX_PLANES; i++) {
        const Plane& p = world.planes[i];
        if (!p.active || !SphereVisible(camera, p.flight.position, 10.0f))
            continue;
        if (LengthSq(p.flight.position - camera.position) > DETAIL_RANGE * DETAIL_RANGE)
            continue;
        int livery = LiveryIndex(p.kind);
        Mat4 model = PlaneModel(p);
        glass.texture = assets.planeTexture[livery];
        render::DrawMesh(assets.canopy[livery], model, glass);
        if (PropellerRps(p) >= PROP_DISC_RPS)
            render::DrawMesh(assets.propellerDisc[livery], PropellerModel(p, livery) * model, disc);
    }
}

// Wingtip vapour in hard turns and speed lines at high speed.
static void DrawAirStreaks(const render::Camera& camera)
{
    int count = 0;
    for (int i = 0; i < MAX_PLANES && count < MAX_STREAKS - 2; i++) {
        const Plane& p = world.planes[i];
        if (!p.alive || p.flight.turnLoad < VAPOUR_LOAD)
            continue;
        float strength = Clamp((p.flight.turnLoad - VAPOUR_LOAD) / 2.0f, 0.2f, 1.0f);
        for (int side = -1; side <= 1; side += 2) {
            Vec3 tip = p.flight.position + Rotate(p.flight.rotation, Vec3(side * 5.6f, 0.2f, 1.0f));
            render::Streak& s = extraStreaks[count++];
            s.from = tip - p.flight.velocity * 0.18f;
            s.to = tip;
            s.width = 0.35f;
            s.color = PackARGB(1.0f, 1.0f, 1.0f, 0.55f * strength);
        }
    }
    const Plane& player = Player();
    if (player.alive && player.flight.speed > 110.0f && !world.titleMode) {
        // Thin lines along the velocity, only in the outer 12 % of the screen.
        float strength = Clamp((player.flight.speed - 110.0f) / 20.0f, 0.0f, 1.0f);
        Vec3 dir = Normalize(player.flight.velocity);
        Vec3 fwd = QuatForward(camera.rotation);
        Vec3 right = QuatRight(camera.rotation);
        Vec3 up = QuatUp(camera.rotation);
        float tanY = tanf(camera.fovY * 0.5f);
        float tanX = tanY * ScreenAspect();
        for (int i = 0; i < 10 && count < MAX_STREAKS; i++) {
            float across = drawRng.Range(-1.0f, 1.0f);
            float edge = drawRng.Range(0.76f, 0.98f) * (drawRng.Uniform() < 0.5f ? -1.0f : 1.0f);
            bool sides = drawRng.Uniform() < 0.6f;
            float nx = sides ? edge : across;
            float ny = sides ? across : edge;
            float depth = drawRng.Range(12.0f, 30.0f);
            Vec3 at = camera.position + (fwd + right * (nx * tanX) + up * (ny * tanY)) * depth;
            render::Streak& s = extraStreaks[count++];
            s.from = at - dir * drawRng.Range(8.0f, 14.0f);
            s.to = at;
            s.width = 0.05f;
            s.color = PackARGB(1.0f, 1.0f, 1.0f, 0.25f * strength);
        }
    }
    if (count > 0)
        render::DrawStreaks(assets.streak, extraStreaks, count, render::Blend::ALPHA);
}

void DrawWorld(const render::Camera& camera)
{
    DrawTerrain(camera);
    DrawPlanes(camera);
    render::SetStage(render::Stage::ZEPPELIN);
    DrawZeppelin();
    render::SetStage(render::Stage::OBJECTS);
    DrawRingsAndCrates();
    render::SetStage(render::Stage::SEA);
    DrawSea();
    render::SetStage(render::Stage::SHADOWS);
    DrawShadows(camera);
    render::SetStage(render::Stage::CLOUDS);
    DrawWeatherDeck(camera);
    render::SetStage(render::Stage::PLANE_PARTS);
    DrawPlaneGlass(camera);
    render::SetStage(render::Stage::CLOUDS);
    DrawClouds(camera);
    DrawPlume();
    DrawMist(camera);
    render::SetStage(render::Stage::PARTICLES);
    DrawTorches(camera);
    DrawEffects();
    DrawProjectiles();
    DrawAirStreaks(camera);
    render::SetStage(render::Stage::LIGHTS);
    DrawLights(camera);
    render::SetStage(render::Stage::WEATHER);
    DrawWeather(camera);
}

} // namespace game
