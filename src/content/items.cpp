// Small meshes: the bullet (MakeBanana: the "banana" guns' round), the rocket (MakeBananaRocket), the supply crate
// and its parachute, the stunt ring and the sky dome. All but the sky dome use the props texture (props_layout.h):
// its swatches tinted by vertex colours, and its planks. docs/design.md §7.
#include "content/content.h"
#include "content/mesh_builder.h"
#include "content/props_layout.h"

#include <math.h>

namespace content {

constexpr uint32_t WHITE = 0xFFFFFFFFu;
constexpr uint32_t COPPER = 0xFFA0603Au;
constexpr uint32_t TRACER = 0xFFFF9A40u;
constexpr uint32_t ROCKET_BODY = 0xFF4A4C40u;
constexpr uint32_t WARHEAD = 0xFF5A201Cu;
constexpr uint32_t BONE = 0xFFB4A88Cu;
constexpr uint32_t SOOT = 0xFF1A1816u;
constexpr uint32_t IRON = 0xFF4A4642u;
constexpr uint32_t CRATE_PAINT = 0xFF9A9A80u;
constexpr uint32_t CANOPY_BONE = 0xFFD8CCB0u;
constexpr uint32_t CANOPY_OXBLOOD = 0xFF8A2E26u;
constexpr uint32_t SHROUD = 0xFFB8AC90u;

// --- Bullet and rocket

// A body of revolution along Z (nose at -Z): profile holds (radius, z) from the nose back; flat colours.
static void AddRound(MeshData& mesh, const std::vector<Vec2>& profile, int sides, const UvRect& uv, uint32_t color)
{
    int last = static_cast<int>(profile.size()) - 1;
    AddSurface(
        mesh, sides, last,
        [&](float s, float t) {
            float f = Clamp(t, 0.0f, 1.0f) * last;
            int i = static_cast<int>(f);
            if (i >= last)
                i = last - 1;
            float k = f - i;
            float r = Lerp(profile[i].x, profile[i + 1].x, k);
            float z = Lerp(profile[i].y, profile[i + 1].y, k);
            float a = s * 2.0f * PI;
            return Vec3(r * FastSin(a), r * FastCos(a), z);
        },
        [&](float s, float t) {
            return MapUv(uv, s, t);
        },
        [&](float, float) {
            return color;
        },
        SurfaceOptions{true, true});
}

MeshData MakeBanana()
{
    // A copper-jacketed pointed slug with a boat tail, 0.55 m (enlarged to read in flight), its tracer burning in
    // the base.
    MeshData mesh;
    UvRect white = PropSwatchUv(PS_WHITE);
    std::vector<Vec2> slug;
    for (int i = 0; i <= 6; i++) {
        float k = static_cast<float>(i) / 6.0f;
        slug.push_back(Vec2{0.055f * (1.0f - (1.0f - k) * (1.0f - k)), -0.28f + 0.22f * k});
    }
    slug.push_back(Vec2{0.055f, 0.14f});
    slug.push_back(Vec2{0.042f, 0.25f});
    AddRound(mesh, slug, 10, white, COPPER);
    std::vector<Vec2> tracer = {{0.042f, 0.25f}, {0.03f, 0.262f}, {0.0f, 0.27f}};
    AddRound(mesh, tracer, 10, PropSwatchUv(PS_LAMP), TRACER);
    return mesh;
}

MeshData MakeBananaRocket()
{
    // A 1930s finned rocket, 1.5 m: an ogive warhead with a bone band and a contact fuze, a riveted steel motor
    // tube, four swept fins on a ring at the tail and a sooty nozzle.
    MeshData mesh;
    UvRect white = PropSwatchUv(PS_WHITE);
    std::vector<Vec2> warhead;
    for (int i = 0; i <= 7; i++) {
        float k = static_cast<float>(i) / 7.0f;
        warhead.push_back(Vec2{0.11f * Sqrt(FastSin(k * PI * 0.5f)) + 0.012f * (1.0f - k), -0.75f + 0.38f * k});
    }
    warhead.push_back(Vec2{0.11f, -0.3f});
    AddRound(mesh, warhead, 12, white, WARHEAD);
    AddTube(mesh, Vec3(0, 0, -0.78f), Vec3(0, 0, -0.74f), 0.014f, 0.016f, 6, PropSwatchUv(PS_METAL), IRON, true);
    AddTube(mesh, Vec3(0, 0, -0.3f), Vec3(0, 0, -0.22f), 0.112f, 0.112f, 12, white, BONE, false);
    AddTube(mesh, Vec3(0, 0, -0.22f), Vec3(0, 0, 0.58f), 0.095f, 0.095f, 12, white, ROCKET_BODY, false);
    for (int i = 0; i < 3; i++)
        AddTube(mesh, Vec3(0, 0, -0.05f + i * 0.25f), Vec3(0, 0, -0.03f + i * 0.25f), 0.099f, 0.099f, 12, white,
                IRON, false);
    // Boat tail into the nozzle.
    std::vector<Vec2> tail = {{0.095f, 0.58f}, {0.08f, 0.66f}, {0.065f, 0.7f}};
    AddRound(mesh, tail, 12, white, IRON);
    AddTube(mesh, Vec3(0, 0, 0.7f), Vec3(0, 0, 0.76f), 0.06f, 0.07f, 10, PropSwatchUv(PS_INK), SOOT, true);
    for (int i = 0; i < 4; i++) {
        MeshData fin;
        std::vector<Vec2> poly = {{0.0f, 0.0f}, {0.36f, 0.0f}, {0.4f, 0.16f}, {0.2f, 0.16f}};
        AddPrism(fin, poly, 0.012f, white, IRON);
        float a = (i + 0.5f) * PI * 0.5f;
        Vec3 radial(FastSin(a), FastCos(a), 0.0f);
        Append(mesh, fin, Basis(Vec3(0, 0, 1), radial, Vec3(0, 0, 0.36f) + radial * 0.09f));
    }
    // The ring bracing the fin tips.
    MeshData ring;
    AddTorus(ring, 0.25f, 0.012f, 20, 4, white, IRON);
    Append(mesh, ring, MatTranslate(Vec3(0, 0, 0.66f)));
    return mesh;
}

// --- Crate and ring

MeshData MakeCrate()
{
    // A wooden supply crate, 2 m: painted planks, end battens, iron corner brackets, rope handles, and stencilled
    // markings (a broad arrow over a row of block letters) on two faces.
    MeshData mesh;
    AddBox(mesh, Vec3(), Vec3(0.97f, 0.97f, 0.97f), PropRect(PX_PLANKS), CRATE_PAINT);
    UvRect wood = PropSwatchUv(PS_DARK_WOOD);
    for (int k = -1; k <= 1; k += 2) {
        for (int e = -1; e <= 1; e += 2) {
            AddBox(mesh, Vec3(k * 0.92f, e * 0.92f, 0), Vec3(0.09f, 0.09f, 0.99f), wood, 0xFFB0A890u);
            AddBox(mesh, Vec3(0, k * 0.92f, e * 0.92f), Vec3(0.99f, 0.09f, 0.09f), wood, 0xFFB0A890u);
            AddBox(mesh, Vec3(k * 0.92f, 0, e * 0.92f), Vec3(0.09f, 0.99f, 0.09f), wood, 0xFFB0A890u);
        }
    }
    UvRect metal = PropSwatchUv(PS_METAL);
    for (int x = -1; x <= 1; x += 2) {
        for (int y = -1; y <= 1; y += 2) {
            for (int z = -1; z <= 1; z += 2)
                AddBox(mesh, Vec3(x * 0.95f, y * 0.95f, z * 0.95f), Vec3(0.08f, 0.08f, 0.08f), metal, IRON);
        }
    }
    MeshData handle;
    AddTorus(handle, 0.16f, 0.03f, 10, 4, PropSwatchUv(PS_ROPE), WHITE);
    for (int k = -1; k <= 1; k += 2)
        Append(mesh, handle, Place(Vec3(k * 1.03f, 0.35f, 0), PI * 0.5f, 0.0f, 0.0f, Vec3(1.0f, 0.6f, 1.0f)));
    // Stencils: on the +Z and -Z faces, slightly proud of the planks.
    UvRect ink = PropSwatchUv(PS_INK);
    for (int face = -1; face <= 1; face += 2) {
        float z = face * 1.0f;
        // A quad on the face (corners counter-clockwise as seen from outside the face).
        auto quad = [&](Vec2 p0, Vec2 p1, Vec2 p2, Vec2 p3) {
            Vec3 a(p0.x, p0.y, z);
            Vec3 b(p1.x, p1.y, z);
            Vec3 c(p2.x, p2.y, z);
            Vec3 d(p3.x, p3.y, z);
            if (face > 0)
                AddCard(mesh, a, b, c, d, ink, 0xFF201C18u, false);
            else
                AddCard(mesh, b, a, d, c, ink, 0xFF201C18u, false);
        };
        auto mark = [&](float x0, float y0, float x1, float y1) {
            quad(Vec2{x0, y0}, Vec2{x1, y0}, Vec2{x1, y1}, Vec2{x0, y1});
        };
        // The broad arrow: a shaft and two barbs.
        mark(-0.04f, 0.05f, 0.04f, 0.55f);
        quad(Vec2{-0.3f, 0.22f}, Vec2{-0.25f, 0.17f}, Vec2{0.02f, 0.5f}, Vec2{-0.03f, 0.56f});
        quad(Vec2{0.25f, 0.17f}, Vec2{0.3f, 0.22f}, Vec2{0.03f, 0.56f}, Vec2{-0.02f, 0.5f});
        // Block letters: stencil bars in a row.
        static const float LETTERS[6][2] = {{-0.6f, 0.07f}, {-0.42f, 0.1f}, {-0.2f, 0.06f},
                                            {0.02f, 0.1f},  {0.24f, 0.07f}, {0.44f, 0.12f}};
        for (int k = 0; k < 6; k++) {
            float x = LETTERS[k][0];
            float w = LETTERS[k][1];
            mark(x, -0.4f, x + 0.035f, -0.12f);
            mark(x + w, -0.4f, x + w + 0.035f, -0.12f);
            mark(x + 0.035f, -0.14f, x + w, -0.12f);
            mark(x + 0.035f, -0.4f, x + w, -0.38f);
            if (k % 2 == 0)
                mark(x + 0.035f, -0.27f, x + w, -0.25f);
        }
    }
    return mesh;
}

MeshData MakeCrateChute()
{
    // A cargo parachute: a shallow silk dome of eight gores, bone and faded oxblood in turn (each gore its own
    // surface, so the colours stay flat), and eight shroud lines from the rim's seams down to the origin, where
    // they meet over the crate's top.
    MeshData mesh;
    constexpr int GORES = 8;
    constexpr float RADIUS = CRATE_CHUTE_RADIUS;
    constexpr float RIM = CRATE_CHUTE_HEIGHT;
    constexpr float CROWN = 1.8f;  // the apex this far above the rim
    UvRect white = PropSwatchUv(PS_WHITE);
    for (int g = 0; g < GORES; g++) {
        uint32_t color = g % 2 == 0 ? CANOPY_BONE : CANOPY_OXBLOOD;
        float a0 = static_cast<float>(g) / GORES * 2.0f * PI;
        float a1 = static_cast<float>(g + 1) / GORES * 2.0f * PI;
        AddSurface(
            mesh, 2, 4,
            [&](float s, float t) {
                float a = Lerp(a0, a1, s);
                // Each gore bellies out a little between its seams.
                float belly = 1.0f + 0.06f * FastSin(s * PI);
                float r = RADIUS * FastSin(t * PI * 0.5f) * belly;
                return Vec3(r * FastCos(a), RIM + CROWN * (1.0f - t * t), r * FastSin(a));
            },
            [&](float, float) {
                return Vec2{white.u0, white.v0};
            },
            [&](float, float) {
                return color;
            },
            SurfaceOptions{false, false});
    }
    UvRect rope = PropSwatchUv(PS_ROPE);
    for (int g = 0; g < GORES; g++) {
        float a = static_cast<float>(g) / GORES * 2.0f * PI;
        Vec3 rim(RADIUS * FastCos(a), RIM, RADIUS * FastSin(a));
        AddTube(mesh, rim, Vec3(), 0.035f, 0.035f, 3, rope, SHROUD, false);
    }
    return mesh;
}

MeshData MakeRing()
{
    MeshData mesh;
    constexpr int BANDS = 12;
    constexpr float RING_R = 15.0f;
    constexpr float TUBE_R = 1.0f;
    static const uint32_t COLORS[3] = {0xFFC1121Fu, 0xFFFFD23Fu, 0xFFF2E6C9u};
    UvRect white = PropSwatchUv(PS_WHITE);
    for (int b = 0; b < BANDS; b++) {
        float a0 = static_cast<float>(b) / BANDS * 2.0f * PI;
        float a1 = static_cast<float>(b + 1) / BANDS * 2.0f * PI;
        uint32_t color = COLORS[b % 3];
        AddSurface(
            mesh, 4, 8,
            [&](float s, float t) {
                float a = Lerp(a0, a1, s);
                float c = t * 2.0f * PI;
                float d = RING_R + TUBE_R * FastCos(c);
                return Vec3(d * FastCos(a), d * FastSin(a), TUBE_R * FastSin(c));
            },
            [&](float, float) {
                return Vec2{white.u0, white.v0};
            },
            [&](float, float) {
                return color;
            },
            SurfaceOptions{false, false});
    }
    return mesh;
}

// --- Sky

MeshData MakeSkyDome()
{
    MeshData mesh;
    Vec3 zenith(0.165f, 0.384f, 0.722f);
    Vec3 mid(0.369f, 0.576f, 0.839f);
    Vec3 horizon(0.788f, 0.867f, 0.922f);
    Vec3 sunHorizon(0.953f, 0.863f, 0.682f);
    Vec3 sunDir = Normalize(Vec3(-0.643f, 0.0f, 0.766f));
    AddSurface(
        mesh, 32, 10,
        [](float s, float t) {
            float a = s * 2.0f * PI;
            float e = Lerp(PI * 0.5f, -0.15f, t);
            return Vec3(FastCos(e) * FastSin(a), FastSin(e), FastCos(e) * FastCos(a));
        },
        [](float s, float t) {
            return Vec2{s, t};
        },
        [&](float s, float t) {
            float a = s * 2.0f * PI;
            float e = Lerp(PI * 0.5f, -0.15f, t);
            float up = Max(FastSin(e), 0.0f);
            float toward = Max(FastSin(a) * sunDir.x + FastCos(a) * sunDir.z, 0.0f);
            Vec3 h = Lerp(horizon, sunHorizon, toward * toward);
            Vec3 c = up < 0.35f ? Lerp(h, mid, up / 0.35f) : Lerp(mid, zenith, (up - 0.35f) / 0.65f);
            return RgbF(c);
        },
        SurfaceOptions{false, true});
    return mesh;
}

} // namespace content
