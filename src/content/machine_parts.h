// Building blocks for the machines (planes, zeppelin, weapons): primitives whose every triangle carries a proper UV
// rectangle (the renderer derives tangents from the UVs for normal mapping), and the material-map helpers that turn
// a painted height field into a tangent-space normal map with a gloss mask in alpha. Internal to src/content
// (docs/design.md §7).
#pragma once

#include <stdint.h>

#include <vector>

#include "content/fast_math.h"
#include "content/mesh_builder.h"
#include "content/paint.h"
#include "core/geometry.h"
#include "core/vmath.h"

namespace content {

// --- UV-mapped primitives

// Cylinder or cone from a to b with radii ra and rb: u around (from the side vector), v from a to b. caps closes the
// ends with discs mapped flat onto the same rectangle. rings > 1 splits the length (for bending light).
void AddMappedTube(MeshData& mesh, const Vec3& a, const Vec3& b, float ra, float rb, int sides, const UvRect& uv,
                   uint32_t color, bool caps, int rings = 1);
// Surface of revolution around +Z: profile holds (radius, z) points; u around (from +Y toward +X), v along the
// profile. outward: the normals point away from the axis when the profile runs toward -Z (front-facing from
// outside); otherwise pass false.
void AddLatheZ(MeshData& mesh, const std::vector<Vec2>& profile, int sides, const UvRect& uv, uint32_t color,
               bool outward, const Vec3& center = Vec3());
// A flat disc facing normal, mapped flat onto the rectangle.
void AddMappedDisc(MeshData& mesh, const Vec3& center, const Vec3& normal, float radius, int sides, const UvRect& uv,
                   uint32_t color);
// A streamlined strut from a to b, closed at both ends: a teardrop section with its chord along chordDir (from the
// leading edge toward the trailing edge; u = 0 at the trailing edge). Under 6 sides the ends stay open.
void AddStrut(MeshData& mesh, const Vec3& a, const Vec3& b, float chord, float thickness, const Vec3& chordDir,
              const UvRect& uv, uint32_t color, int sides = 8);
// A thin wire (4 sides) from a to b.
void AddWire(MeshData& mesh, const Vec3& a, const Vec3& b, float radius, const UvRect& uv, uint32_t color);
// An ellipsoid placed with yaw, pitch and roll (radians) around its centre.
void AddOrientedEllipsoid(MeshData& mesh, const Vec3& center, const Vec3& radii, int slices, int stacks,
                          const UvRect& uv, uint32_t color, float yaw = 0.0f, float pitch = 0.0f, float roll = 0.0f);
// Inset of a rectangle by a fraction of its size on each side (keeps bilinear filtering inside it).
UvRect Inset(const UvRect& r, float fraction);

// --- Material maps

// What a painter produces for one texel: colour, height (in texels: 1 = one texel up) and gloss (0 matte .. 1).
struct Surface {
    Color albedo;
    float height;
    float gloss;
};

// A whole atlas of surface texels, painted region by region, then turned into images. The albedo is packed as it is
// set (0xAARRGGBB, with a faint noise for the 16-bit dither), the gloss as a byte: 6 bytes per texel while painting.
struct SurfaceAtlas {
    int size = 0;
    uint32_t seed = 0;
    std::vector<uint32_t> albedo;
    std::vector<float> height;
    std::vector<uint8_t> gloss;

    SurfaceAtlas(int s, uint32_t ditherSeed);
    void Set(int x, int y, const Surface& surface);
    // The albedo image (moves the pixels out: call it last).
    ImageData Albedo();
    // Tangent-space normal (x = +u, y = +v, z out; flat = 0x8080FF) from the height's Sobel gradient times
    // strength, gloss * 255 in alpha. wrap: the height tiles (else the borders clamp).
    ImageData NormalMap(float strength, bool wrap) const;
};

// A normal map at half the size: each texel the renormalised average of four, the gloss averaged.
ImageData HalveNormalMap(const ImageData& map);
// Normal map from a height field alone (used by the tileable textures).
ImageData NormalFromHeight(const std::vector<float>& heights, const std::vector<uint8_t>& gloss, int width,
                           int height, float strength, bool wrap);

// --- Painting helpers shared by the machines' painters

// Tileable fractal noise from a table built on first use (256 x 256, period 8 units, detail down to 1/8 unit), in
// about [0, 1]: a cheap stand-in for Fbm in per-texel loops. Two independent channels.
float TileNoise(float x, float y);
float TileNoise2(float x, float y);
// Per-texel white noise in [0, 1).
float Grain(int x, int y, uint32_t seed);

// Smooth bump of a groove: 1 at d = 0 falling to 0 at |d| = width (d and width in the same units).
float Groove(float d, float width);
// A row of rivets: distance along the row a, across it b (metres), spacing and head radius (metres). Returns the
// rivet's dome height 0..1.
float RivetRow(float a, float b, float spacing, float radius);
// Paint chips: 0 where the paint is intact, 1 where it is gone to bare metal (and 0.5..1 primer), from noise and a
// wear factor 0..1 (edges, walkways).
float ChipMask(float x, float y, float wear, uint32_t seed);

} // namespace content
