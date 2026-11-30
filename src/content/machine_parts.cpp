// UV-mapped primitives and material-map helpers for the machines (docs/design.md §7).
#include "content/machine_parts.h"

#include "content/noise.h"

namespace content {

// --- UV-mapped primitives

// A frame around an axis: e1 x e2 = -axis, the orientation AddSurface wants with flip set.
static void AxisFrame(const Vec3& axis, const Vec3& hint, Vec3& e1, Vec3& e2)
{
    Vec3 side = hint;
    if (LengthSq(Cross(axis, side)) < 1e-6f)
        side = Abs(axis.y) < 0.9f ? Vec3(0, 1, 0) : Vec3(1, 0, 0);
    e1 = Normalize(side - axis * Dot(side, axis));
    e2 = Cross(e1, axis);
}

// A fan closing an end: rim points from the frame, UVs flat over the rectangle.
static void AddCap(MeshData& mesh, const Vec3& c, const Vec3& e1, const Vec3& e2, const Vec3& normal, float r1,
                   float r2, int sides, const UvRect& uv, uint32_t color)
{
    float cu = (uv.u0 + uv.u1) * 0.5f;
    float cv = (uv.v0 + uv.v1) * 0.5f;
    float hu = (uv.u1 - uv.u0) * 0.5f;
    float hv = (uv.v1 - uv.v0) * 0.5f;
    int center = AddVertex(mesh, c, normal, cu, cv, color);
    int first = static_cast<int>(mesh.vertices.size());
    for (int i = 0; i < sides; i++) {
        float a = static_cast<float>(i) / sides * 2.0f * PI;
        float ca = FastCos(a);
        float sa = FastSin(a);
        AddVertex(mesh, c + e1 * (ca * r1) + e2 * (sa * r2), normal, cu + ca * hu, cv + sa * hv, color);
    }
    // Counter-clockwise seen from the normal's side.
    bool forward = Dot(Cross(e1, e2), normal) > 0.0f;
    for (int i = 0; i < sides; i++) {
        int p = first + i;
        int q = first + (i + 1) % sides;
        if (forward)
            AddTriangle(mesh, center, p, q);
        else
            AddTriangle(mesh, center, q, p);
    }
}

void AddMappedTube(MeshData& mesh, const Vec3& a, const Vec3& b, float ra, float rb, int sides, const UvRect& uv,
                   uint32_t color, bool caps, int rings)
{
    Vec3 axis = Normalize(b - a);
    Vec3 e1;
    Vec3 e2;
    AxisFrame(axis, Vec3(0, 1, 0), e1, e2);
    AddSurface(
        mesh, sides, rings,
        [&](float s, float t) {
            float ang = s * 2.0f * PI;
            return Lerp(a, b, t) + (e1 * FastCos(ang) + e2 * FastSin(ang)) * Lerp(ra, rb, t);
        },
        [&](float s, float t) {
            return MapUv(uv, s, t);
        },
        [&](float, float) {
            return color;
        },
        SurfaceOptions{true, true});
    if (!caps)
        return;
    if (ra > 0.0f)
        AddCap(mesh, a, e1, e2, -axis, ra, ra, sides, uv, color);
    if (rb > 0.0f)
        AddCap(mesh, b, e1, e2, axis, rb, rb, sides, uv, color);
}

void AddLatheZ(MeshData& mesh, const std::vector<Vec2>& profile, int sides, const UvRect& uv, uint32_t color,
               bool outward, const Vec3& center)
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
            float ang = s * 2.0f * PI;
            return center + Vec3(r * FastSin(ang), r * FastCos(ang), z);
        },
        [&](float s, float t) {
            return MapUv(uv, s, t);
        },
        [&](float, float) {
            return color;
        },
        SurfaceOptions{!outward, true});
}

void AddMappedDisc(MeshData& mesh, const Vec3& center, const Vec3& normal, float radius, int sides, const UvRect& uv,
                   uint32_t color)
{
    Vec3 n = Normalize(normal);
    Vec3 e1;
    Vec3 e2;
    AxisFrame(n, Vec3(0, 1, 0), e1, e2);
    AddCap(mesh, center, e1, e2, n, radius, radius, sides, uv, color);
}

void AddStrut(MeshData& mesh, const Vec3& a, const Vec3& b, float chord, float thickness, const Vec3& chordDir,
              const UvRect& uv, uint32_t color, int sides)
{
    Vec3 axis = Normalize(b - a);
    Vec3 e1;
    Vec3 e2;
    AxisFrame(axis, chordDir, e1, e2);
    float rc = chord * 0.5f;
    float rt = thickness * 0.5f;
    AddSurface(
        mesh, sides, 1,
        [&](float s, float t) {
            float ang = s * 2.0f * PI;
            float c = FastCos(ang);
            // A longer, sharper trailing half (toward +chordDir).
            float along = c > 0.0f ? c * 1.3f : c;
            return Lerp(a, b, t) + e1 * (along * rc) + e2 * (FastSin(ang) * rt);
        },
        [&](float s, float t) {
            return MapUv(uv, s, t);
        },
        [&](float, float) {
            return color;
        },
        SurfaceOptions{true, true});
    if (sides < 6)
        return;
    AddCap(mesh, a, e1, e2, -axis, rc, rt, sides, uv, color);
    AddCap(mesh, b, e1, e2, axis, rc, rt, sides, uv, color);
}

