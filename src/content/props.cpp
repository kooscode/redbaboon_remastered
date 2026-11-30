// Level props on the island (ART_DIRECTION.md): palm clusters and jungle trees, a banana plantation, the harbour
// town (timber and plaster houses under clay and corrugated iron, warehouses, a stone quay with cranes, a steamer,
// boats, the lighthouse on its mole), the canyon's rock beds and arch, the ruins of an old ape civilisation (stepped
// temples, colossal ape idols standing in the river, rock-cut cave fronts with carved stairs, broken walls and
// colonnades, all overgrown, with torches burning) and the pirates' iron fortress on its rock tower. Placement is
// computed once (positions only, plus the torch and mist points); geometry is built per culling group on request.
// docs/design.md §2, §7.
#include "content/content.h"
#include "content/mesh_builder.h"
#include "content/noise.h"
#include "content/props_layout.h"
#include "content/terrain_shape.h"

#include <math.h>

#include <algorithm>
#include <vector>

namespace content {

enum class PropKind {
    PALM,
    BANANA_PLANT,
    HUT,
    WAREHOUSE,
    TOWNHOUSE,
    CHURCH,
    WHARF,
    SHIP,
    DOCK,
    BOAT,
    LIGHTHOUSE,
    MOLE,
    WASHING,
    ROCK,
    ARCH,
    PIRATE_BASE,
    JUNGLE_TREE,
    TEMPLE,
    IDOL,
    CAVE,
    RUIN_WALL,
    COLONNADE,
};

// One placed prop: where, which way, how big; seed varies its details.
struct PropPlace {
    PropKind kind;
    float x;
    float y;
    float z;
    float yaw;
    float scale;
    float lean;
    uint32_t seed;
};

constexpr int MAX_PLACES = 1600;
// Culling groups: an 8 x 8 grid over the map (1 km cells).
constexpr int GROUP_GRID = 8;
// The distant layers (PropLayer *_FAR): tiled faces take tiles this many times larger, curves half their segments,
// and pieces (sets of triangles joined by their corners) smaller than FAR_SMALLEST_PIECE metres across, or thinner
// than FAR_THINNEST_PIECE (their area over their length: beams, poles, lattices), are left out.
constexpr float FAR_TILE_SCALE = 4.0f;
constexpr float FAR_CURVE_DETAIL = 0.5f;
constexpr float FAR_SMALLEST_PIECE = 2.5f;
constexpr float FAR_THINNEST_PIECE = 2.5f;
// Rocks this big (radius in metres) are landmarks, smaller ones medium props.
constexpr float LANDMARK_ROCK = 14.0f;
constexpr float MAP_HALF = 4000.0f;
constexpr uint32_t WHITE = 0xFFFFFFFFu;
// The lighthouse mole: length from the shore and the height of its top above the sea.
constexpr float MOLE_LENGTH = 140.0f;
constexpr float MOLE_TOP = 2.5f;
// Height of the lighthouse lamp above the mole.
constexpr float LAMP_HEIGHT = 23.5f;
// The canyon's stretches along x that once each had a strip of strata over the walls (now the terrain's own rock
// material): the placement still draws a random number for each, so every prop after keeps its place.
constexpr float STRATA_STRETCH = 8000.0f / 256.0f * 14.0f;
// The rock arch over the canyon: x position, height of the underside at its centre, rock thickness.
constexpr float ARCH_X = 600.0f;
constexpr float ARCH_UNDERSIDE = 100.0f;
constexpr float ARCH_THICKNESS = 20.0f;
// The pirates' fortress on its rock tower: the keep's height above the deck and the mooring mast above the keep.
constexpr float FORTRESS_HEIGHT = 28.0f;
constexpr float MAST_HEIGHT = 46.0f;
// Masonry texture repeat: metres per tile of PX_STONE (four courses of about 1 m).
constexpr float STONE_TILE = 4.0f;
// Ruins: temple tiers, a cave front's opening and the floor of a cave above the river.
constexpr int TEMPLE_TIERS = 5;
constexpr float CAVE_OPENING_HALF = 3.5f;
constexpr float CAVE_OPENING_HEIGHT = 9.0f;
constexpr float CAVE_FRONT = 10.0f;
// Cave fronts are built at this scale (the dimensions above are before it).
constexpr float CAVE_SCALE = 1.8f;
// Stone and moss tints (vertex colours over the stone textures).
constexpr uint32_t STONE_GREY = 0xFFF0ECE0u;
constexpr uint32_t STONE_DARK = 0xFFC8C2B4u;

// Placements, computed on first use.
static PropPlace g_places[MAX_PLACES];
static int g_placeCount = -1;
// Building a distant layer (MakePropLayer): AddTiledFace takes bigger tiles.
static bool g_far = false;

// Palm clusters: each a run of PALM places in g_places, drawn as one mesh up close and as impostors far away.
struct PalmCluster {
    float x;
    float z;
    float radius;
    int first;
    int count;
};

constexpr int MAX_CLUSTERS = 128;
static PalmCluster g_clusters[MAX_CLUSTERS];
static int g_clusterCount = 0;
// Palm shade baked into the terrain under the clusters: a raster over the map, 0..255.
constexpr int SHADE_RES = 128;
static uint8_t g_palmShade[SHADE_RES * SHADE_RES];
// The lighthouse lamp (world), set when the lighthouse is placed.
static Vec3 g_lamp;
// The middle of the village (world, ground level), set when the village is placed.
static Vec3 g_village;
// The middle of the wharf's deck (world).
static Vec3 g_wharf;
// Flames of the ruins' torches and braziers (world), and the points where mist rises.
constexpr int MAX_TORCHES = 48;
static Vec3 g_torches[MAX_TORCHES];
static int g_torchCount = 0;
constexpr int MAX_MIST = 32;
static Vec3 g_mist[MAX_MIST];
static int g_mistCount = 0;

// --- Placement

static void AddPlace(PropKind kind, float x, float y, float z, float yaw, float scale, float lean, uint32_t seed)
{
    if (g_placeCount >= MAX_PLACES)
        return;
    g_places[g_placeCount++] = PropPlace{kind, x, y, z, yaw, scale, lean, seed};
}

// Model matrix of a placed prop: turned by its yaw, moved to its position.
static Mat4 PlaceMatrix(const PropPlace& p)
{
    return MatRotate(QuatAxisAngle(Vec3(0, 1, 0), p.yaw)) * MatTranslate(Vec3(p.x, p.y, p.z));
}

static bool InCanyon(float x, float z, float margin)
{
    return Abs(x) < 3600.0f && Abs(z - CanyonCenterZ(x)) < CanyonHalfWidth(x) + margin;
}

static float BayDistance(float x, float z)
{
    float bx = (x - BAY_X) / BAY_RADIUS_X;
    float bz = (z - BAY_Z) / BAY_RADIUS_Z;
    return Sqrt(bx * bx + bz * bz);
}

// A cluster of palms around a centre, each with its own height, lean and turn; recorded as one PalmCluster.
static void PlacePalmCluster(const Terrain& t, Rng& rng, float cx, float cz, int count)
{
    if (g_clusterCount >= MAX_CLUSTERS)
        return;
    int first = g_placeCount;
    float radius = 0.0f;
    for (int i = 0; i < count; i++) {
        float a = rng.Range(0.0f, 2.0f * PI);
        float r = rng.Range(2.0f, 5.0f + count * 1.6f);
        float x = cx + FastCos(a) * r;
        float z = cz + FastSin(a) * r;
        float h = t.HeightAt(x, z);
        if (h < 1.2f || t.NormalAt(x, z).y < 0.8f)
            continue;
        // Palms near the shore lean toward the sea (away from the island centre).
        float seaward = FastAtan2(z, x) + rng.Range(-0.7f, 0.7f);
        AddPlace(PropKind::PALM, x, h - 0.3f, z, seaward, rng.Range(10.0f, 15.0f), rng.Range(0.1f, 0.3f), rng.Next());
        radius = Max(radius, r);
    }
    if (g_placeCount == first)
        return;
    g_clusters[g_clusterCount++] = PalmCluster{cx, cz, radius + 12.0f, first, g_placeCount - first};
}

// Is (x, z) free of the village's buildings within radius r?
static bool VillageClear(float x, float z, float r)
{
    for (int k = 0; k < g_placeCount; k++) {
        const PropPlace& p = g_places[k];
        bool building = p.kind == PropKind::HUT || p.kind == PropKind::WAREHOUSE || p.kind == PropKind::CHURCH ||
                        p.kind == PropKind::TOWNHOUSE;
        if (building && (p.x - x) * (p.x - x) + (p.z - z) * (p.z - z) < r * r)
            return false;
    }
    return true;
}

// The waterline of the bay at angle a around its centre (marching out from inside the bay).
static Vec3 BayShore(const Terrain& t, float a)
{
    float c = FastCos(a);
    float sn = FastSin(a);
    for (float e = 0.6f; e < 2.0f; e += 0.01f) {
        float x = BAY_X + c * e * BAY_RADIUS_X;
        float z = BAY_Z + sn * e * BAY_RADIUS_Z;
        if (t.HeightAt(x, z) > 0.8f)
            return Vec3(x, 0.0f, z);
    }
    return Vec3(BAY_X + c * BAY_RADIUS_X, 0.0f, BAY_Z + sn * BAY_RADIUS_Z);
}

static void PlaceVillage(const Terrain& t, Rng& rng)
{
    // The village sits on the bay's north shore: find the waterline due north of the bay centre.
    float sx = BAY_X;
    float sz = BAY_Z;
    for (int step = 0; step < 200 && t.HeightAt(sx, sz) < 1.0f; step++)
        sz -= 5.0f;
    // Street direction (along the shore) and the way inland.
    Vec3 along(1.0f, 0.0f, 0.0f);
    Vec3 inland(0.0f, 0.0f, -1.0f);
    float face = FastAtan2(-inland.x, -inland.z);
    // The main pier runs out from the shore point; a short jetty further west.
    AddPlace(PropKind::DOCK, sx, 0.0f, sz + 4.0f, face, 1.0f, 0.0f, rng.Next());
    AddPlace(PropKind::DOCK, sx - 170.0f, 0.0f, sz + 4.0f + 6.0f, face, 0.7f, 0.0f, rng.Next());
    // Warehouses either side of the pier head, the church at the back of the village.
    for (int side = -1; side <= 1; side += 2) {
        Vec3 w = Vec3(sx, 0, sz) + along * (side * 34.0f) + inland * 22.0f;
        AddPlace(PropKind::WAREHOUSE, w.x, t.HeightAt(w.x, w.z), w.z, face + side * 0.05f, 1.0f, 0.0f, rng.Next());
    }
    g_village = Vec3(sx, 0.0f, sz) + inland * 60.0f;
    // The waterfront: a long wharf with two cranes, a steamer moored along the pier, tall houses facing the quay.
    AddPlace(PropKind::WHARF, sx, 0.0f, sz + 2.0f, face, 1.0f, 0.0f, rng.Next());
    g_wharf = Vec3(sx, 1.7f, sz + 5.0f);
    // Small boats tied up along the wharf.
    for (int i = 0; i < 4; i++) {
        float a = -70.0f + i * 40.0f + rng.Range(-4.0f, 4.0f);
        if (Abs(a) < 20.0f)
            a += 25.0f;
        Vec3 b = Vec3(sx, 0, sz) + along * a - inland * 14.0f;
        AddPlace(PropKind::BOAT, b.x, 0.0f, b.z, face + PI * 0.5f + rng.Range(-0.1f, 0.1f), rng.Range(0.9f, 1.2f),
                 0.0f, rng.Next());
    }
    // Washing lines strung between posts behind the waterfront.
    for (int i = 0; i < 7; i++) {
        Vec3 w = Vec3(sx, 0, sz) + along * (-150.0f + i * 50.0f + rng.Range(-6.0f, 6.0f)) + inland * 31.0f;
        float h = t.HeightAt(w.x, w.z);
        if (h > 1.0f && h < 25.0f)
            AddPlace(PropKind::WASHING, w.x, h, w.z, face + rng.Range(-0.4f, 0.4f), 1.0f, 0.0f, rng.Next());
    }
    AddPlace(PropKind::SHIP, sx + 15.0f, 0.0f, sz + 34.0f, face, 1.0f, 0.0f, rng.Next());
    for (int i = 0; i < 12; i++) {
        float a = -160.0f + i * 29.0f + rng.Range(-3.0f, 3.0f);
        if (Abs(a) < 50.0f)
            continue;
        Vec3 p = Vec3(sx, 0, sz) + along * a + inland * 20.0f;
        float h = t.HeightAt(p.x, p.z);
        if (h < 1.0f || h > 25.0f)
            continue;
        AddPlace(PropKind::TOWNHOUSE, p.x, h, p.z, face + rng.Range(-0.05f, 0.05f), 1.0f, 0.0f, rng.Next());
    }
    Vec3 church = Vec3(sx, 0, sz) + along * 20.0f + inland * 100.0f;
    AddPlace(PropKind::CHURCH, church.x, t.HeightAt(church.x, church.z), church.z, face + 0.1f, 1.0f, 0.0f,
             rng.Next());
    // Three rows of huts along the shore, three sizes, turned up to 15 degrees off the street.
    for (int row = 0; row < 3; row++) {
        for (float a = -200.0f; a <= 200.0f; a += rng.Range(17.0f, 23.0f)) {
            if (rng.Uniform() < 0.15f)
                continue;
            Vec3 p = Vec3(sx, 0, sz) + along * (a + rng.Range(-3.0f, 3.0f)) + inland * (32.0f + row * 24.0f +
                                                                                        rng.Range(-3.0f, 3.0f));
            float h = t.HeightAt(p.x, p.z);
            if (h < 1.5f || h > 30.0f || t.NormalAt(p.x, p.z).y < 0.9f || !VillageClear(p.x, p.z, 16.0f))
                continue;
            static const float SIZES[3] = {1.0f, 1.25f, 1.55f};
            float size = SIZES[static_cast<int>(rng.Uniform() * 2.99f)];
            AddPlace(PropKind::HUT, p.x, h, p.z, face + rng.Range(-0.26f, 0.26f), size, 0.0f, rng.Next());
        }
    }
    // Boats moored along the pier, and a few at anchor in the bay.
    for (int i = 0; i < 4; i++) {
        float side = i % 2 == 0 ? -1.0f : 1.0f;
        Vec3 p = Vec3(sx, 0, sz) + along * (side * 7.5f) - inland * (14.0f + i * 7.0f);
        AddPlace(PropKind::BOAT, p.x, 0.0f, p.z, face + rng.Range(-0.1f, 0.1f), rng.Range(0.9f, 1.2f), 0.0f,
                 rng.Next());
    }
    int boats = 0;
    for (int i = 0; i < 40 && boats < 3; i++) {
        float a = rng.Range(0.0f, 2.0f * PI);
        float e = rng.Range(0.2f, 0.7f);
        float x = BAY_X + FastCos(a) * e * BAY_RADIUS_X;
        float z = BAY_Z + FastSin(a) * e * BAY_RADIUS_Z;
        if (t.HeightAt(x, z) > -3.0f)
            continue;
        AddPlace(PropKind::BOAT, x, 0.0f, z, rng.Range(0.0f, 2.0f * PI), rng.Range(0.9f, 1.4f), 0.0f, rng.Next());
        boats++;
    }
    // Palm groves at both ends of the waterfront (the quay itself stays open, so the houses show).
    for (int side = -1; side <= 1; side += 2) {
        for (int i = 0; i < 2; i++) {
            Vec3 p = Vec3(sx, 0, sz) + along * (side * (130.0f + i * 60.0f)) + inland * rng.Range(8.0f, 16.0f);
            PlacePalmCluster(t, rng, p.x, p.z, 6 + static_cast<int>(rng.Uniform() * 5.0f));
        }
    }
    // More houses along the bay's east shore, toward the lighthouse mole.
    for (float a = PI * 1.62f; a < PI * 2.15f; a += rng.Range(0.035f, 0.05f)) {
        Vec3 shore = BayShore(t, a);
        Vec3 out = Normalize(Vec3(shore.x - BAY_X, 0.0f, shore.z - BAY_Z));
        for (int row = 0; row < 2; row++) {
            Vec3 p = shore + out * (26.0f + row * 22.0f + rng.Range(-3.0f, 3.0f));
            float h = t.HeightAt(p.x, p.z);
            if (rng.Uniform() < 0.2f || h < 1.5f || h > 30.0f || t.NormalAt(p.x, p.z).y < 0.9f ||
                !VillageClear(p.x, p.z, 16.0f))
                continue;
            float toBay = FastAtan2(-out.x, -out.z);
            static const float SIZES[3] = {1.0f, 1.25f, 1.55f};
            AddPlace(PropKind::HUT, p.x, h, p.z, toBay + rng.Range(-0.26f, 0.26f),
                     SIZES[static_cast<int>(rng.Uniform() * 2.99f)], 0.0f, rng.Next());
        }
    }
    // The lighthouse stands at the end of a stone mole running from the eastern shore into the bay's mouth.
    Vec3 root = BayShore(t, PI * 0.18f);
    Vec3 dir = Normalize(Vec3(BAY_X - BAY_RADIUS_X * 0.2f - root.x, 0.0f, BAY_Z + BAY_RADIUS_Z * 0.6f - root.z));
    float moleYaw = FastAtan2(dir.x, dir.z);
    AddPlace(PropKind::MOLE, root.x, 0.0f, root.z, moleYaw, 1.0f, 0.0f, rng.Next());
    Vec3 end = root + dir * MOLE_LENGTH;
    AddPlace(PropKind::LIGHTHOUSE, end.x, MOLE_TOP, end.z, 0.0f, 1.0f, 0.0f, rng.Next());
    g_lamp = Vec3(end.x, MOLE_TOP + LAMP_HEIGHT, end.z);
    // Two boats tied up inside the mole.
    for (int i = 0; i < 2; i++) {
        Vec3 side = Vec3(-dir.z, 0.0f, dir.x);
        Vec3 b = root + dir * (50.0f + i * 35.0f) + side * 9.0f;
        if (t.HeightAt(b.x, b.z) < -2.0f)
            AddPlace(PropKind::BOAT, b.x, 0.0f, b.z, moleYaw, 1.1f, 0.0f, rng.Next());
    }
}

static void PlacePalms(const Terrain& t, Rng& rng)
{
    // The south shore (the harbour side, seen in the intro) gets the most: about 35 clusters along its beaches.
    int south = 0;
    for (int i = 0; i < 6000 && south < 18; i++) {
        float x = rng.Range(-2600.0f, 2600.0f);
        float z = rng.Range(1100.0f, 2800.0f);
        float h = t.HeightAt(x, z);
        if (h < 1.5f || h > 9.0f || t.NormalAt(x, z).y < 0.9f || !VillageClear(x, z, 14.0f))
            continue;
        PlacePalmCluster(t, rng, x, z, 5 + static_cast<int>(rng.Uniform() * 8.0f));
        south++;
    }
    int clusters = 0;
    for (int i = 0; i < 3000 && clusters < 8; i++) {
        float x = rng.Range(-3000.0f, 3000.0f);
        float z = rng.Range(-3000.0f, 3000.0f);
        float h = t.HeightAt(x, z);
        if (h < 1.5f || h > 60.0f || t.NormalAt(x, z).y < 0.88f || InCanyon(x, z, 80.0f))
            continue;
        // Beaches first: high ground only now and then.
        if (h > 8.0f && rng.Uniform() > 0.2f)
            continue;
        if (BayDistance(x, z) < 1.15f)
            continue;
        PlacePalmCluster(t, rng, x, z, 5 + static_cast<int>(rng.Uniform() * 6.0f));
        clusters++;
    }
    // Palms inland too, on the jungle flats behind the beaches, so low flight has things whipping past.
    int inland = 0;
    for (int i = 0; i < 6000 && inland < 10; i++) {
        float x = rng.Range(-2900.0f, 2900.0f);
        float z = rng.Range(-2900.0f, 2900.0f);
        float h = t.HeightAt(x, z);
        if (h < 8.0f || h > 90.0f || t.NormalAt(x, z).y < 0.92f || InCanyon(x, z, 120.0f) ||
            !VillageClear(x, z, 30.0f))
            continue;
        PlacePalmCluster(t, rng, x, z, 4 + static_cast<int>(rng.Uniform() * 4.0f));
        inland++;
    }
    // A cluster on each islet.
    for (int i = 0; i < IsletCount(); i++) {
        const Islet& is = IsletAt(i);
        PlacePalmCluster(t, rng, is.x, is.z, 4 + i % 3);
    }
}

static void PlacePlantation(const Terrain& t, Rng& rng)
{
    // Rows of banana plants on flat ground west of the village.
    float cx = BAY_X - 1300.0f;
    float cz = BAY_Z - 250.0f;
    for (int i = 0; i < 400; i++) {
        float x = rng.Range(-1800.0f, 400.0f);
        float z = rng.Range(1300.0f, 2300.0f);
        float h = t.HeightAt(x, z);
        if (h > 6.0f && h < 60.0f && t.NormalAt(x, z).y > 0.97f) {
            cx = x;
            cz = z;
            break;
        }
    }
    float dir = rng.Range(0.0f, PI);
    for (int row = 0; row < 5; row++) {
        for (int k = 0; k < 6; k++) {
            float ax = (row - 2.5f) * 7.0f + rng.Range(-1.0f, 1.0f);
            float az = (k - 3.0f) * 6.0f + rng.Range(-1.2f, 1.2f);
            float x = cx + ax * FastCos(dir) - az * FastSin(dir);
            float z = cz + ax * FastSin(dir) + az * FastCos(dir);
            float h = t.HeightAt(x, z);
            if (h < 2.0f)
                continue;
            AddPlace(PropKind::BANANA_PLANT, x, h - 0.1f, z, rng.Range(0.0f, 2.0f * PI), rng.Range(0.8f, 1.2f),
                     0.0f, rng.Next());
        }
    }
}

static void PlaceRocks(const Terrain& t, Rng& rng)
{
    // Boulders on the canyon floor along both walls.
    for (int i = 0; i < 30; i++) {
        float x = rng.Range(-3000.0f, 3000.0f);
        float side = rng.Uniform() < 0.5f ? -1.0f : 1.0f;
        float z = CanyonCenterZ(x) + side * (CanyonHalfWidth(x) + rng.Range(-15.0f, 25.0f));
        float h = t.HeightAt(x, z);
        if (h > 12.0f)
            continue;
        AddPlace(PropKind::ROCK, x, h - 1.0f, z, rng.Range(0.0f, 6.28f), rng.Range(5.0f, 12.0f), 0.0f, rng.Next());
    }
    // Fallen rocks at the canyon's waterline.
    for (int i = 0; i < 14; i++) {
        float x = -2600.0f + i * 400.0f + rng.Range(-120.0f, 120.0f);
        float side = i % 2 == 0 ? -1.0f : 1.0f;
        float z = CanyonCenterZ(x) + side * (CanyonHalfWidth(x) - rng.Range(5.0f, 20.0f));
        AddPlace(PropKind::ROCK, x, t.HeightAt(x, z) - 2.0f, z, rng.Range(0.0f, 6.28f), rng.Range(9.0f, 16.0f), 0.0f,
                 rng.Next());
    }
    // The arch (the walls' beds are the terrain's rock material).
    for (float x = -4000.0f + STRATA_STRETCH * 3.0f; x < 2700.0f; x += STRATA_STRETCH)
        rng.Next();
    AddPlace(PropKind::ARCH, ARCH_X, 0.0f, CanyonCenterZ(ARCH_X), 0.0f, 1.0f, 0.0f, rng.Next());
    // Rocks on beaches and rocky slopes.
    int placed = 0;
    for (int i = 0; i < 3000 && placed < 12; i++) {
        float x = rng.Range(-3800.0f, 3800.0f);
        float z = rng.Range(-3800.0f, 3800.0f);
        float h = t.HeightAt(x, z);
        float ny = t.NormalAt(x, z).y;
        if (h < -3.0f || h > 200.0f || ny > 0.92f || ny < 0.6f || BayDistance(x, z) < 1.9f)
            continue;
        AddPlace(PropKind::ROCK, x, h - 0.8f, z, rng.Range(0.0f, 6.28f), rng.Range(3.0f, 9.0f), 0.0f, rng.Next());
        placed++;
    }
}

// --- Placement: ruins, jungle and mist

// Temple shape for a scale: the base's half width, a tier's height, the shrine on top and its door.
struct TempleShape {
    float base;
    float tier;
    float top;
    float shrineHalf;
    float shrineDepth;
    float shrineHeight;
    float doorHalf;
    float doorHeight;
};

static TempleShape TempleDims(float scale)
{
    TempleShape t;
    t.base = 16.0f * scale;
    t.tier = 3.6f * scale;
    t.top = TEMPLE_TIERS * t.tier;
    t.shrineHalf = 4.8f * scale;
    t.shrineDepth = 4.2f * scale;
    t.shrineHeight = 6.5f * scale;
    t.doorHalf = 1.4f * scale;
    t.doorHeight = 3.8f * scale;
    return t;
}

static float TempleTierHalf(const TempleShape& t, int tier)
{
    return t.base * (1.0f - 0.15f * tier);
}

// Local positions of the flames (two per temple door, idol braziers, cave front torches).
static Vec3 TempleTorch(float scale, int side)
{
    TempleShape t = TempleDims(scale);
    return Vec3(side * (t.doorHalf + 1.0f * scale), t.top + 3.0f * scale, t.shrineDepth + 0.7f * scale);
}

static Vec3 IdolBrazier(float scale, int side)
{
    return Vec3(side * 7.6f * scale, 3.0f + 2.1f * scale, 7.0f * scale);
}

static Vec3 CaveTorch(int side)
{
    return Vec3(side * (CAVE_OPENING_HALF + 1.5f), 4.6f, CAVE_FRONT + 0.6f);
}

static void AddTorch(const PropPlace& p, const Vec3& local)
{
    if (g_torchCount < MAX_TORCHES)
        g_torches[g_torchCount++] = TransformPoint(PlaceMatrix(p), local);
}

static void AddMist(const Vec3& at)
{
    if (g_mistCount < MAX_MIST)
        g_mist[g_mistCount++] = at;
}

// Yaw that turns a prop's local +Z toward the direction (dx, dz).
static float YawToward(float dx, float dz)
{
    return FastAtan2(dx, dz);
}

// The canyon wall on one side (+1 south, -1 north) at x: the first point out from the centre line where the ground
// reaches height y.
static float CanyonWallZ(const Terrain& t, float x, int side, float y)
{
    float z0 = CanyonCenterZ(x);
    for (float d = 0.0f; d < 450.0f; d += 1.0f) {
        if (t.HeightAt(x, z0 + side * d) >= y)
            return z0 + side * d;
    }
    return z0 + side * 450.0f;
}

// Is the ground within r of (x, z) flat enough to build on (all of five samples)?
static bool FlatSite(const Terrain& t, float x, float z, float r, float minNy)
{
    static const float OFFSETS[5][2] = {{0, 0}, {1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    for (const auto& o : OFFSETS) {
        if (t.NormalAt(x + o[0] * r, z + o[1] * r).y < minNy)
            return false;
    }
    return true;
}

// Is (x, z) at least r from every placed prop of this kind?
static bool ClearOf(PropKind kind, float x, float z, float r)
{
    for (int k = 0; k < g_placeCount; k++) {
        const PropPlace& q = g_places[k];
        if (q.kind == kind && (q.x - x) * (q.x - x) + (q.z - z) * (q.z - z) < r * r)
            return false;
    }
    return true;
}

// Is the canyon wall on this side at x a cliff (steep from the river up past 60 m)?
static bool CliffAt(const Terrain& t, float x, int side)
{
    float z0 = CanyonWallZ(t, x, side, 2.0f);
    float z1 = CanyonWallZ(t, x, side, 60.0f);
    return Abs(z0 - CanyonCenterZ(x)) < CanyonHalfWidth(x) + 30.0f && Abs(z1 - z0) < 40.0f;
}

// Colossal ape idols standing in the river against the canyon walls: lone guardians and two pairs facing each
// other across the water, between the rings (the middle of the canyon stays open).
static void PlaceIdols(const Terrain& t, Rng& rng)
{
    static const float SITES[6][2] = {{-1800.0f, -1.0f}, {-1200.0f, 1.0f}, {-1200.0f, -1.0f},
                                      {0.0f, -1.0f},     {1800.0f, 1.0f},  {1800.0f, -1.0f}};
    for (const auto& site : SITES) {
        float x = site[0];
        int side = static_cast<int>(site[1]);
        float scale = rng.Range(1.6f, 1.9f);
        float wall = CanyonWallZ(t, x, side, 4.0f);
        // Only against a cliff (not where the canyon opens out).
        if (!CliffAt(t, x, side))
            continue;
        float z = wall - side * 9.0f * scale;
        float dzdx = CanyonCenterZ(x + 1.0f) - CanyonCenterZ(x - 1.0f);
        Vec3 inward = Normalize(Vec3(dzdx * 0.5f * side, 0.0f, -static_cast<float>(side)));
        AddPlace(PropKind::IDOL, x, 0.0f, z, YawToward(inward.x, inward.z), scale, 0.0f, rng.Next());
        const PropPlace& p = g_places[g_placeCount - 1];
        AddTorch(p, IdolBrazier(scale, -1));
        AddTorch(p, IdolBrazier(scale, 1));
    }
}

// Rock-cut temple fronts in the canyon walls with a ledge and carved stairs down to the river, torches either side
// of the dark door.
static void PlaceCaves(const Terrain& t, Rng& rng)
{
    static const float SITES[6][3] = {{-2350.0f, -1.0f, 24.0f}, {-620.0f, 1.0f, 30.0f}, {1420.0f, -1.0f, 22.0f},
                                      {-1650.0f, 1.0f, 26.0f},  {2350.0f, 1.0f, 24.0f}, {1150.0f, 1.0f, 28.0f}};
    int caves = 0;
    for (const auto& site : SITES) {
        float x = site[0];
        int side = static_cast<int>(site[1]);
        float floor = site[2];
        if (caves == 3 || !CliffAt(t, x, side))
            continue;
        caves++;
        float z = CanyonWallZ(t, x, side, floor);
        float dzdx = CanyonCenterZ(x + 1.0f) - CanyonCenterZ(x - 1.0f);
        Vec3 inward = Normalize(Vec3(dzdx * 0.5f * side, 0.0f, -static_cast<float>(side)));
        AddPlace(PropKind::CAVE, x, floor, z, YawToward(inward.x, inward.z), CAVE_SCALE, 0.0f, rng.Next());
        const PropPlace& p = g_places[g_placeCount - 1];
        AddTorch(p, CaveTorch(-1) * CAVE_SCALE);
        AddTorch(p, CaveTorch(1) * CAVE_SCALE);
        AddMist(Vec3(x, 2.0f, CanyonCenterZ(x) + side * 30.0f));
    }
}

// A ruined wall or colonnade near (cx, cz), on flat ground.
static void PlaceRuinBits(const Terrain& t, Rng& rng, float cx, float cz, int count)
{
    for (int i = 0, placed = 0; i < 30 && placed < count; i++) {
        float a = rng.Range(0.0f, 2.0f * PI);
        float r = rng.Range(60.0f, 110.0f);
        float x = cx + FastCos(a) * r;
        float z = cz + FastSin(a) * r;
        if (!FlatSite(t, x, z, 8.0f, 0.9f) || InCanyon(x, z, 40.0f))
            continue;
        PropKind kind = placed % 3 == 2 ? PropKind::COLONNADE : PropKind::RUIN_WALL;
        AddPlace(kind, x, t.HeightAt(x, z), z, a + rng.Range(-0.4f, 0.4f), rng.Range(0.8f, 1.2f), 0.0f, rng.Next());
        placed++;
    }
}

// Stepped temples: two on the canyon's rims, three deeper in the jungle; each with broken walls, a colonnade and
// jungle trees around it, and mist rising from the trees.
static void PlaceTemples(const Terrain& t, Rng& rng)
{
    int rim = 0;
    int deep = 0;
    for (int i = 0; i < 8000 && (rim < 2 || deep < 3); i++) {
        bool atRim = rim < 2;
        float x;
        float z;
        if (atRim) {
            x = rng.Range(-2600.0f, 2600.0f);
            float side = rng.Uniform() < 0.5f ? -1.0f : 1.0f;
            z = CanyonCenterZ(x) + side * (CanyonHalfWidth(x) + rng.Range(170.0f, 320.0f));
        } else {
            x = rng.Range(-2800.0f, 2800.0f);
            z = rng.Range(-2600.0f, 2200.0f);
        }
        float h = t.HeightAt(x, z);
        float dv = Sqrt((x - VOLCANO_X) * (x - VOLCANO_X) + (z - VOLCANO_Z) * (z - VOLCANO_Z));
        if (h < 45.0f || h > 280.0f || dv < 750.0f || InCanyon(x, z, 120.0f) || BayDistance(x, z) < 2.0f)
            continue;
        if (!FlatSite(t, x, z, 32.0f, 0.93f) || !ClearOf(PropKind::TEMPLE, x, z, 900.0f))
            continue;
        float scale = rng.Range(1.5f, 1.9f);
        // Sunk a little, so the bottom tier sits in the ground on any slope.
        AddPlace(PropKind::TEMPLE, x, h - 1.5f, z, rng.Range(0.0f, 2.0f * PI), scale, 0.0f, rng.Next());
        const PropPlace& p = g_places[g_placeCount - 1];
        AddTorch(p, TempleTorch(scale, -1));
        AddTorch(p, TempleTorch(scale, 1));
        PlaceRuinBits(t, rng, x, z, 3);
        AddMist(Vec3(x + rng.Range(-90.0f, 90.0f), h + 8.0f, z + rng.Range(-90.0f, 90.0f)));
        if (atRim)
            rim++;
        else
            deep++;
    }
}

// A jungle tree at (x, z) if the ground suits one.
static bool TryJungleTree(const Terrain& t, Rng& rng, float x, float z)
{
    float h = t.HeightAt(x, z);
    float dv = Sqrt((x - VOLCANO_X) * (x - VOLCANO_X) + (z - VOLCANO_Z) * (z - VOLCANO_Z));
    if (h < 8.0f || h > 460.0f || (dv < 1250.0f && h > 250.0f) || t.NormalAt(x, z).y < 0.78f)
        return false;
    if (InCanyon(x, z, 25.0f) || BayDistance(x, z) < 1.6f)
        return false;
    AddPlace(PropKind::JUNGLE_TREE, x, h - 0.5f, z, rng.Range(0.0f, 2.0f * PI), rng.Range(14.0f, 24.0f), 0.0f,
             rng.Next());
    return true;
}

// Jungle trees: thick along the canyon's rims (where low flight sees them), around the temples and scattered over
// the hills; mist rising over the canyon river and from jungle hollows.
static void PlaceJungle(const Terrain& t, Rng& rng)
{
    int rimTrees = 0;
    for (int i = 0; i < 6000 && rimTrees < 420; i++) {
        float x = rng.Range(-3200.0f, 3000.0f);
        float side = rng.Uniform() < 0.5f ? -1.0f : 1.0f;
        float z = CanyonCenterZ(x) + side * (CanyonHalfWidth(x) + rng.Range(90.0f, 380.0f));
        if (TryJungleTree(t, rng, x, z))
            rimTrees++;
    }
    for (int k = 0; k < g_placeCount; k++) {
        if (g_places[k].kind != PropKind::TEMPLE)
            continue;
        float cx = g_places[k].x;
        float cz = g_places[k].z;
        for (int i = 0; i < 14; i++) {
            float a = rng.Range(0.0f, 2.0f * PI);
            float r = rng.Range(60.0f, 140.0f);
            TryJungleTree(t, rng, cx + FastCos(a) * r, cz + FastSin(a) * r);
        }
    }
    int scattered = 0;
    for (int i = 0; i < 8000 && scattered < 380; i++) {
        float x = rng.Range(-3000.0f, 3000.0f);
        float z = rng.Range(-3000.0f, 2600.0f);
        if (TryJungleTree(t, rng, x, z))
            scattered++;
    }
    for (int k = 0; k < 9; k++) {
        float x = -2700.0f + k * 600.0f;
        AddMist(Vec3(x, 1.5f, CanyonCenterZ(x)));
    }
    int hollows = 0;
    for (int i = 0; i < 3000 && hollows < 8; i++) {
        float x = rng.Range(-2600.0f, 2600.0f);
        float z = rng.Range(-2400.0f, 1600.0f);
        float h = t.HeightAt(x, z);
        if (h < 30.0f || h > 220.0f || InCanyon(x, z, 150.0f) || BayDistance(x, z) < 2.0f)
            continue;
        // A hollow: lower than the ground 120 m around.
        float around = (t.HeightAt(x + 120.0f, z) + t.HeightAt(x - 120.0f, z) + t.HeightAt(x, z + 120.0f) +
                        t.HeightAt(x, z - 120.0f)) * 0.25f;
        if (around < h + 12.0f)
            continue;
        AddMist(Vec3(x, h + 6.0f, z));
        hollows++;
    }
}

// Marks the ground under each palm cluster in the shade raster (a soft disc a little larger than the cluster).
static void StampPalmShade()
{
    float cell = 2.0f * MAP_HALF / SHADE_RES;
    for (int c = 0; c < g_clusterCount; c++) {
        const PalmCluster& pc = g_clusters[c];
        float r = pc.radius + 10.0f;
        int i0 = static_cast<int>((pc.x - r + MAP_HALF) / cell);
        int i1 = static_cast<int>((pc.x + r + MAP_HALF) / cell) + 1;
        int j0 = static_cast<int>((pc.z - r + MAP_HALF) / cell);
        int j1 = static_cast<int>((pc.z + r + MAP_HALF) / cell) + 1;
        for (int j = j0 < 0 ? 0 : j0; j <= j1 && j < SHADE_RES; j++) {
            for (int i = i0 < 0 ? 0 : i0; i <= i1 && i < SHADE_RES; i++) {
                float x = -MAP_HALF + (i + 0.5f) * cell - pc.x;
                float z = -MAP_HALF + (j + 0.5f) * cell - pc.z;
                float k = SmoothStep(r + cell * 0.5f, r * 0.4f, Sqrt(x * x + z * z));
                uint8_t& v = g_palmShade[j * SHADE_RES + i];
                v = static_cast<uint8_t>(Max(static_cast<float>(v), k * 255.0f));
            }
        }
    }
}

static void PlaceAll()
{
    if (g_placeCount >= 0)
        return;
    g_placeCount = 0;
    const Terrain& t = BuildTerrain();
    Rng rng(0x7A1A1Au);
    PlaceVillage(t, rng);
    PlacePalms(t, rng);
    PlacePlantation(t, rng);
    PlaceRocks(t, rng);
    // Crags around the pirates' island.
    for (int i = 0; i < 9; i++) {
        float a = i * 0.7f + rng.Range(-0.2f, 0.2f);
        float r = rng.Range(150.0f, 250.0f);
        float x = PIRATE_X + FastCos(a) * r;
        float z = PIRATE_Z + FastSin(a) * r;
        AddPlace(PropKind::ROCK, x, t.HeightAt(x, z) - 4.0f, z, rng.Range(0.0f, 6.28f), rng.Range(16.0f, 30.0f), 0.0f,
                 rng.Next());
    }
    float py = PirateBasePosition().y - PIRATE_TOWER;
    AddPlace(PropKind::PIRATE_BASE, PIRATE_X, py, PIRATE_Z, 0.4f, 1.0f, 0.0f, rng.Next());
    PlaceIdols(t, rng);
    PlaceCaves(t, rng);
    PlaceTemples(t, rng);
    PlaceJungle(t, rng);
    StampPalmShade();
}

int TorchCount()
{
    PlaceAll();
    return g_torchCount;
}

Vec3 TorchPosition(int index)
{
    PlaceAll();
    return g_torches[index < 0 ? 0 : (index >= g_torchCount ? g_torchCount - 1 : index)];
}

int MistSourceCount()
{
    PlaceAll();
    return g_mistCount;
}

Vec3 MistSource(int index)
{
    PlaceAll();
    return g_mist[index < 0 ? 0 : (index >= g_mistCount ? g_mistCount - 1 : index)];
}

// --- Lights at night

// The night lights, made on first use from the placements.
constexpr int MAX_NIGHT_LIGHTS = 160;
static NightLight g_nightLights[MAX_NIGHT_LIGHTS];
static int g_nightLightCount = -1;

static void AddNightLight(const Vec3& position, uint32_t color, float size)
{
    if (g_nightLightCount < MAX_NIGHT_LIGHTS)
        g_nightLights[g_nightLightCount++] = NightLight{position, color, size};
}

// The fortress's frame: its placement, or none.
static const PropPlace* FortressPlace()
{
    PlaceAll();
    for (int k = 0; k < g_placeCount; k++) {
        if (g_places[k].kind == PropKind::PIRATE_BASE)
            return &g_places[k];
    }
    return nullptr;
}

// A lamp of the fortress's battlements in the keep's frame (BuildPirateBase).
static Vec3 FortressLampLocal(int index, Vec3& out)
{
    float a = index * PI * 0.5f + 0.4f;
    out = Vec3(FastCos(a), 0.0f, FastSin(a));
    return out * 11.0f + Vec3(0, PIRATE_TOWER + FORTRESS_HEIGHT + 2.7f, 0);
}

// A lit window in the right half of a building's front wall (the wall textures put the window there; the front
// faces local +z), about at window height.
static void AddWindow(const PropPlace& p, float w, float d, float height, uint32_t color)
{
    Vec3 local(w * 0.25f, height, d * 0.5f + 0.15f);
    AddNightLight(TransformPoint(PlaceMatrix(p), local), color, 2.2f);
}

static void MakeNightLights()
{
    if (g_nightLightCount >= 0)
        return;
    PlaceAll();
    g_nightLightCount = 0;
    constexpr uint32_t WINDOW = 0xFFFFB45Au;
    constexpr uint32_t LAMP = 0xFFFFD890u;
    for (int k = 0; k < g_placeCount; k++) {
        const PropPlace& p = g_places[k];
        // About two houses in three have a lamp lit (the same ones every time).
        bool lit = (p.seed >> 5) % 3 != 0;
        if (p.kind == PropKind::HUT && lit) {
            Rng rng(p.seed);
            float w = rng.Range(5.5f, 8.0f) * p.scale;
            float d = rng.Range(4.5f, 6.0f) * p.scale;
            float wh = (rng.Uniform() < 0.3f ? 5.6f : 3.3f) * (0.6f + 0.4f * p.scale);
            AddWindow(p, w, d, wh * 0.5f, WINDOW);
        } else if (p.kind == PropKind::TOWNHOUSE && lit) {
            Rng rng(p.seed);
            float w = rng.Range(9.0f, 12.0f);
            float d = rng.Range(8.0f, 10.0f);
            float wh = rng.Uniform() < 0.5f ? 8.5f : 11.5f;
            AddWindow(p, w, d, wh * 0.25f, WINDOW);
            AddWindow(p, -w, d, wh * 0.7f, WINDOW);
        } else if (p.kind == PropKind::WAREHOUSE) {
            AddNightLight(TransformPoint(PlaceMatrix(p), Vec3(-3.0f, 5.0f, 5.4f)), LAMP, 3.0f);
        } else if (p.kind == PropKind::CHURCH) {
            AddNightLight(TransformPoint(PlaceMatrix(p), Vec3(0.0f, 6.0f, 9.0f)), WINDOW, 3.5f);
        }
    }
    // Lamps on posts along the wharf, either side of the pier.
    for (int i = -4; i <= 4; i++) {
        if (i == 0)
            continue;
        AddNightLight(g_wharf + Vec3(i * 32.0f, 3.4f, -2.0f), LAMP, 3.0f);
    }
    // The fortress: its lit slits, the battlement lamps, and the red lamp on top of the mooring mast.
    const PropPlace* fortress = FortressPlace();
    if (fortress != nullptr) {
        Mat4 frame = PlaceMatrix(*fortress);
        for (int k = 0; k < 8; k++) {
            float a = (k + 0.5f) * PI / 4.0f;
            Vec3 slit(FastCos(a) * 15.0f, PIRATE_TOWER + 13.0f, FastSin(a) * 15.0f);
            AddNightLight(TransformPoint(frame, slit), 0xFFFF9A40u, 3.0f);
        }
        for (int k = 0; k < FORTRESS_SEARCHLIGHTS; k++) {
            Vec3 out;
            Vec3 lamp = FortressLampLocal(k, out);
            AddNightLight(TransformPoint(frame, lamp + out * 1.0f), 0xFFE8F0FFu, 4.0f);
        }
        Vec3 mast(0.0f, PIRATE_TOWER + FORTRESS_HEIGHT + MAST_HEIGHT + 2.8f, 0.0f);
        AddNightLight(TransformPoint(frame, mast), 0xFFFF3020u, 5.0f);
    }
}

int NightLightCount()
{
    MakeNightLights();
    return g_nightLightCount;
}

NightLight NightLightAt(int index)
{
    MakeNightLights();
    if (g_nightLightCount <= 0)
        return NightLight{Vec3(), 0u, 0.0f};
    return g_nightLights[index < 0 ? 0 : (index >= g_nightLightCount ? g_nightLightCount - 1 : index)];
}

Vec3 FortressSearchlight(int index)
{
    const PropPlace* fortress = FortressPlace();
    if (fortress == nullptr)
        return PirateBasePosition();
    Vec3 out;
    Vec3 lamp = FortressLampLocal(index, out);
    return TransformPoint(PlaceMatrix(*fortress), lamp + out * 1.0f);
}

Vec3 FortressSearchlightFacing(int index)
{
    const PropPlace* fortress = FortressPlace();
    Vec3 out;
    FortressLampLocal(index, out);
    if (fortress == nullptr)
        return out;
    return Normalize(TransformDir(PlaceMatrix(*fortress), out));
}

Vec3 LighthouseLampPosition()
{
    PlaceAll();
    return g_lamp;
}

Vec3 HarbourVillagePosition()
{
    PlaceAll();
    return g_village;
}

float PalmGroundShade(float x, float z)
{
    PlaceAll();
    float cell = 2.0f * MAP_HALF / SHADE_RES;
    float fx = Clamp((x + MAP_HALF) / cell - 0.5f, 0.0f, SHADE_RES - 1.001f);
    float fz = Clamp((z + MAP_HALF) / cell - 0.5f, 0.0f, SHADE_RES - 1.001f);
    int i = static_cast<int>(fx);
    int j = static_cast<int>(fz);
    float tx = fx - i;
    float tz = fz - j;
    const uint8_t* row = &g_palmShade[j * SHADE_RES + i];
    float a = Lerp(row[0], row[1], tx);
    float b = Lerp(row[SHADE_RES], row[SHADE_RES + 1], tx);
    return Lerp(a, b, tz) / 255.0f;
}

// The emerge shot's frame: u points from the volcano to the tower (outward, north-east), side across it.
static void TowerFrame(Vec3& tower, Vec3& u, Vec3& side)
{
    tower = PirateBasePosition();
    u = Normalize(Vec3(tower.x - VOLCANO_X, 0.0f, tower.z - VOLCANO_Z));
    side = Vec3(-u.z, 0.0f, u.x);
}

void PirateTowerShot(Vec3& eye, Vec3& target)
{
    Vec3 tower;
    Vec3 u;
    Vec3 side;
    TowerFrame(tower, u, side);
    // Low on the island side, looking up past the keep at the mooring mast.
    eye = tower - u * 300.0f + side * 30.0f + Vec3(0.0f, -70.0f, 0.0f);
    target = tower + Vec3(0.0f, FORTRESS_HEIGHT + 10.0f, 0.0f) - side * 40.0f;
}

int ZeppelinEmergePathCount()
{
    return 4;
}

Vec3 ZeppelinEmergePathPoint(int index)
{
    Vec3 tower;
    Vec3 u;
    Vec3 side;
    TowerFrame(tower, u, side);
    float y = tower.y + FORTRESS_HEIGHT + 20.0f;
    // Hidden behind the keep (on the camera's line of sight), sliding out past its side, then toward the volcano.
    const Vec3 points[4] = {tower + u * 380.0f + side * 30.0f, tower + u * 180.0f - side * 150.0f,
                            tower - u * 150.0f - side * 280.0f, tower - u * 700.0f - side * 300.0f};
    Vec3 p = points[index < 0 ? 0 : (index > 3 ? 3 : index)];
    return Vec3(p.x, y, p.z);
}

Vec3 HarbourWharfPosition()
{
    PlaceAll();
    return g_wharf;
}

int PalmCount()
{
    PlaceAll();
    int n = 0;
    for (int c = 0; c < g_clusterCount; c++)
        n += g_clusters[c].count;
    return n;
}

// The palm with the given number, counting through the clusters.
static const PropPlace& NthPalm(int index)
{
    for (int c = 0; c < g_clusterCount; c++) {
        if (index < g_clusters[c].count)
            return g_places[g_clusters[c].first + index];
        index -= g_clusters[c].count;
    }
    return g_places[g_clusters[0].first];
}

PalmInstance Palm(int index)
{
    PlaceAll();
    const PropPlace& p = NthPalm(index);
    Vec3 lean(FastCos(p.yaw), 0.0f, FastSin(p.yaw));
    PalmInstance palm;
    palm.base = Vec3(p.x, p.y, p.z);
    palm.top = palm.base + Vec3(0, p.scale, 0) + lean * (p.lean * p.scale);
    palm.height = p.scale;
    return palm;
}

int PalmClusterCount()
{
    PlaceAll();
    return g_clusterCount;
}

int PalmClusterFirst(int index)
{
    PlaceAll();
    int n = 0;
    for (int c = 0; c < index; c++)
        n += g_clusters[c].count;
    return n;
}

int PalmClusterSize(int index)
{
    PlaceAll();
    return g_clusters[index].count;
}

Vec3 PalmClusterCenter(int index)
{
    PlaceAll();
    const PalmCluster& c = g_clusters[index];
    return Vec3(c.x, BuildTerrain().HeightAt(c.x, c.z) + 7.0f, c.z);
}

float PalmClusterRadius(int index)
{
    PlaceAll();
    return g_clusters[index].radius + 8.0f;
}

// --- Builders: helpers

// Multiplies the colour of vertices from first by the weathering of old stone: grime and stains from noise on the
// position, moss on surfaces facing up (moss 0..1).
static void Weather(MeshData& mesh, int first, uint32_t seed, float moss)
{
    for (size_t i = first; i < mesh.vertices.size(); i++) {
        Vertex& v = mesh.vertices[i];
        float n = ValueNoise(v.px / 7.0f + seed % 97, v.pz / 7.0f + v.py / 9.0f, seed);
        float grime = 0.78f + 0.3f * n;
        float patch = ValueNoise(v.px / 4.0f, v.pz / 4.0f, seed + 3u);
        float up = SmoothStep(0.2f, 0.8f, v.ny) * moss * (0.5f + 0.7f * patch);
        float r = ((v.color >> 16) & 0xFF) / 255.0f * grime;
        float g = ((v.color >> 8) & 0xFF) / 255.0f * grime;
        float b = (v.color & 0xFF) / 255.0f * grime;
        r = Lerp(r, r * 0.5f, up);
        g = Lerp(g, g * 0.78f, up);
        b = Lerp(b, b * 0.42f, up);
        v.color = PackARGB(r, g, b, ((v.color >> 24) & 0xFF) / 255.0f);
    }
}

// A rectangle of a plane divided into cards no larger than tile x tile metres, each mapped to the whole texture
// rectangle (the last row and column take part of it), so a texture that tiles keeps its scale on big faces.
// corner is the bottom-left seen from the front, across and up span the face.
static void AddTiledFace(MeshData& mesh, const Vec3& corner, const Vec3& across, const Vec3& up, const UvRect& r,
                         float tile, uint32_t color)
{
    float w = Length(across);
    float h = Length(up);
    if (g_far)
        tile *= FAR_TILE_SCALE;
    int nu = static_cast<int>(w / tile - 0.01f) + 1;
    int nv = static_cast<int>(h / tile - 0.01f) + 1;
    Vec3 du = across * (1.0f / w);
    Vec3 dv = up * (1.0f / h);
    for (int j = 0; j < nv; j++) {
        float y0 = j * tile;
        float y1 = Min((j + 1) * tile, h);
        for (int i = 0; i < nu; i++) {
            float x0 = i * tile;
            float x1 = Min((i + 1) * tile, w);
            UvRect uv = {r.u0, r.v1 - (r.v1 - r.v0) * (y1 - y0) / tile, r.u0 + (r.u1 - r.u0) * (x1 - x0) / tile, r.v1};
            AddCard(mesh, corner + du * x0 + dv * y0, corner + du * x1 + dv * y0, corner + du * x1 + dv * y1,
                    corner + du * x0 + dv * y1, uv, color, false);
        }
    }
}

// A box of tiled faces (sides and top; the bottom is never seen), axis-aligned in local space.
static void AddTiledBox(MeshData& mesh, const Vec3& c, const Vec3& half, const UvRect& r, float tile, uint32_t color,
                        float topTile = 0.0f)
{
    Vec3 hx(half.x, 0, 0);
    Vec3 hy(0, half.y, 0);
    Vec3 hz(0, 0, half.z);
    Vec3 bottom = c - hy;
    AddTiledFace(mesh, bottom - hx + hz, hx * 2.0f, hy * 2.0f, r, tile, color);
    AddTiledFace(mesh, bottom + hx - hz, hx * -2.0f, hy * 2.0f, r, tile, color);
    AddTiledFace(mesh, bottom + hx + hz, hz * -2.0f, hy * 2.0f, r, tile, color);
    AddTiledFace(mesh, bottom - hx - hz, hz * 2.0f, hy * 2.0f, r, tile, color);
    AddTiledFace(mesh, c + hy - hx + hz, hx * 2.0f, hz * -2.0f, r, topTile > 0.0f ? topTile : tile, color);
}

// A box turned about Y by yaw and tipped by tilt about its local X (fallen blocks, slumped walls).
static void AddTurnedBox(MeshData& mesh, const Vec3& c, const Vec3& half, float yaw, float tilt, const UvRect& r,
                         uint32_t color)
{
    MeshData box;
    AddBox(box, Vec3(), half, r, color);
    Append(mesh, box, MatRotate(QuatAxisAngle(Vec3(1, 0, 0), tilt)) * MatRotate(QuatAxisAngle(Vec3(0, 1, 0), yaw)) *
                          MatTranslate(c));
}

// Pushes vertices out along their normals by noise (weathered, lumpy stone), then gives every face its own normal.
static void Erode(MeshData& part, uint32_t seed, float amount)
{
    for (Vertex& v : part.vertices) {
        float n = Fbm(v.px * 0.35f + seed % 31, v.py * 0.35f + v.pz * 0.2f, 2, seed) - 0.5f;
        v.px += v.nx * n * amount;
        v.py += v.ny * n * amount;
        v.pz += v.nz * n * amount;
    }
    Flatten(part);
}

// An iron torch bracket or brazier bowl whose flame sits at `flame` (the fire itself is the game's billboard).
static void AddTorchHolder(MeshData& mesh, const Vec3& flame, bool brazier)
{
    UvRect iron = PropSwatchUv(PS_INK);
    if (brazier) {
        AddTube(mesh, flame + Vec3(0, -2.0f, 0), flame + Vec3(0, -0.7f, 0), 0.25f, 0.2f, 5, iron, WHITE, false);
        AddTube(mesh, flame + Vec3(0, -0.8f, 0), flame + Vec3(0, -0.1f, 0), 0.5f, 0.9f, 7, iron, WHITE, true);
        return;
    }
    AddTube(mesh, flame + Vec3(0, -1.6f, 0), flame + Vec3(0, -0.45f, 0), 0.08f, 0.08f, 4, iron, WHITE, false);
    AddTube(mesh, flame + Vec3(0, -0.5f, 0), flame + Vec3(0, -0.05f, 0), 0.12f, 0.28f, 5, iron, WHITE, true);
}

// --- Builders: vegetation

// A bent two-sided leaf strip through count points with widths, mapped to an atlas card (base at v1, tip at v0).
static void AddLeaf(MeshData& mesh, const Vec3* pts, const float* widths, int count, const Vec3& side,
                    const UvRect& uv, uint32_t color)
{
    for (int face = 0; face < 2; face++) {
        int base = static_cast<int>(mesh.vertices.size());
        for (int i = 0; i < count; i++) {
            Vec3 along = Normalize(i + 1 < count ? pts[i + 1] - pts[i] : pts[i] - pts[i - 1]);
            Vec3 n = Normalize(Cross(side, along));
            if (face == 1)
                n = -n;
            float v = uv.v1 + (uv.v0 - uv.v1) * static_cast<float>(i) / (count - 1);
            AddVertex(mesh, pts[i] - side * widths[i], n, uv.u0, v, color);
            AddVertex(mesh, pts[i] + side * widths[i], n, uv.u1, v, color);
        }
        for (int i = 0; i + 1 < count; i++) {
            int a = base + i * 2;
            if (face == 0)
                AddQuad(mesh, a, a + 1, a + 3, a + 2);
            else
                AddQuad(mesh, a, a + 2, a + 3, a + 1);
        }
    }
}

// Normals of vertices from first turned mostly up, so foliage takes the baked light evenly (no black undersides).
static void LiftNormals(MeshData& mesh, int first, float keep)
{
    for (size_t v = first; v < mesh.vertices.size(); v++) {
        Vertex& vx = mesh.vertices[v];
        Vec3 n = Normalize(Vec3(vx.nx * keep, 1.0f, vx.nz * keep));
        vx.nx = n.x;
        vx.ny = n.y;
        vx.nz = n.z;
    }
}

// A palm up close: a curved, ringed trunk thickening at the foot and a crown of arching pinnate fronds (young ones
// raised, old ones drooping, one or two dead and hanging brown).
static void BuildPalm(MeshData& mesh, const PropPlace& p)
{
    Rng rng(p.seed);
    float h = p.scale;
    Vec3 base(p.x, p.y, p.z);
    Vec3 lean(FastCos(p.yaw), 0.0f, FastSin(p.yaw));
    float bend = p.lean * h;
    auto trunk = [&](float t) {
        return base + Vec3(0, h * t, 0) + lean * (bend * t * t);
    };
    AddSweep(
        mesh, 4, 5, trunk,
        [](float t) {
            return Lerp(0.38f, 0.17f, t) + 0.1f * SmoothStep(0.15f, 0.0f, t);
        },
        PropRect(PX_TRUNK), 0xFFB8B0A0u);
    Vec3 top = trunk(1.0f);
    int first = static_cast<int>(mesh.vertices.size());
    constexpr int FRONDS = 9;
    float turn = rng.Range(0.0f, PI);
    for (int k = 0; k < FRONDS; k++) {
        float a = turn + k * 2.0f * PI / FRONDS + rng.Range(-0.2f, 0.2f);
        Vec3 dir(FastCos(a), 0.0f, FastSin(a));
        Vec3 side = Normalize(Cross(Vec3(0, 1, 0), dir));
        // Rise then droop: young fronds (k small) stand higher, old ones hang; the last may be dead.
        float age = static_cast<float>(k % 3) / 2.0f + rng.Range(-0.1f, 0.1f);
        bool dead = k == FRONDS - 1 && (p.seed & 1);
        float length = h * rng.Range(0.36f, 0.46f);
        float rise = Lerp(0.5f, -0.1f, age) * length;
        float droop = Lerp(0.15f, 0.75f, age) * length;
        if (dead) {
            rise = -0.2f * length;
            droop = 1.1f * length;
        }
        Vec3 pts[4] = {top, top + dir * (0.32f * length) + Vec3(0, rise, 0),
                       top + dir * (0.68f * length) + Vec3(0, rise * 0.8f - droop * 0.45f, 0),
                       top + dir * (0.92f * length) + Vec3(0, rise * 0.5f - droop, 0)};
        float widths[4] = {0.1f * length, 0.21f * length, 0.18f * length, 0.07f * length};
        uint32_t tint = dead ? 0xFFB09068u : PackARGB(rng.Range(0.85f, 1.0f), rng.Range(0.92f, 1.0f), 0.9f);
        AddLeaf(mesh, pts, widths, 4, side, PropRect(PX_FROND), tint);
    }
    LiftNormals(mesh, first, 0.35f);
}

static void BuildBananaPlant(MeshData& mesh, const PropPlace& p)
{
    Rng rng(p.seed);
    float s = p.scale;
    Vec3 base(p.x, p.y, p.z);
    Vec3 top = base + Vec3(0, 2.4f * s, 0);
    AddTube(mesh, base, top, 0.18f * s, 0.13f * s, 4, PropSwatchUv(PS_WHITE), 0xFF4A5E30u, false);
    for (int i = 0; i < 4; i++) {
        float a = p.yaw + i * 2.0f * PI / 4.0f + rng.Range(-0.3f, 0.3f);
        Vec3 dir(FastCos(a), 0.0f, FastSin(a));
        Vec3 side = Normalize(Cross(Vec3(0, 1, 0), dir));
        Vec3 pts[3] = {top - Vec3(0, 0.3f, 0), top + dir * (1.1f * s) + Vec3(0, 0.6f * s, 0),
                       top + dir * (2.1f * s) + Vec3(0, 0.2f * s, 0)};
        float widths[3] = {0.12f * s, 0.42f * s, 0.15f * s};
        AddLeaf(mesh, pts, widths, 3, side, PropRect(PX_BANANA_LEAF), WHITE);
    }
    MeshData bunch;
    AddEllipsoid(bunch, Vec3(), Vec3(0.25f, 0.4f, 0.25f), 4, 2, PropSwatchUv(PS_WHITE), 0xFF5A6A2Eu);
    Append(mesh, bunch, MatTranslate(top + Vec3(0.3f * s, -0.7f * s, 0)));
}

// A jungle tree for the canopy: a pale buttressed trunk and a broad leafy crown of two crossed cards and one seen
// from above (billboard-cheap: 18 triangles), its normals lifted so the baked light is even.
// The trunk and the crown go to meshes of their own (either may be nullptr), for the layers (PropLayer).
static void BuildJungleTreeParts(MeshData* trunk, MeshData* crown, const PropPlace& p)
{
    Rng rng(p.seed);
    float h = p.scale;
    Vec3 base(p.x, p.y, p.z);
    float crownW = h * rng.Range(0.8f, 1.05f);
    float crownH = crownW * 0.5f;
    float crownBase = h - crownH * 0.8f;
    if (trunk != nullptr)
        AddTube(*trunk, base - Vec3(0, 1.0f, 0), base + Vec3(0, crownBase + crownH * 0.3f, 0), 0.06f * h, 0.03f * h,
                4, PropRect(PX_TRUNK), 0xFF9A9488u, false);
    if (crown == nullptr)
        return;
    MeshData& mesh = *crown;
    int first = static_cast<int>(mesh.vertices.size());
    uint32_t tint = PackARGB(rng.Range(0.82f, 1.0f), rng.Range(0.88f, 1.0f), rng.Range(0.8f, 0.95f));
    for (int k = 0; k < 2; k++) {
        float a = p.yaw + k * PI * 0.5f;
        Vec3 across(FastCos(a) * crownW * 0.5f, 0.0f, FastSin(a) * crownW * 0.5f);
        Vec3 lo = base + Vec3(0, crownBase, 0);
        Vec3 hi = base + Vec3(0, crownBase + crownH, 0);
        AddCard(mesh, lo - across, lo + across, hi + across, hi - across, PropRect(PX_CANOPY), tint, true);
    }
    float a = p.yaw + 0.4f;
    Vec3 e1(FastCos(a) * crownW * 0.45f, 0.0f, FastSin(a) * crownW * 0.45f);
    Vec3 e2(-e1.z, 0.0f, e1.x);
    Vec3 c = base + Vec3(0, crownBase + crownH * 0.62f, 0);
    AddCard(mesh, c - e1 - e2, c + e1 - e2, c + e1 + e2, c - e1 + e2, PropRect(PX_CANOPY_TOP), tint, false);
    LiftNormals(mesh, first, 0.3f);
}

static void BuildJungleTree(MeshData& mesh, const PropPlace& p)
{
    BuildJungleTreeParts(&mesh, &mesh, p);
}

// A boulder: a lumpy, smooth-shaded blob (noise on the radius, so the normals follow the lumps), rock texture.
static void BuildRock(MeshData& mesh, const PropPlace& p)
{
    MeshData rock;
    float seedX = static_cast<float>(p.seed % 97);
    UvRect r = PropRect(PX_ROCK);
    AddSurface(
        rock, 6, 4,
        [&](float s, float t) {
            float a = s * 2.0f * PI;
            float b = t * PI;
            Vec3 dir(FastSin(b) * FastSin(a), FastCos(b), FastSin(b) * FastCos(a));
            float lump = Fbm(dir.x * 1.6f + seedX, dir.z * 1.6f + dir.y * 1.3f, 3, p.seed);
            float k = 0.7f + 0.55f * lump;
            return Vec3(dir.x * k, dir.y * 0.7f * k, dir.z * 0.85f * k);
        },
        [&](float s, float t) {
            return Vec2{Lerp(r.u0, r.u1, s), Lerp(r.v0, r.v1, t)};
        },
        [&](float, float) {
            float warm = ((p.seed >> 3) % 7) / 6.0f;
            return PackARGB(0.82f + 0.1f * warm, 0.78f + 0.05f * warm, 0.72f);
        },
        SurfaceOptions{true, true});
    Append(mesh, rock, MatScale(Vec3(p.scale, p.scale, p.scale)) * PlaceMatrix(p));
}

// --- Builders: the harbour town

// Four walls of a w x d box, wall height wh, mapped to a wall texture whose left half holds a door (the front
// wall, facing +Z, shows it; the others only the window half).
static void AddWalls(MeshData& mesh, float w, float d, float wh, uint32_t color, const AtlasRect& rect = PX_WALL)
{
    UvRect r = PropRect(rect);
    float hw = w * 0.5f;
    float hd = d * 0.5f;
    Vec3 corners[4] = {Vec3(-hw, 0, hd), Vec3(hw, 0, hd), Vec3(hw, 0, -hd), Vec3(-hw, 0, -hd)};
    for (int i = 0; i < 4; i++) {
        Vec3 a = corners[i];
        Vec3 b = corners[(i + 1) % 4];
        UvRect wr = i == 0 ? r : UvRect{r.u0 + (r.u1 - r.u0) * 0.5f, r.v0, r.u1, r.v1};
        AddCard(mesh, a, b, b + Vec3(0, wh, 0), a + Vec3(0, wh, 0), wr, color, false);
    }
}

// Roof colours: faded clay tiles, and corrugated iron (light, the rust is in the texture).
constexpr uint32_t ROOF_CLAY = 0xFFA8705Au;
constexpr uint32_t ROOF_IRON = 0xFFD8D4CCu;

// Hip roof over a w x d box at height wh with an overhang; underside included.
static void AddHipRoof(MeshData& mesh, float w, float d, float wh, float rise, float overhang,
                       uint32_t color = ROOF_CLAY, const AtlasRect& rect = PX_ROOF)
{
    UvRect r = PropRect(rect);
    float hw = w * 0.5f + overhang;
    float hd = d * 0.5f + overhang;
    float ridge = Max(hw - hd, 0.0f);
    Vec3 e0(-hw, wh - 0.2f, hd);
    Vec3 e1(hw, wh - 0.2f, hd);
    Vec3 e2(hw, wh - 0.2f, -hd);
    Vec3 e3(-hw, wh - 0.2f, -hd);
    Vec3 r0(-ridge, wh + rise, 0);
    Vec3 r1(ridge, wh + rise, 0);
    AddCard(mesh, e0, e1, r1, r0, r, color, false);
    AddCard(mesh, e2, e3, r0, r1, r, color, false);
    UvRect tri = {r.u0 + (r.u1 - r.u0) * 0.25f, r.v0, r.u0 + (r.u1 - r.u0) * 0.75f, r.v1};
    Vec3 n1 = Normalize(Cross(e2 - e1, r1 - e1));
    int a = AddVertex(mesh, e1, n1, tri.u0, tri.v1, color);
    int b = AddVertex(mesh, e2, n1, tri.u1, tri.v1, color);
    int c = AddVertex(mesh, r1, n1, (tri.u0 + tri.u1) * 0.5f, tri.v0, color);
    AddTriangle(mesh, a, b, c);
    Vec3 n3 = Normalize(Cross(e0 - e3, r0 - e3));
    a = AddVertex(mesh, e3, n3, tri.u0, tri.v1, color);
    b = AddVertex(mesh, e0, n3, tri.u1, tri.v1, color);
    c = AddVertex(mesh, r0, n3, (tri.u0 + tri.u1) * 0.5f, tri.v0, color);
    AddTriangle(mesh, a, b, c);
    AddCard(mesh, e3, e2, e1, e0, PropSwatchUv(PS_DARK_WOOD), WHITE, false);
}

// Muted wall tints: dirty lime, ochre wash, grey, faded sea green, sooty.
static const uint32_t WALL_TINTS[5] = {0xFFE0D8C6u, 0xFFD8C08Eu, 0xFFB8B4AAu, 0xFFA8B8A8u, 0xFFC8B8A0u};

// A small house: timber or lime plaster on a stone footing, under clay tiles or corrugated iron, some with a lean-to
// porch on posts.
static void BuildHut(MeshData& mesh, const PropPlace& p)
{
    Rng rng(p.seed);
    MeshData hut;
    float w = rng.Range(5.5f, 8.0f) * p.scale;
    float d = rng.Range(4.5f, 6.0f) * p.scale;
    float wh = (rng.Uniform() < 0.3f ? 5.6f : 3.3f) * (0.6f + 0.4f * p.scale);
    AddBox(hut, Vec3(0, -0.4f, 0), Vec3(w * 0.5f + 0.25f, 0.6f, d * 0.5f + 0.25f), PropRect(PX_STONE), 0xFFA8A090u);
    bool timber = (p.seed >> 2) % 5 < 3;
    AddWalls(hut, w, d, wh, timber ? 0xFFD0C8B8u : WALL_TINTS[p.seed % 5], timber ? PX_TIMBER : PX_WALL);
    bool iron = (p.seed >> 5) % 2 == 0;
    static const uint32_t CLAY[3] = {ROOF_CLAY, 0xFF8A5A48u, 0xFF9A8A7Au};
    AddHipRoof(hut, w, d, wh, rng.Range(1.4f, 2.2f), 0.75f, iron ? ROOF_IRON : CLAY[(p.seed >> 6) % 3],
               iron ? PX_CORRUGATED : PX_ROOF);
    if (rng.Uniform() < 0.5f) {
        UvRect post = PropSwatchUv(PS_DARK_WOOD);
        AddTube(hut, Vec3(-w * 0.3f, 0, d * 0.5f + 1.4f), Vec3(-w * 0.3f, 2.4f, d * 0.5f + 1.4f), 0.1f, 0.1f, 4, post,
                WHITE, false);
        AddTube(hut, Vec3(w * 0.3f, 0, d * 0.5f + 1.4f), Vec3(w * 0.3f, 2.4f, d * 0.5f + 1.4f), 0.1f, 0.1f, 4, post,
                WHITE, false);
        Vec3 a(-w * 0.4f, 2.4f, d * 0.5f + 1.7f);
        Vec3 b(w * 0.4f, 2.4f, d * 0.5f + 1.7f);
        Vec3 up(0, 0.9f, -1.7f);
        AddCard(hut, a, b, b + up, a + up, PropRect(PX_CORRUGATED), ROOF_IRON, true);
    }
    Append(mesh, hut, PlaceMatrix(p));
}

// A warehouse: corrugated iron walls and roof on a stone footing, crates and drums by the door.
static void BuildWarehouse(MeshData& mesh, const PropPlace& p)
{
    MeshData shed;
    float w = 16.0f;
    float d = 10.0f;
    float wh = 6.0f;
    AddBox(shed, Vec3(0, -0.5f, 0), Vec3(w * 0.5f + 0.3f, 0.8f, d * 0.5f + 0.3f), PropRect(PX_STONE), 0xFFA8A090u);
    AddWalls(shed, w, d, wh, 0xFFC8C0B0u, PX_TIMBER);
    AddHipRoof(shed, w, d, wh, 3.0f, 0.9f, ROOF_IRON, PX_CORRUGATED);
    for (int i = 0; i < 3; i++)
        AddBox(shed, Vec3(-5.0f + i * 1.7f, 0.75f, d * 0.5f + 1.5f), Vec3(0.75f, 0.75f, 0.75f), PropRect(PX_CRATE),
               WHITE);
    AddBox(shed, Vec3(-4.2f, 2.25f, d * 0.5f + 1.5f), Vec3(0.75f, 0.75f, 0.75f), PropRect(PX_CRATE), WHITE);
    for (int i = 0; i < 3; i++)
        AddTube(shed, Vec3(3.0f + i * 1.0f, 0.0f, d * 0.5f + 1.2f), Vec3(3.0f + i * 1.0f, 1.3f, d * 0.5f + 1.2f), 0.45f,
                0.45f, 7, PropRect(PX_PAINTED), 0xFF6A3A2Au, true);
    Append(mesh, shed, PlaceMatrix(p));
}

// A flag on a pole: the pole from foot up height metres, the flag streaming along dir.
static void AddFlagPole(MeshData& mesh, const Vec3& foot, float height, const Vec3& dir, const AtlasRect& flag)
{
    AddTube(mesh, foot, foot + Vec3(0, height, 0), 0.12f, 0.08f, 4, PropSwatchUv(PS_WHITE), 0xFF8A8478u, false);
    Vec3 mid = foot + Vec3(0, height - 1.1f, 0);
    Vec3 pts[3] = {mid + dir * 0.1f, mid + dir * 1.8f + Vec3(0, -0.15f, 0), mid + dir * 3.4f + Vec3(0, 0.05f, 0)};
    float widths[3] = {0.95f, 0.95f, 0.9f};
    AddLeaf(mesh, pts, widths, 3, Vec3(0, 1, 0), PropRect(flag), WHITE);
}

// A washing line: two posts, a sagging line and a row of worn, faded clothes.
static void BuildWashing(MeshData& mesh, const PropPlace& p)
{
    Rng rng(p.seed);
    MeshData line;
    float half = 5.0f;
    UvRect white = PropSwatchUv(PS_WHITE);
    for (int side = -1; side <= 1; side += 2)
        AddTube(line, Vec3(side * half, 0, 0), Vec3(side * half, 2.6f, 0), 0.07f, 0.06f, 4, PropSwatchUv(PS_DARK_WOOD),
                WHITE, false);
    AddTube(line, Vec3(-half, 2.5f, 0), Vec3(half, 2.5f, 0), 0.02f, 0.02f, 3, PropSwatchUv(PS_INK), WHITE, false);
    static const uint32_t CLOTHES[6] = {0xFFD8D2C4u, 0xFF7A3A30u, 0xFF4A5A6Au, 0xFFB8A478u, 0xFF5A6A4Au,
                                        0xFF8A7A6Au};
    for (int i = 0; i < 6; i++) {
        float x = -half + 1.0f + i * 1.6f;
        float w = rng.Range(0.5f, 0.75f);
        float hgt = rng.Range(0.7f, 1.2f);
        float sag = 0.12f * (1.0f - (x / half) * (x / half));
        Vec3 a(x - w, 2.5f - sag - hgt, 0.0f);
        Vec3 b(x + w, 2.5f - sag - hgt, 0.0f);
        Vec3 c(x + w, 2.5f - sag, 0.0f);
        Vec3 d(x - w, 2.5f - sag, 0.0f);
        AddCard(line, a, b, c, d, white, CLOTHES[(p.seed + i * 7) % 6], true);
    }
    Append(mesh, line, PlaceMatrix(p));
}

// A tall harbour house of two or three storeys: lime-washed or timber upper floor over a plaster ground floor, a
// balcony, clay or iron roof, a chimney.
static void BuildTownhouse(MeshData& mesh, const PropPlace& p)
{
    Rng rng(p.seed);
    MeshData house;
    float w = rng.Range(9.0f, 12.0f);
    float d = rng.Range(8.0f, 10.0f);
    float wh = rng.Uniform() < 0.5f ? 8.5f : 11.5f;
    AddBox(house, Vec3(0, -0.4f, 0), Vec3(w * 0.5f + 0.3f, 0.7f, d * 0.5f + 0.3f), PropRect(PX_STONE), 0xFFA8A090u);
    AddWalls(house, w, d, wh * 0.5f, WALL_TINTS[p.seed % 5]);
    MeshData upper;
    bool timber = (p.seed >> 3) % 3 == 0;
    AddWalls(upper, w, d, wh * 0.5f, timber ? 0xFFC8C0B0u : WALL_TINTS[(p.seed + 2) % 5], timber ? PX_TIMBER : PX_WALL);
    Append(house, upper, MatTranslate(Vec3(0, wh * 0.5f, 0)));
    AddBox(house, Vec3(0, wh * 0.5f, d * 0.5f + 0.7f), Vec3(w * 0.4f, 0.12f, 0.7f), PropRect(PX_PLANKS), WHITE);
    bool iron = (p.seed >> 5) % 3 == 0;
    AddHipRoof(house, w, d, wh, rng.Range(2.4f, 3.2f), 0.6f, iron ? ROOF_IRON : ROOF_CLAY,
               iron ? PX_CORRUGATED : PX_ROOF);
    if ((p.seed >> 7) % 3 == 0)
        AddFlagPole(house, Vec3(w * 0.3f, wh + 1.0f, 0.0f), 5.0f, Vec3(1, 0, 0), PX_TOWN_FLAG);
    Vec3 chimney(-w * 0.25f, wh + 1.6f, -d * 0.2f);
    AddBox(house, chimney, Vec3(0.5f, 1.6f, 0.5f), PropRect(PX_STONE), 0xFF6A5E52u);
    Append(mesh, house, PlaceMatrix(p));
}

// A cargo crane on the quay: a riveted iron lattice tower (four legs and cross braces), the machinery house, a jib
// and a hanging hook, painted dark and rusting.
static void AddCrane(MeshData& mesh, const Vec3& base, float yaw)
{
    MeshData crane;
    UvRect paint = PropRect(PX_PAINTED);
    uint32_t iron = 0xFF4A3A30u;
    AddBox(crane, Vec3(0, 0.6f, 0), Vec3(2.2f, 0.6f, 2.2f), PropRect(PX_STONE), 0xFF9A9488u);
    for (int leg = 0; leg < 4; leg++) {
        float sx = leg % 2 == 0 ? -1.0f : 1.0f;
        float sz = leg < 2 ? -1.0f : 1.0f;
        AddTube(crane, Vec3(sx * 1.6f, 1.2f, sz * 1.6f), Vec3(sx * 0.8f, 14.5f, sz * 0.8f), 0.14f, 0.12f, 4, paint,
                iron, false);
    }
    for (int level = 0; level < 4; level++) {
        float y0 = 1.2f + level * 3.3f;
        float y1 = y0 + 3.3f;
        float r0 = 1.6f - level * 0.2f;
        float r1 = r0 - 0.2f;
        for (int face = 0; face < 4; face++) {
            Vec3 a0 = face % 2 == 0 ? Vec3(-r0, y0, (face < 2 ? -r0 : r0)) : Vec3((face < 2 ? -r0 : r0), y0, -r0);
            Vec3 b1 = face % 2 == 0 ? Vec3(r1, y1, (face < 2 ? -r1 : r1)) : Vec3((face < 2 ? -r1 : r1), y1, r1);
            AddTube(crane, a0, b1, 0.07f, 0.07f, 3, paint, iron, false);
        }
    }
    AddBox(crane, Vec3(0, 15.6f, -1.6f), Vec3(1.4f, 1.1f, 1.8f), PropRect(PX_CORRUGATED), ROOF_IRON);
    AddTube(crane, Vec3(-0.4f, 16.2f, 1.0f), Vec3(-0.1f, 18.5f, 16.0f), 0.18f, 0.12f, 4, paint, iron, false);
    AddTube(crane, Vec3(0.4f, 16.2f, 1.0f), Vec3(0.1f, 18.5f, 16.0f), 0.18f, 0.12f, 4, paint, iron, false);
    AddTube(crane, Vec3(0, 18.4f, 15.5f), Vec3(0, 8.0f, 15.5f), 0.05f, 0.05f, 3, PropSwatchUv(PS_INK), WHITE, false);
    AddBox(crane, Vec3(0, 7.6f, 15.5f), Vec3(0.4f, 0.4f, 0.4f), PropSwatchUv(PS_INK), WHITE);
    Append(mesh, crane, MatRotate(QuatAxisAngle(Vec3(0, 1, 0), yaw)) * MatTranslate(base));
}

// The waterfront: a stone quay along the shore with a timber edge on piles, two cranes, crates, drums, rope coils
// and iron bollards.
static void BuildWharf(MeshData& mesh, const PropPlace& p)
{
    MeshData wharf;
    int first = static_cast<int>(wharf.vertices.size());
    AddTiledBox(wharf, Vec3(0, -1.6f, 1.0f), Vec3(85.0f, 3.3f, 4.0f), PropRect(PX_STONE), STONE_TILE, 0xFFB0AA9Cu);
    Weather(wharf, first, p.seed, 0.3f);
    AddBox(wharf, Vec3(0, 1.45f, 6.6f), Vec3(85.0f, 0.25f, 1.6f), PropRect(PX_PLANKS), WHITE);
    for (int i = 0; i < 18; i++)
        AddTube(wharf, Vec3(-84.0f + i * 9.9f, -5.0f, 8.0f), Vec3(-84.0f + i * 9.9f, 1.6f, 8.0f), 0.28f, 0.28f, 4,
                PropSwatchUv(PS_DARK_WOOD), WHITE, false);
    for (int side = -1; side <= 1; side += 2)
        AddCrane(wharf, Vec3(side * 30.0f, 1.7f, 2.0f), side > 0 ? 0.3f : -0.3f);
    for (int i = 0; i < 6; i++) {
        float x = -60.0f + i * 22.0f;
        AddBox(wharf, Vec3(x, 2.6f, 0.0f), Vec3(0.9f, 0.9f, 0.9f), PropRect(PX_CRATE), WHITE);
        AddBox(wharf, Vec3(x + 2.0f, 2.6f, 0.2f), Vec3(0.9f, 0.9f, 0.9f), PropRect(PX_CRATE), WHITE);
        AddBox(wharf, Vec3(x + 1.0f, 4.4f, 0.1f), Vec3(0.9f, 0.9f, 0.9f), PropRect(PX_CRATE), WHITE);
        AddTube(wharf, Vec3(x + 5.0f, 1.7f, 1.5f), Vec3(x + 5.0f, 3.0f, 1.5f), 0.45f, 0.45f, 7, PropRect(PX_PAINTED),
                i % 2 ? 0xFF5A2A20u : 0xFF3A3E36u, true);
        MeshData coil;
        AddTorus(coil, 0.6f, 0.18f, 8, 3, PropSwatchUv(PS_ROPE), WHITE);
        Append(wharf, coil, Place(Vec3(x + 8.0f, 1.9f, 5.5f), 0.0f, PI * 0.5f, 0.0f));
    }
    for (int i = 0; i < 9; i++)
        AddTube(wharf, Vec3(-80.0f + i * 20.0f, 1.7f, 7.4f), Vec3(-80.0f + i * 20.0f, 2.4f, 7.4f), 0.3f, 0.36f, 6,
                PropSwatchUv(PS_INK), WHITE, true);
    Append(mesh, wharf, PlaceMatrix(p));
}

// A coastal steamer moored along the pier (bow toward the place's +Z): a black riveted hull with a red-brown boot
// top and rust runs, a weathered deck house, a black funnel with a rust band, two masts, deck cargo. About 46 m.
static void BuildShip(MeshData& mesh, const PropPlace& p)
{
    MeshData ship;
    float length = 46.0f;
    float beam = 4.6f;
    float depth = 5.0f;
    UvRect painted = PropRect(PX_PAINTED);
    AddSurface(
        ship, 10, 8,
        [&](float s, float t) {
            float z = (t - 0.5f) * length;
            float k = 1.0f - FastPow(Abs(t - 0.4f) / 0.6f, 3.0f);
            float a = (s - 0.5f) * PI;
            return Vec3(beam * k * FastSin(a), 3.2f - depth * FastCos(a) * (0.5f + 0.5f * k), z);
        },
        [&](float s, float t) {
            return MapUv(painted, t * 1.0f, Abs(s - 0.5f) * 2.0f);
        },
        [&](float s, float) {
            float down = Abs(s - 0.5f);
            return down < 0.2f ? 0xFF6A2A22u : (down > 0.44f ? 0xFF8A7E6Eu : 0xFF3A3634u);
        },
        SurfaceOptions{true, false});
    AddBox(ship, Vec3(0, 3.2f, 0), Vec3(beam * 0.92f, 0.1f, length * 0.42f), PropRect(PX_PLANKS), WHITE);
    AddBox(ship, Vec3(0, 5.2f, -4.0f), Vec3(3.2f, 2.0f, 6.0f), painted, 0xFFC8C0B0u);
    AddBox(ship, Vec3(0, 7.6f, -6.0f), Vec3(2.6f, 0.5f, 2.6f), painted, 0xFF8A8478u);
    AddTube(ship, Vec3(0, 7.0f, -1.0f), Vec3(0, 11.2f, -1.0f), 1.3f, 1.2f, 8, painted, 0xFF2A2624u, false);
    AddTube(ship, Vec3(0, 11.2f, -1.0f), Vec3(0, 12.1f, -1.0f), 1.22f, 1.22f, 8, painted, 0xFF7A3A22u, false);
    AddTube(ship, Vec3(0, 12.1f, -1.0f), Vec3(0, 13.6f, -1.0f), 1.22f, 1.25f, 8, painted, 0xFF1A1816u, true);
    AddTube(ship, Vec3(0, 3.2f, 14.0f), Vec3(0, 16.0f, 14.0f), 0.25f, 0.15f, 4, PropSwatchUv(PS_DARK_WOOD), WHITE,
            false);
    AddTube(ship, Vec3(0, 3.2f, -16.0f), Vec3(0, 14.0f, -16.0f), 0.25f, 0.15f, 4, PropSwatchUv(PS_DARK_WOOD), WHITE,
            false);
    AddTube(ship, Vec3(0, 16.0f, 14.0f), Vec3(0, 13.6f, -1.0f), 0.03f, 0.03f, 3, PropSwatchUv(PS_INK), WHITE, false);
    AddTube(ship, Vec3(0, 13.6f, -1.0f), Vec3(0, 14.0f, -16.0f), 0.03f, 0.03f, 3, PropSwatchUv(PS_INK), WHITE, false);
    for (int i = 0; i < 4; i++)
        AddBox(ship, Vec3((i % 2) * 2.0f - 1.0f, 4.1f, 6.0f + (i / 2) * 2.2f), Vec3(0.9f, 0.9f, 0.9f),
               PropRect(PX_CRATE), WHITE);
    AddFlagPole(ship, Vec3(0, 3.2f, -21.0f), 4.0f, Vec3(0, 0, -1), PX_TOWN_FLAG);
    Append(mesh, ship, PlaceMatrix(p));
}

// The town's church: a stone nave under clay tiles and a square stone bell tower with a pyramid cap.
static void BuildChurch(MeshData& mesh, const PropPlace& p)
{
    MeshData church;
    AddBox(church, Vec3(0, -0.6f, 0), Vec3(6.6f, 0.9f, 10.6f), PropRect(PX_STONE), 0xFFA8A090u);
    MeshData nave;
    AddTiledBox(nave, Vec3(0, 3.5f, 0), Vec3(10.0f, 3.5f, 6.0f), PropRect(PX_STONE), STONE_TILE, 0xFFC8C0AEu);
    AddHipRoof(nave, 20.0f, 12.0f, 7.0f, 4.0f, 0.8f);
    Append(church, nave, MatRotate(QuatAxisAngle(Vec3(0, 1, 0), PI * 0.5f)));
    MeshData tower;
    AddTiledBox(tower, Vec3(0, 8.5f, 0), Vec3(2.5f, 8.5f, 2.5f), PropRect(PX_STONE), STONE_TILE, 0xFFC8C0AEu);
    AddBox(tower, Vec3(0, 14.5f, 2.55f), Vec3(0.8f, 1.4f, 0.05f), PropSwatchUv(PS_INK), WHITE);
    AddBox(tower, Vec3(2.55f, 14.5f, 0), Vec3(0.05f, 1.4f, 0.8f), PropSwatchUv(PS_INK), WHITE);
    AddBox(tower, Vec3(-2.55f, 14.5f, 0), Vec3(0.05f, 1.4f, 0.8f), PropSwatchUv(PS_INK), WHITE);
    AddHipRoof(tower, 5.0f, 5.0f, 17.0f, 4.5f, 0.5f, 0xFF8A5A48u);
    Append(church, tower, MatTranslate(Vec3(0, 0, 12.5f)));
    Weather(church, 0, p.seed, 0.4f);
    Append(mesh, church, PlaceMatrix(p));
}

// A pier from the shore out over the water (along the place's +Z after rotation).
static void BuildDock(MeshData& mesh, const PropPlace& p)
{
    MeshData dock;
    float length = 40.0f * p.scale;
    AddBox(dock, Vec3(0, 1.3f, length * 0.5f - 6.0f), Vec3(2.0f, 0.2f, length * 0.5f), PropRect(PX_PLANKS), WHITE);
    int posts = static_cast<int>(length / 6.0f) + 1;
    for (int i = 0; i < posts; i++) {
        float z = -6.0f + i * (length / (posts - 1));
        for (int side = -1; side <= 1; side += 2)
            AddTube(dock, Vec3(side * 1.8f, -5.0f, z), Vec3(side * 1.8f, 1.6f, z), 0.18f, 0.18f, 4,
                    PropSwatchUv(PS_DARK_WOOD), WHITE, false);
    }
    AddBox(dock, Vec3(0, 1.3f, length - 4.0f), Vec3(7.0f, 0.2f, 2.5f), PropRect(PX_PLANKS), WHITE);
    for (int side = -1; side <= 1; side += 2)
        AddTube(dock, Vec3(side * 6.0f, 1.5f, length - 4.0f), Vec3(side * 6.0f, 2.1f, length - 4.0f), 0.25f, 0.3f, 5,
                PropSwatchUv(PS_INK), WHITE, true);
    Append(mesh, dock, PlaceMatrix(p));
}

static void BuildBoat(MeshData& mesh, const PropPlace& p)
{
    static const uint32_t HULLS[5] = {0xFF6A3A30u, 0xFF3E5A5Au, 0xFFB8B0A0u, 0xFF2A2826u, 0xFF5A6A4Eu};
    uint32_t hullColor = HULLS[p.seed % 5];
    MeshData boat;
    float length = 9.0f;
    float beam = 1.4f;
    float depth = 1.3f;
    UvRect planks = PropRect(PX_PLANKS);
    AddSurface(
        boat, 8, 6,
        [&](float s, float t) {
            float z = (t - 0.5f) * length;
            float k = 1.0f - FastPow(Abs(t - 0.45f) / 0.55f, 2.2f);
            float a = (s - 0.5f) * PI;
            return Vec3(beam * k * FastSin(a), 0.8f - depth * FastCos(a) * (0.4f + 0.6f * k), z);
        },
        [&](float s, float t) {
            return MapUv(planks, s, t * 2.0f);
        },
        [&](float s, float) {
            return Abs(s - 0.5f) > 0.42f ? 0xFFB0A894u : hullColor;
        },
        SurfaceOptions{true, false});
    AddBox(boat, Vec3(0, 0.75f, 0), Vec3(beam * 0.8f, 0.05f, length * 0.38f), planks, WHITE);
    AddBox(boat, Vec3(0, 1.4f, 1.0f), Vec3(0.8f, 0.65f, 1.2f), PropRect(PX_TIMBER), 0xFFC0B8A8u);
    if (p.seed & 2)
        AddTube(boat, Vec3(0, 0.8f, -1.5f), Vec3(0, 7.0f, -1.5f), 0.1f, 0.07f, 4, PropSwatchUv(PS_DARK_WOOD), WHITE,
                false);
    Append(mesh, boat, MatScale(Vec3(p.scale, p.scale, p.scale)) * PlaceMatrix(p));
}

// The lighthouse: a tapering masonry tower, lime-washed and streaked by weather, with a corbelled gallery and iron
// railing, a glazed lantern in a black iron frame under a copper dome gone dark, and the keeper's stone cottage.
static void BuildLighthouse(MeshData& mesh, const PropPlace& p)
{
    MeshData tower;
    UvRect painted = PropRect(PX_PAINTED);
    uint32_t lime = 0xFFE4DED0u;
    std::vector<Vec2> shaft = {{2.25f, 19.6f}, {2.6f, 13.0f}, {3.0f, 6.0f}, {3.4f, -1.0f}};
    AddLathe(tower, shaft, 14, painted, lime, false);
    // Plinth and the gallery's corbel ring.
    AddTube(tower, Vec3(0, -1.0f, 0), Vec3(0, 1.0f, 0), 4.2f, 4.0f, 12, PropRect(PX_STONE), 0xFFA8A090u, true);
    AddTube(tower, Vec3(0, 19.2f, 0), Vec3(0, 20.0f, 0), 2.3f, 3.2f, 14, painted, 0xFFC8C2B4u, false);
    AddTube(tower, Vec3(0, 20.0f, 0), Vec3(0, 20.35f, 0), 3.2f, 3.2f, 14, PropSwatchUv(PS_INK), WHITE, true);
    // Lantern: glass between iron mullions, a black dome and a vent ball.
    AddTube(tower, Vec3(0, 20.35f, 0), Vec3(0, 21.0f, 0), 1.75f, 1.75f, 10, PropSwatchUv(PS_INK), WHITE, false);
    AddTube(tower, Vec3(0, 21.0f, 0), Vec3(0, 23.8f, 0), 1.7f, 1.7f, 10, PropSwatchUv(PS_LAMP), WHITE, false);
    for (int k = 0; k < 10; k++) {
        float a = k * 2.0f * PI / 10.0f;
        Vec3 at(FastCos(a) * 1.74f, 0.0f, FastSin(a) * 1.74f);
        AddTube(tower, at + Vec3(0, 21.0f, 0), at + Vec3(0, 23.8f, 0), 0.05f, 0.05f, 3, PropSwatchUv(PS_INK), WHITE,
                false);
    }
    std::vector<Vec2> dome = {{0.0f, 25.6f}, {1.0f, 25.2f}, {1.7f, 24.4f}, {1.95f, 23.8f}};
    AddLathe(tower, dome, 10, PropSwatchUv(PS_WHITE), 0xFF2E3430u, false);
    MeshData ball;
    AddEllipsoid(ball, Vec3(0, 26.0f, 0), Vec3(0.35f, 0.35f, 0.35f), 6, 3, PropSwatchUv(PS_INK), WHITE);
    Append(tower, ball);
    MeshData rail;
    AddTorus(rail, 3.1f, 0.05f, 16, 3, PropSwatchUv(PS_INK), WHITE);
    Append(tower, rail, Place(Vec3(0, 21.3f, 0), 0.0f, PI * 0.5f, 0.0f));
    for (int k = 0; k < 12; k++) {
        float a = k * 2.0f * PI / 12.0f;
        Vec3 at(FastCos(a) * 3.1f, 20.35f, FastSin(a) * 3.1f);
        AddTube(tower, at, at + Vec3(0, 0.95f, 0), 0.04f, 0.04f, 3, PropSwatchUv(PS_INK), WHITE, false);
    }
    // Door and two small windows up the shaft.
    AddBox(tower, Vec3(0, 2.0f, 3.25f), Vec3(0.7f, 1.2f, 0.12f), PropSwatchUv(PS_DARK_WOOD), WHITE);
    AddBox(tower, Vec3(0, 9.0f, 2.85f), Vec3(0.35f, 0.6f, 0.1f), PropSwatchUv(PS_INK), WHITE);
    AddBox(tower, Vec3(0, 15.0f, 2.45f), Vec3(0.35f, 0.6f, 0.1f), PropSwatchUv(PS_INK), WHITE);
    Append(mesh, tower, PlaceMatrix(p));
}

// The stone mole: a causeway of dressed blocks from the shore out along the place's +Z, a round platform for the
// lighthouse, tumbled blocks along both sides.
static void BuildMole(MeshData& mesh, const PropPlace& p)
{
    Rng rng(p.seed);
    MeshData mole;
    AddTiledBox(mole, Vec3(0, (MOLE_TOP - 8.0f) * 0.5f, MOLE_LENGTH * 0.5f), Vec3(5.0f, (MOLE_TOP + 8.0f) * 0.5f,
                MOLE_LENGTH * 0.5f + 1.0f), PropRect(PX_STONE), STONE_TILE, 0xFFB8B2A4u);
    AddTube(mole, Vec3(0, -8.0f, MOLE_LENGTH), Vec3(0, MOLE_TOP, MOLE_LENGTH), 9.0f, 8.5f, 14, PropRect(PX_STONE),
            0xFFB0AA9Cu, true);
    Weather(mole, 0, p.seed, 0.25f);
    Append(mesh, mole, PlaceMatrix(p));
    for (int i = 0; i < 10; i++) {
        float side = i % 2 == 0 ? -1.0f : 1.0f;
        float z = rng.Range(5.0f, MOLE_LENGTH - 5.0f);
        Vec3 local(side * rng.Range(5.0f, 7.0f), -0.5f, z);
        Vec3 w = TransformPoint(PlaceMatrix(p), local);
        PropPlace block = {PropKind::ROCK, w.x, w.y, w.z, rng.Range(0.0f, 6.28f), rng.Range(2.5f, 4.0f), 0.0f,
                           rng.Next()};
        BuildRock(mesh, block);
    }
}

// --- Builders: the canyon

// Tint of the strata texture on the arch at a point: broad lighter and darker reaches and a little warmth, so the
// repeat of the texture does not show.
static uint32_t StrataTint(const Vec3& p)
{
    float broad = Fbm(p.x / 400.0f, p.y / 150.0f + p.z / 400.0f, 2, 551u);
    float warm = ValueNoise(p.x / 250.0f + 7.0f, p.y / 120.0f, 553u);
    float k = 0.78f + 0.36f * broad;
    return PackARGB(k * (0.96f + 0.08f * warm), k, k * (1.02f - 0.08f * warm), 1.0f);
}

Vec3 CanyonArchPosition()
{
    return Vec3(ARCH_X, ARCH_UNDERSIDE * 0.5f, CanyonCenterZ(ARCH_X));
}

// A natural rock arch across the canyon: a lumpy, rounded rock tube on a half ellipse, thicker at its feet, whose
// legs sink into both walls. Smooth shading, the rock texture tinted like the beds.
static void BuildArch(MeshData& mesh, const PropPlace& p)
{
    float half = CanyonHalfWidth(p.x) + 110.0f;
    float legY = -20.0f;
    float apex = ARCH_UNDERSIDE + ARCH_THICKNESS * 0.8f;
    auto path = [&](float t) {
        float a = t * PI;
        return Vec3(p.x + 6.0f * FastSin(a * 2.0f), legY + (apex - legY) * FastSin(a), p.z - half * FastCos(a));
    };
    AddSurface(
        mesh, 10, 24,
        [&](float s, float t) {
            constexpr float E = 1e-3f;
            Vec3 tangent = Normalize(path(Clamp(t + E, 0.0f, 1.0f)) - path(Clamp(t - E, 0.0f, 1.0f)));
            Vec3 side = Normalize(Cross(Vec3(0, 1, 0), tangent));
            Vec3 up = Cross(tangent, side);
            float a = s * 2.0f * PI;
            float lump = Fbm(FastCos(a) * 1.5f + t * 9.0f, FastSin(a) * 1.5f + t * 5.0f, 3, p.seed);
            float r = ARCH_THICKNESS * (1.0f + 1.2f * Abs(FastCos(t * PI))) * (0.8f + 0.45f * lump);
            return path(t) + side * (FastCos(a) * r * 1.3f) + up * (FastSin(a) * r * 0.8f);
        },
        [&](float s, float t) {
            UvRect r = PropRect(PX_ROCK);
            return Vec2{Lerp(r.u0, r.u1, s), Lerp(r.v0, r.v1, Abs(t - 0.5f) * 2.0f)};
        },
        [&](float s, float t) {
            Vec3 at = path(t);
            return StrataTint(at + Vec3(s * 40.0f, 0.0f, 0.0f));
        },
        SurfaceOptions{false, true});
    // Creepers hanging from the arch's underside.
    Rng rng(p.seed);
    for (int i = 0; i < 8; i++) {
        float t = rng.Range(0.25f, 0.75f);
        Vec3 at = path(t) + Vec3(rng.Range(-8.0f, 8.0f), -ARCH_THICKNESS * 0.55f, 0.0f);
        float len = rng.Range(10.0f, 22.0f);
        Vec3 across(4.0f, 0.0f, rng.Range(-1.5f, 1.5f));
        AddCard(mesh, at - across - Vec3(0, len, 0), at + across - Vec3(0, len, 0), at + across, at - across,
                PropRect(PX_VINES), WHITE, true);
    }
}

// --- Builders: the ruins

// Creepers hanging down a face from its top edge (a to b along the edge, out = the face's outward normal).
static void AddCreepers(MeshData& mesh, const Vec3& a, const Vec3& b, const Vec3& out, float length)
{
    Vec3 lift = out * 0.08f;
    AddCard(mesh, a - Vec3(0, length, 0) + lift, b - Vec3(0, length, 0) + lift, b + lift, a + lift, PropRect(PX_VINES),
            WHITE, true);
}

// A stepped temple: five shrinking tiers of big dressed blocks, a stair up the front, a shrine on top with a dark
// door between two torches under a carved frieze; corners slumped, blocks tumbled at the foot, creepers and moss.
static void BuildTemple(MeshData& mesh, const PropPlace& p)
{
    Rng rng(p.seed);
    TempleShape s = TempleDims(p.scale);
    MeshData temple;
    UvRect stone = PropRect(PX_STONE);
    for (int i = 0; i < TEMPLE_TIERS; i++) {
        float half = TempleTierHalf(s, i);
        // The bottom tier reaches 6 m into the ground, so it sits on a slope.
        float y0 = i == 0 ? -6.0f : i * s.tier;
        float y1 = (i + 1) * s.tier;
        // Upper tiers slump a little off centre.
        Vec3 shift(rng.Range(-0.4f, 0.4f) * i * 0.3f, 0.0f, rng.Range(-0.4f, 0.4f) * i * 0.3f);
        AddTiledBox(temple, Vec3(0, (y0 + y1) * 0.5f, 0) + shift, Vec3(half, (y1 - y0) * 0.5f, half), stone,
                    STONE_TILE, STONE_GREY, 8.0f);
        // A carved band along the top of every tier's front and sides.
        for (int face = 0; face < 3; face++) {
            Vec3 out = face == 0 ? Vec3(0, 0, 1) : (face == 1 ? Vec3(1, 0, 0) : Vec3(-1, 0, 0));
            Vec3 along = Cross(Vec3(0, 1, 0), out);
            Vec3 c = out * (half + 0.06f) + Vec3(0, y1 - 0.9f * p.scale, 0) + shift;
            float bandH = 0.8f * p.scale;
            AddTiledFace(temple, c - along * half, along * (2.0f * half), Vec3(0, bandH, 0), PropRect(PX_CARVED),
                         bandH * 1.6f, STONE_GREY);
        }
        if (i > 0 && i < TEMPLE_TIERS - 1) {
            for (int k = 0; k < 2; k++) {
                float x = rng.Range(-half * 0.8f, half * 0.6f);
                AddCreepers(temple, Vec3(x, y1, half + 0.1f), Vec3(x + rng.Range(2.0f, 4.0f), y1, half + 0.1f),
                            Vec3(0, 0, 1), rng.Range(3.0f, s.tier * 1.6f));
            }
        }
    }
    // The stair: a flight up the front between low side walls, from the ground to the top tier.
    float stairHalf = 2.6f * p.scale;
    float topFront = TempleTierHalf(s, TEMPLE_TIERS - 1);
    // Far off, a few taller steps make the same flight.
    int steps = g_far ? 6 : 22;
    for (int k = 0; k < steps; k++) {
        float f0 = static_cast<float>(k) / steps;
        float f1 = static_cast<float>(k + 1) / steps;
        float z0 = Lerp(s.base + 3.0f * p.scale, topFront, f0);
        float y = s.top * f1;
        AddBox(temple, Vec3(0, (y - 3.0f) * 0.5f, (z0 + topFront) * 0.5f),
               Vec3(stairHalf, (y + 3.0f) * 0.5f, (z0 - topFront) * 0.5f + 0.01f), stone, STONE_GREY);
    }
    for (int side = -1; side <= 1; side += 2) {
        Vec3 a(side * (stairHalf + 0.5f), 0.0f, s.base + 3.0f * p.scale);
        Vec3 b(side * (stairHalf + 0.5f), s.top + 1.0f, topFront);
        AddTube(temple, a, b, 0.7f * p.scale, 0.7f * p.scale, 4, stone, STONE_DARK, false);
    }
    // The shrine: walls around a dark door, a heavy lintel, a stepped roof with a frieze.
    float top = s.top;
    float sh = s.shrineHalf;
    float sd = s.shrineDepth;
    float wallH = s.shrineHeight;
    float postHalf = (sh - s.doorHalf) * 0.5f;
    for (int side = -1; side <= 1; side += 2)
        AddTiledBox(temple, Vec3(side * (s.doorHalf + postHalf), top + wallH * 0.5f, sd - 0.6f),
                    Vec3(postHalf, wallH * 0.5f, 0.6f), stone, STONE_TILE, STONE_GREY);
    AddTiledBox(temple, Vec3(0, top + wallH * 0.5f, -0.6f), Vec3(sh, wallH * 0.5f, sd - 1.2f), stone, STONE_TILE,
                STONE_DARK);
    float lintelY = top + s.doorHeight;
    AddTiledBox(temple, Vec3(0, (lintelY + top + wallH) * 0.5f, sd - 0.6f),
                Vec3(s.doorHalf + 0.01f, (top + wallH - lintelY) * 0.5f, 0.6f), stone, STONE_TILE, STONE_GREY);
    // The door's darkness: a recess that fades to black.
    uint32_t dark = 0xFF141210u;
    AddCard(temple, Vec3(-s.doorHalf, top, sd - 1.5f), Vec3(s.doorHalf, top, sd - 1.5f),
            Vec3(s.doorHalf, lintelY, sd - 1.5f), Vec3(-s.doorHalf, lintelY, sd - 1.5f), PropSwatchUv(PS_INK), dark,
            false);
    for (int side = -1; side <= 1; side += 2) {
        Vec3 a(side * s.doorHalf, top, sd);
        Vec3 b(side * s.doorHalf, top, sd - 1.5f);
        if (side < 0)
            AddCard(temple, b, a, a + Vec3(0, s.doorHeight, 0), b + Vec3(0, s.doorHeight, 0), PropSwatchUv(PS_INK),
                    0xFF2A2620u, false);
        else
            AddCard(temple, a, b, b + Vec3(0, s.doorHeight, 0), a + Vec3(0, s.doorHeight, 0), PropSwatchUv(PS_INK),
                    0xFF2A2620u, false);
    }
    AddTiledBox(temple, Vec3(0, top + wallH + 0.6f * p.scale, 0), Vec3(sh + 0.8f, 0.6f * p.scale, sd + 0.8f), stone,
                STONE_TILE, STONE_DARK);
    AddTiledBox(temple, Vec3(0, top + wallH + 1.8f * p.scale, 0), Vec3(sh - 0.6f, 0.6f * p.scale, sd - 0.6f), stone,
                STONE_TILE, STONE_GREY);
    float friezeY = top + wallH - 1.6f * p.scale;
    AddTiledFace(temple, Vec3(-sh, friezeY, sd + 0.05f), Vec3(2.0f * sh, 0, 0), Vec3(0, 1.4f * p.scale, 0),
                 PropRect(PX_CARVED), 1.4f * p.scale * 1.6f, STONE_GREY);
    for (int side = -1; side <= 1; side += 2)
        AddTorchHolder(temple, TempleTorch(p.scale, side), false);
    // Tumbled blocks at the foot and on the tiers.
    for (int k = 0; k < 9; k++) {
        float a = rng.Range(0.0f, 2.0f * PI);
        float r = s.base + rng.Range(0.5f, 7.0f);
        Vec3 c(FastCos(a) * r, rng.Range(0.2f, 0.9f), FastSin(a) * r);
        if (Abs(c.x) < stairHalf + 2.0f && c.z > 0.0f)
            continue;
        AddTurnedBox(temple, c, Vec3(rng.Range(0.8f, 1.6f), rng.Range(0.5f, 0.9f), rng.Range(0.7f, 1.3f)),
                     rng.Range(0.0f, PI), rng.Range(-0.4f, 0.4f), stone, STONE_DARK);
    }
    Weather(temple, 0, p.seed, 0.6f);
    Append(mesh, temple, PlaceMatrix(p));
}

// A colossal ape idol, seated and hunched on a plinth that stands in the river: massive shoulders, long arms down to
// knuckles resting on the plinth's edge, a heavy blocky head with a carved scowling face. Faceted and eroded; some are
// broken, the head fallen into the water. Braziers burn at the plinth's front corners.
static void BuildIdol(MeshData& mesh, const PropPlace& p)
{
    Rng rng(p.seed);
    float s = p.scale;
    bool broken = (p.seed & 3) == 0;
    MeshData idol;
    UvRect stone = PropRect(PX_STONE);
    UvRect rock = PropRect(PX_ROCK);
    uint32_t body = 0xFFB0AC9Cu;
    AddTiledBox(idol, Vec3(0, -3.5f, -0.5f), Vec3(9.5f, 6.5f, 8.5f), stone, STONE_TILE, STONE_GREY);
    AddTiledBox(idol, Vec3(0, 3.6f, -1.0f), Vec3(8.6f, 0.6f, 7.6f), PropRect(PX_CARVED), 1.2f * 1.6f, STONE_GREY,
                STONE_TILE);
    MeshData parts;
    // Haunches, belly, chest and the shoulder mass.
    for (int side = -1; side <= 1; side += 2)
        AddEllipsoid(parts, Vec3(side * 4.6f, 7.4f, -0.5f), Vec3(3.8f, 3.6f, 5.6f), 7, 5, rock, body);
    AddEllipsoid(parts, Vec3(0, 10.5f, -2.5f), Vec3(5.6f, 6.0f, 4.6f), 8, 6, rock, body);
    AddEllipsoid(parts, Vec3(0, 16.0f, -1.6f), Vec3(8.6f, 3.6f, 5.0f), 8, 5, rock, body);
    for (int side = -1; side <= 1; side += 2) {
        Vec3 shoulder(side * 7.8f, 16.0f, -0.8f);
        Vec3 elbow(side * 9.4f, 10.0f, 2.0f);
        Vec3 fist(side * 7.4f, 5.4f, 5.6f);
        AddTube(parts, shoulder, elbow, 2.5f, 2.0f, 6, rock, body, false);
        AddTube(parts, elbow, fist, 2.0f, 1.8f, 6, rock, body, false);
        AddEllipsoid(parts, elbow, Vec3(2.1f, 2.1f, 2.1f), 6, 4, rock, body);
        AddEllipsoid(parts, fist, Vec3(2.2f, 1.6f, 2.5f), 6, 4, rock, body);
    }
    Erode(parts, p.seed, 0.9f);
    Append(idol, parts);
    // The head: a carved block with the face, a brow shelf, a crest; or a broken neck, the head in the river.
    MeshData head;
    Vec3 headAt(0, 20.6f, 1.6f);
    AddBox(head, Vec3(), Vec3(3.4f, 3.6f, 3.0f), rock, body);
    AddBox(head, Vec3(0, 1.3f, 3.0f), Vec3(3.5f, 0.6f, 0.5f), stone, STONE_GREY);
    AddBox(head, Vec3(0, -1.9f, 3.0f), Vec3(2.3f, 1.4f, 0.8f), rock, body);
    AddBox(head, Vec3(0, 3.8f, -0.6f), Vec3(0.7f, 0.9f, 2.4f), rock, body);
    for (int side = -1; side <= 1; side += 2)
        AddBox(head, Vec3(side * 3.6f, 0.4f, -0.5f), Vec3(0.4f, 1.0f, 0.8f), rock, body);
    AddCard(head, Vec3(-3.3f, -3.4f, 3.05f), Vec3(3.3f, -3.4f, 3.05f), Vec3(3.3f, 3.4f, 3.05f),
            Vec3(-3.3f, 3.4f, 3.05f), PropRect(PX_IDOL_FACE), 0xFFE8E4D8u, false);
    if (broken) {
        AddEllipsoid(idol, Vec3(0, 18.8f, 0.0f), Vec3(2.6f, 1.6f, 2.4f), 6, 3, rock, body);
        Mat4 fallen = MatRotate(QuatAxisAngle(Vec3(0, 0, 1), 1.9f)) * MatRotate(QuatAxisAngle(Vec3(0, 1, 0), 0.6f));
        Append(idol, head, fallen * MatTranslate(Vec3(rng.Range(-6.0f, 6.0f), 1.0f, 17.0f)));
    } else {
        Append(idol, head, MatScale(Vec3(1.25f, 1.25f, 1.25f)) * MatRotate(QuatAxisAngle(Vec3(1, 0, 0), 0.12f)) *
                               MatTranslate(headAt));
    }
    for (int side = -1; side <= 1; side += 2)
        AddTorchHolder(idol, IdolBrazier(s, side) * (1.0f / s), true);
    // Creepers down the plinth and the chest.
    for (int k = 0; k < 3; k++) {
        float x = rng.Range(-7.0f, 5.0f);
        AddCreepers(idol, Vec3(x, 3.0f, 8.05f), Vec3(x + 3.0f, 3.0f, 8.05f), Vec3(0, 0, 1), rng.Range(4.0f, 9.0f));
    }
    AddCreepers(idol, Vec3(-2.5f, 15.0f, 3.2f), Vec3(1.5f, 15.0f, 3.2f), Vec3(0, 0, 1), 7.0f);
    Weather(idol, 0, p.seed, 0.9f);
    Append(mesh, idol, MatScale(Vec3(s, s, s)) * PlaceMatrix(p));
}

// A rock-cut temple front in a canyon wall: a block of dressed stone pushed out of the cliff with a dark doorway,
// carved posts and lintel, torches either side, a ledge before it and a carved stair down the wall to the river.
// Local +Z points out of the wall; the origin is the door's sill on the wall's face.
static void BuildCave(MeshData& mesh, const PropPlace& p)
{
    Rng rng(p.seed);
    MeshData cave;
    UvRect stone = PropRect(PX_STONE);
    float half = 12.0f;
    float height = 18.0f;
    float back = -9.0f;
    float oh = CAVE_OPENING_HALF;
    float ot = CAVE_OPENING_HEIGHT;
    float sideHalf = (half - oh) * 0.5f;
    // Façade blocks either side of the opening and above it.
    for (int side = -1; side <= 1; side += 2)
        AddTiledBox(cave, Vec3(side * (oh + sideHalf), height * 0.5f - 2.0f, (CAVE_FRONT + back) * 0.5f),
                    Vec3(sideHalf, height * 0.5f, (CAVE_FRONT - back) * 0.5f), stone, STONE_TILE, STONE_DARK);
    AddTiledBox(cave, Vec3(0, (ot + height - 2.0f) * 0.5f, (CAVE_FRONT + back) * 0.5f),
                Vec3(oh + 0.01f, (height - 2.0f - ot) * 0.5f, (CAVE_FRONT - back) * 0.5f), stone, STONE_TILE,
                STONE_DARK);
    // Carved posts and lintel framing the door, standing proud of the façade.
    for (int side = -1; side <= 1; side += 2)
        AddTiledBox(cave, Vec3(side * (oh + 0.7f), ot * 0.5f, CAVE_FRONT + 0.4f), Vec3(0.7f, ot * 0.5f, 0.4f),
                    PropRect(PX_CARVED), 1.4f * 1.6f, STONE_GREY);
    AddTiledBox(cave, Vec3(0, ot + 0.9f, CAVE_FRONT + 0.5f), Vec3(oh + 1.8f, 0.9f, 0.5f), PropRect(PX_CARVED),
                1.8f * 1.6f, STONE_GREY);
    // The passage: walls, ceiling and floor facing inward, darkening to black at the back.
    uint32_t mouth = 0xFF4A4238u;
    uint32_t deep = 0xFF0C0A08u;
    float inner = 1.0f;
    UvRect ink = PropRect(PX_ROCK);
    int first = static_cast<int>(cave.vertices.size());
    AddCard(cave, Vec3(-oh, 0, inner), Vec3(oh, 0, inner), Vec3(oh, ot, inner), Vec3(-oh, ot, inner), ink, deep,
            false);
    AddCard(cave, Vec3(-oh, 0, CAVE_FRONT), Vec3(-oh, 0, inner), Vec3(-oh, ot, inner), Vec3(-oh, ot, CAVE_FRONT), ink,
            mouth, false);
    AddCard(cave, Vec3(oh, 0, inner), Vec3(oh, 0, CAVE_FRONT), Vec3(oh, ot, CAVE_FRONT), Vec3(oh, ot, inner), ink,
            mouth, false);
    AddCard(cave, Vec3(-oh, ot, CAVE_FRONT), Vec3(-oh, ot, inner), Vec3(oh, ot, inner), Vec3(oh, ot, CAVE_FRONT), ink,
            mouth, false);
    AddCard(cave, Vec3(-oh, 0.02f, inner), Vec3(-oh, 0.02f, CAVE_FRONT), Vec3(oh, 0.02f, CAVE_FRONT),
            Vec3(oh, 0.02f, inner), ink, mouth, false);
    // Vertices at the back of the passage go dark.
    for (size_t i = first; i < cave.vertices.size(); i++) {
        if (cave.vertices[i].pz < inner + 0.5f)
            cave.vertices[i].color = deep;
    }
    for (int side = -1; side <= 1; side += 2)
        AddTorchHolder(cave, CaveTorch(side), false);
    // Ledge before the door, and the stair down the wall toward the river (along -X), each step a block reaching
    // down into the rock below it.
    AddTiledBox(cave, Vec3(0, -1.2f, CAVE_FRONT + 3.5f), Vec3(half, 1.2f, 3.5f), stone, STONE_TILE, STONE_GREY);
    int steps = static_cast<int>(p.y / (1.1f * p.scale));
    for (int k = 0; k < steps && k < 40; k++) {
        float y = -1.1f * (k + 1);
        float x = -half - 0.9f * (k + 1);
        AddBox(cave, Vec3(x, y - 3.0f, CAVE_FRONT + 2.6f), Vec3(0.5f, 3.0f, 2.2f), stone, STONE_GREY);
    }
    for (int k = 0; k < 4; k++) {
        float x = rng.Range(-half, half);
        AddCreepers(cave, Vec3(x, height - 2.0f, CAVE_FRONT + 0.05f), Vec3(x + 3.0f, height - 2.0f, CAVE_FRONT + 0.05f),
                    Vec3(0, 0, 1), rng.Range(4.0f, 10.0f));
    }
    Weather(cave, 0, p.seed, 0.7f);
    Append(mesh, cave, MatScale(Vec3(p.scale, p.scale, p.scale)) * PlaceMatrix(p));
}

// A broken wall: a run of masonry of uneven, broken height with a fallen block or two.
static void BuildRuinWall(MeshData& mesh, const PropPlace& p)
{
    Rng rng(p.seed);
    MeshData wall;
    float length = 18.0f * p.scale;
    constexpr int PIECES = 4;
    for (int k = 0; k < PIECES; k++) {
        float h = rng.Range(1.5f, 6.5f) * p.scale;
        float x = -length * 0.5f + (k + 0.5f) * length / PIECES;
        AddTiledBox(wall, Vec3(x, h * 0.5f - 1.5f, 0), Vec3(length / PIECES * 0.5f, h * 0.5f + 1.5f, 0.9f),
                    PropRect(PX_STONE), STONE_TILE, STONE_GREY);
    }
    for (int k = 0; k < 3; k++)
        AddTurnedBox(wall, Vec3(rng.Range(-length * 0.5f, length * 0.5f), 0.4f, rng.Range(1.5f, 4.0f)),
                     Vec3(0.9f, 0.5f, 0.6f), rng.Range(0.0f, PI), rng.Range(-0.3f, 0.3f), PropRect(PX_STONE),
                     STONE_DARK);
    AddCreepers(wall, Vec3(-2.0f, 4.0f, 0.95f), Vec3(1.0f, 4.0f, 0.95f), Vec3(0, 0, 1), 3.5f);
    Weather(wall, 0, p.seed, 0.9f);
    Append(mesh, wall, PlaceMatrix(p));
}

// A colonnade: a row of drum columns on a stone stylobate, some whole with capitals, some broken short, two fallen.
static void BuildColonnade(MeshData& mesh, const PropPlace& p)
{
    Rng rng(p.seed);
    MeshData row;
    UvRect stone = PropRect(PX_STONE);
    constexpr int COLUMNS = 6;
    float spacing = 4.5f * p.scale;
    float span = spacing * (COLUMNS - 1);
    AddTiledBox(row, Vec3(0, -0.6f, 0), Vec3(span * 0.5f + 2.0f, 1.2f, 2.2f), stone, STONE_TILE, STONE_GREY);
    for (int k = 0; k < COLUMNS; k++) {
        float x = -span * 0.5f + k * spacing;
        float r = 0.75f * p.scale;
        float roll = rng.Uniform();
        if (roll < 0.3f) {
            // Fallen: drums lying in a line beside the row.
            float a = rng.Range(-0.5f, 0.5f);
            Vec3 foot(x, r, 3.5f);
            Vec3 dir(FastSin(a), 0.0f, FastCos(a));
            AddTube(row, foot, foot + dir * (7.0f * p.scale), r, r, 7, stone, STONE_DARK, true);
            continue;
        }
        float h = roll < 0.6f ? rng.Range(1.5f, 4.0f) : 8.0f * p.scale;
        AddTube(row, Vec3(x, 0.6f, 0), Vec3(x, 0.6f + h, 0), r, r * 0.92f, 7, stone, STONE_GREY, true);
        if (h > 6.0f)
            AddBox(row, Vec3(x, 0.6f + h + 0.35f, 0), Vec3(r * 1.4f, 0.35f, r * 1.4f), stone, STONE_GREY);
    }
    Weather(row, 0, p.seed, 0.9f);
    Append(mesh, row, PlaceMatrix(p));
}

// --- Builders: the pirate base

// Iron cladding around a tapering drum (the keep): panels of the riveted-plate texture in rings, so the plates keep
// their size.
static void AddIronDrum(MeshData& mesh, float y0, float y1, float r0, float r1, int sides, int rings, uint32_t color)
{
    UvRect iron = PropRect(PX_IRON);
    for (int j = 0; j < rings; j++) {
        float ya = Lerp(y0, y1, static_cast<float>(j) / rings);
        float yb = Lerp(y0, y1, static_cast<float>(j + 1) / rings);
        float ra = Lerp(r0, r1, static_cast<float>(j) / rings);
        float rb = Lerp(r0, r1, static_cast<float>(j + 1) / rings);
        for (int k = 0; k < sides; k++) {
            float a0 = k * 2.0f * PI / sides;
            float a1 = (k + 1) * 2.0f * PI / sides;
            Vec3 p0(FastCos(a1) * ra, ya, FastSin(a1) * ra);
            Vec3 p1(FastCos(a0) * ra, ya, FastSin(a0) * ra);
            Vec3 p2(FastCos(a0) * rb, yb, FastSin(a0) * rb);
            Vec3 p3(FastCos(a1) * rb, yb, FastSin(a1) * rb);
            AddCard(mesh, p0, p1, p2, p3, iron, color, false);
        }
    }
}

// A lattice tower of riveted iron: legs (3 or 4) tapering from footRadius to topRadius, X-bracing on every face in
// levels, a platform on top.
static void AddLattice(MeshData& mesh, const Vec3& foot, float height, float footRadius, float topRadius, int legs,
                       int levels, float beam, uint32_t color)
{
    UvRect iron = PropRect(PX_PAINTED);
    for (int k = 0; k < legs; k++) {
        float a = k * 2.0f * PI / legs + PI / legs;
        Vec3 d(FastCos(a), 0.0f, FastSin(a));
        AddTube(mesh, foot + d * footRadius, foot + d * topRadius + Vec3(0, height, 0), beam, beam * 0.8f, 4, iron,
                color, false);
    }
    for (int j = 0; j < levels; j++) {
        float t0 = static_cast<float>(j) / levels;
        float t1 = static_cast<float>(j + 1) / levels;
        float r0 = Lerp(footRadius, topRadius, t0);
        float r1 = Lerp(footRadius, topRadius, t1);
        for (int k = 0; k < legs; k++) {
            float a0 = k * 2.0f * PI / legs + PI / legs;
            float a1 = (k + 1) * 2.0f * PI / legs + PI / legs;
            Vec3 d0(FastCos(a0), 0.0f, FastSin(a0));
            Vec3 d1(FastCos(a1), 0.0f, FastSin(a1));
            Vec3 lo0 = foot + d0 * r0 + Vec3(0, height * t0, 0);
            Vec3 hi1 = foot + d1 * r1 + Vec3(0, height * t1, 0);
            Vec3 lo1 = foot + d1 * r0 + Vec3(0, height * t0, 0);
            Vec3 hi0 = foot + d0 * r1 + Vec3(0, height * t1, 0);
            AddTube(mesh, lo0, hi1, beam * 0.5f, beam * 0.5f, 3, iron, color, false);
            AddTube(mesh, lo1, hi0, beam * 0.5f, beam * 0.5f, 3, iron, color, false);
        }
    }
}

// A fuel tank: a riveted cylinder with a shallow dome, a ladder and rust runs, standing on a stone pad.
static void AddFuelTank(MeshData& mesh, const Vec3& at, float radius, float height, uint32_t color)
{
    AddTube(mesh, at - Vec3(0, 3.0f, 0), at + Vec3(0, 0.4f, 0), radius + 1.0f, radius + 1.0f, 10, PropRect(PX_STONE),
            0xFF9A9488u, true);
    MeshData drum;
    AddIronDrum(drum, 0.4f, height, radius, radius, 12, 2, color);
    Append(mesh, drum, MatTranslate(at));
    std::vector<Vec2> dome = {{0.0f, height + radius * 0.3f}, {radius * 0.7f, height + radius * 0.2f},
                              {radius, height}};
    MeshData cap;
    AddLathe(cap, dome, 12, PropRect(PX_PAINTED), color, false);
    Append(mesh, cap, MatTranslate(at));
    AddTube(mesh, at + Vec3(radius + 0.3f, 0.4f, 0), at + Vec3(radius + 0.3f, height + 0.4f, 0), 0.06f, 0.06f, 3,
            PropSwatchUv(PS_INK), WHITE, false);
    AddTube(mesh, at + Vec3(radius + 0.3f, 0.4f, 0.6f), at + Vec3(radius + 0.3f, height + 0.4f, 0.6f), 0.06f, 0.06f, 3,
            PropSwatchUv(PS_INK), WHITE, false);
}

// A banner hanging from a crossbar (two-sided), width w, drop h, top centre at `top`, facing along `out`.
static void AddBanner(MeshData& mesh, const Vec3& top, const Vec3& out, float w, float h)
{
    Vec3 across = Normalize(Cross(Vec3(0, 1, 0), out)) * (w * 0.5f);
    Vec3 lift = out * 0.15f;
    AddCard(mesh, top - across - Vec3(0, h, 0) + lift, top + across - Vec3(0, h, 0) + lift, top + across + lift,
            top - across + lift, PropRect(PX_BANNER), WHITE, true);
    AddTube(mesh, top - across * 1.1f + lift, top + across * 1.1f + lift, 0.12f, 0.12f, 4, PropSwatchUv(PS_INK), WHITE,
            false);
}

static void BuildPirateBase(MeshData& mesh, const PropPlace& p)
{
    MeshData base;
    Rng rng(p.seed);
    // The rock spire: a rough faceted column up to the deck.
    MeshData spire;
    std::vector<Vec2> profile = {{10.0f, PIRATE_TOWER - 1.0f}, {13.0f, PIRATE_TOWER - 14.0f}, {19.0f, 100.0f},
                                 {16.0f, 80.0f},               {22.0f, 58.0f},                 {30.0f, 34.0f},
                                 {42.0f, 12.0f},               {56.0f, -14.0f}};
    AddLathe(spire, profile, 11, PropRect(PX_STRATA), WHITE, false);
    for (Vertex& v : spire.vertices) {
        float n = Fbm(FastAtan2(v.pz, v.px) * 2.0f, v.py / 9.0f, 3, p.seed);
        float k = 0.8f + 0.45f * n;
        v.px *= k;
        v.pz *= k;
    }
    Flatten(spire);
    TintMesh(spire, 0xFF5A524Cu);
    Append(base, spire);
    UvRect planks = PropRect(PX_PLANKS);
    UvRect painted = PropRect(PX_PAINTED);
    float deckY = PIRATE_TOWER;
    constexpr uint32_t RUST = 0xFF8A6A58u;
    constexpr uint32_t BLACK_IRON = 0xFF4A4644u;
    constexpr uint32_t INK = 0xFF1A1A1Au;
    // The top deck on iron girders down to the rock, and a lower ring gallery.
    AddTube(base, Vec3(0, deckY - 0.8f, 0), Vec3(0, deckY, 0), 21.0f, 21.0f, 14, planks, WHITE, true);
    for (int i = 0; i < 6; i++) {
        float a = i * PI / 3.0f;
        Vec3 rim(FastCos(a) * 19.0f, deckY - 0.8f, FastSin(a) * 19.0f);
        AddTube(base, rim, Vec3(FastCos(a) * 11.0f, deckY - 18.0f, FastSin(a) * 11.0f), 0.6f, 0.6f, 4, painted,
                BLACK_IRON, false);
    }
    AddTube(base, Vec3(0, 79.4f, 0), Vec3(0, 80.0f, 0), 25.0f, 25.0f, 12, planks, WHITE, true);
    // The keep: a drum of riveted, rusting iron plates, battlements of plate, lit slits, war banners.
    float keepY = deckY;
    AddIronDrum(base, keepY, keepY + FORTRESS_HEIGHT, 15.0f, 13.0f, 16, 3, WHITE);
    AddTube(base, Vec3(0, keepY + FORTRESS_HEIGHT - 0.2f, 0), Vec3(0, keepY + FORTRESS_HEIGHT, 0), 13.2f, 13.2f, 16,
            planks, WHITE, true);
    for (int k = 0; k < 8; k++) {
        float a = (k + 0.5f) * PI / 4.0f;
        Vec3 c(FastCos(a) * 12.5f, keepY + FORTRESS_HEIGHT + 1.5f, FastSin(a) * 12.5f);
        AddBox(base, c, Vec3(2.2f, 1.5f, 2.2f), PropRect(PX_IRON), WHITE);
        Vec3 w(FastCos(a) * 14.6f, keepY + 13.0f, FastSin(a) * 14.6f);
        AddBox(base, w, Vec3(0.5f, 2.0f, 0.5f), PropSwatchUv(PS_WHITE), 0xFFE8A050u);
    }
    // Banners toward the island and the sea, on the keep's flanks.
    float toIsland = FastAtan2(VOLCANO_X - p.x, VOLCANO_Z - p.z) - p.yaw;
    for (int side = 0; side < 4; side++) {
        float a = toIsland + side * PI * 0.5f;
        Vec3 out(FastSin(a), 0.0f, FastCos(a));
        AddBanner(base, out * 14.6f + Vec3(0, keepY + FORTRESS_HEIGHT - 1.0f, 0), out, 7.0f, 16.0f);
    }
    // Searchlights on the battlements.
    for (int k = 0; k < 4; k++) {
        float a = k * PI * 0.5f + 0.4f;
        Vec3 out(FastCos(a), 0.0f, FastSin(a));
        Vec3 c = out * 11.0f + Vec3(0, keepY + FORTRESS_HEIGHT + 0.5f, 0);
        AddTube(base, c, c + Vec3(0, 1.5f, 0), 0.5f, 0.5f, 4, painted, INK, false);
        Vec3 lamp = c + Vec3(0, 2.2f, 0);
        AddTube(base, lamp - out * 1.0f, lamp + out * 0.8f + Vec3(0, 0.6f, 0), 1.0f, 1.2f, 8, painted, BLACK_IRON,
                false);
        AddTube(base, lamp + out * 0.8f + Vec3(0, 0.6f, 0), lamp + out * 0.85f + Vec3(0, 0.62f, 0), 1.15f, 1.15f, 8,
                PropSwatchUv(PS_LAMP), WHITE, true);
    }
    // The mooring mast: a three-legged iron lattice tapering up from the keep's roof to the mooring cone and a red
    // lamp.
    float mastFoot = keepY + FORTRESS_HEIGHT;
    AddLattice(base, Vec3(0, mastFoot, 0), MAST_HEIGHT, 4.0f, 0.9f, 3, 7, 0.35f, RUST);
    MeshData cone;
    AddEllipsoid(cone, Vec3(), Vec3(2.0f, 2.6f, 2.0f), 8, 4, painted, BLACK_IRON);
    AddEllipsoid(cone, Vec3(0, 2.8f, 0), Vec3(0.7f, 0.7f, 0.7f), 6, 3, PropSwatchUv(PS_WHITE), 0xFFE0402Au);
    Append(base, cone, MatTranslate(Vec3(0, mastFoot + MAST_HEIGHT, 0)));
    // Pirate flags on the deck's rim.
    for (int i = 0; i < 4; i++) {
        float a = 0.2f + i * PI * 0.5f;
        Vec3 foot(FastCos(a) * 19.0f, deckY, FastSin(a) * 19.0f);
        AddTube(base, foot, foot + Vec3(0, 22.0f, 0), 0.3f, 0.2f, 4, painted, INK, false);
        Vec3 dir(-FastSin(a), 0, FastCos(a));
        Vec3 mid = foot + Vec3(0, 18.5f, 0);
        Vec3 pts[3] = {mid + dir * 0.3f, mid + dir * 5.0f + Vec3(0, -0.5f, 0), mid + dir * 9.5f + Vec3(0, 0.2f, 0)};
        float widths[3] = {3.0f, 3.0f, 2.8f};
        AddLeaf(base, pts, widths, 3, Vec3(0, 1, 0), PropRect(PX_FLAG), WHITE);
    }
    // Fuel drums on the lower gallery.
    for (int i = 0; i < 8; i++) {
        float a = i * 0.45f + rng.Range(-0.1f, 0.1f);
        Vec3 c(FastCos(a) * 21.0f, 80.0f, FastSin(a) * 21.0f);
        AddTube(base, c, c + Vec3(0, 1.6f, 0), 0.6f, 0.6f, 6, painted, i % 2 ? 0xFF6A2A1Eu : 0xFF3A3A34u, true);
    }
    // Down on the rock: fuel tanks, two lattice watch towers with searchlights, a crane and iron sheds, each on the
    // ground where it stands.
    const Terrain& t = BuildTerrain();
    Mat4 place = PlaceMatrix(p);
    auto ground = [&](float lx, float lz) {
        Vec3 w = TransformPoint(place, Vec3(lx, 0, lz));
        return Vec3(lx, t.HeightAt(w.x, w.z) - p.y, lz);
    };
    static const float TANKS[4][3] = {{78.0f, 14.0f, 11.0f}, {100.0f, -18.0f, 9.0f}, {70.0f, -44.0f, 8.0f},
                                      {-88.0f, 44.0f, 10.0f}};
    for (const auto& tank : TANKS)
        AddFuelTank(base, ground(tank[0], tank[1]), tank[2], tank[2] * 1.6f, 0xFF8A5A48u);
    static const float TOWERS[2][2] = {{-60.0f, -70.0f}, {40.0f, 95.0f}};
    for (const auto& tower : TOWERS) {
        Vec3 foot = ground(tower[0], tower[1]);
        AddLattice(base, foot, 46.0f, 7.0f, 3.0f, 4, 7, 0.45f, RUST);
        AddBox(base, foot + Vec3(0, 46.5f, 0), Vec3(4.5f, 0.4f, 4.5f), planks, WHITE);
        AddBox(base, foot + Vec3(0, 48.6f, 0), Vec3(3.0f, 1.8f, 3.0f), PropRect(PX_CORRUGATED), ROOF_IRON);
        AddTube(base, foot + Vec3(0, 50.8f, 0), foot + Vec3(1.6f, 51.8f, 1.6f), 1.0f, 1.2f, 8, painted, BLACK_IRON,
                true);
        AddBanner(base, foot + Vec3(0, 45.0f, 4.8f), Vec3(0, 0, 1), 5.0f, 12.0f);
    }
    for (int i = 0; i < 3; i++) {
        Vec3 at = ground(-30.0f - i * 24.0f, 78.0f + i * 10.0f);
        MeshData shed;
        AddWalls(shed, 18.0f, 11.0f, 6.0f, 0xFFB8A898u, PX_CORRUGATED);
        AddHipRoof(shed, 18.0f, 11.0f, 6.0f, 1.8f, 0.6f, ROOF_IRON, PX_CORRUGATED);
        Append(base, shed, MatRotate(QuatAxisAngle(Vec3(0, 1, 0), 0.3f * i)) * MatTranslate(at - Vec3(0, 0.3f, 0)));
    }
    AddCrane(base, ground(95.0f, 30.0f), 1.2f);
    Append(mesh, base, place);
}

// --- Groups

static void BuildPlace(MeshData& mesh, const PropPlace& p)
{
    switch (p.kind) {
    case PropKind::PALM:
        BuildPalm(mesh, p);
        break;
    case PropKind::BANANA_PLANT:
        BuildBananaPlant(mesh, p);
        break;
    case PropKind::HUT:
        BuildHut(mesh, p);
        break;
    case PropKind::WAREHOUSE:
        BuildWarehouse(mesh, p);
        break;
    case PropKind::TOWNHOUSE:
        BuildTownhouse(mesh, p);
        break;
    case PropKind::WHARF:
        BuildWharf(mesh, p);
        break;
    case PropKind::SHIP:
        BuildShip(mesh, p);
        break;
    case PropKind::CHURCH:
        BuildChurch(mesh, p);
        break;
    case PropKind::DOCK:
        BuildDock(mesh, p);
        break;
    case PropKind::BOAT:
        BuildBoat(mesh, p);
        break;
    case PropKind::LIGHTHOUSE:
        BuildLighthouse(mesh, p);
        break;
    case PropKind::MOLE:
        BuildMole(mesh, p);
        break;
    case PropKind::WASHING:
        BuildWashing(mesh, p);
        break;
    case PropKind::ROCK:
        BuildRock(mesh, p);
        break;
    case PropKind::ARCH:
        BuildArch(mesh, p);
        break;
    case PropKind::PIRATE_BASE:
        BuildPirateBase(mesh, p);
        break;
    case PropKind::JUNGLE_TREE:
        BuildJungleTree(mesh, p);
        break;
    case PropKind::TEMPLE:
        BuildTemple(mesh, p);
        break;
    case PropKind::IDOL:
        BuildIdol(mesh, p);
        break;
    case PropKind::CAVE:
        BuildCave(mesh, p);
        break;
    case PropKind::RUIN_WALL:
        BuildRuinWall(mesh, p);
        break;
    case PropKind::COLONNADE:
        BuildColonnade(mesh, p);
        break;
    }
}

static int GroupOf(const PropPlace& p)
{
    int gx = static_cast<int>(Clamp((p.x + MAP_HALF) / (2.0f * MAP_HALF) * GROUP_GRID, 0.0f, GROUP_GRID - 1.0f));
    int gz = static_cast<int>(Clamp((p.z + MAP_HALF) / (2.0f * MAP_HALF) * GROUP_GRID, 0.0f, GROUP_GRID - 1.0f));
    return gz * GROUP_GRID + gx;
}

int PropGroupCount()
{
    return GROUP_GRID * GROUP_GRID;
}

MeshData MakePropGroup(int index)
{
    PlaceAll();
    MeshData mesh;
    for (int i = 0; i < g_placeCount; i++) {
        if (g_places[i].kind != PropKind::PALM && GroupOf(g_places[i]) == index)
            BuildPlace(mesh, g_places[i]);
    }
    return mesh;
}

// Which layer a place belongs to at full detail: SMALL, MEDIUM or LANDMARKS (jungle trees are TRUNKS and CROWNS).
static PropLayer LayerOf(const PropPlace& p)
{
    switch (p.kind) {
    case PropKind::BANANA_PLANT:
    case PropKind::WASHING:
    case PropKind::BOAT:
        return PropLayer::SMALL;
    case PropKind::TEMPLE:
    case PropKind::IDOL:
    case PropKind::CAVE:
    case PropKind::PIRATE_BASE:
    case PropKind::LIGHTHOUSE:
    case PropKind::ARCH:
    case PropKind::WHARF:
    case PropKind::MOLE:
        return PropLayer::LANDMARKS;
    case PropKind::ROCK:
        return p.scale >= LANDMARK_ROCK ? PropLayer::LANDMARKS : PropLayer::MEDIUM;
    default:
        return PropLayer::MEDIUM;
    }
}

// Leaves out the pieces of a mesh (triangles joined through shared corner positions) smaller than `smallest`
// metres across or thinner than `thinnest` (area over largest extent), and the vertices no triangle uses any more.
static void DropSmallPieces(MeshData& mesh, float smallest, float thinnest)
{
    int count = static_cast<int>(mesh.vertices.size());
    // Vertices at the same position (to a centimetre) are one corner.
    std::vector<int> parent(count);
    for (int i = 0; i < count; i++)
        parent[i] = i;
    auto root = [&](int i) {
        while (parent[i] != i) {
            parent[i] = parent[parent[i]];
            i = parent[i];
        }
        return i;
    };
    auto join = [&](int a, int b) {
        int ra = root(a);
        int rb = root(b);
        if (ra != rb)
            parent[ra] = rb;
    };
    std::vector<int> order(count);
    for (int i = 0; i < count; i++)
        order[i] = i;
    auto key = [&](int i) {
        const Vertex& v = mesh.vertices[i];
        return Vec3(floorf(v.px * 100.0f + 0.5f), floorf(v.py * 100.0f + 0.5f), floorf(v.pz * 100.0f + 0.5f));
    };
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        Vec3 ka = key(a);
        Vec3 kb = key(b);
        if (ka.x != kb.x)
            return ka.x < kb.x;
        if (ka.y != kb.y)
            return ka.y < kb.y;
        return ka.z < kb.z;
    });
    for (int i = 1; i < count; i++) {
        Vec3 a = key(order[i - 1]);
        Vec3 b = key(order[i]);
        if (a.x == b.x && a.y == b.y && a.z == b.z)
            join(order[i - 1], order[i]);
    }
    for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        join(mesh.indices[t], mesh.indices[t + 1]);
        join(mesh.indices[t], mesh.indices[t + 2]);
    }
    // Each piece's bounds and area.
    std::vector<Vec3> lo(count, Vec3(1e30f, 1e30f, 1e30f));
    std::vector<Vec3> hi(count, Vec3(-1e30f, -1e30f, -1e30f));
    std::vector<float> area(count, 0.0f);
    for (int i = 0; i < count; i++) {
        const Vertex& v = mesh.vertices[i];
        int r = root(i);
        lo[r] = Vec3(Min(lo[r].x, v.px), Min(lo[r].y, v.py), Min(lo[r].z, v.pz));
        hi[r] = Vec3(Max(hi[r].x, v.px), Max(hi[r].y, v.py), Max(hi[r].z, v.pz));
    }
    auto position = [&](int i) {
        const Vertex& v = mesh.vertices[i];
        return Vec3(v.px, v.py, v.pz);
    };
    for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        Vec3 a = position(mesh.indices[t]);
        Vec3 b = position(mesh.indices[t + 1]);
        Vec3 c = position(mesh.indices[t + 2]);
        area[root(mesh.indices[t])] += Length(Cross(b - a, c - a)) * 0.5f;
    }
    MeshData kept;
    std::vector<int> remap(count, -1);
    for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        int r = root(mesh.indices[t]);
        Vec3 size = hi[r] - lo[r];
        float largest = Max(size.x, Max(size.y, size.z));
        if (largest < smallest || area[r] < thinnest * largest)
            continue;
        for (int c = 0; c < 3; c++) {
            int v = mesh.indices[t + c];
            if (remap[v] < 0) {
                remap[v] = static_cast<int>(kept.vertices.size());
                kept.vertices.push_back(mesh.vertices[v]);
            }
            kept.indices.push_back(static_cast<uint16_t>(remap[v]));
        }
    }
    mesh = std::move(kept);
}

