// Plane meshes in three levels of detail: the hero's heavy low-wing fighter and the pirates' biplanes (the aces with
// twin fins), their pilots (a baboon, gorillas), propellers, propeller discs, windscreen glass and the hero's scarf.
// docs/design.md §7; the painter (plane_textures.cpp) shares the shapes and the atlas in plane_shapes.h.
#include "content/content.h"
#include "content/machine_parts.h"
#include "content/mesh_builder.h"
#include "content/noise.h"
#include "content/plane_shapes.h"

#include <math.h>

namespace content {

// Vertex colours: white leaves the texture as it is; the pilots tint their fur, skin and cloth patches.
constexpr uint32_t WHITE = 0xFFFFFFFFu;
constexpr uint32_t BABOON_FUR = 0xFF8A7A5Cu;
constexpr uint32_t BABOON_MANE = 0xFFA8977Au;
constexpr uint32_t BABOON_MUZZLE = 0xFF6A5A56u;
constexpr uint32_t GORILLA_FUR = 0xFF4A4644u;
constexpr uint32_t GORILLA_FACE = 0xFF3A3434u;
constexpr uint32_t JACKET = 0xFFA48C78u;
constexpr uint32_t HELMET = 0xFFC4B4A4u;
constexpr uint32_t SCARF_CRIMSON = 0xFF9A2A26u;
constexpr uint32_t SHEEPSKIN = 0xFF8C806Cu;

// Pilots are modelled at life size.
constexpr float HEAD_SCALE = 1.0f;

// Scarf ribbon dimensions.
constexpr int SCARF_SEGMENTS = 5;
constexpr float SCARF_SEGMENT_LENGTH = 0.30f;
constexpr float SCARF_WIDTH = 0.13f;

// Tessellation of one level of detail.
struct Detail {
    int fuselageAround;
    int fuselageAlong;
    int wingChord;
    int wingSpan;
    int tailChord;
    int tailSpan;
    int cowlAround;
    int cylinderSides; // 0: no cylinders (a dark engine face)
    int podAround;
    int podAlong;
    int tubeSides;     // small round parts
    int strutSides;    // struts and gear legs (under 6: open ends)
    int cowlStep;      // use every n-th point of the cowling's profile
    bool wires;        // bracing wires, pushrods, antenna
    bool smallParts;   // guns, tail wheel, pitot, rocker boxes, exhausts
    bool wheels;       // tyres (the hero's spats hide all but their bottoms)
    int pilot;         // 0 none, 1 simple, 2 full
};

constexpr Detail DETAILS[PLANE_LODS] = {
    {30, 44, 10, 13, 6, 7, 28, 8, 12, 10, 8, 8, 1, true, true, true, 2},
    {13, 14, 4, 5, 2, 3, 12, 4, 6, 4, 5, 4, 2, false, true, true, 1},
    {8, 7, 2, 3, 1, 2, 8, 0, 4, 3, 4, 3, 4, false, false, false, 0},
};

// --- Fuselage

// The top of the fuselage's cross-section at (x, z), before the cockpit tub.
static float FuselageTopY(const FuselageDesc& d, float x, float z)
{
    FuselageKey k = FuselageSection(d, z);
    float n = d.exponent;
    float q = Clamp(Abs(x) / k.halfWidth, 0.0f, 1.0f);
    float mid = (k.top + k.bottom) * 0.5f;
    float half = (k.top - k.bottom) * 0.5f;
    return mid + half * FastPow(Max(1.0f - FastPow(q, n), 1e-6f), 1.0f / n);
}

static void AddFuselage(MeshData& mesh, Airframe airframe, const Detail& dt)
{
    FuselageDesc d = FuselageOf(airframe);
    UvRect r = PlaneRect(AtlasOf(airframe).fuselage);
    float z0 = FuselageFront(d);
    float z1 = FuselageBack(d);
    AddSurface(
        mesh, dt.fuselageAround, dt.fuselageAlong,
        [&](float s, float t) {
            return FuselagePoint(d, Lerp(z0, z1, t), FuselageThetaOfV(s));
        },
        [&](float s, float t) {
            return MapUv(r, t, s);
        },
        [&](float, float) {
            return WHITE;
        },
        SurfaceOptions{true, true});
    // Close the tail end (a thin vertical slit behind the rudder post).
    FuselageKey k = FuselageSection(d, z1);
    AddMappedDisc(mesh, Vec3(0, (k.top + k.bottom) * 0.5f, z1), Vec3(0, 0, 1), Max(k.halfWidth, 0.02f), 6,
                  MaterialUv(PM_PAINT), WHITE);
}

// The padded leather rim around the cockpit opening.
static void AddCoaming(MeshData& mesh, Airframe airframe, const Detail& dt)
{
    FuselageDesc d = FuselageOf(airframe);
    const Cockpit& c = d.cockpit;
    AddSweep(
        mesh, dt.pilot >= 2 ? 20 : 10, dt.pilot >= 2 ? 4 : 3,
        [&](float t) {
            float a = t * 2.0f * PI;
            float x = c.halfWidth * 1.02f * FastSin(a);
            float z = c.z - c.halfLength * 1.02f * FastCos(a);
            return Vec3(x, FuselageTopY(d, x, z) + 0.008f, z);
        },
        [](float) {
            return 0.02f;
        },
        MaterialUv(PM_LEATHER), JACKET);
}

// --- Wings, tailplanes and fins

// One wing surface pair (top and bottom), right side only, in wing space.
static MeshData MakeWingHalf(const WingDesc& w, const AtlasRect& topRect, const AtlasRect& bottomRect, int chordCols,
                             int spanRows)
{
    MeshData m;
    for (int side = 0; side < 2; side++) {
        bool top = side == 0;
        UvRect r = PlaneRect(top ? topRect : bottomRect);
        AddSurface(
            m, chordCols, spanRows,
            [&](float s, float t) {
                return WingPoint(w, t, WingChordFrac(s), top);
            },
            [&](float s, float t) {
                return MapUv(r, WingSpanU(t), WingChordFrac(s));
            },
            [&](float, float) {
                return WHITE;
            },
            SurfaceOptions{!top, false});
    }
    return m;
}

// Both halves of a wing or tailplane.
static void AddWingPair(MeshData& mesh, const WingDesc& w, const AtlasRect& topRect, const AtlasRect& bottomRect,
                        int chordCols, int spanRows)
{
    MeshData half = MakeWingHalf(w, topRect, bottomRect, chordCols, spanRows);
    Append(mesh, half);
    Append(mesh, half, MatScale(Vec3(-1, 1, 1)));
}

// A fin: a wing standing up (span along +Y from root), both faces mapped to the fin rectangle (v from the tip down).
static void AddFin(MeshData& mesh, const WingDesc& w, const AtlasRect& rect, const Vec3& root, int chordCols,
                   int spanRows)
{
    MeshData fin;
    UvRect r = PlaneRect(rect);
    for (int side = 0; side < 2; side++) {
        bool top = side == 0;
        AddSurface(
            fin, chordCols, spanRows,
            [&](float s, float t) {
                return WingPoint(w, t, WingChordFrac(s), top);
            },
            [&](float s, float t) {
                return MapUv(r, WingChordFrac(s), 1.0f - WingSpanU(t));
            },
            [&](float, float) {
                return WHITE;
            },
            SurfaceOptions{!top, false});
    }
    Append(mesh, fin, Place(root, 0.0f, 0.0f, PI * 0.5f));
}

// --- Engine

// One cylinder at angle a around the crankcase: finned barrel, finned head, rocker boxes and pushrods.
static void AddCylinder(MeshData& mesh, Airframe airframe, float a, const Detail& dt)
{
    const EngineDesc& e = EngineOf(airframe);
    UvRect r = PlaneRect(AtlasOf(airframe).cylinder);
    UvRect barrelUv = {r.u0, r.v0, r.u1, (r.v0 + r.v1) * 0.5f};
    UvRect headUv = {r.u0, (r.v0 + r.v1) * 0.5f, r.u1, r.v1};
    Vec3 dir(FastSin(a), FastCos(a), 0.0f);
    Vec3 base = dir * e.cylinderBase + Vec3(0, 0, e.cylinderZ);
    Vec3 mid = dir * Lerp(e.cylinderBase, e.cylinderTop, 0.52f) + Vec3(0, 0, e.cylinderZ);
    Vec3 top = dir * e.cylinderTop + Vec3(0, 0, e.cylinderZ);
    if (dt.cylinderSides < 6) {
        AddMappedTube(mesh, base, top, e.barrelRadius, e.headRadius, dt.cylinderSides, r, WHITE, false);
        return;
    }
    AddMappedTube(mesh, base, mid, e.barrelRadius, e.barrelRadius, dt.cylinderSides, barrelUv, WHITE, false);
    AddMappedTube(mesh, mid, top, e.headRadius, e.headRadius * 0.9f, dt.cylinderSides, headUv, WHITE, true);
    if (!dt.smallParts)
        return;
    // Rocker boxes on the head's front and back, and the two pushrods running in to the crankcase.
    Vec3 side(FastCos(a), -FastSin(a), 0.0f);
    for (int k = -1; k <= 1; k += 2) {
        Vec3 c = top - dir * 0.045f + Vec3(0, 0, k * 0.07f);
        MeshData box;
        AddBox(box, Vec3(), Vec3(0.032f, 0.026f, 0.03f), MaterialUv(PM_DARK_METAL), WHITE);
        Append(mesh, box, Basis(side, dir, c));
    }
    if (!dt.wires)
        return;
    for (int k = -1; k <= 1; k += 2) {
        Vec3 from = dir * (e.cylinderBase + 0.02f) + side * (k * 0.03f) + Vec3(0, 0, e.cylinderZ - 0.09f);
        Vec3 to = top - dir * 0.06f + side * (k * 0.02f) + Vec3(0, 0, -0.07f);
        AddMappedTube(mesh, from, to, 0.008f, 0.008f, 4, MaterialUv(PM_STEEL), WHITE, false);
    }
}

// Cowling (or Townend ring), the cylinders, the crankcase nose and the baffle behind them.
static void AddEngine(MeshData& mesh, Airframe airframe, const Detail& dt)
{
    const EngineDesc& e = EngineOf(airframe);
    const PlaneAtlas& atlas = AtlasOf(airframe);
    bool pirate = IsPirate(airframe);
    std::vector<Vec2> profile;
    const Vec2* points = pirate ? PIRATE_COWL : HERO_COWL;
    int count = pirate ? static_cast<int>(sizeof(PIRATE_COWL) / sizeof(PIRATE_COWL[0]))
                       : static_cast<int>(sizeof(HERO_COWL) / sizeof(HERO_COWL[0]));
    for (int i = 0; i < count; i += dt.cowlStep)
        profile.push_back(points[i]);
    if (pirate)
        profile.push_back(points[0]);
    else if ((count - 1) % dt.cowlStep != 0)
        profile.push_back(points[count - 1]);
    AddLatheZ(mesh, profile, dt.cowlAround, PlaneRect(atlas.cowl), WHITE, true);
    // The baffle (hero) or firewall (pirate) closes the view into the fuselage.
    AddMappedDisc(mesh, Vec3(0, 0, e.baffleZ), Vec3(0, 0, -1), e.baffleRadius, Max(dt.cowlAround / 2, 8),
                  MaterialUv(pirate ? PM_RUST : PM_BLACK), WHITE);
    if (dt.cylinderSides == 0) {
        AddMappedDisc(mesh, Vec3(0, 0, e.cylinderZ), Vec3(0, 0, -1), e.cylinderTop, 10, MaterialUv(PM_DARK_METAL),
                      WHITE);
        return;
    }
    for (int i = 0; i < CYLINDERS; i++)
        AddCylinder(mesh, airframe, i * 2.0f * PI / CYLINDERS, dt);
    // Crankcase: a drum behind the cylinders and the reduction-gear nose in front, up to the hub.
    float z = e.cylinderZ;
    std::vector<Vec2> nose = {{0.0f, z + 0.16f},           {e.cylinderBase + 0.02f, z + 0.14f},
                              {e.cylinderBase + 0.03f, z - 0.06f}, {e.cylinderBase - 0.02f, z - 0.14f},
                              {0.20f, z - 0.22f},           {0.15f, e.hubZ + 0.12f},
                              {0.09f, e.hubZ + 0.03f},      {0.0f, e.hubZ + 0.02f}};
    AddLatheZ(mesh, nose, Max(dt.cowlAround / 2, 8), MaterialUv(PM_DARK_METAL), WHITE, true);
    if (pirate && dt.smallParts) {
        // The bare engine's mount: a ring of tubes from the firewall to the crankcase, and the accessory drum.
        AddMappedTube(mesh, Vec3(0, 0, e.baffleZ), Vec3(0, 0, z + 0.12f), 0.30f, 0.27f, 10, MaterialUv(PM_DARK_METAL),
                      WHITE, false);
        for (int i = 0; i < 6; i++) {
            float a = (i + 0.5f) * 2.0f * PI / 6.0f;
            Vec3 dir(FastSin(a), FastCos(a), 0.0f);
            AddMappedTube(mesh, dir * 0.55f + Vec3(0, 0, e.baffleZ - 0.01f), dir * 0.28f + Vec3(0, 0, z + 0.1f),
                          0.018f, 0.018f, 4, MaterialUv(PM_STEEL), WHITE, false);
        }
    }
}

// Exhausts: the hero's short stacks under the cowling's skirt, the pirates' long pipes along the flanks. Each is
// (inlet, outlet, radius at the outlet) before the pirate scale.
struct ExhaustPipe {
    Vec3 from;
    Vec3 to;
    float radius;
};

static const ExhaustPipe HERO_EXHAUSTS[4] = {
    {Vec3(-0.50f, -0.42f, -3.55f), Vec3(-0.64f, -0.50f, -3.05f), 0.055f},
    {Vec3(-0.36f, -0.58f, -3.55f), Vec3(-0.45f, -0.70f, -3.05f), 0.055f},
    {Vec3(0.50f, -0.42f, -3.55f), Vec3(0.64f, -0.50f, -3.05f), 0.055f},
    {Vec3(0.36f, -0.58f, -3.55f), Vec3(0.45f, -0.70f, -3.05f), 0.055f},
};

static const ExhaustPipe PIRATE_EXHAUSTS[4] = {
    {Vec3(-0.52f, -0.36f, -3.15f), Vec3(-0.71f, -0.40f, -1.70f), 0.062f},
    {Vec3(-0.40f, -0.52f, -3.15f), Vec3(-0.55f, -0.66f, -1.55f), 0.062f},
    {Vec3(0.52f, -0.36f, -3.15f), Vec3(0.71f, -0.40f, -1.70f), 0.062f},
    {Vec3(0.40f, -0.52f, -3.15f), Vec3(0.55f, -0.66f, -1.55f), 0.062f},
};

static const ExhaustPipe* ExhaustsOf(Airframe a)
{
    return IsPirate(a) ? PIRATE_EXHAUSTS : HERO_EXHAUSTS;
}

static void AddExhausts(MeshData& mesh, Airframe airframe, const Detail& dt)
{
    const ExhaustPipe* pipes = ExhaustsOf(airframe);
    for (int i = 0; i < 4; i++) {
        const ExhaustPipe& p = pipes[i];
        AddMappedTube(mesh, p.from, p.to, p.radius * 0.85f, p.radius, dt.tubeSides, MaterialUv(PM_EXHAUST), WHITE,
                      false, IsPirate(airframe) && dt.wires ? 3 : 1);
        // The sooty bore.
        Vec3 dir = Normalize(p.to - p.from);
        AddMappedDisc(mesh, p.to - dir * 0.01f, dir, p.radius * 0.8f, dt.tubeSides, MaterialUv(PM_BLACK), WHITE);
    }
}

// --- Pods, gear, struts and wires

// A teardrop pod (wheel spat, gun pod) centred at c, nose toward -Z.
static void AddPod(MeshData& mesh, Airframe airframe, const Vec3& c, float length, float halfWidth, float halfHeight,
                   int around, int along)
{
    UvRect r = PlaneRect(AtlasOf(airframe).pod);
    AddSurface(
        mesh, around, along,
        [&](float s, float t) {
            float p = FastPow(Max(t, 1e-4f), 0.8f);
            float prof = FastPow(Max(FastSin(PI * p), 0.0f), 0.55f);
            float a = (s - 0.5f) * 2.0f * PI;
            return c + Vec3(halfWidth * prof * FastSin(a), halfHeight * prof * FastCos(a), (t - 0.5f) * length);
        },
        [&](float s, float t) {
            return MapUv(r, s, t);
        },
        [&](float, float) {
            return WHITE;
        },
        SurfaceOptions{true, true});
}

// A wheel: tyre (a torus around X), and hub discs on both faces.
static void AddWheel(MeshData& mesh, const Vec3& c, float radius, float width, const Detail& dt, bool hubs)
{
    MeshData tyre;
    AddTorus(tyre, radius - width * 0.5f, width * 0.5f, Max(dt.podAround, 6), dt.tubeSides >= 8 ? 5 : 3,
             MaterialUv(PM_RUBBER), WHITE);
    Append(mesh, tyre, Place(c, PI * 0.5f));
    if (!hubs)
        return;
    for (int k = -1; k <= 1; k += 2) {
        Vec3 n(static_cast<float>(k), 0, 0);
        AddMappedDisc(mesh, c + n * (width * 0.3f), n, radius - width * 0.8f, Max(dt.podAround, 6),
                      MaterialUv(PM_DARK_METAL), WHITE);
    }
}

// The hero's gear: trousered legs into spats, the tyre showing under each; the tail wheel.
static void AddHeroGear(MeshData& mesh, const Detail& dt)
{
    const WingDesc& w = HERO_WING;
    UvRect strut = PlaneRect(HERO_ATLAS.strut);
    for (int side = -1; side <= 1; side += 2) {
        float x = side * 1.62f;
        Vec3 spat(x, -1.66f, -0.92f);
        AddPod(mesh, Airframe::HERO, spat, 1.25f, 0.14f, 0.27f, dt.podAround, dt.podAlong);
        if (dt.wheels)
            AddWheel(mesh, spat + Vec3(0, -0.04f, 0.05f), 0.33f, 0.12f, dt, false);
        AddStrut(mesh, spat + Vec3(0, 0.16f, 0.05f), Vec3(x * 0.99f, WingY(w, 1.6f), -0.82f), 0.36f, 0.09f,
                 Vec3(0, 0, 1), strut, WHITE, dt.strutSides);
    }
    if (!dt.smallParts)
        return;
    Vec3 fork(0.0f, -0.40f, 4.02f);
    AddMappedTube(mesh, Vec3(0, -0.02f, 3.86f), fork, 0.03f, 0.025f, dt.tubeSides, MaterialUv(PM_DARK_METAL), WHITE,
                  false);
    AddWheel(mesh, fork + Vec3(0, -0.02f, 0.02f), 0.11f, 0.06f, dt, true);
}

// The pirates' gear: V struts, an axle bar, spoked wheels with hub caps; a tail skid.
static void AddPirateGear(MeshData& mesh, const Detail& dt)
{
    UvRect strut = PlaneRect(PIRATE_ATLAS.strut);
    Vec3 axle[2];
    for (int k = 0; k < 2; k++) {
        float side = k == 0 ? -1.0f : 1.0f;
        axle[k] = Vec3(side * 0.95f, -1.62f, -1.35f);
        AddStrut(mesh, Vec3(side * 0.36f, -0.55f, -2.05f), axle[k], 0.12f, 0.05f, Vec3(0, 0, 1), strut, WHITE,
                 dt.strutSides);
        AddStrut(mesh, Vec3(side * 0.36f, -0.52f, -0.80f), axle[k], 0.12f, 0.05f, Vec3(0, 0, 1), strut, WHITE,
                 dt.strutSides);
        AddWheel(mesh, axle[k] + Vec3(side * 0.10f, 0, 0), 0.36f, 0.13f, dt, dt.smallParts);
    }
    if (!dt.smallParts)
        return;
    AddMappedTube(mesh, axle[0], axle[1], 0.035f, 0.035f, dt.tubeSides, MaterialUv(PM_RUST), WHITE, true);
    AddStrut(mesh, Vec3(0, -0.12f, 3.45f), Vec3(0, -0.42f, 3.85f), 0.07f, 0.04f, Vec3(0, 0, 1),
             MaterialUv(PM_RUST), WHITE, dt.strutSides);
}

// The hero's bracing: landing wires from the cowling's shoulders to the wing tops, flying wires from the spats to
// the wing undersides, and the tailplane's wires.
static void AddHeroWires(MeshData& mesh)
{
    const WingDesc& w = HERO_WING;
    UvRect wire = MaterialUv(PM_WIRE);
    constexpr float R = 0.009f;
    for (int side = -1; side <= 1; side += 2) {
        float x = 3.1f;
        Vec3 front = WingPointAt(w, x, 0.18f, true);
        Vec3 back = WingPointAt(w, x, 0.62f, true);
        Vec3 frontBelow = WingPointAt(w, x, 0.18f, false);
        Vec3 backBelow = WingPointAt(w, x, 0.62f, false);
        Vec3 s(static_cast<float>(side), 1, 1);
        AddWire(mesh, Mul(Vec3(0.30f, 0.62f, -2.35f), s), Mul(front, s), R, wire, WHITE);
        AddWire(mesh, Mul(Vec3(0.28f, 0.62f, -1.85f), s), Mul(back, s), R, wire, WHITE);
        AddWire(mesh, Mul(Vec3(1.60f, -1.40f, -1.22f), s), Mul(frontBelow, s), R, wire, WHITE);
        AddWire(mesh, Mul(Vec3(1.60f, -1.40f, -0.62f), s), Mul(backBelow, s), R, wire, WHITE);
        // Tailplane: up to the fin, down to the fuselage.
        Vec3 tail = WingPointAt(HERO_TAIL, 0.95f, 0.3f, true);
        Vec3 tailBelow = WingPointAt(HERO_TAIL, 0.95f, 0.3f, false);
        AddWire(mesh, Mul(tail, s), Vec3(0, 0.95f, 4.02f), R, wire, WHITE);
        AddWire(mesh, Mul(tailBelow, s), Mul(Vec3(0.10f, -0.10f, 3.55f), s), R, wire, WHITE);
    }
    // Radio mast on the headrest fairing, its wire to the fin's tip.
    AddMappedTube(mesh, Vec3(0, 0.74f, 1.30f), Vec3(0, 1.16f, 1.42f), 0.022f, 0.01f, 4, MaterialUv(PM_DARK_METAL),
                  WHITE, false);
    AddWire(mesh, Vec3(0, 1.15f, 1.42f), Vec3(0, 1.70f, 4.28f), 0.006f, wire, WHITE);
}

// The pirates' cabane and interplane struts (N struts at INTERPLANE_X) and their wires.
constexpr float INTERPLANE_X = 3.55f;

static void AddPirateRigging(MeshData& mesh, const Detail& dt)
{
    UvRect strut = PlaneRect(PIRATE_ATLAS.strut);
    UvRect wire = MaterialUv(PM_WIRE);
    constexpr float R = 0.009f;
    const WingDesc& lo = PIRATE_LOWER;
    const WingDesc& up = PIRATE_UPPER;
    for (int side = -1; side <= 1; side += 2) {
        Vec3 s(static_cast<float>(side), 1, 1);
        float x = INTERPLANE_X;
        Vec3 loFront = WingPointAt(lo, x, 0.2f, true);
        Vec3 loBack = WingPointAt(lo, x, 0.72f, true);
        Vec3 upFront = WingPointAt(up, x + 0.05f, 0.2f, false);
        Vec3 upBack = WingPointAt(up, x + 0.05f, 0.72f, false);
        AddStrut(mesh, Mul(loFront, s), Mul(upFront, s), 0.13f, 0.045f, Vec3(0, 0, 1), strut, WHITE, dt.strutSides);
        AddStrut(mesh, Mul(loBack, s), Mul(upBack, s), 0.13f, 0.045f, Vec3(0, 0, 1), strut, WHITE, dt.strutSides);
        if (dt.smallParts)
            AddStrut(mesh, Mul(loBack, s), Mul(upFront, s), 0.10f, 0.04f, Vec3(0, 0, 1), strut, WHITE,
                     dt.strutSides);
        if (!dt.smallParts)
            continue;
        // Cabane: two struts per side from the fuselage's shoulders up to the centre section.
        Vec3 cabFront = WingPointAt(up, 0.42f, 0.18f, false);
        Vec3 cabBack = WingPointAt(up, 0.42f, 0.70f, false);
        AddStrut(mesh, Mul(Vec3(0.30f, 0.56f, -1.70f), s), Mul(cabFront, s), 0.10f, 0.04f, Vec3(0, 0, 1), strut,
                 WHITE, dt.strutSides);
        AddStrut(mesh, Mul(Vec3(0.30f, 0.56f, -0.70f), s), Mul(cabBack, s), 0.10f, 0.04f, Vec3(0, 0, 1), strut,
                 WHITE, dt.strutSides);
        if (!dt.wires)
            continue;
        // Flying wires (lower root up to the strut tops) and landing wires (upper root down to the strut feet).
        Vec3 loRootFront = WingPointAt(lo, 0.62f, 0.2f, true);
        Vec3 loRootBack = WingPointAt(lo, 0.62f, 0.72f, true);
        Vec3 upRootFront = WingPointAt(up, 0.5f, 0.2f, false);
        Vec3 upRootBack = WingPointAt(up, 0.5f, 0.72f, false);
        AddWire(mesh, Mul(loRootFront, s), Mul(upFront, s), R, wire, WHITE);
        AddWire(mesh, Mul(loRootBack, s), Mul(upBack, s), R, wire, WHITE);
        AddWire(mesh, Mul(upRootFront, s), Mul(loFront, s), R, wire, WHITE);
        AddWire(mesh, Mul(upRootBack, s), Mul(loBack, s), R, wire, WHITE);
        // Tailplane wires up to the fin (or the ace's fins down to the fuselage).
        Vec3 tail = WingPointAt(PIRATE_TAIL, 1.0f, 0.3f, true);
        Vec3 tailBelow = WingPointAt(PIRATE_TAIL, 1.0f, 0.3f, false);
        AddWire(mesh, Mul(tail, s), Vec3(0, 0.95f, 3.55f), R, wire, WHITE);
        AddWire(mesh, Mul(tailBelow, s), Mul(Vec3(0.10f, -0.06f, 3.10f), s), R, wire, WHITE);
    }
}

// --- Guns

// Hero: a barrel and blast tube out of each wing's leading edge, two cowl guns in troughs on the cowling's shoulders.
constexpr float HERO_GUN_X = 2.30f;
constexpr float HERO_GUN_REACH = 0.42f;

static Vec3 HeroWingGunPort(float side)
{
    const WingDesc& w = HERO_WING;
    float x = HERO_GUN_X;
    return Vec3(side * x, WingY(w, x) + 0.01f, WingLeadZ(w, x) + 0.04f);
}

static void AddHeroGuns(MeshData& mesh, const Detail& dt)
{
    UvRect metal = MaterialUv(PM_DARK_METAL);
    for (int side = -1; side <= 1; side += 2) {
        Vec3 port = HeroWingGunPort(static_cast<float>(side));
        AddMappedTube(mesh, port + Vec3(0, 0, 0.1f), port + Vec3(0, 0, -0.12f), 0.038f, 0.034f, dt.tubeSides, metal,
                      WHITE, false);
        AddMappedTube(mesh, port, port + Vec3(0, 0, -HERO_GUN_REACH), 0.017f, 0.015f, dt.tubeSides, metal, WHITE,
                      true);
        Vec3 cowlGun(side * 0.20f, 0.66f, -2.70f);
        AddMappedTube(mesh, cowlGun, cowlGun + Vec3(0, 0.03f, -0.75f), 0.017f, 0.015f, dt.tubeSides, metal, WHITE,
                      true);
    }
}

// Pirates: two heavy cowl guns with cooling jackets and receivers in front of the windscreen; gun pods under the
// lower wing (their muzzles are GunMuzzle, where the old wing guns were).
constexpr Vec3 PIRATE_COWL_GUN = Vec3(0.19f, 0.745f, -2.95f);
constexpr float PIRATE_POD_X = 2.6f;

// Centre of the right gun pod under the lower wing; its barrel's muzzle is the pirates' GunMuzzle.
static Vec3 PiratePod()
{
    float x = PIRATE_POD_X;
    return Vec3(x, WingY(PIRATE_LOWER, x) - 0.20f, WingLeadZ(PIRATE_LOWER, x) + 0.42f);
}

constexpr float PIRATE_POD_BARREL = 0.95f;

static void AddPirateGuns(MeshData& mesh, const Detail& dt)
{
    UvRect metal = MaterialUv(PM_DARK_METAL);
    for (int side = -1; side <= 1; side += 2) {
        Vec3 m = Mul(PIRATE_COWL_GUN, Vec3(static_cast<float>(side), 1, 1));
        Vec3 breech = m + Vec3(0, -0.06f, 1.75f);
        AddMappedTube(mesh, breech, m + Vec3(0, 0, 0.25f), 0.045f, 0.045f, dt.tubeSides, metal, WHITE, true);
        AddMappedTube(mesh, m + Vec3(0, 0, 0.26f), m, 0.018f, 0.016f, dt.tubeSides, metal, WHITE, true);
        AddBox(mesh, breech + Vec3(0, -0.02f, 0.18f), Vec3(0.06f, 0.07f, 0.2f), metal, WHITE);
        // Gun pod under the lower wing, its barrel sticking out of the nose.
        Vec3 pod = Mul(PiratePod(), Vec3(static_cast<float>(side), 1, 1));
        AddPod(mesh, Airframe::PIRATE, pod, 1.2f, 0.11f, 0.12f, Max(dt.podAround * 2 / 3, 4),
               Max(dt.podAlong * 2 / 3, 3));
        AddStrut(mesh, pod + Vec3(0, 0.05f, 0.0f), pod + Vec3(0, 0.22f, 0.0f), 0.5f, 0.05f, Vec3(0, 0, 1),
                 PlaneRect(PIRATE_ATLAS.strut), WHITE, dt.strutSides);
        AddMappedTube(mesh, pod + Vec3(0, 0, -0.5f), pod + Vec3(0, 0, -PIRATE_POD_BARREL), 0.02f, 0.018f,
                      dt.tubeSides, metal, WHITE, true);
    }
}

// --- Cockpit fittings

// The windscreen's panes as quads (corners counter-clockwise from the front: bottom-left, bottom-right, top-right,
// top-left) with their part of the glass rectangle (u0, u1).
struct Pane {
    Vec3 corner[4];
    float u0;
    float u1;
};

static int WindscreenPanes(Airframe airframe, Pane* panes)
{
    WindscreenDesc w = WindscreenOf(airframe);
    float topY = w.baseY + w.height;
    if (!w.threePanes) {
        // One pane curved around the front in four flat strips.
        for (int i = 0; i < 4; i++) {
            float a0 = (i / 4.0f - 0.5f) * 1.5f;
            float a1 = ((i + 1) / 4.0f - 0.5f) * 1.5f;
            Pane& p = panes[i];
            p.corner[0] = Vec3(w.halfWidth * FastSin(a0), w.baseY, w.z + 0.12f * (1.0f - FastCos(a0)));
            p.corner[1] = Vec3(w.halfWidth * FastSin(a1), w.baseY, w.z + 0.12f * (1.0f - FastCos(a1)));
            p.corner[2] = p.corner[1] + Vec3(0, w.height, w.rake);
            p.corner[3] = p.corner[0] + Vec3(0, w.height, w.rake);
            p.u0 = i / 4.0f;
            p.u1 = (i + 1) / 4.0f;
        }
        return 4;
    }
    float front = w.halfWidth * 0.6f;
    Vec3 bl(-front, w.baseY, w.z);
    Vec3 br(front, w.baseY, w.z);
    Vec3 tr(front * 0.9f, topY, w.z + w.rake);
    Vec3 tl(-front * 0.9f, topY, w.z + w.rake);
    panes[0] = Pane{{bl, br, tr, tl}, 0.3f, 0.7f};
    Vec3 backBase(w.halfWidth, w.baseY - 0.01f, w.z + 0.30f);
    Vec3 backTop(w.halfWidth * 0.85f, topY - 0.02f, w.z + 0.30f + w.rake * 0.6f);
    panes[1] = Pane{{br, backBase, backTop, tr}, 0.7f, 1.0f};
    panes[2] = Pane{{Mul(backBase, Vec3(-1, 1, 1)), bl, tl, Mul(backTop, Vec3(-1, 1, 1))}, 0.0f, 0.3f};
    return 3;
}

static void AddWindscreenFrame(MeshData& mesh, Airframe airframe, const Detail& dt)
{
    Pane panes[4];
    int count = WindscreenPanes(airframe, panes);
    UvRect metal = MaterialUv(PM_DARK_METAL);
    float r = 0.012f;
    for (int i = 0; i < count; i++) {
        const Pane& p = panes[i];
        AddMappedTube(mesh, p.corner[3], p.corner[2], r, r, 4, metal, WHITE, false);
        if (i == 0 || count == 3)
            AddMappedTube(mesh, p.corner[0], p.corner[3], r, r, 4, metal, WHITE, false);
        if (i == count - 1 || count == 3)
            AddMappedTube(mesh, p.corner[1], p.corner[2], r, r, 4, metal, WHITE, false);
    }
    if (airframe != Airframe::HERO || !dt.smallParts)
        return;
    // The telescopic gun sight through the front pane, and the instrument panel under the coaming.
    WindscreenDesc w = WindscreenOf(airframe);
    AddMappedTube(mesh, Vec3(0, w.baseY + 0.16f, w.z - 0.35f), Vec3(0, w.baseY + 0.13f, w.z + 0.45f), 0.022f,
                  0.025f, dt.tubeSides, metal, WHITE, true);
    AddBox(mesh, Vec3(0, 0.50f, -0.16f), Vec3(0.26f, 0.10f, 0.02f), MaterialUv(PM_COCKPIT), WHITE);
}

// The hero's headrest fairing behind the cockpit, in the livery's paint.
static void AddHeadrest(MeshData& mesh, const Detail& dt)
{
    FuselageDesc d = FuselageOf(Airframe::HERO);
    float zStart = d.cockpit.z + d.cockpit.halfLength - 0.05f;
    float zEnd = 3.1f;
    AddSurface(
        mesh, Max(dt.podAround / 2, 4), dt.podAlong,
        [&](float s, float t) {
            float z = Lerp(zStart, zEnd, t);
            float k = FastPow(Max(FastSin(PI * (0.5f + 0.5f * t)), 0.0f), 0.7f);
            float front = SmoothStep(0.0f, 0.08f, t);
            float a = (s - 0.5f) * PI;
            float base = FuselageTopY(d, 0.0f, z) - 0.06f;
            return Vec3(0.16f * k * front * FastSin(a), base + (0.24f * k * front + 0.02f) * FastCos(a), z);
        },
        [&](float s, float t) {
            return MapUv(MaterialUv(PM_PAINT), s, t);
        },
        [&](float, float) {
            return WHITE;
        },
        SurfaceOptions{true, false});
}

// --- Pilots

static void AddGoggles(MeshData& mesh, const Vec3& h, float up, float spread, float forward, int sides)
{
    for (int k = -1; k <= 1; k += 2) {
        Vec3 c = h + Vec3(k * spread, up, -forward);
        Vec3 dir = Normalize(Vec3(k * 0.25f, 0.1f + up * 2.0f, -1.0f));
        AddMappedTube(mesh, c - dir * 0.012f, c + dir * 0.022f, 0.030f, 0.028f, sides, MaterialUv(PM_BRASS), WHITE,
                      false);
        AddMappedDisc(mesh, c + dir * 0.018f, dir, 0.026f, sides, MaterialUv(PM_LENS), WHITE);
    }
}

// The leather helmet: cap, ear flaps, chin strap, the goggles' strap.
static void AddHelmet(MeshData& mesh, const Vec3& h, float size, int slices, bool full)
{
    UvRect leather = MaterialUv(PM_LEATHER);
    AddOrientedEllipsoid(mesh, h + Vec3(0, 0.02f, 0.018f) * size, Vec3(0.1f, 0.09f, 0.118f) * size, slices,
                         slices / 2 + 1, leather, HELMET);
    if (!full)
        return;
    // The flap over the nape and the ear flaps.
    AddOrientedEllipsoid(mesh, h + Vec3(0, -0.05f, 0.07f) * size, Vec3(0.088f, 0.07f, 0.06f) * size, 8, 4, leather,
                         HELMET);
    for (int k = -1; k <= 1; k += 2)
        AddOrientedEllipsoid(mesh, h + Vec3(k * 0.094f, -0.04f, 0.015f) * size, Vec3(0.022f, 0.058f, 0.048f) * size,
                             6, 4, leather, HELMET);
    // The goggles' strap round the back of the head at eye level.
    AddSweep(
        mesh, 8, 3,
        [&](float t) {
            float a = (0.22f + 0.56f * t) * 2.0f * PI;
            return h + Vec3(0.104f * FastSin(a), -0.004f, -0.118f * FastCos(a)) * size;
        },
        [](float) {
            return 0.006f;
        },
        leather, 0xFF5A4A3Au);
}

// Shoulders and chest in a leather jacket with a sheepskin collar, sitting low in the cockpit, and the neck.
static void AddTorso(MeshData& mesh, const Vec3& h, float width, int slices, uint32_t neckColor, bool full)
{
    UvRect leather = MaterialUv(PM_LEATHER);
    AddOrientedEllipsoid(mesh, h + Vec3(0, -0.48f, 0.1f), Vec3(width, 0.22f, 0.15f), slices, slices / 2 + 1, leather,
                         JACKET);
    if (!full)
        return;
    for (int k = -1; k <= 1; k += 2)
        AddOrientedEllipsoid(mesh, h + Vec3(k * width * 0.7f, -0.31f, 0.1f), Vec3(0.1f, 0.055f, 0.095f),
                             slices / 2 + 2, 4, leather, JACKET);
    AddMappedTube(mesh, h + Vec3(0, -0.27f, 0.05f), h + Vec3(0, -0.05f, 0.02f), 0.058f, 0.052f, slices / 2 + 2,
                  MaterialUv(PM_FUR), neckColor, false);
    // The jacket's sheepskin collar, turned up under the jaw.
    AddOrientedEllipsoid(mesh, h + Vec3(0, -0.225f, 0.075f), Vec3(width * 0.62f, 0.045f, 0.11f), slices, 4,
                         MaterialUv(PM_FUR), SHEEPSKIN);
}

// The hero: a grim baboon with a long dark muzzle angled down and a grey mane, goggles down, crimson scarf at the
// throat.
static void AddBaboon(MeshData& mesh, const Vec3& h, int level)
{
    UvRect fur = MaterialUv(PM_FUR);
    UvRect skin = MaterialUv(PM_SKIN);
    int n = level >= 2 ? 10 : 6;
    AddTorso(mesh, h, 0.2f, n, BABOON_MANE, level >= 2);
    if (level >= 2)
        AddOrientedEllipsoid(mesh, h + Vec3(0, -0.045f, 0.035f), Vec3(0.108f, 0.08f, 0.095f), n, n / 2 + 1, fur,
                             BABOON_MANE);
    AddOrientedEllipsoid(mesh, h, Vec3(0.085f, 0.09f, 0.1f), n, n / 2 + 1, fur, BABOON_FUR);
    AddOrientedEllipsoid(mesh, h + Vec3(0, -0.075f, -0.13f), Vec3(0.044f, 0.05f, 0.098f), n, n / 2, skin,
                         BABOON_MUZZLE, 0.0f, -0.45f);
    AddHelmet(mesh, h, 0.95f, n, level >= 2);
    if (level < 2)
        return;
    AddOrientedEllipsoid(mesh, h + Vec3(0, 0.0f, -0.08f), Vec3(0.076f, 0.022f, 0.034f), 8, 4, fur, BABOON_FUR);
    AddOrientedEllipsoid(mesh, h + Vec3(0, -0.125f, -0.1f), Vec3(0.038f, 0.024f, 0.062f), 8, 4, fur, BABOON_FUR, 0.0f,
                         -0.35f);
    AddOrientedEllipsoid(mesh, h + Vec3(0, -0.113f, -0.212f), Vec3(0.03f, 0.025f, 0.016f), 6, 4, skin, 0xFF3A302Eu,
                         0.0f, -0.45f);
    AddGoggles(mesh, h, -0.004f, 0.037f, 0.086f, 8);
    MeshData scarf;
    AddTorus(scarf, 0.058f, 0.024f, 10, 4, MaterialUv(PM_CLOTH), SCARF_CRIMSON);
    Append(mesh, scarf, Place(h + Vec3(0, -0.15f, 0.03f), 0.0f, PI * 0.5f, 0.0f, Vec3(1.1f, 1.0f, 1.0f)));
}

// A pirate gorilla: a broad black head under the helmet, heavy brow, deep-set eyes, flat broad face, goggles pushed
// up, a kerchief at the throat.
static void AddGorilla(MeshData& mesh, const Vec3& h, uint32_t kerchief, int level)
{
    UvRect fur = MaterialUv(PM_FUR);
    UvRect skin = MaterialUv(PM_SKIN);
    int n = level >= 2 ? 10 : 6;
    AddTorso(mesh, h, 0.26f, n, GORILLA_FUR, level >= 2);
    AddOrientedEllipsoid(mesh, h + Vec3(0, -0.01f, 0.0f), Vec3(0.105f, 0.108f, 0.112f), n, n / 2 + 1, fur,
                         GORILLA_FUR);
    AddOrientedEllipsoid(mesh, h + Vec3(0, -0.07f, -0.08f), Vec3(0.078f, 0.064f, 0.058f), n, n / 2, skin,
                         GORILLA_FACE);
    AddHelmet(mesh, h + Vec3(0, 0.015f, 0.01f), 1.05f, n, level >= 2);
    if (level < 2)
        return;
    AddOrientedEllipsoid(mesh, h + Vec3(0, -0.004f, -0.095f), Vec3(0.094f, 0.028f, 0.042f), 8, 4, fur, GORILLA_FUR);
    for (int k = -1; k <= 1; k += 2) {
        AddOrientedEllipsoid(mesh, h + Vec3(k * 0.034f, -0.03f, -0.122f), Vec3(0.015f, 0.009f, 0.008f), 6, 3,
                             MaterialUv(PM_LENS), 0xFF2A2020u);
        AddOrientedEllipsoid(mesh, h + Vec3(k * 0.016f, -0.088f, -0.136f), Vec3(0.015f, 0.011f, 0.01f), 6, 3, skin,
                             0xFF1E1A1Au);
    }
    AddOrientedEllipsoid(mesh, h + Vec3(0, -0.125f, -0.066f), Vec3(0.066f, 0.033f, 0.056f), 8, 4, skin, GORILLA_FACE);
    AddGoggles(mesh, h, 0.082f, 0.04f, 0.08f, 8);
    MeshData cloth;
    AddTorus(cloth, 0.07f, 0.028f, 10, 4, MaterialUv(PM_CLOTH), kerchief);
    Append(mesh, cloth, Place(h + Vec3(0, -0.16f, 0.025f), 0.0f, PI * 0.5f, 0.0f, Vec3(1.15f, 1.0f, 1.0f)));
}

static uint32_t KerchiefOf(Livery livery)
{
    return livery == Livery::PIRATE_PURPLE ? 0xFF5A2430u : 0xFF6E7046u;
}

// --- Assembling

static void AddHero(MeshData& mesh, const Detail& dt)
{
    const PlaneAtlas& atlas = HERO_ATLAS;
    AddFuselage(mesh, Airframe::HERO, dt);
    AddWingPair(mesh, HERO_WING, atlas.wingTop, atlas.wingBottom, dt.wingChord, dt.wingSpan);
    AddWingPair(mesh, HERO_TAIL, atlas.tailTop, atlas.tailBottom, dt.tailChord, dt.tailSpan);
    AddFin(mesh, HERO_FIN, atlas.fin, Vec3(0, 0.34f, 0), dt.tailChord, dt.tailSpan);
    AddEngine(mesh, Airframe::HERO, dt);
    AddHeroGear(mesh, dt);
    if (dt.pilot > 0) {
        AddHeadrest(mesh, dt);
        AddCoaming(mesh, Airframe::HERO, dt);
        AddWindscreenFrame(mesh, Airframe::HERO, dt);
        AddBaboon(mesh, PilotHead(Airframe::HERO) * HEAD_SCALE, dt.pilot);
    }
    if (dt.smallParts) {
        AddExhausts(mesh, Airframe::HERO, dt);
        AddHeroGuns(mesh, dt);
    }
    if (dt.wires) {
        AddHeroWires(mesh);
        // Pitot tube under the left wing.
        Vec3 p = WingPointAt(HERO_WING, 4.3f, 0.1f, false);
        AddMappedTube(mesh, Vec3(-p.x, p.y - 0.05f, p.z + 0.1f), Vec3(-p.x, p.y - 0.05f, p.z - 0.45f), 0.014f,
                      0.011f, 4, MaterialUv(PM_STEEL), WHITE, true);
    }
}

static void AddPirate(MeshData& mesh, Livery livery, const Detail& detail)
{
    // The biplane has twice the wing area: a little coarser fuselage and chords keep it in the same budget.
    Detail dt = detail;
    dt.fuselageAround = Max(dt.fuselageAround - 4, 8);
    dt.wingChord = Max(dt.wingChord - 2, 2);
    dt.fuselageAlong = Max(dt.fuselageAlong - 4, 7);
    Airframe airframe = AirframeOf(livery);
    const PlaneAtlas& atlas = PIRATE_ATLAS;
    AddFuselage(mesh, airframe, dt);
    AddWingPair(mesh, PIRATE_LOWER, atlas.wingTop, atlas.wingBottom, dt.wingChord, dt.wingSpan);
    AddWingPair(mesh, PIRATE_UPPER, atlas.upperTop, atlas.upperBottom, dt.wingChord, dt.wingSpan);
    AddWingPair(mesh, PIRATE_TAIL, atlas.tailTop, atlas.tailBottom, dt.tailChord, dt.tailSpan);
    if (airframe == Airframe::PIRATE_ACE) {
        float y = WingY(PIRATE_TAIL, ACE_FIN_X) - ACE_FIN_BELOW;
        AddFin(mesh, ACE_FIN, atlas.fin, Vec3(ACE_FIN_X, y, 0), dt.tailChord, dt.tailSpan);
        AddFin(mesh, ACE_FIN, atlas.fin, Vec3(-ACE_FIN_X, y, 0), dt.tailChord, dt.tailSpan);
    } else {
        AddFin(mesh, PIRATE_FIN, atlas.fin, Vec3(0, 0.32f, 0), dt.tailChord, dt.tailSpan);
    }
    AddEngine(mesh, airframe, dt);
    AddPirateGear(mesh, dt);
    AddPirateRigging(mesh, dt);
    if (dt.pilot > 0) {
        AddCoaming(mesh, airframe, dt);
        AddWindscreenFrame(mesh, airframe, dt);
        AddGorilla(mesh, PilotHead(airframe) * HEAD_SCALE, KerchiefOf(livery), dt.pilot);
    }
    if (dt.smallParts) {
        AddExhausts(mesh, airframe, dt);
        AddPirateGuns(mesh, dt);
    }
    TransformMesh(mesh, MatScale(Vec3(PIRATE_SCALE, PIRATE_SCALE, PIRATE_SCALE)));
}

MeshData MakePlane(Livery livery, int lod)
{
    const Detail& dt = DETAILS[lod < 0 ? 0 : (lod >= PLANE_LODS ? PLANE_LODS - 1 : lod)];
    MeshData mesh;
    if (livery == Livery::PLAYER_RED)
        AddHero(mesh, dt);
    else
        AddPirate(mesh, livery, dt);
    return mesh;
}

MeshData MakePlane(Livery livery)
{
    return MakePlane(livery, 0);
}

// --- Windscreen glass

MeshData MakeCanopyGlass(Livery livery)
{
    Airframe airframe = AirframeOf(livery);
    MeshData mesh;
    UvRect r = PlaneRect(AtlasOf(airframe).glass);
    Pane panes[4];
    int count = WindscreenPanes(airframe, panes);
    for (int i = 0; i < count; i++) {
        const Pane& p = panes[i];
        UvRect sub = {Lerp(r.u0, r.u1, p.u0), r.v0, Lerp(r.u0, r.u1, p.u1), r.v1};
        AddCard(mesh, p.corner[0], p.corner[1], p.corner[2], p.corner[3], sub, WHITE, true);
    }
    if (IsPirate(airframe))
        TransformMesh(mesh, MatScale(Vec3(PIRATE_SCALE, PIRATE_SCALE, PIRATE_SCALE)));
    return mesh;
}

// --- Propellers

Vec3 PropellerHub()
{
    return Vec3(0.0f, 0.0f, HERO_ENGINE.hubZ);
}

Vec3 PropellerHub(Livery livery)
{
    if (livery == Livery::PLAYER_RED)
        return PropellerHub();
    return Vec3(0.0f, 0.0f, PIRATE_ENGINE.hubZ) * PIRATE_SCALE;
}

static float PropellerRadius(Livery livery)
{
    return livery == Livery::PLAYER_RED ? 1.4f : 1.6f;
}

// One blade along +Y from the hub: round shank, widening to a broad blade with a rounded tip, twisted from steep at
// the root to flat at the tip, a thin cambered section.
static void AddBlade(MeshData& mesh, const UvRect& uv, float radius, float rootRadius, float width, float angle,
                     int spanRows)
{
    MeshData blade;
    AddSurface(
        blade, 10, spanRows,
        [&](float s, float t) {
            float r = Lerp(rootRadius, radius, t);
            float shank = SmoothStep(0.0f, 0.22f, t);
            float chord = Lerp(0.07f, width * (0.82f + 0.18f * FastSin(Clamp(t * 1.6f, 0.0f, 1.0f) * PI * 0.5f)),
                               shank);
            if (t > 0.82f)
                chord *= Sqrt(Max(1.0f - (t - 0.82f) * (t - 0.82f) / (0.18f * 0.18f), 0.02f));
            float thickness = Lerp(0.95f, 0.09f, shank) * chord * 0.5f;
            float twist = Lerp(62.0f, 16.0f, t) * DEG;
            float a = s * 2.0f * PI;
            float cx = 0.5f * chord * FastCos(a);
            float cz = thickness * FastSin(a) + (FastSin(a) > 0.0f ? 0.0f : 0.3f * thickness * FastSin(a));
            return Vec3(cx * FastCos(twist) - cz * FastSin(twist), r, cx * FastSin(twist) + cz * FastCos(twist));
        },
        [&](float s, float t) {
            return MapUv(uv, t, s);
        },
        [](float, float) {
            return WHITE;
        },
        SurfaceOptions{true, true});
    Append(mesh, blade, Place(Vec3(), 0.0f, 0.0f, angle));
}

static MeshData BuildPropeller(Livery livery)
{
    Airframe airframe = AirframeOf(livery);
    const PlaneAtlas& atlas = AtlasOf(airframe);
    MeshData mesh;
    bool hero = livery == Livery::PLAYER_RED;
    float radius = PropellerRadius(livery);
    int blades = hero ? 3 : 2;
    for (int i = 0; i < blades; i++)
        AddBlade(mesh, PlaneRect(atlas.blade), radius, 0.12f, hero ? 0.27f : 0.25f, i * 2.0f * PI / blades, 12);
    // Spinner: an ogive from the tip back to its base plate.
    float length = hero ? 0.44f : 0.28f;
    float base = hero ? 0.27f : 0.17f;
    std::vector<Vec2> profile;
    for (int i = 0; i <= 8; i++) {
        float k = static_cast<float>(i) / 8.0f;
        profile.push_back(Vec2{base * Sqrt(FastSin(k * PI * 0.5f)), -length * (1.0f - k)});
    }
    profile.push_back(Vec2{base, 0.06f});
    profile.push_back(Vec2{base * 0.6f, 0.07f});
    AddLatheZ(mesh, profile, 18, PlaneRect(atlas.spinner), WHITE, false);
    if (!hero)
        TransformMesh(mesh, MatScale(Vec3(PIRATE_SCALE, PIRATE_SCALE, PIRATE_SCALE)));
    return mesh;
}

MeshData MakePropeller()
{
    return BuildPropeller(Livery::PLAYER_RED);
}

MeshData MakePropeller(Livery livery)
{
    return BuildPropeller(livery);
}

MeshData MakePropellerDisc(Livery livery)
{
    MeshData mesh;
    float radius = PropellerRadius(livery) * (livery == Livery::PLAYER_RED ? 1.02f : 1.02f * PIRATE_SCALE);
    constexpr int SEGMENTS = 32;
    for (int face = 0; face < 2; face++) {
        Vec3 n(0, 0, face == 0 ? -1.0f : 1.0f);
        int base = static_cast<int>(mesh.vertices.size());
        for (int i = 0; i <= SEGMENTS; i++) {
            float a = i * 2.0f * PI / SEGMENTS;
            for (int ring = 0; ring < 2; ring++) {
                float r = ring == 0 ? 0.15f : radius;
                float x = r * FastCos(a);
                float y = r * FastSin(a);
                AddVertex(mesh, Vec3(x, y, 0.0f), n, 0.5f + 0.5f * x / radius, 0.5f - 0.5f * y / radius, WHITE);
            }
        }
        for (int i = 0; i < SEGMENTS; i++) {
            int a = base + i * 2;
            if (face == 0)
                AddQuad(mesh, a, a + 1, a + 3, a + 2);
            else
                AddQuad(mesh, a, a + 2, a + 3, a + 1);
        }
    }
    return mesh;
}

MeshData MakePropellerDisc()
{
    return MakePropellerDisc(Livery::PLAYER_RED);
}

// --- Guns and exhausts

Vec3 GunMuzzle(Livery livery, int index)
{
    float side = index == 0 ? -1.0f : 1.0f;
    if (livery == Livery::PLAYER_RED)
        return HeroWingGunPort(side) + Vec3(0, 0, -HERO_GUN_REACH);
    return Mul(PiratePod() + Vec3(0, 0, -PIRATE_POD_BARREL), Vec3(side, 1, 1)) * PIRATE_SCALE;
}

Vec3 GunMuzzle(int index)
{
    return GunMuzzle(Livery::PLAYER_RED, index);
}

int ExhaustCount(Livery livery)
{
    return 4;
}

Vec3 ExhaustPoint(Livery livery, int index)
{
    Airframe airframe = AirframeOf(livery);
    const ExhaustPipe& p = ExhaustsOf(airframe)[index < 0 ? 0 : index % 4];
    return p.to * AirframeScale(airframe);
}

Vec3 ExhaustDirection(Livery livery)
{
    return livery == Livery::PLAYER_RED ? Normalize(Vec3(0.0f, -0.2f, 1.0f)) : Normalize(Vec3(0.0f, -0.05f, 1.0f));
}

// --- Scarf

int ScarfSegmentCount()
{
    return SCARF_SEGMENTS;
}

float ScarfSegmentLength()
{
    return SCARF_SEGMENT_LENGTH;
}

Vec3 ScarfAnchor()
{
    Vec3 h = PilotHead(Airframe::HERO);
    return h + Vec3(0.0f, -0.14f, 0.09f) * HEAD_SCALE;
}

MeshData MakeScarfSegment(int index)
{
    MeshData mesh;
    UvRect r = PlaneRect(HERO_ATLAS.scarf);
    float v0 = static_cast<float>(index) / SCARF_SEGMENTS;
    float v1 = static_cast<float>(index + 1) / SCARF_SEGMENTS;
    float taper = 1.0f - 0.07f * index;
    for (int face = 0; face < 2; face++) {
        AddSurface(
            mesh, 3, 2,
            [&](float s, float t) {
                float w = SCARF_WIDTH * Lerp(taper, taper - 0.07f, t);
                float x = (s - 0.5f) * w;
                float curl = 0.02f * (1.0f - 4.0f * (s - 0.5f) * (s - 0.5f));
                return Vec3(x, curl, t * SCARF_SEGMENT_LENGTH);
            },
            [&](float s, float t) {
                return MapUv(r, s, Lerp(v0, v1, t));
            },
            [](float, float) {
                return WHITE;
            },
            SurfaceOptions{face == 1, false});
    }
    return mesh;
}

MeshData MakeScarf()
{
    MeshData mesh;
    Vec3 p = ScarfAnchor();
    Quat q = QuatAxisAngle(Vec3(1, 0, 0), 0.12f);
    for (int i = 0; i < SCARF_SEGMENTS; i++) {
        MeshData seg = MakeScarfSegment(i);
        Append(mesh, seg, MatRotate(q) * MatTranslate(p));
        p = p + Rotate(q, Vec3(0, 0, SCARF_SEGMENT_LENGTH));
        q = q * QuatAxisAngle(Vec3(1, 0, 0), 0.05f) * QuatAxisAngle(Vec3(0, 1, 0), i % 2 == 0 ? 0.18f : -0.22f) *
            QuatAxisAngle(Vec3(0, 0, 1), 0.25f);
    }
    return mesh;
}

} // namespace content