void AddWire(MeshData& mesh, const Vec3& a, const Vec3& b, float radius, const UvRect& uv, uint32_t color)
{
    AddMappedTube(mesh, a, b, radius, radius, 4, uv, color, false);
}

void AddOrientedEllipsoid(MeshData& mesh, const Vec3& center, const Vec3& radii, int slices, int stacks,
                          const UvRect& uv, uint32_t color, float yaw, float pitch, float roll)
{
    MeshData part;
    AddEllipsoid(part, Vec3(), radii, slices, stacks, uv, color);
    Append(mesh, part, Place(center, yaw, pitch, roll));
}

UvRect Inset(const UvRect& r, float fraction)
{
    float du = (r.u1 - r.u0) * fraction;
    float dv = (r.v1 - r.v0) * fraction;
    return UvRect{r.u0 + du, r.v0 + dv, r.u1 - du, r.v1 - dv};
}

// --- Material maps

SurfaceAtlas::SurfaceAtlas(int s, uint32_t ditherSeed)
    : size(s), seed(ditherSeed), albedo(static_cast<size_t>(s) * s, 0xFFFFFFFFu),
      height(static_cast<size_t>(s) * s, 0.0f), gloss(static_cast<size_t>(s) * s, 0)
{
}

// Integer hash of a texel, uniform in [0, 1).
static float TexelHash(uint32_t x, uint32_t y, uint32_t seed)
{
    uint32_t h = x * 0x8DA6B343u ^ y * 0xD8163841u ^ seed * 0xCB1AB31Fu;
    h ^= h >> 13;
    h *= 0x5BD1E995u;
    h ^= h >> 15;
    return (h & 0xFFFFFF) * (1.0f / 16777216.0f);
}

void SurfaceAtlas::Set(int x, int y, const Surface& surface)
{
    size_t i = static_cast<size_t>(y) * size + x;
    const Color& c = surface.albedo;
    float k = 1.0f + (TexelHash(x, y, seed) - 0.5f) * 0.035f;
    albedo[i] = PackARGB(c.r * k, c.g * k, c.b * k, c.a);
    height[i] = surface.height;
    gloss[i] = static_cast<uint8_t>(Clamp(surface.gloss, 0.0f, 1.0f) * 255.0f + 0.5f);
}

ImageData SurfaceAtlas::Albedo()
{
    ImageData img;
    img.width = size;
    img.height = size;
    img.pixels.swap(albedo);
    return img;
}

ImageData SurfaceAtlas::NormalMap(float strength, bool wrap) const
{
    return NormalFromHeight(height, gloss, size, size, strength, wrap);
}

ImageData NormalFromHeight(const std::vector<float>& heights, const std::vector<uint8_t>& gloss, int width,
                           int height, float strength, bool wrap)
{
    ImageData img;
    img.width = width;
    img.height = height;
    img.pixels.resize(static_cast<size_t>(width) * height);
    float k = strength / 8.0f;
    for (int y = 0; y < height; y++) {
        int y0 = wrap ? (y + height - 1) % height : (y > 0 ? y - 1 : 0);
        int y1 = wrap ? (y + 1) % height : (y < height - 1 ? y + 1 : y);
        const float* r0 = &heights[static_cast<size_t>(y0) * width];
        const float* r1 = &heights[static_cast<size_t>(y) * width];
        const float* r2 = &heights[static_cast<size_t>(y1) * width];
        for (int x = 0; x < width; x++) {
            int x0 = wrap ? (x + width - 1) % width : (x > 0 ? x - 1 : 0);
            int x1 = wrap ? (x + 1) % width : (x < width - 1 ? x + 1 : x);
            float gx = (r0[x1] + 2.0f * r1[x1] + r2[x1]) - (r0[x0] + 2.0f * r1[x0] + r2[x0]);
            float gy = (r2[x0] + 2.0f * r2[x] + r2[x1]) - (r0[x0] + 2.0f * r0[x] + r0[x1]);
            float nx = -gx * k;
            float ny = -gy * k;
            float inv = 1.0f / Sqrt(nx * nx + ny * ny + 1.0f);
            size_t i = static_cast<size_t>(y) * width + x;
            uint32_t rgb = PackARGB(nx * inv * 0.5f + 0.5f, ny * inv * 0.5f + 0.5f, inv * 0.5f + 0.5f, 0.0f);
            img.pixels[i] = (rgb & 0x00FFFFFFu) | (static_cast<uint32_t>(gloss[i]) << 24);
        }
    }
    return img;
}

