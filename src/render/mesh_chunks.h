// Mesh preparation for the GPU, independent of the graphics API: triangle order for the post-transform vertex cache,
// big meshes cut into chunks that are culled on their own, and bounding spheres. render_xodk.cpp uses it.
#pragma once

#include "core/geometry.h"
#include "core/vmath.h"

#include <stdint.h>

#include <vector>

namespace render {

// Meshes are cut into chunks of at most CHUNK_TRIANGLES that span at most CHUNK_EXTENT metres (unless down to
// CHUNK_MIN_TRIANGLES), each culled on its own.
constexpr int CHUNK_TRIANGLES = 256;
constexpr float CHUNK_EXTENT = 400.0f;
constexpr int CHUNK_MIN_TRIANGLES = 16;

// Bounding sphere (box centre, farthest vertex) of the vertices a triangle list uses.
void BoundingSphere(const std::vector<Vertex>& vertices, const std::vector<uint16_t>& indices, Vec3& center,
                    float& radius);

// Reorders a triangle list so the GPU's post-transform cache shades each vertex as few times as possible.
void OptimizeTriangleOrder(std::vector<uint16_t>& indices, int vertexCount);

// How many times the vertex program runs for a triangle list drawn alone: the vertices that miss a first-in,
// first-out post-transform cache of `cacheSize` entries (the NV2A's keeps transformed vertices by index).
int CountVertexTransforms(const uint16_t* indices, int count, int cacheSize);

// The mesh's triangles as chunks of at most CHUNK_TRIANGLES (one chunk for a small mesh).
std::vector<std::vector<uint16_t>> SplitIntoChunks(const std::vector<Vertex>& vertices,
                                                   const std::vector<uint16_t>& indices);

// The cone a triangle list's faces (counter-clockwise from the front) point within: its axis, and the cosine and sine
// of its half angle; a cosine of 0 when it is as wide as a half space.
void FacingCone(const std::vector<Vertex>& vertices, const std::vector<uint16_t>& indices, Vec3& axis, float& cosine,
                float& sine);

} // namespace render