MeshData MakePropLayer(int index, PropLayer layer)
{
    PlaceAll();
    MeshData mesh;
    bool far = layer == PropLayer::MEDIUM_FAR || layer == PropLayer::LANDMARKS_FAR;
    PropLayer full = layer == PropLayer::MEDIUM_FAR ? PropLayer::MEDIUM :
                     (layer == PropLayer::LANDMARKS_FAR ? PropLayer::LANDMARKS : layer);
    g_far = far;
    SetCurveDetail(far ? FAR_CURVE_DETAIL : 1.0f);
    for (int i = 0; i < g_placeCount; i++) {
        const PropPlace& p = g_places[i];
        if (p.kind == PropKind::PALM || GroupOf(p) != index)
            continue;
        if (p.kind == PropKind::JUNGLE_TREE) {
            if (layer == PropLayer::TRUNKS || layer == PropLayer::CROWNS)
                BuildJungleTreeParts(layer == PropLayer::TRUNKS ? &mesh : nullptr,
                                     layer == PropLayer::CROWNS ? &mesh : nullptr, p);
            continue;
        }
        if (LayerOf(p) == full)
            BuildPlace(mesh, p);
    }
    g_far = false;
    SetCurveDetail(1.0f);
    if (far)
        DropSmallPieces(mesh, FAR_SMALLEST_PIECE, FAR_THINNEST_PIECE);
    return mesh;
}

Vec3 PropGroupCenter(int index)
{
    float cell = 2.0f * MAP_HALF / GROUP_GRID;
    return Vec3(-MAP_HALF + (index % GROUP_GRID + 0.5f) * cell, 120.0f, -MAP_HALF + (index / GROUP_GRID + 0.5f) * cell);
}

float PropGroupRadius(int)
{
    float half = MAP_HALF / GROUP_GRID;
    return Sqrt(2.0f * half * half + 260.0f * 260.0f) + 40.0f;
}

MeshData MakePalmCluster(int index)
{
    PlaceAll();
    MeshData mesh;
    const PalmCluster& c = g_clusters[index];
    for (int i = 0; i < c.count; i++)
        BuildPalm(mesh, g_places[c.first + i]);
    return mesh;
}

} // namespace content
