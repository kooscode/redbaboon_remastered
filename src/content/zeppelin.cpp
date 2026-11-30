// The zeppelin "Silverback", the sky pirates' rigid war airship: doped fabric stretched over a 24-sided girder frame
// (sagging between the longitudinals and the rings), burnable hull sections, the bare frame, cruciform fins, riveted
// iron gondolas, armoured turrets on sponsons, engine pods with pusher propellers, ape-made banners and
// searchlights; and its 512x512 albedo and normal/gloss maps. docs/design.md §2 (boss), §7.
#include "content/content.h"
#include "content/emblems.h"
#include "content/machine_parts.h"
#include "content/mesh_builder.h"
#include "content/noise.h"
#include "content/paint.h"

#include <math.h>

#include <utility>

namespace content {

// Hull: length along Z (nose at -LENGTH/2), maximum radius.
constexpr float LENGTH = 180.0f;
constexpr float RADIUS = 21.0f;
// The frame: longitudinal girders around, rings along (main rings every other one).
constexpr int GIRDERS = 24;
constexpr float RING_SPACING = 7.5f;
// How deep the fabric sags between girders and between rings (fraction of the radius).
constexpr float SAG_GIRDER = 0.0075f;
constexpr float SAG_RING = 0.004f;
// Hull skin tessellation: two vertices per girder bay around, two rows per ring bay along.
constexpr int HULL_AROUND = GIRDERS * 2;
// The hull skin burns away in 12 sections: 6 along the length, each split into its right and left half.
constexpr int HULL_LENGTHS = 6;
constexpr int HULL_SECTIONS = HULL_LENGTHS * 2;
constexpr int ROWS_PER_SECTION = 8;

// --- Texture atlas (512 x 512)

constexpr int ZEP_TEX = 512;
// Hull: u along (nose to tail), v around one side (0 the spine, 1 the keel); both sides share it.
constexpr AtlasRect ZT_HULL = {0, 0, 512, 320};
// Fins: u along the hull, v from the tip (0) to the root (1), both faces.
constexpr AtlasRect ZT_FIN = {0, 320, 256, 96};
// Gondolas: u along (bow to stern), v around (0 the keel line, 0.5 the roof).
constexpr AtlasRect ZT_GONDOLA = {256, 320, 256, 64};
// Engine nacelle: u around, v along the profile (nose to tail).
constexpr AtlasRect ZT_ENGINE = {256, 384, 128, 64};
// Turret armour: u around, v from the base up over the roof.
constexpr AtlasRect ZT_TURRET = {384, 384, 128, 64};
// Banner cloth: u across, v from the top down.
constexpr AtlasRect ZT_BANNER = {0, 416, 128, 96};
// Material patches: 32 x 32, 12 x 3 of them at (128, 416).
constexpr int ZM_X = 128;
constexpr int ZM_Y = 416;
constexpr int ZM_SIZE = 32;
constexpr int ZM_COLUMNS = 12;

enum ZeppelinMaterial {
    ZM_IRON,      // dark rusted iron plate
    ZM_RUST,
    ZM_GIRDER,    // the frame's dull alloy
    ZM_CHARRED,   // burnt girders
    ZM_EMBER,     // glowing girders
    ZM_BLACK,
    ZM_GUN,       // gun steel
    ZM_GLASS,     // dark window glass
    ZM_LAMP,      // searchlight lens
    ZM_ROPE,
    ZM_BLADE,     // propeller blades
    ZM_OXBLOOD,   // painted iron
    ZM_BONE,      // bone paint
    ZM_CATWALK,   // the keel catwalk's planks
    ZM_COUNT,
};

static AtlasRect ZMaterialRect(int m)
{
    return AtlasRect{ZM_X + (m % ZM_COLUMNS) * ZM_SIZE, ZM_Y + (m / ZM_COLUMNS) * ZM_SIZE, ZM_SIZE, ZM_SIZE};
}

static UvRect ZMat(int m)
{
    AtlasRect r = ZMaterialRect(m);
    return AtlasUv(r.x + 3, r.y + 3, r.w - 6, r.h - 6, ZEP_TEX);
}

static UvRect ZRect(const AtlasRect& r)
{
    return AtlasUv(r.x, r.y, r.w, r.h, ZEP_TEX);
}

constexpr uint32_t WHITE = 0xFFFFFFFFu;

// Engine pods: positions (hull-local).
static const Vec3 ENGINE_POS[4] = {Vec3(31.0f, -10.0f, -8.0f), Vec3(-31.0f, -10.0f, -8.0f),
                                   Vec3(29.0f, -9.0f, 40.0f), Vec3(-29.0f, -9.0f, 40.0f)};
// Engine pods are modelled at 1 m units and scaled up to read as targets.
constexpr float ENGINE_SCALE = 1.6f;
// Turrets likewise.
constexpr float TURRET_SCALE = 1.4f;
// Turrets: on sponsons low on the flanks, upright (they yaw around +Y).
static const Vec3 TURRET_POS[4] = {Vec3(22.6f, -7.0f, -34.0f), Vec3(-22.6f, -7.0f, -34.0f),
                                   Vec3(22.2f, -7.0f, 18.0f), Vec3(-22.2f, -7.0f, 18.0f)};
// Searchlights: two in the control gondola's bow, one under the tail; and where they point.
static const Vec3 SEARCHLIGHT_POS[3] = {Vec3(2.6f, -24.6f, -50.5f), Vec3(-2.6f, -24.6f, -50.5f),
                                        Vec3(0.0f, -13.6f, 62.0f)};
static const Vec3 SEARCHLIGHT_DIR[3] = {Vec3(0.15f, -0.35f, -1.0f), Vec3(-0.15f, -0.35f, -1.0f),
                                        Vec3(0.0f, -1.0f, 0.4f)};
// The gondolas: front, back (z), half width, height, roof (y).
struct GondolaDesc {
    float zFront;
    float zBack;
    float halfWidth;
    float height;
    float topY;
};

static const GondolaDesc GONDOLAS[2] = {{-53.0f, -11.0f, 5.0f, 7.4f, -19.4f}, {22.0f, 42.0f, 3.4f, 4.8f, -18.6f}};

// --- Shape

// Hull radius at z (on the girders): elliptical nose, parallel middle, long tapering tail.
static float HullRadius(float z)
{
    float u = Clamp((z + LENGTH * 0.5f) / LENGTH, 0.0f, 1.0f);
    if (u < 0.26f) {
        float k = (0.26f - u) / 0.26f;
        return RADIUS * Sqrt(Max(1.0f - k * k, 0.0f)) * (1.0f - 0.04f * k);
    }
    if (u < 0.55f)
        return RADIUS;
    float k = (u - 0.55f) / 0.45f;
    return RADIUS * (1.0f - 0.9f * FastPow(k, 1.9f));
}

// How far the fabric has sagged in at (z, theta): 0 on a girder at a ring, up to 1 mid-bay.
static float HullSag(float z, float theta)
{
    float g = theta * GIRDERS / (2.0f * PI);
    float fg = g - Floor(g);
    float r = (z + LENGTH * 0.5f) / RING_SPACING;
    float fr = r - Floor(r);
    float sg = FastSin(fg * PI);
    float sr = FastSin(fr * PI);
    return sg * sg * (0.55f + 0.45f * sr * sr) + 0.35f * sr * sr * (1.0f - sg * sg);
}

static Vec3 HullPoint(float u, float theta)
{
    float z = -LENGTH * 0.5f + u * LENGTH;
    float sag = HullSag(z, theta);
    float r = HullRadius(z) * (1.0f - SAG_GIRDER * sag - SAG_RING * sag);
    return Vec3(r * FastSin(theta), r * FastCos(theta), z);
}

// --- Hull skin

int ZeppelinHullSectionCount()
{
    return HULL_SECTIONS;
}

MeshData MakeZeppelinHullSection(int index)
{
    MeshData mesh;
    int along = index / 2;
    float s0 = (index % 2) * 0.5f;
    float u0 = static_cast<float>(along) / HULL_LENGTHS;
    float u1 = static_cast<float>(along + 1) / HULL_LENGTHS;
    UvRect r = ZRect(ZT_HULL);
    AddSurface(
        mesh, HULL_AROUND / 2, ROWS_PER_SECTION,
        [&](float s, float t) {
            return HullPoint(Lerp(u0, u1, t), (s0 + s * 0.5f) * 2.0f * PI);
        },
        [&](float s, float t) {
            float a = s0 + s * 0.5f;
            float half = a <= 0.5f ? a * 2.0f : (1.0f - a) * 2.0f;
            return MapUv(r, Lerp(u0, u1, t), half);
        },
        [](float, float) {
            return WHITE;
        },
        SurfaceOptions{true, false});
    return mesh;
}

Vec3 ZeppelinHullSectionCenter(int index)
{
    float u = (index / 2 + 0.5f) / HULL_LENGTHS;
    float z = -LENGTH * 0.5f + u * LENGTH;
    float side = index % 2 == 0 ? 1.0f : -1.0f;
    return Vec3(side * HullRadius(z) * 0.64f, 0.0f, z);
}

// --- Girder frame

MeshData MakeZeppelinFrame()
{
    // Triangular girders 1.2 m deep (readable at 300 m), charred, about a third still glowing near the flames: the
    // main rings, the longitudinals and the keel.
    MeshData mesh;
    Rng rng(0x5EEDu);
    constexpr int RINGS = 11;
    for (int i = 1; i <= RINGS; i++) {
        float u = static_cast<float>(i) / (RINGS + 1);
        UvRect uv = ZMat(rng.Uniform() < 0.3f ? ZM_EMBER : ZM_CHARRED);
        AddSweep(
            mesh, GIRDERS, 3,
            [&](float t) {
                float theta = t * 2.0f * PI;
                float z = -LENGTH * 0.5f + u * LENGTH;
                float r = HullRadius(z) * 0.97f;
                return Vec3(r * FastSin(theta), r * FastCos(theta), z);
            },
            [](float) {
                return 0.6f;
            },
            uv, WHITE);
    }
    constexpr int STRINGERS = 16;
    for (int i = 0; i < STRINGERS; i++) {
        float theta = (i + 0.5f) * 2.0f * PI / STRINGERS;
        UvRect uv = ZMat(rng.Uniform() < 0.3f ? ZM_EMBER : ZM_CHARRED);
        AddSweep(
            mesh, 20, 3,
            [&](float t) {
                float z = -LENGTH * 0.5f + Lerp(0.02f, 0.97f, t) * LENGTH;
                float r = HullRadius(z) * 0.96f;
                return Vec3(r * FastSin(theta), r * FastCos(theta), z);
            },
            [](float) {
                return 0.5f;
            },
            uv, WHITE);
    }
    AddSweep(
        mesh, 12, 3,
        [&](float t) {
            float z = -LENGTH * 0.5f + Lerp(0.08f, 0.9f, t) * LENGTH;
            return Vec3(0.0f, -HullRadius(z) * 0.9f, z);
        },
        [](float) {
            return 1.4f;
        },
        ZMat(ZM_CHARRED), WHITE);
    return mesh;
}

// --- Fins, gondolas, sponsons, struts, banners, searchlights

// A flat plate in local (x along the hull, y outward) extruded to thickness, placed with its outward axis along
// dir (perpendicular to Z).
static void AddFinPlate(MeshData& mesh, const std::vector<Vec2>& poly, float thickness, const Vec3& dir,
                        const UvRect& uv)
{
    MeshData plate;
    AddPrism(plate, poly, thickness, uv, WHITE);
    Append(mesh, plate, Basis(Vec3(0, 0, 1), Normalize(dir), Vec3()));
}

// The fin's texture rectangle covers the whole fin and rudder: z0..z1 + 1 along, root..root + span + 1.4 out.
constexpr float FIN_Z0 = 48.0f;
constexpr float FIN_Z1 = 84.0f;
constexpr float FIN_SPAN = 17.0f;

static void AddFins(MeshData& mesh)
{
    float r0 = HullRadius(FIN_Z0) - 1.0f;
    float r1 = HullRadius(FIN_Z1) - 0.5f;
    UvRect full = ZRect(ZT_FIN);
    // Sub-rectangles of the fin texture for each plate, in the plate's own bounding box.
    float zSpan = FIN_Z1 + 1.0f - FIN_Z0;
    float ySpan = FIN_SPAN + 1.4f + (r0 - r1);
    auto sub = [&](float za, float zb, float ya, float yb) {
        float yTop = r1 + FIN_SPAN + 1.4f;
        return UvRect{Lerp(full.u0, full.u1, (za - FIN_Z0) / zSpan), Lerp(full.v0, full.v1, (yTop - yb) / ySpan),
                      Lerp(full.u0, full.u1, (zb - FIN_Z0) / zSpan), Lerp(full.v0, full.v1, (yTop - ya) / ySpan)};
    };
    for (int i = 0; i < 4; i++) {
        float a = i * PI * 0.5f;
        Vec3 dir(FastSin(a), FastCos(a), 0.0f);
        // Main fin: swept leading edge, straight trailing edge; the rudder behind it; an iron tip plate.
        std::vector<Vec2> fin = {{FIN_Z0, r0}, {FIN_Z1 - 8.0f, r1}, {FIN_Z1 - 8.0f, r1 + FIN_SPAN * 0.9f},
                                 {FIN_Z0 + 16.0f, r0 + FIN_SPAN}};
        AddFinPlate(mesh, fin, 1.2f, dir, sub(FIN_Z0, FIN_Z1 - 8.0f, r1, r0 + FIN_SPAN));
        std::vector<Vec2> rudder = {{FIN_Z1 - 8.0f, r1}, {FIN_Z1, r1 + 0.5f}, {FIN_Z1 + 1.0f, r1 + FIN_SPAN * 0.85f},
                                    {FIN_Z1 - 8.0f, r1 + FIN_SPAN * 0.9f}};
        AddFinPlate(mesh, rudder, 0.9f, dir, sub(FIN_Z1 - 8.0f, FIN_Z1 + 1.0f, r1, r1 + FIN_SPAN * 0.9f));
        std::vector<Vec2> tip = {{FIN_Z0 + 16.0f, r0 + FIN_SPAN - 0.2f}, {FIN_Z1 - 8.0f, r1 + FIN_SPAN * 0.9f - 0.2f},
                                 {FIN_Z1 - 8.0f, r1 + FIN_SPAN * 0.9f + 1.4f}, {FIN_Z0 + 17.0f, r0 + FIN_SPAN + 1.4f}};
        AddFinPlate(mesh, tip, 1.3f, dir, ZMat(ZM_IRON));
    }
}

// A gondola: a boxy hull of riveted plates (superellipse sections lofted along Z) with a rounded bow.
static void AddGondola(MeshData& mesh, const GondolaDesc& g)
{
    UvRect r = ZRect(ZT_GONDOLA);
    AddSurface(
        mesh, 20, 14,
        [&](float s, float t) {
            float k = t * 2.0f - 1.0f;
            float bow = k < 0.0f ? FastPow(Abs(k), 2.4f) : FastPow(Abs(k), 4.0f);
            float shape = Sqrt(Max(1.0f - bow, 0.0f));
            float theta = (s - 0.5f) * 2.0f * PI;
            float c = FastCos(theta);
            float sn = FastSin(theta);
            float ex = 0.45f;
            float x = g.halfWidth * shape * (sn < 0.0f ? -FastPow(-sn, ex) : FastPow(sn, ex));
            float yc = c < 0.0f ? -FastPow(-c, ex) : FastPow(c, ex);
            // The keel rises toward the ends; the roof stays under the hull.
            float y = g.topY - g.height * 0.5f + g.height * 0.5f * yc * (yc < 0.0f ? shape : 1.0f);
            return Vec3(x, y, Lerp(g.zFront, g.zBack, t));
        },
        [&](float s, float t) {
            return MapUv(r, t, s);
        },
        [](float, float) {
            return WHITE;
        },
        SurfaceOptions{true, true});
}

// A searchlight: a short drum with a cooling-finned back and a lens facing dir.
static void AddSearchlight(MeshData& mesh, const Vec3& p, const Vec3& dir)
{
    Vec3 d = Normalize(dir);
    AddMappedTube(mesh, p - d * 1.1f, p, 0.75f, 0.85f, 12, ZMat(ZM_IRON), WHITE, false, 2);
    AddMappedDisc(mesh, p - d * 1.1f, -d, 0.75f, 12, ZMat(ZM_IRON), WHITE);
    AddMappedTube(mesh, p, p + d * 0.12f, 0.92f, 0.92f, 12, ZMat(ZM_BLACK), WHITE, false);
    AddMappedDisc(mesh, p + d * 0.06f, d, 0.8f, 12, ZMat(ZM_LAMP), WHITE);
}

// A banner hung under the hull: a ragged cloth strip (both faces) in the plane x = 0 between z0 and z1.
static void AddBanner(MeshData& mesh, float z0, float z1, float top, float length)
{
    UvRect r = ZRect(ZT_BANNER);
    for (int face = 0; face < 2; face++) {
        AddSurface(
            mesh, 4, 6,
            [&](float s, float t) {
                float z = Lerp(z0, z1, s);
                float ragged = t >= 1.0f ? (static_cast<int>(s * 4.0f + 0.5f) % 2 == 0 ? 1.0f : 0.82f) : 1.0f;
                float y = top - length * t * ragged;
                float billow = 0.35f * FastSin(s * PI) * FastSin(t * PI * 0.8f) + 0.4f * t * t;
                return Vec3(billow, y, z + 1.6f * t * t);
            },
            [&](float s, float t) {
                return MapUv(r, s, t);
            },
            [](float, float) {
                return WHITE;
            },
            SurfaceOptions{face == 1, false});
    }
}

static void AddBody(MeshData& mesh)
{
    AddFins(mesh);
    for (const GondolaDesc& g : GONDOLAS)
        AddGondola(mesh, g);
    float bottom = -RADIUS;
    // The keel catwalk between the gondolas, its lamps, and the struts from the gondola roofs up to the hull.
    AddBox(mesh, Vec3(0, bottom + 0.2f, 5.0f), Vec3(1.3f, 0.35f, 17.5f), ZMat(ZM_CATWALK), WHITE);
    for (int i = 0; i < 6; i++)
        AddBox(mesh, Vec3(0, bottom - 0.25f, -10.0f + i * 6.0f), Vec3(0.35f, 0.2f, 0.35f), ZMat(ZM_LAMP), WHITE);
    for (const GondolaDesc& g : GONDOLAS) {
        for (float z = g.zFront + 6.0f; z < g.zBack - 3.0f; z += 8.0f) {
            for (int side = -1; side <= 1; side += 2) {
                Vec3 a(side * g.halfWidth * 0.7f, g.topY - 0.2f, z);
                Vec3 b(side * g.halfWidth * 0.4f, -HullRadius(z) + 1.5f, z + 1.5f);
                AddMappedTube(mesh, a, b, 0.32f, 0.32f, 5, ZMat(ZM_IRON), WHITE, false);
            }
        }
    }
    // Turret sponsons: a riveted drum on a bracket.
    for (const Vec3& t : TURRET_POS) {
        float side = Sign(t.x);
        AddMappedTube(mesh, t - Vec3(0, 1.1f, 0), t, 3.3f, 3.1f, 16, ZMat(ZM_IRON), WHITE, true);
        AddMappedTube(mesh, t + Vec3(-side * 1.0f, -0.9f, 0), t + Vec3(-side * 3.6f, 1.6f, 0), 0.9f, 0.9f, 6,
                      ZMat(ZM_IRON), WHITE, false);
        AddMappedTube(mesh, t + Vec3(-side * 0.5f, -1.1f, -1.5f), t + Vec3(-side * 3.3f, 0.4f, -2.5f), 0.4f, 0.4f, 5,
                      ZMat(ZM_RUST), WHITE, false);
    }
    // Engine outriggers: two struts per pod to the hull and a brace down to the hull's belly.
    for (const Vec3& e : ENGINE_POS) {
        float side = Sign(e.x);
        float r = HullRadius(e.z);
        Vec3 hullPoint = Normalize(Vec3(e.x, e.y + 4.0f, 0.0f)) * (r - 1.0f) + Vec3(0, 0, e.z);
        AddMappedTube(mesh, e + Vec3(-side * 2.0f, 0.8f, -2.4f), hullPoint + Vec3(0, 0, -4.0f), 0.6f, 0.6f, 6,
                      ZMat(ZM_IRON), WHITE, false);
        AddMappedTube(mesh, e + Vec3(-side * 2.0f, 0.8f, 2.4f), hullPoint + Vec3(0, 0, 4.0f), 0.6f, 0.6f, 6,
                      ZMat(ZM_IRON), WHITE, false);
        AddMappedTube(mesh, e + Vec3(-side * 1.4f, -1.6f, 0.0f), Vec3(e.x * 0.55f, e.y - 8.0f, e.z), 0.45f, 0.45f, 5,
                      ZMat(ZM_RUST), WHITE, false);
    }
    // Banners hung from the keel fore and aft of the rear gondola, and the searchlights.
    AddBanner(mesh, 8.0f, 16.0f, bottom + 0.3f, 13.0f);
    AddBanner(mesh, 46.0f, 53.0f, -HullRadius(50.0f) + 0.6f, 11.0f);
    for (int i = 0; i < 3; i++)
        AddSearchlight(mesh, SEARCHLIGHT_POS[i], SEARCHLIGHT_DIR[i]);
    // The mooring cone on the nose.
    float nose = -LENGTH * 0.5f;
    std::vector<Vec2> cone = {{2.6f, nose + 1.6f}, {1.9f, nose - 0.2f}, {0.8f, nose - 1.2f}, {0.0f, nose - 1.4f}};
    AddLatheZ(mesh, cone, 16, ZMat(ZM_IRON), WHITE, true);
}

MeshData MakeZeppelinBody()
{
    MeshData mesh;
    AddBody(mesh);
    return mesh;
}

MeshData MakeZeppelin()
{
    MeshData mesh;
    for (int i = 0; i < HULL_SECTIONS; i++)
        Append(mesh, MakeZeppelinHullSection(i));
    AddBody(mesh);
    return mesh;
}

int ZeppelinSearchlightCount()
{
    return 3;
}

Vec3 ZeppelinSearchlight(int index)
{
    return SEARCHLIGHT_POS[index < 0 ? 0 : index % 3];
}

Vec3 ZeppelinSearchlightDirection(int index)
{
    return Normalize(SEARCHLIGHT_DIR[index < 0 ? 0 : index % 3]);
}

// --- Engines and turrets

int ZeppelinEngineCount()
{
    return 4;
}

Vec3 ZeppelinEngine(int index)
{
    return ENGINE_POS[index];
}

// A pusher blade along +Y: a broad twisted paddle.
static void AddPusherBlade(MeshData& mesh, float angle)
{
    MeshData blade;
    AddSurface(
        blade, 8, 8,
        [&](float s, float t) {
            float r = Lerp(0.5f, 3.2f, t);
            float chord = Lerp(0.35f, 0.75f, FastSin(Clamp(t * 1.5f, 0.0f, 1.0f) * PI * 0.5f));
            if (t > 0.8f)
                chord *= Sqrt(Max(1.0f - (t - 0.8f) * (t - 0.8f) / 0.04f, 0.03f));
            float twist = Lerp(55.0f, 18.0f, t) * DEG;
            float a = s * 2.0f * PI;
            float cx = 0.5f * chord * FastCos(a);
            float cz = 0.06f * chord * FastSin(a);
            return Vec3(cx * FastCos(twist) - cz * FastSin(twist), r, cx * FastSin(twist) + cz * FastCos(twist));
        },
        [&](float s, float t) {
            return MapUv(ZMat(ZM_BLADE), t, s);
        },
        [](float, float) {
            return WHITE;
        },
        SurfaceOptions{true, true});
    Append(mesh, blade, Place(Vec3(0, 0, 4.4f), 0.0f, 0.0f, angle));
}

MeshData MakeZeppelinEngine()
{
    MeshData mesh;
    // Nacelle: riveted iron, radiator in the nose, the engine's bulge, tapering to the pusher's hub.
    std::vector<Vec2> profile;
    for (int i = 0; i <= 12; i++) {
        float k = static_cast<float>(i) / 12.0f;
        float z = Lerp(4.0f, -4.4f, k);
        float r = 1.9f * Sqrt(Max(FastSin(Clamp((1.0f - k) * 1.1f + 0.04f, 0.0f, 1.0f) * PI), 0.0f));
        if (k < 0.15f)
            r = Max(r, 0.55f);
        profile.push_back(Vec2{r, z});
    }
    AddLatheZ(mesh, profile, 16, ZRect(ZT_ENGINE), WHITE, true);
    // Radiator grille, exhaust stacks along the flanks, the hub and four blades.
    AddMappedDisc(mesh, Vec3(0, 0, -4.35f), Vec3(0, 0, -1), 1.05f, 12, ZMat(ZM_BLACK), WHITE);
    for (int side = -1; side <= 1; side += 2) {
        for (int i = 0; i < 3; i++) {
            Vec3 a(side * 1.55f, 0.75f, -1.2f + i * 1.0f);
            AddMappedTube(mesh, a, a + Vec3(side * 0.2f, 0.5f, 0.6f), 0.16f, 0.2f, 6, ZMat(ZM_RUST), WHITE, false);
        }
    }
    MeshData hub;
    AddEllipsoid(hub, Vec3(0, 0, 4.3f), Vec3(0.55f, 0.55f, 0.8f), 10, 5, ZMat(ZM_GUN), WHITE);
    Append(mesh, hub);
    for (int i = 0; i < 4; i++)
        AddPusherBlade(mesh, i * PI * 0.5f + 0.4f);
    TransformMesh(mesh, MatScale(Vec3(ENGINE_SCALE, ENGINE_SCALE, ENGINE_SCALE)));
    return mesh;
}

int ZeppelinTurretCount()
{
    return 4;
}

Vec3 ZeppelinTurret(int index)
{
    return TURRET_POS[index];
}

MeshData MakeTurret()
{
    MeshData mesh;
    // Rotating base ring, a riveted armoured drum with a sloped roof and a vision hood, the mantlet, twin barrels
    // in perforated cooling jackets with flash hiders.
    AddMappedTube(mesh, Vec3(0, 0, 0), Vec3(0, 0.5f, 0), 2.1f, 2.0f, 16, ZMat(ZM_IRON), WHITE, true);
    std::vector<Vec2> drum = {{0.0f, 2.05f}, {1.15f, 2.0f}, {1.75f, 1.55f}, {1.85f, 1.2f}, {1.85f, 0.5f},
                              {1.7f, 0.45f}};
    MeshData body;
    AddLatheZ(body, drum, 18, ZRect(ZT_TURRET), WHITE, true);
    Append(mesh, body, Place(Vec3(), 0.0f, -PI * 0.5f, 0.0f));
    AddBox(mesh, Vec3(0, 1.85f, -0.6f), Vec3(0.5f, 0.25f, 0.45f), ZMat(ZM_IRON), WHITE);
    AddBox(mesh, Vec3(0, 1.88f, -1.06f), Vec3(0.42f, 0.06f, 0.02f), ZMat(ZM_BLACK), WHITE);
    AddBox(mesh, Vec3(0, 1.0f, -1.75f), Vec3(1.1f, 0.48f, 0.3f), ZMat(ZM_OXBLOOD), WHITE);
    for (int side = -1; side <= 1; side += 2) {
        Vec3 a(side * 0.55f, 1.0f, -1.9f);
        AddMappedTube(mesh, a, a + Vec3(0, 0, -2.2f), 0.26f, 0.26f, 10, ZMat(ZM_GUN), WHITE, true);
        AddMappedTube(mesh, a + Vec3(0, 0, -2.2f), a + Vec3(0, 0, -3.6f), 0.13f, 0.12f, 8, ZMat(ZM_GUN), WHITE, false);
        AddMappedTube(mesh, a + Vec3(0, 0, -3.45f), a + Vec3(0, 0, -3.9f), 0.2f, 0.22f, 8, ZMat(ZM_BLACK), WHITE,
                      true);
    }
    TransformMesh(mesh, MatScale(Vec3(TURRET_SCALE, TURRET_SCALE, TURRET_SCALE)));
    return mesh;
}

// --- Texture

// The zeppelin's colours (0xRRGGBB).
constexpr uint32_t FABRIC_GREY = 0x3A3836;
constexpr uint32_t FABRIC_OXBLOOD = 0x431C1A;
constexpr uint32_t BONE_PAINT = 0xA89C80;

// Hull texel at u along, v around one side (0 spine .. 1 keel): doped panels between girders and rings, lacing over
// the girders, sag between them, the crude war paint, the mark, streaks and patches.
static Surface HullTexel(float u, float v, int px, int py)
{
    float z = -LENGTH * 0.5f + u * LENGTH;
    float r = HullRadius(z);
    float theta = v * PI;
    float arc = theta * r;
    float g = theta * GIRDERS / (2.0f * PI);
    int gore = static_cast<int>(Floor(g));
    float fg = g - gore;
    float ringF = (z + LENGTH * 0.5f) / RING_SPACING;
    int ring = static_cast<int>(Floor(ringF));
    float fr = ringF - ring;
    // Soot grey above, oxblood below, the boundary painted crudely.
    float rough = (TileNoise(u * 24.0f, v * 6.0f) - 0.44f) * 0.25f;
    float lower = SmoothStep(0.44f, 0.5f, v + rough);
    Color base = Mix(Hex(FABRIC_GREY), Hex(FABRIC_OXBLOOD), lower);
    // Each panel (gore x bay) a little lighter or darker; dope mottling; streaks running down the flanks.
    base = Shade(base, 0.94f + 0.1f * Hash2(gore, ring, 79u));
    base = Shade(base, 0.85f + 0.3f * TileNoise(u * 40.0f, v * 10.0f));
    float streak = TileNoise2(u * 120.0f, v * 3.0f);
    base = Shade(base, 1.0f - 0.25f * SmoothStep(0.45f, 0.7f, streak) * SmoothStep(0.15f, 0.6f, v));
    Surface s{base, 0.0f, 0.22f};
    // Height: sag between girders and rings, lacing over the girders, stitched seams down the panels' middles.
    float sag = HullSag(z, theta);
    s.height = -sag * 4.0f;
    float dGirder = (fg < 0.5f ? fg : fg - 1.0f) * (2.0f * PI * r / GIRDERS);
    float dRing = (fr < 0.5f ? fr : fr - 1.0f) * RING_SPACING;
    float lacing = Groove(dGirder, 0.3f) * (0.6f + 0.4f * ((static_cast<int>(z * 2.5f) & 1) ? 1.0f : 0.0f));
    s.height += lacing * 1.2f + Groove(dRing, 0.35f) * 0.8f;
    s.height -= Groove(Abs(fg - 0.5f) * (2.0f * PI * r / GIRDERS), 0.12f) * 0.5f;
    s.albedo = Shade(s.albedo, 1.0f - 0.18f * Groove(dGirder, 0.3f));
    // Patches: squares of fresher fabric with stitched edges.
    int pa = static_cast<int>(Floor(z / 9.0f));
    int pb = static_cast<int>(Floor(arc / 7.0f));
    if (Hash2(pa, pb, 51u) < 0.22f) {
        float ca = (pa + 0.3f + 0.4f * Hash2(pa, pb, 52u)) * 9.0f;
        float cb = (pb + 0.3f + 0.4f * Hash2(pa, pb, 53u)) * 7.0f;
        float ha = 0.8f + 1.0f * Hash2(pa, pb, 54u);
        float hb = 0.7f + 0.9f * Hash2(pa, pb, 55u);
        float inside = Min(ha - Abs(z - ca), hb - Abs(arc - cb));
        if (inside > 0.0f) {
            s.albedo = Shade(Mix(s.albedo, Hex(0x4A3E34), 0.15f), 0.92f + 0.12f * Hash2(pa, pb, 56u));
            s.height += 0.3f + (inside < 0.25f ? 0.6f : 0.0f);
        }
    }
    // A crudely brushed black band round the forward hull with a ragged bone stripe behind it.
    float brush = (TileNoise(arc * 0.6f, z * 0.3f) - 0.44f) * 3.0f;
    float band = Coverage(Abs(z + 66.0f) - 3.5f - brush, 0.4f);
    s.albedo = Mix(s.albedo, Shade(Hex(0x141211), 0.85f + 0.3f * TileNoise(arc, z)), band * 0.95f);
    float stripe = Coverage(Abs(z + 60.5f) - 0.6f - brush * 0.3f, 0.3f);
    s.albedo = Mix(s.albedo, Shade(Hex(BONE_PAINT), 0.75f + 0.3f * TileNoise(arc * 2.0f, z)), stripe * 0.85f);
    if (z < -86.0f)
        s.albedo = Mix(s.albedo, Hex(0x2A2522), 0.6f);
    // The pirates' mark on each flank, 18 m high, painted crudely in bone.
    Vec2 mp = {(z + 16.0f) / 9.0f, (arc - r * PI * 0.5f + 1.0f) / 9.0f};
    if (Abs(mp.x) < 1.3f && Abs(mp.y) < 1.5f) {
        float cover = 0.0f;
        s.albedo = PaintPirateMark(s.albedo, mp, (LENGTH / 512.0f) / 9.0f, Shade(Hex(BONE_PAINT), 0.9f), cover);
    }
    // Soot and grime under the gondolas and along the keel.
    float keel = SmoothStep(0.8f, 1.0f, v);
    s.albedo = Mix(s.albedo, Hex(0x141210), keel * 0.4f * TileNoise(u * 30.0f, v * 4.0f + 3.0f));
    s.albedo = Shade(s.albedo, 0.94f + 0.12f * Grain(px, py, 5u));
    return s;
}

// Fin texel: u along the hull, v from the tip (0) to the root (1): fabric over ribs, the rudder in oxblood with crude
// bone slashes.
static Surface FinTexel(float u, float v)
{
    float z = FIN_Z0 + u * (FIN_Z1 + 1.0f - FIN_Z0);
    bool rudder = z > FIN_Z1 - 8.0f;
    Color base = Hex(rudder ? FABRIC_OXBLOOD : FABRIC_GREY);
    base = Shade(base, 0.85f + 0.3f * TileNoise(u * 16.0f, v * 8.0f));
    Surface s{base, 0.0f, 0.2f};
    float rib = u * 14.0f;
    float fr = rib - Floor(rib);
    s.height = -FastSin(fr * PI) * FastSin(fr * PI) * 1.5f + Groove(fr < 0.5f ? fr : fr - 1.0f, 0.08f) * 1.0f;
    if (rudder) {
        float k = (v * 4.0f + u * 3.0f);
        float f = k - Floor(k);
        s.albedo = Mix(s.albedo, Shade(Hex(BONE_PAINT), 0.8f), f < 0.18f ? 0.85f : 0.0f);
        s.height -= Groove(z - (FIN_Z1 - 8.0f), 0.3f) * 2.0f;
    }
    return s;
}

// Gondola texel: u along (bow to stern), v around (0 the keel, 0.25 the left side, 0.5 the roof, 0.75 the right):
// riveted iron plates streaked with rust, a row of windows on each side, the bridge's glazing at the bow.
static Surface GondolaTexel(float u, float v, int px, int py)
{
    float side = Abs(v - 0.5f);
    float n = TileNoise(u * 12.0f, v * 6.0f);
    Surface s{Shade(Hex(0x34302C), 0.75f + 0.5f * n), 0.0f, 0.3f};
    // Plates: 1/16 of the length by 1/10 of the girth, rivets round each.
    float pu = u * 16.0f;
    float pv = v * 10.0f;
    float du = (pu - Floor(pu + 0.5f)) / 16.0f * 40.0f;
    float dv = (pv - Floor(pv + 0.5f)) / 10.0f * 24.0f;
    s.height += -0.8f * Groove(du, 0.06f) - 0.8f * Groove(dv, 0.06f);
    s.height += 0.7f * RivetRow(v * 24.0f, Abs(du) - 0.14f, 0.28f, 0.07f);
    s.height += 0.7f * RivetRow(u * 40.0f, Abs(dv) - 0.14f, 0.28f, 0.07f);
    s.height += (n - 0.45f) * 2.0f;
    // Rust running down from the seams.
    float streak = TileNoise2(u * 60.0f, v * 4.0f);
    float rust = SmoothStep(0.5f, 0.7f, streak) * (0.4f + 0.6f * Groove(dv, 0.6f));
    s.albedo = Mix(s.albedo, Shade(Hex(0x6A3A1E), 0.8f + 0.4f * Grain(px, py, 9u)), Clamp(rust, 0.0f, 0.8f));
    s.gloss = Lerp(s.gloss, 0.08f, rust);
    // Windows: a row along each side, dim amber light behind dirty glass.
    float wv = Abs(side - 0.2f);
    if (wv < 0.05f && u > 0.12f && u < 0.9f) {
        float w = u * 26.0f;
        float f = w - Floor(w);
        if (f > 0.25f && f < 0.85f) {
            s.albedo = Mix(Hex(0x4A3418), Hex(0x14100C), SmoothStep(0.0f, 0.05f, wv) * 0.6f + 0.2f * n);
            s.gloss = 0.9f;
            s.height -= 1.5f;
        }
    }
    // The bow's bridge glazing.
    if (u < 0.1f && side > 0.08f && side < 0.32f) {
        float f = side * 22.0f - Floor(side * 22.0f);
        s.albedo = f > 0.2f ? Hex(0x2A2418) : Hex(0x1A1612);
        s.gloss = 0.9f;
    }
    return s;
}

// Engine nacelle: u around, v nose to tail: riveted iron, louvres, soot aft of the stacks.
static Surface EngineTexel(float u, float v, int px, int py)
{
    float n = TileNoise(u * 6.0f, v * 4.0f);
    Surface s{Shade(Hex(0x3A3430), 0.75f + 0.5f * n), 0.0f, 0.3f};
    float pv = v * 8.0f;
    float dv = (pv - Floor(pv + 0.5f)) * 1.0f;
    s.height += -0.8f * Groove(dv, 0.05f) + 0.7f * RivetRow(u * 60.0f, Abs(dv) - 0.1f, 1.0f, 0.06f);
    float side = Abs(u - 0.25f) < 0.12f || Abs(u - 0.75f) < 0.12f ? 1.0f : 0.0f;
    if (side > 0.0f && v > 0.3f && v < 0.5f) {
        float f = v * 40.0f - Floor(v * 40.0f);
        s.height += f < 0.5f ? 1.0f : -1.0f;
        s.albedo = Shade(s.albedo, f < 0.5f ? 1.0f : 0.5f);
    }
    float soot = side * SmoothStep(0.45f, 0.9f, v) * (0.5f + 0.5f * TileNoise2(u * 30.0f, v * 3.0f));
    s.albedo = Mix(s.albedo, Hex(0x121010), soot * 0.8f);
    s.albedo = Mix(s.albedo, Hex(0x5E3420), SmoothStep(0.55f, 0.72f, TileNoise2(u * 9.0f, v * 2.0f)) * 0.6f);
    s.albedo = Shade(s.albedo, 0.94f + 0.12f * Grain(px, py, 3u));
    return s;
}

// Turret armour: u around, v base to roof: oxblood paint over riveted plate, chipped to rust.
static Surface TurretTexel(float u, float v, int px, int py)
{
    float n = TileNoise(u * 8.0f, v * 3.0f);
    Surface s{Shade(Hex(0x4A1E1C), 0.75f + 0.5f * n), 0.0f, 0.35f};
    float chip = ChipMask(u * 6.0f, v * 2.0f, 0.6f, 71u);
    s.albedo = Mix(s.albedo, Hex(0x5E3420), chip);
    float pu = u * 8.0f;
    float du = pu - Floor(pu + 0.5f);
    s.height += -0.8f * Groove(du, 0.04f) + 0.8f * RivetRow(v * 12.0f, Abs(du) * 3.0f - 0.25f, 0.5f, 0.12f);
    s.height += 0.8f * RivetRow(u * 60.0f, Abs(v - 0.3f) * 12.0f - 0.0f, 1.0f, 0.15f);
    s.albedo = Shade(s.albedo, 0.94f + 0.12f * Grain(px, py, 4u));
    return s;
}

// Banner: oxblood cloth, the gorilla skull in bone, hand-stitched edges, frayed.
static Surface BannerTexel(float u, float v)
{
    float n = TileNoise(u * 4.0f, v * 6.0f);
    Surface s{Shade(Hex(0x3E1514), 0.75f + 0.5f * n), 0.0f, 0.06f};
    s.height = FastSin(u * PI * 5.0f + v * 3.0f) * 1.2f + (n - 0.45f) * 2.0f;
    if (u < 0.05f || u > 0.95f || v < 0.04f)
        s.albedo = Shade(s.albedo, 0.6f);
    float cover = 0.0f;
    Vec2 p = {(u - 0.5f) * 2.4f, (v - 0.38f) * 3.0f};
    s.albedo = PaintPirateMark(s.albedo, p, 0.03f, Shade(Hex(BONE_PAINT), 0.85f), cover);
    return s;
}

static Surface ZMaterialTexel(int m, int x, int y, float u, float v)
{
    float n = TileNoise(u * 2.0f + m, v * 2.0f);
    float g = Grain(x, y, static_cast<uint32_t>(m) + 31u);
    switch (m) {
    case ZM_IRON:
        return Surface{Shade(Mix(Hex(0x33302C), Hex(0x5A3420), SmoothStep(0.5f, 0.65f, n)), 0.8f + 0.3f * g),
                       (g - 0.5f) * 0.8f, 0.3f};
    case ZM_RUST:
        return Surface{Shade(Hex(0x5E341E), 0.7f + 0.5f * n), (g - 0.5f) * 1.5f, 0.08f};
    case ZM_GIRDER:
        return Surface{Shade(Hex(0x6A6862), 0.8f + 0.3f * n), 0.0f, 0.4f};
    case ZM_CHARRED:
        return Surface{Shade(Hex(0x221E1B), 0.7f + 0.5f * g), (g - 0.5f) * 1.2f, 0.05f};
    case ZM_EMBER:
        return Surface{Mix(Hex(0x7A2408), Hex(0xE07018), n), 0.0f, 0.1f};
    case ZM_BLACK:
        return Surface{Hex(0x121110), 0.0f, 0.05f};
    case ZM_GUN:
        return Surface{Shade(Hex(0x2A2A2A), 0.8f + 0.4f * n), 0.0f, 0.6f};
    case ZM_GLASS:
        return Surface{Hex(0x1A1C1E), 0.0f, 1.0f};
    case ZM_LAMP:
        return Surface{Mix(Hex(0xE8DCB8), Hex(0xFFF4D8), n), 0.0f, 1.0f};
    case ZM_ROPE:
        return Surface{Shade(Hex(0x7A6A4E), 0.8f + 0.3f * g), (g - 0.5f), 0.05f};
    case ZM_BLADE:
        return Surface{Shade(Hex(0x2E2A26), 0.8f + 0.4f * n), 0.0f, 0.35f};
    case ZM_OXBLOOD:
        return Surface{Shade(Hex(0x4A1E1C), 0.75f + 0.5f * n), (g - 0.5f) * 0.5f, 0.35f};
    case ZM_BONE:
        return Surface{Shade(Hex(BONE_PAINT), 0.8f + 0.3f * n), 0.0f, 0.3f};
    case ZM_CATWALK: {
        float plank = v * 6.0f - Floor(v * 6.0f);
        return Surface{Shade(Hex(0x3A3026), 0.7f + 0.5f * n), plank < 0.1f ? -1.0f : 0.0f, 0.1f};
    }
    default:
        return Surface{Hex(0xFF00FF), 0.0f, 0.0f};
    }
}

template <typename F>
static void PaintRect(SurfaceAtlas& atlas, const AtlasRect& r, F texel)
{
    for (int y = 0; y < r.h; y++) {
        for (int x = 0; x < r.w; x++)
            atlas.Set(r.x + x, r.y + y, texel((x + 0.5f) / r.w, (y + 0.5f) / r.h, r.x + x, r.y + y));
    }
}

static SurfaceAtlas PaintZeppelin()
{
    SurfaceAtlas atlas(ZEP_TEX, 0x2E99u);
    PaintRect(atlas, ZT_HULL, [](float u, float v, int x, int y) {
        return HullTexel(u, v, x, y);
    });
    PaintRect(atlas, ZT_FIN, [](float u, float v, int, int) {
        return FinTexel(u, v);
    });
    PaintRect(atlas, ZT_GONDOLA, [](float u, float v, int x, int y) {
        return GondolaTexel(u, v, x, y);
    });
    PaintRect(atlas, ZT_ENGINE, [](float u, float v, int x, int y) {
        return EngineTexel(u, v, x, y);
    });
    PaintRect(atlas, ZT_TURRET, [](float u, float v, int x, int y) {
        return TurretTexel(u, v, x, y);
    });
    PaintRect(atlas, ZT_BANNER, [](float u, float v, int, int) {
        return BannerTexel(u, v);
    });
    for (int m = 0; m < ZM_COUNT; m++) {
        PaintRect(atlas, ZMaterialRect(m), [&](float u, float v, int x, int y) {
            return ZMaterialTexel(m, x, y, u, v);
        });
    }
    return atlas;
}

// What is left of the last painting for the map not yet asked for: the albedo, or the height and gloss the normal
// map is made from (so the Sobel pass only runs when the normal map is wanted).
struct ZeppelinMapCache {
    bool valid = false;
    bool hasNormal = false;
    ImageData albedo;
    std::vector<float> height;
    std::vector<uint8_t> gloss;
};

static ZeppelinMapCache g_zeppelinMapCache;

// The normal map at half size: the airship is seen from afar, the sag and plates still read, and it saves 1 MB.
static ImageData ZeppelinNormal(const std::vector<float>& height, const std::vector<uint8_t>& gloss)
{
    return HalveNormalMap(NormalFromHeight(height, gloss, ZEP_TEX, ZEP_TEX, 1.0f, false));
}

static ImageData ZeppelinMap(bool normal)
{
    ZeppelinMapCache& c = g_zeppelinMapCache;
    if (c.valid && c.hasNormal == normal) {
        c.valid = false;
        if (!normal)
            return std::move(c.albedo);
        ImageData out = ZeppelinNormal(c.height, c.gloss);
        std::vector<float>().swap(c.height);
        std::vector<uint8_t>().swap(c.gloss);
        return out;
    }
    SurfaceAtlas atlas = PaintZeppelin();
    c.valid = true;
    c.hasNormal = !normal;
    if (normal) {
        ImageData out = ZeppelinNormal(atlas.height, atlas.gloss);
        c.albedo = atlas.Albedo();
        return out;
    }
    c.height.swap(atlas.height);
    c.gloss.swap(atlas.gloss);
    return atlas.Albedo();
}

ImageData MakeZeppelinTexture()
{
    return ZeppelinMap(false);
}

ImageData MakeZeppelinNormalMap()
{
    return ZeppelinMap(true);
}

} // namespace content
