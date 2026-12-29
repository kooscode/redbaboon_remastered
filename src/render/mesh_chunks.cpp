// Mesh preparation for the GPU (mesh_chunks.h).
#include "render/mesh_chunks.h"

#include <math.h>

#include <algorithm>

namespace render {

namespace {

// Post-transform vertex cache size the triangle order is optimised for.
constexpr int VERTEX_CACHE_SIZE = 16;

// --- Triangle order

// Score of a vertex for the cache optimiser (Tom Forsyth, "Linear-Speed Vertex Cache Optimisation", 2006):
// vertices in the cache score higher (the last triangle's three a fixed amount), and vertices with few triangles
// left get a boost so they are finished off.
float VertexScore(int cachePosition, int trianglesLeft)
{
    // Both terms come from small tables built once (powf and sqrtf per call made mesh loading slow).
    constexpr int VALENCE_TABLE = 32;
    static float cacheScore[VERTEX_CACHE_SIZE];
    static float valenceScore[VALENCE_TABLE];
    static bool built = false;
    if (!built) {
        for (int i = 0; i < VERTEX_CACHE_SIZE; i++) {
            float t = 1.0f - static_cast<float>(i - 3) / (VERTEX_CACHE_SIZE - 3);
            cacheScore[i] = i < 3 ? 0.75f : powf(t, 1.5f);
        }
        for (int i = 1; i < VALENCE_TABLE; i++)
            valenceScore[i] = 2.0f / sqrtf(static_cast<float>(i));
        built = true;
    }
    if (trianglesLeft == 0)
        return -1.0f;
    float score = cachePosition >= 0 ? cacheScore[cachePosition] : 0.0f;
    if (trianglesLeft < VALENCE_TABLE)
        return score + valenceScore[trianglesLeft];
    return score + 2.0f / sqrtf(static_cast<float>(trianglesLeft));
}

float Axis(const Vertex& v, int axis)
{
    if (axis == 0)
        return v.px;
    return axis == 1 ? v.py : v.pz;
}

// Splits triangles (by their centres) in halves along the widest axis until each part has at most CHUNK_TRIANGLES
// and spans at most CHUNK_EXTENT (or is down to CHUNK_MIN_TRIANGLES): chunks stay balanced, small where the mesh is
// dense, and compact where its triangles are big (so each culls well against the view and the depth ranges).
void SplitTriangles(const std::vector<Vertex>& vertices, const std::vector<uint16_t>& indices,
                    std::vector<int>& triangles, int first, int count, std::vector<std::vector<uint16_t>>& chunks)
{
    float lo[3] = {1e30f, 1e30f, 1e30f};
    float hi[3] = {-1e30f, -1e30f, -1e30f};
    float extent = 0.0f;
    {
        float vlo[3] = {1e30f, 1e30f, 1e30f};
        float vhi[3] = {-1e30f, -1e30f, -1e30f};
        for (int i = first; i < first + count; i++) {
            for (int corner = 0; corner < 3; corner++) {
                const Vertex& v = vertices[indices[triangles[i] * 3 + corner]];
                for (int a = 0; a < 3; a++) {
                    vlo[a] = std::min(vlo[a], Axis(v, a));
                    vhi[a] = std::max(vhi[a], Axis(v, a));
                }
            }
        }
        for (int a = 0; a < 3; a++)
            extent = std::max(extent, vhi[a] - vlo[a]);
    }
    bool compact = extent <= CHUNK_EXTENT || count <= CHUNK_MIN_TRIANGLES;
    if (count <= CHUNK_TRIANGLES && compact) {
        std::vector<uint16_t> chunk;
        for (int i = first; i < first + count; i++) {
            int t = triangles[i];
            chunk.insert(chunk.end(), indices.begin() + t * 3, indices.begin() + t * 3 + 3);
        }
        chunks.push_back(std::move(chunk));
        return;
    }
    auto centre = [&](int t, int axis) {
        return Axis(vertices[indices[t * 3]], axis) + Axis(vertices[indices[t * 3 + 1]], axis) +
               Axis(vertices[indices[t * 3 + 2]], axis);
    };
    for (int i = first; i < first + count; i++) {
        for (int a = 0; a < 3; a++) {
            lo[a] = std::min(lo[a], centre(triangles[i], a));
            hi[a] = std::max(hi[a], centre(triangles[i], a));
        }
    }
    int axis = 0;
    for (int a = 1; a < 3; a++) {
        if (hi[a] - lo[a] > hi[axis] - lo[axis])
            axis = a;
    }
    int half = count / 2;
    std::nth_element(triangles.begin() + first, triangles.begin() + first + half, triangles.begin() + first + count,
                     [&](int a, int b) {
                         return centre(a, axis) < centre(b, axis);
                     });
    SplitTriangles(vertices, indices, triangles, first, half, chunks);
    SplitTriangles(vertices, indices, triangles, first + half, count - half, chunks);
}

// OptimizeTriangleOrder on a list whose vertices are numbered 0 .. vertexCount - 1, every one of them used.
void OptimizeDenseTriangleOrder(std::vector<uint16_t>& indices, int vertexCount)
{
    int triangleCount = static_cast<int>(indices.size() / 3);
    std::vector<int> trianglesLeft(vertexCount, 0);
    for (int i = 0; i < triangleCount * 3; i++)
        trianglesLeft[indices[i]]++;
    std::vector<int> firstTriangle(vertexCount + 1, 0);
    for (int v = 0; v < vertexCount; v++)
        firstTriangle[v + 1] = firstTriangle[v] + trianglesLeft[v];
    std::vector<int> vertexTriangles(triangleCount * 3);
    std::vector<int> fill(firstTriangle.begin(), firstTriangle.end() - 1);
    for (int t = 0; t < triangleCount; t++) {
        for (int c = 0; c < 3; c++)
            vertexTriangles[fill[indices[t * 3 + c]]++] = t;
    }

    std::vector<int> cachePosition(vertexCount, -1);
    std::vector<float> vertexScore(vertexCount);
    for (int v = 0; v < vertexCount; v++)
        vertexScore[v] = VertexScore(-1, trianglesLeft[v]);
    std::vector<float> triangleScore(triangleCount);
    std::vector<uint8_t> emitted(triangleCount, 0);
    for (int t = 0; t < triangleCount; t++) {
        triangleScore[t] = vertexScore[indices[t * 3]] + vertexScore[indices[t * 3 + 1]] +
                           vertexScore[indices[t * 3 + 2]];
    }

    std::vector<uint16_t> out;
    out.reserve(indices.size());
    // The simulated cache, most recent first; newCache is built from it for each emitted triangle.
    std::vector<int> cache;
    std::vector<int> newCache;
    cache.reserve(VERTEX_CACHE_SIZE + 3);
    newCache.reserve(VERTEX_CACHE_SIZE + 3);
    int scan = 0;
    int best = -1;
    while (static_cast<int>(out.size()) < triangleCount * 3) {
        if (best < 0) {
            // Nothing in the cache to continue from: take the best triangle not yet emitted.
            while (emitted[scan])
                scan++;
            best = scan;
            for (int t = scan; t < triangleCount; t++) {
                if (!emitted[t] && triangleScore[t] > triangleScore[best])
                    best = t;
            }
        }
        emitted[best] = 1;
        newCache.clear();
        for (int c = 0; c < 3; c++) {
            int v = indices[best * 3 + c];
            out.push_back(static_cast<uint16_t>(v));
            newCache.push_back(v);

            // Each vertex's list keeps its remaining triangles first: move this one behind them.
            int* list = &vertexTriangles[firstTriangle[v]];
            int active = trianglesLeft[v];
            for (int i = 0; i < active; i++) {
                if (list[i] == best) {
                    list[i] = list[active - 1];
                    list[active - 1] = best;
                    break;
                }
            }
            trianglesLeft[v]--;
        }
        for (int v : cache) {
            if (std::find(newCache.begin(), newCache.end(), v) == newCache.end())
                newCache.push_back(v);
        }
        for (size_t i = 0; i < newCache.size(); i++) {
            int v = newCache[i];
            if (i < static_cast<size_t>(VERTEX_CACHE_SIZE)) {
                cachePosition[v] = static_cast<int>(i);
            } else {
                cachePosition[v] = -1;
                vertexScore[v] = VertexScore(-1, trianglesLeft[v]);
            }
        }
        if (newCache.size() > static_cast<size_t>(VERTEX_CACHE_SIZE))
            newCache.resize(VERTEX_CACHE_SIZE);
        cache.swap(newCache);

        // Rescore the cached vertices' remaining triangles and continue with the best of them.
        best = -1;
        float bestScore = -1.0f;
        for (int v : cache)
            vertexScore[v] = VertexScore(cachePosition[v], trianglesLeft[v]);
        for (int v : cache) {
            for (int i = 0; i < trianglesLeft[v]; i++) {
                int t = vertexTriangles[firstTriangle[v] + i];
                float score = vertexScore[indices[t * 3]] + vertexScore[indices[t * 3 + 1]] +
                              vertexScore[indices[t * 3 + 2]];
                triangleScore[t] = score;
                if (score > bestScore) {
                    bestScore = score;
                    best = t;
                }
            }
        }
    }
    indices.swap(out);
}

} // namespace

// Reorders a triangle list so the GPU's post-transform cache shades each vertex as few times as possible.
void OptimizeTriangleOrder(std::vector<uint16_t>& indices, int vertexCount)
{
    // The work runs on the vertices the list uses, numbered densely: a chunk of a big mesh uses a few hundred of its
    // tens of thousands, and arrays over all of them for every chunk made loading slow. The order found is the same.
    std::vector<int> dense(vertexCount, -1);
    std::vector<uint16_t> original;
    original.reserve(indices.size());
    for (uint16_t& index : indices) {
        if (dense[index] < 0) {
            dense[index] = static_cast<int>(original.size());
            original.push_back(index);
        }
        index = static_cast<uint16_t>(dense[index]);
    }
    OptimizeDenseTriangleOrder(indices, static_cast<int>(original.size()));
    for (uint16_t& index : indices)
        index = original[index];
}

// Bounding sphere (box centre, farthest vertex) of the vertices a triangle list uses.
void BoundingSphere(const std::vector<Vertex>& vertices, const std::vector<uint16_t>& indices, Vec3& center,
                    float& radius)
{
    Vec3 lo(1e30f, 1e30f, 1e30f);
    Vec3 hi(-1e30f, -1e30f, -1e30f);
    for (uint16_t i : indices) {
        const Vertex& v = vertices[i];
        lo = Vec3(std::min(lo.x, v.px), std::min(lo.y, v.py), std::min(lo.z, v.pz));
        hi = Vec3(std::max(hi.x, v.px), std::max(hi.y, v.py), std::max(hi.z, v.pz));
    }
    center = (lo + hi) * 0.5f;
    float radiusSq = 0.0f;
    for (uint16_t i : indices) {
        const Vertex& v = vertices[i];
        radiusSq = std::max(radiusSq, LengthSq(Vec3(v.px, v.py, v.pz) - center));
    }
    radius = sqrtf(radiusSq);
}

int CountVertexTransforms(const uint16_t* indices, int count, int cacheSize)
{
    std::vector<int> cache(static_cast<size_t>(std::max(cacheSize, 1)), -1);
    size_t next = 0;
    int transforms = 0;
    for (int i = 0; i < count; i++) {
        int index = indices[i];
        if (std::find(cache.begin(), cache.end(), index) != cache.end())
            continue;
        cache[next] = index;
        next = (next + 1) % cache.size();
        transforms++;
    }
    return transforms;
}

// The mesh's triangles as chunks of at most CHUNK_TRIANGLES (one chunk for a small mesh).
std::vector<std::vector<uint16_t>> SplitIntoChunks(const std::vector<Vertex>& vertices,
                                                   const std::vector<uint16_t>& indices)
{
    int count = static_cast<int>(indices.size() / 3);
    std::vector<int> triangles(count);
    for (int t = 0; t < count; t++)
        triangles[t] = t;
    std::vector<std::vector<uint16_t>> chunks;
    SplitTriangles(vertices, indices, triangles, 0, count, chunks);
    return chunks;
}

// A triangle's normal by its winding, its length twice its area.
static Vec3 TriangleNormal(const std::vector<Vertex>& vertices, const uint16_t* corners)
{
    const Vertex& a = vertices[corners[0]];
    const Vertex& b = vertices[corners[1]];
    const Vertex& c = vertices[corners[2]];
    return Cross(Vec3(b.px - a.px, b.py - a.py, b.pz - a.pz), Vec3(c.px - a.px, c.py - a.py, c.pz - a.pz));
}

void FacingCone(const std::vector<Vertex>& vertices, const std::vector<uint16_t>& indices, Vec3& axis, float& cosine,
                float& sine)
{
    axis = Vec3(0.0f, 0.0f, 0.0f);
    cosine = 0.0f;
    sine = 1.0f;
    Vec3 sum(0.0f, 0.0f, 0.0f);
    std::vector<Vec3> normals;
    normals.reserve(indices.size() / 3);
    for (size_t i = 0; i + 2 < indices.size(); i += 3) {
        Vec3 normal = TriangleNormal(vertices, &indices[i]);
        float length = Length(normal);
        // (A triangle without area is never drawn.)
        if (length < 1e-9f)
            continue;
        normals.push_back(normal * (1.0f / length));
        sum += normals.back();
    }
    float length = Length(sum);
    if (normals.empty() || length < 1e-4f)
        return;
    axis = sum * (1.0f / length);
    float least = 1.0f;
    for (const Vec3& normal : normals)
        least = std::min(least, Dot(normal, axis));
    // A little wider for rounding.
    least -= 0.002f;
    if (least <= 0.0f)
        return;
    cosine = least;
    sine = sqrtf(1.0f - least * least);
}

} // namespace render
