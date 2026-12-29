// The island of the level "Raid on Isla Platano": the height field (volcano with a lava crater, an east-west canyon
// with a river, beaches, the harbour bay, the pirates' rock island, islets, the sea floor), its tiles with vertex
// colours, the sea with depth colours, the canyon rings and the landmarks. docs/design.md §2, §7; creative brief §1.
#include "content/content.h"
#include "content/mesh_builder.h"
#include "content/noise.h"
#include "content/terrain_shape.h"

#include <math.h>

#include <algorithm>

namespace content {

// Map extent and samples.
constexpr float MAP_SIZE = 8000.0f;
constexpr int RESOLUTION = 257;
constexpr float SPACING = MAP_SIZE / (RESOLUTION - 1);
// Tiles: 8 x 8, each 32 x 32 cells.
constexpr int TILES = 8;
constexpr int TILE_CELLS = (RESOLUTION - 1) / TILES;
// Texture repeat of the terrain UVs (metres per tile of the macro texture; the detail is 25 times finer: 16 m).
constexpr float UV_METRES = 400.0f;

// Landmarks.
constexpr float CRATER_RADIUS = 190.0f;
constexpr float LAVA_LEVEL = 520.0f;
constexpr float CANYON_FLOOR = -8.0f;
// Ring count along the canyon.
constexpr int RINGS = 8;

// Islets: x, z, radius, height.
static const Islet ISLETS[] = {
    {-3300.0f, 1500.0f, 280.0f, 38.0f}, {-2650.0f, -3000.0f, 320.0f, 55.0f}, {2700.0f, 2950.0f, 230.0f, 26.0f},
    {3500.0f, 700.0f, 210.0f, 32.0f},   {-1200.0f, -3350.0f, 190.0f, 22.0f}, {-600.0f, 3350.0f, 150.0f, 14.0f},
};

// The terrain, built on first use.
static Terrain g_terrain;
static bool g_built = false;

// --- Shape

float CanyonCenterZ(float x)
{
    return 620.0f + 170.0f * FastSin(x / 650.0f + 0.6f) + 60.0f * FastSin(x / 260.0f);
}

float CanyonHalfWidth(float x)
{
    return 100.0f + 20.0f * FastSin(x / 400.0f);
}

int IsletCount()
{
    return static_cast<int>(sizeof(ISLETS) / sizeof(ISLETS[0]));
}

const Islet& IsletAt(int index)
{
    return ISLETS[index];
}

static float SmoothMax(float a, float b, float k)
{
    float h = Clamp(0.5f + 0.5f * (b - a) / k, 0.0f, 1.0f);
    return Lerp(a, b, h) + k * h * (1.0f - h);
}

// Normalised distance from the island centre (1 at the coast), with a noisy coastline.
static float CoastDistance(float x, float z)
{
    float n = Fbm(x / 1400.0f + 10.0f, z / 1400.0f + 10.0f, 4, 17u);
    float r = Sqrt(x * x + z * z * 1.17f);
    return r / (2500.0f + 1000.0f * (n - 0.5f));
}

static float IslandHeight(float x, float z)
{
    float d = CoastDistance(x, z);
    float h;
    if (d > 1.0f) {
        h = -4.0f - 50.0f * SmoothStep(1.0f, 1.2f, d) - 150.0f * SmoothStep(1.2f, 1.9f, d);
    } else {
        float coastal = Lerp(-4.0f, 8.0f, SmoothStep(1.0f, 0.93f, d));
        float hills = 150.0f * SmoothStep(0.93f, 0.45f, d);
        float rolling = 110.0f * (Fbm(x / 800.0f, z / 800.0f, 4, 23u) - 0.45f) * SmoothStep(0.97f, 0.7f, d);
        float ridges = 70.0f * RidgedFbm(x / 600.0f + 3.0f, z / 600.0f, 4, 29u) * SmoothStep(0.9f, 0.6f, d);
        h = coastal + hills + rolling + ridges;
        // The plateau rises along the canyon so its walls stand 200-400 m high.
        float dc = Abs(z - CanyonCenterZ(x));
        h += 230.0f * SmoothStep(650.0f, 180.0f, dc) * SmoothStep(0.98f, 0.72f, d);
    }
    // Volcano: a cone with gullies, a crater with a lava lake.
    float dv = Sqrt((x - VOLCANO_X) * (x - VOLCANO_X) + (z - VOLCANO_Z) * (z - VOLCANO_Z));
    if (dv < 1700.0f) {
        float cone = 760.0f * FastPow(Max(1.0f - dv / 1650.0f, 0.0f), 1.5f);
        cone += 35.0f * RidgedFbm(FastAtan2(z - VOLCANO_Z, x - VOLCANO_X) * 4.0f, dv / 160.0f, 3, 31u) *
                SmoothStep(80.0f, 400.0f, cone);
        h = SmoothMax(h, cone, 60.0f);
        float rim = h;
        float inside = SmoothStep(CRATER_RADIUS + 40.0f, CRATER_RADIUS - 60.0f, dv);
        float bowl = LAVA_LEVEL + (rim - LAVA_LEVEL) * FastPow(Clamp(dv / CRATER_RADIUS, 0.0f, 1.0f), 3.0f);
        h = Lerp(h, Min(h, bowl), inside);
        if (dv < CRATER_RADIUS * 0.55f)
            h = Max(LAVA_LEVEL, Min(h, LAVA_LEVEL + 2.0f));
    }
    // Canyon: steep stepped walls down to a river at sea level, open to the sea at both ends.
    if (Abs(x) < 3600.0f) {
        float dc = Abs(z - CanyonCenterZ(x));
        // The wall line wanders +-6 m on a 40 m scale, so the walls are not ruler-straight.
        float hw = CanyonHalfWidth(x) + 12.0f * (ValueNoise(x / 40.0f, z / 40.0f, 39u) - 0.5f);
        if (dc < hw + 90.0f) {
            float t = Clamp((dc - hw) / 90.0f, 0.0f, 1.0f);
            float steps = t + 0.08f * FastSin(t * PI * 6.0f);
            float wall = FastPow(Clamp(steps, 0.0f, 1.0f), 0.55f);
            h = Min(h, Lerp(CANYON_FLOOR + 6.0f * (Fbm(x / 90.0f, z / 90.0f, 2, 37u) - 0.5f), h, wall));
        }
    }
    // Harbour bay on the south shore, with flat ground for the village around it.
    float bx = (x - BAY_X) / BAY_RADIUS_X;
    float bz = (z - BAY_Z) / BAY_RADIUS_Z;
    float e = Sqrt(bx * bx + bz * bz);
    if (e < 2.2f) {
        float village = 3.0f + 40.0f * Max(e - 1.1f, 0.0f) * Max(e - 1.1f, 0.0f) + 12.0f * Max(e - 1.1f, 0.0f);
        float flat = SmoothStep(2.4f, 1.3f, e);
        h = Lerp(h, Min(h, village), flat);
        h = Lerp(Min(h, -14.0f), h, SmoothStep(0.8f, 1.12f, e));
    }
    // The pirates' rock island to the north-east: cliffs around a rocky top.
    float dp = Sqrt((x - PIRATE_X) * (x - PIRATE_X) + (z - PIRATE_Z) * (z - PIRATE_Z));
    if (dp < 700.0f) {
        float rock = -45.0f + 70.0f * SmoothStep(300.0f, 210.0f, dp) +
                     20.0f * SmoothStep(200.0f, 60.0f, dp) + 24.0f * (Fbm(x / 70.0f, z / 70.0f, 3, 41u) - 0.5f);
        h = Max(h, rock);
    }
    for (const Islet& is : ISLETS) {
        float di = Sqrt((x - is.x) * (x - is.x) + (z - is.z) * (z - is.z));
        if (di > is.radius * 1.6f)
            continue;
        float k = SmoothStep(is.radius, is.radius * 0.25f, di);
        float islet = -40.0f + (is.height + 40.0f) * k + 12.0f * (Fbm(x / 60.0f, z / 60.0f, 2, 43u) - 0.5f) * k;
        h = Max(h, islet);
    }
    return h;
}

// --- Terrain sampling

float Terrain::HeightAt(float x, float z) const
{
    float fx = Clamp((x / size + 0.5f) * (resolution - 1), 0.0f, resolution - 1.001f);
    float fz = Clamp((z / size + 0.5f) * (resolution - 1), 0.0f, resolution - 1.001f);
    int ix = static_cast<int>(fx);
    int iz = static_cast<int>(fz);
    float tx = fx - ix;
    float tz = fz - iz;
    const float* row0 = &heights[static_cast<size_t>(iz) * resolution];
    const float* row1 = row0 + resolution;
    float a = row0[ix] + (row0[ix + 1] - row0[ix]) * tx;
    float b = row1[ix] + (row1[ix + 1] - row1[ix]) * tx;
    return a + (b - a) * tz;
}

Vec3 Terrain::NormalAt(float x, float z) const
{
    float s = size / (resolution - 1);
    float dx = HeightAt(x + s, z) - HeightAt(x - s, z);
    float dz = HeightAt(x, z + s) - HeightAt(x, z - s);
    return Normalize(Vec3(-dx, 2.0f * s, -dz));
}

const Terrain& BuildTerrain()
{
    if (g_built)
        return g_terrain;
    g_terrain.size = MAP_SIZE;
    g_terrain.resolution = RESOLUTION;
    g_terrain.heights.resize(static_cast<size_t>(RESOLUTION) * RESOLUTION);
    for (int j = 0; j < RESOLUTION; j++) {
        float z = -MAP_SIZE * 0.5f + j * SPACING;
        for (int i = 0; i < RESOLUTION; i++) {
            float x = -MAP_SIZE * 0.5f + i * SPACING;
            g_terrain.heights[static_cast<size_t>(j) * RESOLUTION + i] = IslandHeight(x, z);
        }
    }
    g_built = true;
    return g_terrain;
}

static float Sample(int i, int j)
{
    i = i < 0 ? 0 : (i >= RESOLUTION ? RESOLUTION - 1 : i);
    j = j < 0 ? 0 : (j >= RESOLUTION ? RESOLUTION - 1 : j);
    return g_terrain.heights[static_cast<size_t>(j) * RESOLUTION + i];
}

static Vec3 SampleNormal(int i, int j)
{
    float dx = Sample(i + 1, j) - Sample(i - 1, j);
    float dz = Sample(i, j + 1) - Sample(i, j - 1);
    return Normalize(Vec3(-dx, 2.0f * SPACING, -dz));
}

// Shading normals of a block of samples starting at (i0, j0), count x count, each the 3 x 3 neighbourhood's sample
// normals weighted 1-2-1 (smooth hills, no facets).
static std::vector<Vec3> SmoothNormals(int i0, int j0, int count, int step)
{
    int m = count + 2;
    std::vector<Vec3> raw(static_cast<size_t>(m) * m);
    for (int j = 0; j < m; j++) {
        for (int i = 0; i < m; i++)
            raw[static_cast<size_t>(j) * m + i] = SampleNormal(i0 + (i - 1) * step, j0 + (j - 1) * step);
    }
    std::vector<Vec3> out(static_cast<size_t>(count) * count);
    for (int j = 0; j < count; j++) {
        for (int i = 0; i < count; i++) {
            Vec3 sum;
            for (int dj = 0; dj < 3; dj++) {
                for (int di = 0; di < 3; di++) {
                    float w = (di == 1 ? 2.0f : 1.0f) * (dj == 1 ? 2.0f : 1.0f);
                    sum += raw[static_cast<size_t>(j + dj) * m + i + di] * w;
                }
            }
            out[static_cast<size_t>(j) * count + i] = Normalize(sum);
        }
    }
    return out;
}

// --- Colours

static Vec3 Col(uint32_t rgb)
{
    return Vec3(((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f);
}

// Sedimentary beds of the canyon walls (and other cliffs): the colour of the bed at height h, warped by noise so the
// beds dip and pinch. Beds are 3-14 m thick in a sequence of sandstones, shales and limestone; hard beds stand out
// pale, and the soft bed under each hard one is darker (the ledge above shades it: an overhang). The palette is the
// arch's strata texture's (props_texture.cpp), so they agree.
static Vec3 StrataColor(float x, float z, float h)
{
    static const uint32_t BEDS[8] = {0x8C6E50, 0x5E4A3E, 0xA48A68, 0x6E5242, 0x9A9284, 0x7A5A44, 0xB09878, 0x564A42};
    static const float THICK[8] = {9.0f, 4.0f, 13.0f, 5.0f, 7.0f, 11.0f, 6.0f, 3.5f};
    static const bool HARD[8] = {true, false, true, false, true, false, true, false};
    constexpr float CYCLE = 58.5f;
    float warp = 6.0f * (Fbm(x / 300.0f, z / 300.0f, 2, 87u) - 0.5f) +
                 1.5f * (ValueNoise(x / 40.0f, z / 40.0f, 89u) - 0.5f);
    float y = h + warp + 0.02f * x;
    float cycle = y / CYCLE;
    float within = (cycle - Floor(cycle)) * CYCLE;
    int bed = 0;
    float top = 0.0f;
    while (bed < 7 && within > top + THICK[bed]) {
        top += THICK[bed];
        bed++;
    }
    // The bed's colour, greyed toward the island's weathered rock (the grim palette).
    Vec3 c = Col(BEDS[bed]);
    float grey = (c.x + c.y + c.z) / 3.0f;
    c = Lerp(c, Vec3(grey, grey, grey * 0.96f), 0.45f);
    // Hard (pale) beds: bright lip at the top; the bed below them is shaded near its top.
    float depth = within - top;
    if (HARD[(bed + 1) % 8] && !HARD[bed])
        c = c * (0.65f + 0.35f * SmoothStep(0.0f, 3.0f, THICK[bed] - depth));
    c = c * (0.9f + 0.2f * ValueNoise(x / 25.0f, h / 6.0f, 91u));
    return c;
}

// Below this height GroundAt gives the sea floor: no jungle, no rock.
constexpr float SEA_FLOOR_BELOW = -0.6f;

// The ground at a point: its albedo (the terrain's vertex colour), how much of it is jungle canopy and how much
// bare rock.
struct GroundSample {
    Vec3 color;
    float jungle = 0.0f;
    float rock = 0.0f;
};

// The ground's albedo (ART_DIRECTION.md): dark wet sand and the surf line at the water, pale dry sand, a dense dark
// jungle canopy (darkest on slopes and in hollows, lighter olive clearings on flats), clearings from dry yellow-green
// grass to dark wet green with bare earth in patches, grey-brown rock with sedimentary beds and lichen on cliffs and
// in the canyon, scree fans at the foot of the walls, grey ash and black basalt on the volcano, lava in the crater,
// dark weathered rock on the pirates' island. Unlit: the renderer lights the terrain per pixel.
static GroundSample GroundAt(float x, float z, float h, const Vec3& n)
{
    float noise = Fbm(x / 140.0f, z / 140.0f, 2, 53u);
    float fine = ValueNoise(x / 35.0f, z / 35.0f, 59u);
    float macro = Fbm(x / 600.0f + 5.0f, z / 600.0f, 2, 61u);
    float value50 = ValueNoise(x / 50.0f + 3.0f, z / 50.0f, 67u);
    float value15 = ValueNoise(x / 15.0f, z / 15.0f + 7.0f, 71u);
    Vec3 sand = Lerp(Col(0xC8B48E), Col(0xB8A07A), fine);
    Vec3 wet = Col(0x7E6A50);
    Vec3 c;
    float jungleW = 0.0f;
    float rockW = 0.0f;
    if (h < SEA_FLOOR_BELOW) {
        // Below the sea: wet sand going quickly to a smooth dark blue-green bed (the water hides it but at the shore).
        Vec3 bed = Lerp(Col(0x3E5A5C), Col(0x1E3440), SmoothStep(3.0f, 30.0f, -h));
        c = Lerp(wet, bed, SmoothStep(-0.6f, -3.0f, h));
    } else {
        // Canopy: deep greens with crowns (15 m), clumps (50 m) and darker hollows; slopes and gullies darker
        // and bluer (dense, wet forest), flats lighter and more olive.
        Vec3 canopyDark = Col(0x1C3418);
        Vec3 canopyMid = Col(0x2C4A22);
        Vec3 canopyLit = Col(0x3E5A2A);
        float crowns = 0.6f * value15 + 0.4f * value50;
        Vec3 jungle = Lerp(canopyDark, canopyMid, SmoothStep(0.25f, 0.65f, crowns));
        jungle = Lerp(jungle, canopyLit, SmoothStep(0.62f, 0.85f, crowns) * 0.7f);
        float steep = SmoothStep(0.97f, 0.85f, n.y);
        jungle = Lerp(jungle, Col(0x183020), steep * 0.45f);
        jungle = jungle * (0.85f + 0.3f * noise);
        // Clearings: olive scrub and dry yellow-green grass on low flats near the coast, dark wet green in the
        // hollows and along the damp ground, and patches of bare earth.
        Vec3 clearing = Lerp(Col(0x5A6234), Col(0x7A7448), SmoothStep(0.3f, 0.7f, macro));
        float moisture = SmoothStep(0.45f, 0.75f, ValueNoise(x / 220.0f + 9.0f, z / 220.0f, 63u)) *
                         (0.6f + 0.4f * SmoothStep(30.0f, 8.0f, h));
        clearing = Lerp(clearing, Col(0x3A4C28), moisture * 0.75f);
        clearing = Lerp(clearing, Col(0x5E5242), SmoothStep(0.68f, 0.8f, value50) * (1.0f - moisture) * 0.6f);
        clearing = clearing * (0.9f + 0.2f * value15);
        float coast = SmoothStep(0.72f, 0.86f, CoastDistance(x, z));
        float clearK = SmoothStep(0.9f, 0.96f, n.y) * SmoothStep(70.0f, 30.0f, h) * coast *
                       SmoothStep(0.62f, 0.42f, noise);
        clearK = Max(clearK, 0.6f * SmoothStep(0.97f, 0.99f, n.y) * SmoothStep(0.58f, 0.75f, value50) *
                                 SmoothStep(160.0f, 60.0f, h));
        c = Lerp(jungle, clearing, clearK);
        jungleW = 1.0f - clearK;
        // Darker under palm clusters (they are not drawn beyond 600 m; the ground keeps their mark).
        c = Lerp(c, Col(0x23401E), 0.7f * PalmGroundShade(x, z));
        // The harbour town's trodden ground: dusty earth and patchy grass around the bay.
        float bx = (x - BAY_X) / BAY_RADIUS_X;
        float bz = (z - BAY_Z) / BAY_RADIUS_Z;
        float bay = Sqrt(bx * bx + bz * bz);
        float townK = SmoothStep(2.0f, 1.5f, bay) * SmoothStep(35.0f, 15.0f, h) * (0.6f + 0.4f * value50);
        c = Lerp(c, Lerp(Col(0x5E5442), Col(0x4A5032), SmoothStep(0.4f, 0.7f, value15)), townK);
        jungleW *= 1.0f - townK;
        // Beach: dry sand, a dark wet band, the surf line right at the water.
        float beach = SmoothStep(4.5f + 3.0f * noise, 2.0f, h);
        Vec3 shore = Lerp(sand, wet, SmoothStep(1.5f, 0.6f, h));
        shore = Lerp(shore, Col(0x9A8A70), SmoothStep(0.45f, 0.2f, h) * 0.6f);
        c = Lerp(c, shore, beach);
        jungleW *= 1.0f - beach;
        // Rock from about 32 degrees, jittered so the edge is not the 31 m grid: grey-brown rock, beds on cliffs.
        float jitter = 0.07f * (value50 - 0.5f) * 2.0f + 0.035f * (value15 - 0.5f) * 2.0f;
        float rockK = SmoothStep(0.848f, 0.743f, n.y + jitter);
        // Rock: grey and dark grey, a faint hint of the beds' colours, ochre and rust stains running down in
        // streaks, grey-green lichen and moss where the face lies back (ledges).
        Vec3 rock = Lerp(Col(0x55534E), Col(0x6C6860), fine);
        rock = Lerp(rock, StrataColor(x, z, h), SmoothStep(0.8f, 0.68f, n.y) * 0.3f);
        float stainRun = SmoothStep(0.58f, 0.8f, ValueNoise(x / 22.0f, h / 110.0f + z / 22.0f, 95u));
        rock = Lerp(rock, Col(0x7A6040), stainRun * 0.4f);
        rock = Lerp(rock, Col(0x4A5236), SmoothStep(0.66f, 0.8f, n.y) * (0.15f + 0.15f * value15));
        rock = Lerp(rock, Col(0x5E6252), SmoothStep(0.6f, 0.8f, value50) * 0.3f);
        // Moss and creepers hang on the upper rock where it meets the jungle.
        rock = Lerp(rock, Col(0x2E4224), SmoothStep(0.78f, 0.84f, n.y + jitter) * 0.5f);
        c = Lerp(c, rock, rockK);
        jungleW *= 1.0f - rockK;
        rockW = rockK;
        // Scree: pale broken rock fanning out at the foot of the canyon walls, above the river.
        float dc = Abs(z - CanyonCenterZ(x));
        float wallFoot = SmoothStep(CanyonHalfWidth(x) - 30.0f, CanyonHalfWidth(x) + 5.0f, dc) *
                         SmoothStep(CanyonHalfWidth(x) + 60.0f, CanyonHalfWidth(x) + 15.0f, dc);
        float screeK = Abs(x) < 3600.0f ? wallFoot * SmoothStep(-2.0f, 3.0f, h) * SmoothStep(45.0f, 15.0f, h) : 0.0f;
        screeK *= 0.55f + 0.45f * value15;
        c = Lerp(c, Lerp(Col(0x8A7E70), Col(0x6A6058), value15), screeK);
        jungleW *= 1.0f - screeK;
        // Volcano: grey ash above 340 m darkening to black basalt at the rim, lava-rock streaks down the gullies.
        float dv = Sqrt((x - VOLCANO_X) * (x - VOLCANO_X) + (z - VOLCANO_Z) * (z - VOLCANO_Z));
        float ashK = SmoothStep(300.0f + 60.0f * noise, 380.0f + 60.0f * noise, h) * SmoothStep(1500.0f, 1100.0f, dv);
        Vec3 ash = Lerp(Col(0x5E5852), Col(0x2C2826), SmoothStep(470.0f, 600.0f, h));
        float ashNoise =
            ValueNoise(x / 60.0f, z / 60.0f + 11.0f, 73u) * 0.6f + ValueNoise(x / 22.0f, z / 22.0f, 79u) * 0.4f;
        ash = ash * (0.84f + 0.32f * ashNoise);
        float around = FastAtan2(z - VOLCANO_Z, x - VOLCANO_X);
        float streak = ValueNoise(around * 9.0f, dv / 260.0f, 83u);
        ash = Lerp(ash, Col(0x262220), SmoothStep(0.6f, 0.78f, streak) * SmoothStep(1200.0f, 300.0f, dv));
        // Sulphur and rust stains near the crater.
        ash = Lerp(ash, Col(0x7A6440), SmoothStep(0.7f, 0.85f, value50) * SmoothStep(420.0f, 260.0f, dv) * 0.5f);
        c = Lerp(c, ash, ashK);
        jungleW *= 1.0f - ashK;
        // Burnt, sparse forest on the lower slopes, below the ash.
        float scorch = SmoothStep(220.0f, 330.0f, h) * (1.0f - ashK) * SmoothStep(1500.0f, 1100.0f, dv);
        c = Lerp(c, Col(0x3A3A26), scorch * 0.5f);
        if (dv < CRATER_RADIUS * 0.6f && h < LAVA_LEVEL + 6.0f) {
            c = Lerp(Col(0xE8541A), Col(0xFFA040), fine);
            jungleW = 0.0f;
        }
        // Pirate rock: dark weathered basalt with rust stains.
        float dp = Sqrt((x - PIRATE_X) * (x - PIRATE_X) + (z - PIRATE_Z) * (z - PIRATE_Z));
        if (dp < 330.0f && h > 2.0f) {
            Vec3 basalt = Lerp(Col(0x34302C), Col(0x4E4640), fine);
            basalt = Lerp(basalt, Col(0x5A3A28), SmoothStep(0.7f, 0.85f, value15) * 0.6f);
            c = Lerp(c, basalt, SmoothStep(330.0f, 260.0f, dp));
            jungleW *= 1.0f - SmoothStep(330.0f, 260.0f, dp);
            rockW = Max(rockW, SmoothStep(330.0f, 260.0f, dp));
        }
    }
    // Broad lighter and darker patches over everything.
    c = c * (0.92f + 0.16f * macro);
    GroundSample sample;
    sample.color = c;
    sample.jungle = jungleW;
    sample.rock = rockW;
    return sample;
}

// The vertex colour of the ground: its albedo, and the jungle weight in alpha. The terrain is drawn opaque.
static uint32_t GroundColor(float x, float z, float h, const Vec3& n)
{
    GroundSample g = GroundAt(x, z, h, n);
    return PackARGB(Clamp(g.color.x, 0.0f, 1.0f), Clamp(g.color.y, 0.0f, 1.0f), Clamp(g.color.z, 0.0f, 1.0f),
                    g.jungle);
}

// Texture coordinates (macro tile per 400 m, the detail 25 times finer): from above on gentle ground, along the
// wall on steep ground (so cliffs are not smeared into vertical streaks): u runs along the wall, v with the height.
static Vec2 GroundUv(float x, float z, float h, const Vec3& n)
{
    if (n.y > 0.72f)
        return Vec2{x / UV_METRES, z / UV_METRES};
    float along = Abs(n.z) > Abs(n.x) ? x : z;
    return Vec2{along / UV_METRES, -h / UV_METRES};
}

// --- Island map

// The island map (MakeTerrainIslandMap): texels per side over the whole map, about 7.8 m a texel.
constexpr int ISLAND_MAP_SIZE = 1024;

// Fields over the height samples the island map interpolates: the smoothed normals, the jungle and rock weights and
// the sky's occlusion (1 open, toward 0 deep in the canyon).
struct GroundFields {
    std::vector<Vec3> normals;
    std::vector<float> jungle;
    std::vector<float> rock;
    std::vector<float> openness;
};

// How much of the sky a sample sees: the horizon's height in eight directions out to 250 m, as the sine of its angle,
// averaged.
static float Openness(int i, int j)
{
    static const int DIRECTIONS[8][2] = {{1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}, {1, -1}};
    float h0 = Sample(i, j);
    float occlusion = 0.0f;
    for (const auto& d : DIRECTIONS) {
        float length = Sqrt(static_cast<float>(d[0] * d[0] + d[1] * d[1])) * SPACING;
        float slope = 0.0f;
        for (int step = 1; step <= 8; step *= 2)
            slope = Max(slope, (Sample(i + d[0] * step, j + d[1] * step) - h0) / (length * step));
        occlusion += slope / Sqrt(1.0f + slope * slope);
    }
    return 1.0f - occlusion / 8.0f;
}

static GroundFields BuildGroundFields()
{
    GroundFields f;
    f.normals = SmoothNormals(0, 0, RESOLUTION, 1);
    size_t count = static_cast<size_t>(RESOLUTION) * RESOLUTION;
    f.jungle.resize(count);
    f.rock.resize(count);
    f.openness.resize(count);
    for (int j = 0; j < RESOLUTION; j++) {
        for (int i = 0; i < RESOLUTION; i++) {
            size_t k = static_cast<size_t>(j) * RESOLUTION + i;
            float x = -MAP_SIZE * 0.5f + i * SPACING;
            float z = -MAP_SIZE * 0.5f + j * SPACING;
            // Under the sea the ground has neither jungle nor rock (GroundAt's sea floor): no need to work it out.
            float h = Sample(i, j);
            GroundSample g = h < SEA_FLOOR_BELOW ? GroundSample() : GroundAt(x, z, h, f.normals[k]);
            f.jungle[k] = g.jungle;
            f.rock[k] = g.rock;
            f.openness[k] = Openness(i, j);
        }
    }
    return f;
}

// Bilinear lookup of a field at sample coordinates (fx, fz).
static float FieldAt(const std::vector<float>& field, float fx, float fz)
{
    int i = std::clamp(static_cast<int>(Floor(fx)), 0, RESOLUTION - 2);
    int j = std::clamp(static_cast<int>(Floor(fz)), 0, RESOLUTION - 2);
    float tx = Clamp(fx - i, 0.0f, 1.0f);
    float tz = Clamp(fz - j, 0.0f, 1.0f);
    const float* row0 = &field[static_cast<size_t>(j) * RESOLUTION + i];
    const float* row1 = row0 + RESOLUTION;
    float a = row0[0] + (row0[1] - row0[0]) * tx;
    float b = row1[0] + (row1[1] - row1[0]) * tx;
    return a + (b - a) * tz;
}

static Vec3 NormalFieldAt(const std::vector<Vec3>& field, float fx, float fz)
{
    int i = std::clamp(static_cast<int>(Floor(fx)), 0, RESOLUTION - 2);
    int j = std::clamp(static_cast<int>(Floor(fz)), 0, RESOLUTION - 2);
    float tx = Clamp(fx - i, 0.0f, 1.0f);
    float tz = Clamp(fz - j, 0.0f, 1.0f);
    const Vec3* row0 = &field[static_cast<size_t>(j) * RESOLUTION + i];
    const Vec3* row1 = row0 + RESOLUTION;
    return Lerp(Lerp(row0[0], row0[1], tx), Lerp(row1[0], row1[1], tx), tz);
}

// Catmull-Rom weights of the four samples around t in [0, 1).
static void CubicWeights(float t, float w[4])
{
    float t2 = t * t;
    float t3 = t2 * t;
    w[0] = 0.5f * (-t3 + 2.0f * t2 - t);
    w[1] = 0.5f * (3.0f * t3 - 5.0f * t2 + 2.0f);
    w[2] = 0.5f * (-3.0f * t3 + 4.0f * t2 + t);
    w[3] = 0.5f * (t3 - t2);
}

// One row of the height field interpolated smoothly (bicubic, so its slopes have no creases at the samples) at
// sample row fz: first down each sample column, then across. column holds the columns -1 .. RESOLUTION + 1.
static void SmoothRow(float fz, std::vector<float>& column)
{
    int j = static_cast<int>(Floor(fz));
    float wz[4];
    CubicWeights(fz - j, wz);
    column.resize(RESOLUTION + 3);
    for (int c = -1; c <= RESOLUTION + 1; c++) {
        float h = 0.0f;
        for (int b = 0; b < 4; b++)
            h += wz[b] * Sample(c, j - 1 + b);
        column[c + 1] = h;
    }
}

static float SmoothHeightAt(const std::vector<float>& column, float fx)
{
    int i = std::clamp(static_cast<int>(Floor(fx)), 0, RESOLUTION - 1);
    float wx[4];
    CubicWeights(fx - i, wx);
    return wx[0] * column[i] + wx[1] * column[i + 1] + wx[2] * column[i + 2] + wx[3] * column[i + 3];
}

// Relief finer than the height samples, in metres, and how deep a hollow it makes (0..1): canopy crowns over the
// jungle, hummocks and scrub in the open, gullies down the slopes, ledges of the beds on the cliffs and lava ridges on
// the volcano. Each is only worked out where it shows (the sea floor has none).
// Below this height the ground has no fine relief.
constexpr float RELIEF_FLOOR = -4.0f;

static float FineRelief(float x, float z, float h, float jungle, const Vec3& n, float& hollow)
{
    hollow = 0.0f;
    if (h < RELIEF_FLOOR)
        return 0.0f;
    float land = SmoothStep(-2.0f, 3.0f, h);
    float steep = SmoothStep(0.97f, 0.8f, n.y);
    float cliff = SmoothStep(0.85f, 0.6f, n.y);
    float relief = 0.0f;
    if (jungle > 0.02f) {
        relief += jungle * (2.6f * (ValueNoise(x / 13.0f, z / 13.0f, 301u) - 0.5f) +
                            1.6f * (ValueNoise(x / 33.0f, z / 33.0f, 303u) - 0.5f));
    }
    float open = (1.0f - jungle) * (1.0f - cliff) * land;
    if (open > 0.02f) {
        // Hummocks, and clumps of low scrub standing a metre or two out of the grass.
        float scrub = SmoothStep(0.62f, 0.8f, ValueNoise(x / 11.0f, z / 11.0f, 308u));
        relief += open * (2.4f * (ValueNoise(x / 42.0f, z / 42.0f, 305u) - 0.5f) +
                          1.0f * (ValueNoise(x / 17.0f, z / 17.0f, 307u) - 0.5f) + 1.6f * scrub);
    }
    // Gullies: the crests of ridged noise on axes turned off the world's (value noise's lattice shows along them).
    float gullies = steep * (1.0f - cliff) * land;
    if (gullies > 0.02f) {
        float gx = (x * 0.8f + z * 0.6f) / 90.0f;
        float gz = (z * 0.8f - x * 0.6f) / 90.0f;
        float ridge = 1.0f - Abs(Fbm(gx, gz, 2, 309u) * 2.0f - 1.0f);
        relief -= 4.0f * gullies * ridge * ridge * ridge;
    }
    float dv = Sqrt((x - VOLCANO_X) * (x - VOLCANO_X) + (z - VOLCANO_Z) * (z - VOLCANO_Z));
    if (dv < 1500.0f && h > 250.0f) {
        float around = FastAtan2(z - VOLCANO_Z, x - VOLCANO_X);
        relief += 2.5f * (RidgedFbm(around * 14.0f, dv / 90.0f, 1, 313u) - 0.5f) * SmoothStep(250.0f, 360.0f, h);
    }
    hollow = Clamp(-relief * 0.12f, 0.0f, 0.45f);
    // Ledges: the beds stepped every 22 m (warped so the steps wander, broken up), the risers steep, the treads
    // flatter; faint, the cliffs' buttresses (CliffRibs) are their main form.
    if (cliff > 0.02f) {
        float beds = h / 22.0f + 0.6f * ValueNoise(x / 90.0f, z / 90.0f, 311u);
        float tread = beds - Floor(beds);
        float broken = SmoothStep(0.35f, 0.6f, ValueNoise(x / 60.0f, h / 40.0f, 312u));
        relief += (SmoothStep(0.6f, 1.0f, tread) - tread) * 22.0f * 0.25f * cliff * broken;
    }
    return relief;
}

// The cliffs' big form: buttresses and gullies running down the faces (ridged noise over the ground, about 40 m
// across, whose crests cross a wall as ribs) broken every so often by the beds (steps of the height), so each rib
// has a lit side and a shadowed side as the light rakes along the wall. Returns the normal's offset, along the wall
// (the slope of the ribs across it); adds the gullies' depth to hollow.
static Vec3 CliffRibs(float x, float h, float z, const Vec3& n, float& hollow)
{
    Vec3 along = Vec3(-n.z, 0.0f, n.x);
    float length = Sqrt(along.x * along.x + along.z * along.z);
    if (length < 0.05f)
        return Vec3();
    along = along * (1.0f / length);
    // The beds shift the ribs' pattern, so a buttress steps sideways from one bed to the next.
    float bed = Floor(h / 26.0f + 0.5f * ValueNoise(x / 120.0f, z / 120.0f, 321u));
    float shift = 17.0f * bed;
    auto rib = [&](float s) {
        float px = x + along.x * s + shift;
        float pz = z + along.z * s - shift * 0.6f;
        float r = 1.0f - Abs(ValueNoise(px / 38.0f, pz / 38.0f, 323u) * 2.0f - 1.0f);
        return r * r;
    };
    constexpr float STEP = 4.0f;
    float here = rib(0.0f);
    float slope = (rib(STEP) - rib(-STEP)) / (2.0f * STEP) * 38.0f;
    hollow = Max(hollow, 0.2f * (1.0f - here));
    return along * Clamp(-0.6f * slope, -0.5f, 0.5f);
}

// Below this height the island map's bed is smooth: its normal straight up.
constexpr float SMOOTH_BED_BELOW = -4.0f;

ImageData MakeTerrainIslandMap()
{
    BuildTerrain();
    GroundFields fields = BuildGroundFields();
    constexpr int N = ISLAND_MAP_SIZE;
    const float texel = MAP_SIZE / N;
    ImageData image;
    image.width = N;
    image.height = N;
    image.pixels.resize(static_cast<size_t>(N) * N);
    // Three rows of heights (texels -1 .. N), rolled down the map, for the normals' central differences.
    std::vector<float> rows[3];
    std::vector<float> hollows[3];
    for (int r = 0; r < 3; r++) {
        rows[r].resize(N + 2);
        hollows[r].resize(N + 2);
    }
    std::vector<float> column;
    auto fillRow = [&](int j, std::vector<float>& heights, std::vector<float>& hollow) {
        float z = -MAP_SIZE * 0.5f + (j + 0.5f) * texel;
        float fz = (z / MAP_SIZE + 0.5f) * (RESOLUTION - 1);
        SmoothRow(fz, column);
        for (int i = -1; i <= N; i++) {
            float x = -MAP_SIZE * 0.5f + (i + 0.5f) * texel;
            float fx = (x / MAP_SIZE + 0.5f) * (RESOLUTION - 1);
            float h = SmoothHeightAt(column, fx);
            if (h < RELIEF_FLOOR) {
                // The sea floor has no fine relief (FineRelief's first test): skip the fields it would read.
                heights[i + 1] = h;
                hollow[i + 1] = 0.0f;
                continue;
            }
            Vec3 n = NormalFieldAt(fields.normals, fx, fz);
            float jungle = FieldAt(fields.jungle, fx, fz);
            heights[i + 1] = h + FineRelief(x, z, h, jungle, n, hollow[i + 1]);
        }
    };
    fillRow(-1, rows[0], hollows[0]);
    fillRow(0, rows[1], hollows[1]);
    for (int j = 0; j < N; j++) {
        fillRow(j + 1, rows[(j + 2) % 3], hollows[(j + 2) % 3]);
        const std::vector<float>& above = rows[j % 3];
        const std::vector<float>& here = rows[(j + 1) % 3];
        const std::vector<float>& below = rows[(j + 2) % 3];
        const std::vector<float>& hollow = hollows[(j + 1) % 3];
        float z = -MAP_SIZE * 0.5f + (j + 0.5f) * texel;
        float fz = (z / MAP_SIZE + 0.5f) * (RESOLUTION - 1);
        for (int i = 0; i < N; i++) {
            float x = -MAP_SIZE * 0.5f + (i + 0.5f) * texel;
            float fx = (x / MAP_SIZE + 0.5f) * (RESOLUTION - 1);
            float h = here[i + 1];
            if (h < SMOOTH_BED_BELOW) {
                // The smooth sea bed: the normal straight up, no rock, the sky's light from the samples' openness
                // and the fine relief's hollows (as the full path below works out for it).
                float open = FieldAt(fields.openness, fx, fz);
                float ambient = Clamp(0.25f + 0.85f * open * (1.0f - hollow[i + 1]), 0.3f, 1.0f);
                image.pixels[static_cast<size_t>(j) * N + i] = PackARGB(0.5f, 0.5f * ambient + 0.5f, 0.5f, 0.0f);
                continue;
            }
            float dhdx = (here[i + 2] - here[i]) / (2.0f * texel);
            float dhdz = (below[i + 1] - above[i + 1]) / (2.0f * texel);
            Vec3 n = Normalize(Vec3(-dhdx, 1.0f, -dhdz));
            float hole = hollow[i + 1];
            // The cliffs' buttresses and gullies turn the steep faces' normals along the wall.
            float cliff = SmoothStep(0.8f, 0.55f, n.y) * SmoothStep(2.0f, 10.0f, h);
            if (cliff > 0.01f) {
                float ribHollow = 0.0f;
                n = Normalize(n + CliffRibs(x, h, z, n, ribHollow) * cliff);
                hole = Max(hole, ribHollow * cliff);
            }
            // Under the sea the bed is smooth (the water hides it but in the shallowest band at the shore).
            n = Normalize(Lerp(n, Vec3(0.0f, 1.0f, 0.0f), SmoothStep(-0.5f, SMOOTH_BED_BELOW, h)));
            // The sky's light: the samples' openness, darker in the fine hollows; never quite black.
            float open = FieldAt(fields.openness, fx, fz);
            float ambient = Clamp(0.25f + 0.85f * open * (1.0f - hole), 0.3f, 1.0f);
            // Rock where the slope (of the smoothed samples, jittered, and of the fine relief) is steep, from about 40
            // degrees, and on the rock the samples mark.
            float rock = 0.0f;
            if (h >= -1.0f) {
                Vec3 smooth = NormalFieldAt(fields.normals, fx, fz);
                float jitter = 0.08f * (ValueNoise(x / 40.0f, z / 40.0f, 315u) - 0.5f);
                float steepness = Min(smooth.y + jitter, n.y + 0.12f);
                float marked = FieldAt(fields.rock, fx, fz) * SmoothStep(0.97f, 0.85f, n.y);
                rock = Max(SmoothStep(0.8f, 0.62f, steepness), marked);
            }
            Vec3 c = n * (0.5f * ambient) + Vec3(0.5f, 0.5f, 0.5f);
            image.pixels[static_cast<size_t>(j) * N + i] = PackARGB(c.x, c.y, c.z, rock);
        }
    }
    return image;
}

// --- Tiles

// A vertex of the terrain, pushed in or out across steep faces by up to CLIFF_PUSH metres (noise over about 40 m),
// so cliffs break up into facets and their outline is ragged; the gentle ground stays on the height field. The same
// for every tile at the same sample, so tiles still meet.
constexpr float CLIFF_PUSH = TERRAIN_CLIFF_PUSH;

static Vec3 CliffVertex(float x, float h, float z, const Vec3& n)
{
    float steep = SmoothStep(0.8f, 0.55f, n.y) * SmoothStep(2.0f, 12.0f, h);
    if (steep <= 0.0f)
        return Vec3(x, h, z);
    float push = (ValueNoise(x / 40.0f + h / 70.0f, z / 40.0f, 341u) - 0.5f) * 2.0f * CLIFF_PUSH * steep;
    Vec3 across = Normalize(Vec3(n.x, 0.0f, n.z));
    return Vec3(x, h, z) + across * push;
}

int TerrainTileCount()
{
    return TILES * TILES;
}

// A tile far under the sea is drawn with a quarter of the samples (it is only seen through the water).
static bool TileIsDeep(int tx, int tz)
{
    float maxH = -1e9f;
    for (int j = tz * TILE_CELLS; j <= (tz + 1) * TILE_CELLS; j++) {
        for (int i = tx * TILE_CELLS; i <= (tx + 1) * TILE_CELLS; i++)
            maxH = Max(maxH, Sample(i, j));
    }
    return maxH < -25.0f;
}

MeshData MakeTerrainTile(int index)
{
    BuildTerrain();
    int tx = index % TILES;
    int tz = index / TILES;
    bool deep = TileIsDeep(tx, tz);
    int step = deep ? 4 : 1;
    int n = TILE_CELLS / step;
    MeshData mesh;
    mesh.vertices.reserve(static_cast<size_t>(n + 1) * (n + 1) + 8 * n);
    mesh.indices.reserve(static_cast<size_t>(n) * n * 6 + 48 * n);
    std::vector<Vec3> normals = SmoothNormals(tx * TILE_CELLS, tz * TILE_CELLS, n + 1, step);
    for (int j = 0; j <= n; j++) {
        for (int i = 0; i <= n; i++) {
            int si = tx * TILE_CELLS + i * step;
            int sj = tz * TILE_CELLS + j * step;
            float x = -MAP_SIZE * 0.5f + si * SPACING;
            float z = -MAP_SIZE * 0.5f + sj * SPACING;
            float h = Sample(si, sj);
            Vec3 nrm = normals[static_cast<size_t>(j) * (n + 1) + i];
            Vec2 uv = GroundUv(x, z, h, nrm);
            AddVertex(mesh, CliffVertex(x, h, z, nrm), nrm, uv.x, uv.y, GroundColor(x, z, h, nrm));
        }
    }
    for (int j = 0; j < n; j++) {
        for (int i = 0; i < n; i++) {
            int a = j * (n + 1) + i;
            int b = a + 1;
            int c = a + n + 2;
            int d = a + n + 1;
            // Counter-clockwise seen from above (+Y): a(x,z) -> d(x,z+1) -> c -> b.
            if ((i + j) % 2 == 0) {
                AddTriangle(mesh, a, d, c);
                AddTriangle(mesh, a, c, b);
            } else {
                AddTriangle(mesh, a, d, b);
                AddTriangle(mesh, b, d, c);
            }
        }
    }
    // Skirts on the edges hide cracks between full and reduced tiles: a 30 m curtain hanging from each edge that
    // borders a reduced tile (or every edge of a reduced tile), with both faces.
    bool neighbourDeep[4] = {tz > 0 && TileIsDeep(tx, tz - 1), tx < TILES - 1 && TileIsDeep(tx + 1, tz),
                             tz < TILES - 1 && TileIsDeep(tx, tz + 1), tx > 0 && TileIsDeep(tx - 1, tz)};
    for (int edge = 0; edge < 4; edge++) {
        if (!deep && !neighbourDeep[edge])
            continue;
        for (int k = 0; k < n; k++) {
            int i0 = edge == 1 ? n : (edge == 3 ? 0 : k);
            int j0 = edge == 0 ? 0 : (edge == 2 ? n : k);
            int i1 = edge == 0 || edge == 2 ? k + 1 : i0;
            int j1 = edge == 1 || edge == 3 ? k + 1 : j0;
            Vertex va = mesh.vertices[j0 * (n + 1) + i0];
            Vertex vb = mesh.vertices[j1 * (n + 1) + i1];
            Vec3 pa(va.px, va.py, va.pz);
            Vec3 pb(vb.px, vb.py, vb.pz);
            Vec3 down(0.0f, -30.0f, 0.0f);
            AddCard(mesh, pa + down, pb + down, pb, pa, UvRect{va.u, va.v, vb.u, vb.v}, va.color, true);
        }
    }
    return mesh;
}

Vec3 TerrainTileCenter(int index)
{
    BuildTerrain();
    int tx = index % TILES;
    int tz = index / TILES;
    float lo = 1e9f;
    float hi = -1e9f;
    for (int j = tz * TILE_CELLS; j <= (tz + 1) * TILE_CELLS; j++) {
        for (int i = tx * TILE_CELLS; i <= (tx + 1) * TILE_CELLS; i++) {
            lo = Min(lo, Sample(i, j));
            hi = Max(hi, Sample(i, j));
        }
    }
    float tile = MAP_SIZE / TILES;
    return Vec3(-MAP_SIZE * 0.5f + (tx + 0.5f) * tile, (lo + hi) * 0.5f - 15.0f, -MAP_SIZE * 0.5f + (tz + 0.5f) * tile);
}

float TerrainTileRadius(int index)
{
    Vec3 c = TerrainTileCenter(index);
    int tx = index % TILES;
    int tz = index / TILES;
    float hi = -1e9f;
    for (int j = tz * TILE_CELLS; j <= (tz + 1) * TILE_CELLS; j++) {
        for (int i = tx * TILE_CELLS; i <= (tx + 1) * TILE_CELLS; i++)
            hi = Max(hi, Sample(i, j));
    }
    float half = MAP_SIZE / TILES * 0.5f;
    float dy = Max(hi - c.y, 30.0f);
    return Sqrt(2.0f * half * half + dy * dy);
}

// --- Sea

// Finest sea cell, the largest cell allowed inside the map, and the sea's extent.
constexpr float SEA_FINE = 62.5f;
constexpr float SEA_MAP_MAX = 250.0f;
constexpr float SEA_EXTENT = 16000.0f;
// Water repeat (metres per texture tile).
constexpr float WATER_METRES = 32.0f;

struct SeaBuilder {
    MeshData mesh;
    std::vector<int> index; // vertex of each finest-grid point, or -1
    int gridSize;
};

// The water's colour and opacity over a depth: a muted turquoise-blue in the shallows, blue-green, then deep
// blue-green; nearly opaque, so the bed shows only faintly in the shallowest band at the shore.
static uint32_t SeaColor(float depth)
{
    Vec3 lagoon = Col(0x3A8A94);
    Vec3 mid = Col(0x1B5C70);
    Vec3 deepC = Col(0x0E3550);
    Vec3 c;
    if (depth < 2.5f)
        c = lagoon;
    else if (depth < 18.0f)
        c = Lerp(lagoon, mid, SmoothStep(2.5f, 18.0f, depth));
    else
        c = Lerp(mid, deepC, SmoothStep(18.0f, 90.0f, depth));
    float a = Lerp(0.74f, 1.0f, SmoothStep(-0.5f, 7.0f, depth));
    return PackARGB(c.x, c.y, c.z, a);
}

static float TerrainOrSea(float x, float z)
{
    if (Abs(x) > MAP_SIZE * 0.5f || Abs(z) > MAP_SIZE * 0.5f)
        return -220.0f;
    return g_terrain.HeightAt(x, z);
}

static int SeaVertex(SeaBuilder& sb, int gx, int gz)
{
    int& slot = sb.index[static_cast<size_t>(gz) * (sb.gridSize + 1) + gx];
    if (slot >= 0)
        return slot;
    float x = -SEA_EXTENT + gx * SEA_FINE;
    float z = -SEA_EXTENT + gz * SEA_FINE;
    // Depth averaged over 90 m, so the lagoon colours follow the coast as soft curves, not grid steps.
    float depth = -(TerrainOrSea(x, z) * 2.0f + TerrainOrSea(x + 45.0f, z) + TerrainOrSea(x - 45.0f, z) +
                    TerrainOrSea(x, z + 45.0f) + TerrainOrSea(x, z - 45.0f)) / 6.0f;
    uint32_t color = SeaColor(depth);
    // The canyon river runs dark green between the walls.
    if (Abs(x) < 3700.0f && Abs(z - CanyonCenterZ(x)) < CanyonHalfWidth(x) + 40.0f && depth < 20.0f)
        color = PackARGB(0.13f, 0.24f, 0.2f, 0.88f);
    slot = AddVertex(sb.mesh, Vec3(x, 0.0f, z), Vec3(0, 1, 0), x / WATER_METRES, z / WATER_METRES, color);
    return slot;
}

// Lowest and highest terrain over a cell (sampled at the terrain's spacing).
static void CellRange(float x0, float z0, float size, float& lo, float& hi)
{
    lo = 1e9f;
    hi = -1e9f;
    float step = Min(size, SPACING);
    float half = MAP_SIZE * 0.5f;
    // Outside the map the sea floor is deep; only the part over the map needs sampling.
    if (x0 < -half || x0 + size > half || z0 < -half || z0 + size > half)
        lo = -220.0f;
    float xa = Max(x0, -half);
    float xb = Min(x0 + size, half);
    float za = Max(z0, -half);
    float zb = Min(z0 + size, half);
    for (float z = za; z <= zb + 0.1f; z += step) {
        for (float x = xa; x <= xb + 0.1f; x += step) {
            float h = TerrainOrSea(x, z);
            lo = Min(lo, h);
            hi = Max(hi, h);
        }
    }
    if (hi < lo)
        hi = lo;
}

static void SeaCell(SeaBuilder& sb, int gx, int gz, int cells)
{
    float size = cells * SEA_FINE;
    float x0 = -SEA_EXTENT + gx * SEA_FINE;
    float z0 = -SEA_EXTENT + gz * SEA_FINE;
    bool inMap = x0 < MAP_SIZE * 0.5f + 600.0f && x0 + size > -MAP_SIZE * 0.5f - 600.0f &&
                 z0 < MAP_SIZE * 0.5f + 600.0f && z0 + size > -MAP_SIZE * 0.5f - 600.0f;
    float lo = -220.0f;
    float hi = -220.0f;
    if (inMap)
        CellRange(x0, z0, size, lo, hi);
    // Dry land: no water drawn.
    if (lo > 3.0f)
        return;
    bool near = Abs(x0 + size * 0.5f) < 12000.0f && Abs(z0 + size * 0.5f) < 12000.0f;
    bool split = cells > 1 && ((inMap && size > SEA_MAP_MAX) || (inMap && hi > -40.0f) || (near && size > 1000.0f) ||
                               size > 4000.0f);
    if (split) {
        int h = cells / 2;
        SeaCell(sb, gx, gz, h);
        SeaCell(sb, gx + h, gz, h);
        SeaCell(sb, gx, gz + h, h);
        SeaCell(sb, gx + h, gz + h, h);
        return;
    }
    int a = SeaVertex(sb, gx, gz);
    int b = SeaVertex(sb, gx + cells, gz);
    int c = SeaVertex(sb, gx + cells, gz + cells);
    int d = SeaVertex(sb, gx, gz + cells);
    AddTriangle(sb.mesh, a, d, c);
    AddTriangle(sb.mesh, a, c, b);
}

// --- Shore foam

// Height of the coastline contour, and the foam strip's width on the land and sea sides of it.
constexpr float SHORE_LEVEL = 0.2f;
constexpr float FOAM_LAND = 2.5f;
constexpr float FOAM_SEA = 9.0f;
constexpr float FOAM_Y = 0.12f;
// Points of a smoothed coastline closer than this are merged.
constexpr float FOAM_SPACING = 10.0f;

// Crossing of the contour with the sample edge e (bottom edges 2k, left edges 2k + 1 of sample k).
static Vec2 EdgePoint(int e)
{
    int k = e / 2;
    int i = k % RESOLUTION;
    int j = k / RESOLUTION;
    int i2 = (e & 1) ? i : i + 1;
    int j2 = (e & 1) ? j + 1 : j;
    float a = Sample(i, j) - SHORE_LEVEL;
    float b = Sample(i2, j2) - SHORE_LEVEL;
    float t = Clamp(a / (a - b), 0.0f, 1.0f);
    float x = -MAP_SIZE * 0.5f + Lerp(static_cast<float>(i), static_cast<float>(i2), t) * SPACING;
    float z = -MAP_SIZE * 0.5f + Lerp(static_cast<float>(j), static_cast<float>(j2), t) * SPACING;
    return Vec2{x, z};
}

static void Link(std::vector<int>& links, int a, int b)
{
    for (int k = 0; k < 2; k++) {
        if (links[a * 2 + k] < 0) {
            links[a * 2 + k] = b;
            break;
        }
    }
    for (int k = 0; k < 2; k++) {
        if (links[b * 2 + k] < 0) {
            links[b * 2 + k] = a;
            break;
        }
    }
}

// The coastline as chains of points: marching squares on the height field at SHORE_LEVEL.
static std::vector<std::vector<Vec2>> CoastChains()
{
    int edges = RESOLUTION * RESOLUTION * 2;
    std::vector<int> links(static_cast<size_t>(edges) * 2, -1);
    for (int j = 0; j + 1 < RESOLUTION; j++) {
        for (int i = 0; i + 1 < RESOLUTION; i++) {
            bool c00 = Sample(i, j) > SHORE_LEVEL;
            bool c10 = Sample(i + 1, j) > SHORE_LEVEL;
            bool c11 = Sample(i + 1, j + 1) > SHORE_LEVEL;
            bool c01 = Sample(i, j + 1) > SHORE_LEVEL;
            int bottom = (j * RESOLUTION + i) * 2;
            int left = bottom + 1;
            int top = ((j + 1) * RESOLUTION + i) * 2;
            int right = (j * RESOLUTION + i + 1) * 2 + 1;
            int crossing[4];
            int n = 0;
            if (c00 != c10)
                crossing[n++] = bottom;
            if (c10 != c11)
                crossing[n++] = right;
            if (c11 != c01)
                crossing[n++] = top;
            if (c01 != c00)
                crossing[n++] = left;
            if (n == 2) {
                Link(links, crossing[0], crossing[1]);
            } else if (n == 4) {
                // Saddle: join by the cell centre's side.
                float centre = (Sample(i, j) + Sample(i + 1, j) + Sample(i + 1, j + 1) + Sample(i, j + 1)) * 0.25f;
                if ((centre > SHORE_LEVEL) == c00) {
                    Link(links, bottom, right);
                    Link(links, top, left);
                } else {
                    Link(links, bottom, left);
                    Link(links, top, right);
                }
            }
        }
    }
    std::vector<std::vector<Vec2>> chains;
    std::vector<uint8_t> used(static_cast<size_t>(edges), 0);
    // Open chains first (they start at an edge with one neighbour), then closed loops.
    for (int pass = 0; pass < 2; pass++) {
        for (int e = 0; e < edges; e++) {
            int degree = (links[e * 2] >= 0) + (links[e * 2 + 1] >= 0);
            if (used[e] || degree == 0 || (pass == 0 && degree != 1))
                continue;
            std::vector<Vec2> chain;
            int prev = -1;
            int cur = e;
            while (cur >= 0 && !used[cur]) {
                used[cur] = 1;
                chain.push_back(EdgePoint(cur));
                int next = links[cur * 2] != prev ? links[cur * 2] : links[cur * 2 + 1];
                prev = cur;
                cur = next;
            }
            if (chain.size() >= 4)
                chains.push_back(chain);
        }
    }
    return chains;
}

// Chaikin corner cutting (closed: the chain is a loop), then merges points closer than FOAM_SPACING.
static std::vector<Vec2> SmoothChain(const std::vector<Vec2>& in, bool closed)
{
    std::vector<Vec2> pts = in;
    for (int round = 0; round < 2; round++) {
        std::vector<Vec2> out;
        int n = static_cast<int>(pts.size());
        if (!closed)
            out.push_back(pts[0]);
        for (int i = 0; i < (closed ? n : n - 1); i++) {
            Vec2 a = pts[i];
            Vec2 b = pts[(i + 1) % n];
            out.push_back(Vec2{a.x * 0.75f + b.x * 0.25f, a.y * 0.75f + b.y * 0.25f});
            out.push_back(Vec2{a.x * 0.25f + b.x * 0.75f, a.y * 0.25f + b.y * 0.75f});
        }
        if (!closed)
            out.push_back(pts[n - 1]);
        pts = out;
    }
    std::vector<Vec2> sparse;
    for (const Vec2& p : pts) {
        if (!sparse.empty()) {
            Vec2 q = sparse.back();
            if ((p.x - q.x) * (p.x - q.x) + (p.y - q.y) * (p.y - q.y) < FOAM_SPACING * FOAM_SPACING)
                continue;
        }
        sparse.push_back(p);
    }
    return sparse;
}

// Appends the foam strip along every coastline to the sea mesh.
static void AddShoreFoam(MeshData& mesh)
{
    std::vector<std::vector<Vec2>> chains = CoastChains();
    uint32_t inner = PackARGB(0.96f, 0.97f, 0.95f, 0.9f);
    uint32_t outer = PackARGB(0.96f, 0.97f, 0.95f, 0.0f);
    for (const std::vector<Vec2>& raw : chains) {
        Vec2 first = raw.front();
        Vec2 last = raw.back();
        bool closed = (first.x - last.x) * (first.x - last.x) + (first.y - last.y) * (first.y - last.y) <
                      SPACING * SPACING * 2.0f;
        std::vector<Vec2> pts = SmoothChain(raw, closed);
        int n = static_cast<int>(pts.size());
        if (n < 3 || mesh.vertices.size() + n * 2 + 2 > 65000)
            continue;
        int base = static_cast<int>(mesh.vertices.size());
        int count = closed ? n + 1 : n;
        for (int k = 0; k < count; k++) {
            int i = k % n;
            Vec2 a = pts[i == 0 ? (closed ? n - 1 : 0) : i - 1];
            Vec2 b = pts[i == n - 1 ? (closed ? 0 : n - 1) : i + 1];
            Vec2 t = {b.x - a.x, b.y - a.y};
            float len = Sqrt(t.x * t.x + t.y * t.y);
            Vec2 side = {-t.y / Max(len, 1e-3f), t.x / Max(len, 1e-3f)};
            Vec2 p = pts[i];
            // Point the side vector out to sea (downhill).
            if (g_terrain.HeightAt(p.x + side.x * 6.0f, p.y + side.y * 6.0f) >
                g_terrain.HeightAt(p.x - side.x * 6.0f, p.y - side.y * 6.0f)) {
                side.x = -side.x;
                side.y = -side.y;
            }
            Vec3 land(p.x - side.x * FOAM_LAND, FOAM_Y, p.y - side.y * FOAM_LAND);
            Vec3 sea(p.x + side.x * FOAM_SEA, FOAM_Y, p.y + side.y * FOAM_SEA);
            AddVertex(mesh, land, Vec3(0, 1, 0), land.x / WATER_METRES, land.z / WATER_METRES, inner);
            AddVertex(mesh, sea, Vec3(0, 1, 0), sea.x / WATER_METRES, sea.z / WATER_METRES, outer);
        }
        for (int k = 0; k + 1 < count; k++) {
            int l0 = base + k * 2;
            int s0 = l0 + 1;
            int l1 = l0 + 2;
            int s1 = l0 + 3;
            const Vertex& vl0 = mesh.vertices[l0];
            const Vertex& vs0 = mesh.vertices[s0];
            const Vertex& vl1 = mesh.vertices[l1];
            // Counter-clockwise seen from above: the cross product of the two edges must point up.
            float cy = (vs0.pz - vl0.pz) * (vl1.px - vl0.px) - (vs0.px - vl0.px) * (vl1.pz - vl0.pz);
            if (cy > 0.0f) {
                AddTriangle(mesh, l0, s0, s1);
                AddTriangle(mesh, l0, s1, l1);
            } else {
                AddTriangle(mesh, l0, s1, s0);
                AddTriangle(mesh, l0, l1, s1);
            }
        }
    }
}

// --- Sea mesh

MeshData MakeSea()
{
    BuildTerrain();
    SeaBuilder sb;
    sb.gridSize = static_cast<int>(2.0f * SEA_EXTENT / SEA_FINE);
    sb.index.assign(static_cast<size_t>(sb.gridSize + 1) * (sb.gridSize + 1), -1);
    SeaCell(sb, 0, 0, sb.gridSize);
    AddShoreFoam(sb.mesh);
    return sb.mesh;
}

// --- Rings and landmarks

int RingCount()
{
    return RINGS;
}

Vec3 RingPosition(int index)
{
    float x = -2100.0f + index * 600.0f;
    return Vec3(x, 48.0f + 14.0f * FastSin(index * 1.7f), CanyonCenterZ(x));
}

Quat RingRotation(int index)
{
    float x = -2100.0f + index * 600.0f;
    float dzdx = (CanyonCenterZ(x + 1.0f) - CanyonCenterZ(x - 1.0f)) * 0.5f;
    Vec3 along = Normalize(Vec3(1.0f, 0.0f, dzdx));
    // The ring's axis (local Z) runs along the canyon toward the east: forward (-Z) points west.
    return QuatLook(-along, Vec3(0, 1, 0));
}

Vec3 HarbourPosition()
{
    return Vec3(BAY_X, 0.0f, BAY_Z);
}

Vec3 PirateBasePosition()
{
    BuildTerrain();
    return Vec3(PIRATE_X, g_terrain.HeightAt(PIRATE_X, PIRATE_Z) + PIRATE_TOWER, PIRATE_Z);
}

Vec3 VolcanoCraterPosition()
{
    return Vec3(VOLCANO_X, LAVA_LEVEL, VOLCANO_Z);
}

} // namespace content