ImageData HalveNormalMap(const ImageData& map)
{
    ImageData img;
    img.width = map.width / 2;
    img.height = map.height / 2;
    img.pixels.resize(static_cast<size_t>(img.width) * img.height);
    for (int y = 0; y < img.height; y++) {
        for (int x = 0; x < img.width; x++) {
            Vec3 n(0, 0, 0);
            float gloss = 0.0f;
            for (int k = 0; k < 4; k++) {
                uint32_t p = map.pixels[static_cast<size_t>(y * 2 + k / 2) * map.width + x * 2 + k % 2];
                n += Vec3(((p >> 16) & 0xFF) / 127.5f - 1.0f, ((p >> 8) & 0xFF) / 127.5f - 1.0f,
                          (p & 0xFF) / 127.5f - 1.0f);
                gloss += ((p >> 24) & 0xFF) / 255.0f;
            }
            n = n * (1.0f / Max(Sqrt(LengthSq(n)), 1e-6f));
            img.pixels[static_cast<size_t>(y) * img.width + x] =
                PackARGB(n.x * 0.5f + 0.5f, n.y * 0.5f + 0.5f, n.z * 0.5f + 0.5f, gloss * 0.25f);
        }
    }
    return img;
}

// --- Painting helpers

// The noise tables: two channels of 4-octave fractal noise, 256 x 256 tiling every 8 units.
constexpr int NOISE_SIZE = 256;
constexpr int NOISE_PERIOD = 8;

static const std::vector<float>& NoiseTable(int channel)
{
    static std::vector<float> tables[2];
    std::vector<float>& t = tables[channel];
    if (!t.empty())
        return t;
    t.resize(static_cast<size_t>(NOISE_SIZE) * NOISE_SIZE);
    float scale = static_cast<float>(NOISE_PERIOD) / NOISE_SIZE;
    for (int y = 0; y < NOISE_SIZE; y++) {
        for (int x = 0; x < NOISE_SIZE; x++)
            t[static_cast<size_t>(y) * NOISE_SIZE + x] =
                Fbm(x * scale, y * scale, 4, 0xA11CEu + channel * 977u, NOISE_PERIOD, 0.5f);
    }
    return t;
}

// Bilinear lookup in a noise table at (x, y) units.
static float SampleTable(const std::vector<float>& t, float x, float y)
{
    constexpr float K = static_cast<float>(NOISE_SIZE) / NOISE_PERIOD;
    float fx = x * K;
    float fy = y * K;
    float ix = Floor(fx);
    float iy = Floor(fy);
    float tx = fx - ix;
    float ty = fy - iy;
    int x0 = static_cast<int>(ix) & (NOISE_SIZE - 1);
    int y0 = static_cast<int>(iy) & (NOISE_SIZE - 1);
    int x1 = (x0 + 1) & (NOISE_SIZE - 1);
    int y1 = (y0 + 1) & (NOISE_SIZE - 1);
    const float* r0 = &t[static_cast<size_t>(y0) * NOISE_SIZE];
    const float* r1 = &t[static_cast<size_t>(y1) * NOISE_SIZE];
    float a = r0[x0] + (r0[x1] - r0[x0]) * tx;
    float b = r1[x0] + (r1[x1] - r1[x0]) * tx;
    return a + (b - a) * ty;
}

float TileNoise(float x, float y)
{
    return SampleTable(NoiseTable(0), x, y);
}

float TileNoise2(float x, float y)
{
    return SampleTable(NoiseTable(1), x, y);
}

float Grain(int x, int y, uint32_t seed)
{
    return TexelHash(static_cast<uint32_t>(x), static_cast<uint32_t>(y), seed);
}

float Groove(float d, float width)
{
    float a = Abs(d);
    if (a >= width)
        return 0.0f;
    float k = 1.0f - a / width;
    return k * k * (3.0f - 2.0f * k);
}

float RivetRow(float a, float b, float spacing, float radius)
{
    if (Abs(b) >= radius)
        return 0.0f;
    float da = a - spacing * Floor(a / spacing + 0.5f);
    float r2 = (da * da + b * b) / (radius * radius);
    return r2 < 1.0f ? Sqrt(1.0f - r2) : 0.0f;
}

float ChipMask(float x, float y, float wear, uint32_t seed)
{
    if (wear <= 0.0f)
        return 0.0f;
    float o = static_cast<float>(seed % 97u) * 0.37f;
    float n = TileNoise(x + o, y - o) * 0.6f + TileNoise2(x * 3.1f - o, y * 3.1f + o) * 0.4f;
    // The mixture has a median near 0.44 and a spread of about 0.1: wear 0 leaves almost no chips, wear 0.3 chips
    // ~4 % of the area, wear 1 ~30 %.
    float threshold = 0.75f - 0.25f * Clamp(wear, 0.0f, 1.5f);
    return Clamp((n - threshold) / 0.03f, 0.0f, 1.0f);
}

} // namespace content
