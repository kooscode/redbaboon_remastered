// GPU resources of the game: generates every mesh and texture with the content generator, uploads them and frees
// the CPU copies (docs/design.md §7). The prop groups get the fixed sun and sky light baked into their vertex colours,
// so they draw with the renderer's short unlit vertex program; the terrain is lit per pixel (render::DrawTerrain).
// Also makes the game's own tracer ribbon texture, and keeps the landmarks the mission needs.
#include "game/world.h"

#include <string.h>

#include <algorithm>
#include <chrono>
#include <unordered_map>

namespace game {

// The game's own textures are made 128 x 128: smaller textures did not show on the Xbox renderer (2026-11-11:
// content's 64 x 64 blob shadow and a 32 x 32 streak drew nothing; the same quad with a 256 x 256 texture drew).
constexpr int STREAK_SIZE = 128;
constexpr float ZEPPELIN_LOD_CELL = 6.0f;
constexpr float RING_LOD_CELL = 2.5f;

Assets assets;

// --- Helpers

// Multiplies every vertex colour by the sun and sky light its normal receives (the renderer's lit formula without
// specular: hemisphere ambient plus sun diffuse), clamped to 1.
static void BakeLighting(MeshData& mesh)
{
    render::Environment env;
    for (Vertex& v : mesh.vertices) {
        Vec3 n(v.nx, v.ny, v.nz);
        Vec3 ambient = Lerp(env.groundAmbient, env.ambient, n.y * 0.5f + 0.5f);
        Vec3 light = ambient + env.sunColor * fmaxf(Dot(n, env.sunDirection), 0.0f);
        float a = ((v.color >> 24) & 0xFF) / 255.0f;
        float r = ((v.color >> 16) & 0xFF) / 255.0f * light.x;
        float g = ((v.color >> 8) & 0xFF) / 255.0f * light.y;
        float b = (v.color & 0xFF) / 255.0f * light.z;
        v.color = PackARGB(r, g, b, a);
    }
}

static render::MeshId UploadBaked(MeshData mesh)
{
    BakeLighting(mesh);
    return render::CreateMesh(mesh);
}

// The side of a terrain tile's grid: content's tiles start with an (n+1) x (n+1) grid of vertices, row by row (the
// first row: the vertices whose z is that of the first; the cliffs' vertices are pushed a few metres off the grid,
// far less than its spacing).
static int TileGridSide(const MeshData& tile)
{
    int row = 0;
    while (row < static_cast<int>(tile.vertices.size()) && fabsf(tile.vertices[row].pz - tile.vertices[0].pz) < 12.0f)
        row++;
    return static_cast<int>(tile.vertices.size()) >= row * row ? row : 0;
}

// The geomorph of a tile grid of `side` x `side` vertices (the first of the mesh) drawn up to `distance`
// (render::DrawTerrain): u = each vertex's height at half the resolution (its own where the coarser grid has it, else
// the middle of the coarser edge or quad diagonal it lies on, as MakeTileLod splits quads: a to c), v = when the
// blend starts. `distance` 0: no blend (the coarsest level). Vertices after the grid keep their height.
static void SetMorphTargets(MeshData& tile, int side, float distance)
{
    for (Vertex& v : tile.vertices) {
        v.u = v.py;
        v.v = 0.0f;
    }
    if (distance <= 0.0f || side < 3 || (side - 1) % 2 != 0)
        return;
    float rate = 1.0f / (render::TERRAIN_MORPH_SHARE * distance);
    auto height = [&](int i, int j) {
        return tile.vertices[j * side + i].py;
    };
    for (int k = 0; k < side * side; k++) {
        Vertex& v = tile.vertices[k];
        int i = k % side;
        int j = k / side;
        v.v = rate;
        if (i % 2 == 1 && j % 2 == 1)
            v.u = (height(i - 1, j - 1) + height(i + 1, j + 1)) * 0.5f;
        else if (i % 2 == 1)
            v.u = (height(i - 1, j) + height(i + 1, j)) * 0.5f;
        else if (j % 2 == 1)
            v.u = (height(i, j - 1) + height(i, j + 1)) * 0.5f;
    }
}

// How far a coarse tile's skirts hang: more than two neighbouring levels of detail differ by on the steepest ridges.
constexpr float SKIRT_DEPTH = 120.0f;

// A coarser version of a terrain tile for distant drawing (`step` 2: half resolution, 4: a quarter). Content's
// tiles start with an (n+1) x (n+1) grid of vertices, row by row; this keeps every step-th vertex and hangs a
// two-sided skirt (SKIRT_DEPTH) from all four edges (the cracks against finer tiles are hidden behind it). Returns an empty
// mesh when the tile is already coarse. The skirts' triangles come after the surface's `surfaceIndices`.
static MeshData MakeTileLod(const MeshData& full, int step, int& surfaceIndices)
{
    surfaceIndices = 0;
    MeshData lod;
    int row = TileGridSide(full);
    int n = row - 1;
    if (n < 16 || n % step != 0)
        return lod;
    int half = n / step;
    for (int j = 0; j <= half; j++) {
        for (int i = 0; i <= half; i++)
            lod.vertices.push_back(full.vertices[(j * step) * row + i * step]);
    }
    int side = half + 1;
    for (int j = 0; j < half; j++) {
        for (int i = 0; i < half; i++) {
            uint16_t a = static_cast<uint16_t>(j * side + i);
            uint16_t b = static_cast<uint16_t>(a + 1);
            uint16_t c = static_cast<uint16_t>(a + side + 1);
            uint16_t d = static_cast<uint16_t>(a + side);
            const uint16_t quad[6] = {a, d, c, a, c, b};
            for (uint16_t index : quad)
                lod.indices.push_back(index);
        }
    }
    surfaceIndices = static_cast<int>(lod.indices.size());
    // Half resolution blends into a quarter before the quarter takes over; a quarter is the coarsest.
    SetMorphTargets(lod, side, step == 2 ? TILE_FAR_DISTANCE : 0.0f);
    // Skirts: for each edge, a strip from each pair of edge vertices down, both faces, following the edge's
    // blend.
    for (int edge = 0; edge < 4; edge++) {
        for (int k = 0; k < half; k++) {
            int i0 = edge == 1 ? half : (edge == 3 ? 0 : k);
            int j0 = edge == 0 ? 0 : (edge == 2 ? half : k);
            int i1 = edge == 0 || edge == 2 ? k + 1 : i0;
            int j1 = edge == 1 || edge == 3 ? k + 1 : j0;
            uint16_t top0 = static_cast<uint16_t>(j0 * side + i0);
            uint16_t top1 = static_cast<uint16_t>(j1 * side + i1);
            uint16_t base = static_cast<uint16_t>(lod.vertices.size());
            Vertex low0 = lod.vertices[top0];
            Vertex low1 = lod.vertices[top1];
            low0.py -= SKIRT_DEPTH;
            low1.py -= SKIRT_DEPTH;
            low0.u -= SKIRT_DEPTH;
            low1.u -= SKIRT_DEPTH;
            lod.vertices.push_back(low0);
            lod.vertices.push_back(low1);
            uint16_t b0 = base;
            uint16_t b1 = static_cast<uint16_t>(base + 1);
            const uint16_t strip[12] = {top0, b0, b1, top0, b1, top1, top0, b1, b0, top0, top1, b1};
            for (uint16_t index : strip)
                lod.indices.push_back(index);
        }
    }
    return lod;
}

// A coarse copy of a mesh for drawing at range (vertex clustering): vertices in the same cube of `cell` metres
// merge into the first of them, and triangles that collapse are dropped. Cheap and good enough where the mesh
// is a few dozen pixels across.
static MeshData MakeDistantMesh(const MeshData& mesh, float cell)
{
    MeshData out;
    std::unordered_map<uint64_t, uint16_t> cells;
    std::vector<uint16_t> remap(mesh.vertices.size());
    for (size_t i = 0; i < mesh.vertices.size(); i++) {
        const Vertex& v = mesh.vertices[i];
        auto key = [&](float c) {
            return static_cast<uint64_t>(static_cast<int64_t>(floorf(c / cell)) + 32768) & 0xFFFF;
        };
        uint64_t id = key(v.px) | (key(v.py) << 16) | (key(v.pz) << 32);
        auto found = cells.find(id);
        if (found == cells.end()) {
            uint16_t index = static_cast<uint16_t>(out.vertices.size());
            cells.emplace(id, index);
            out.vertices.push_back(v);
            remap[i] = index;
        } else {
            remap[i] = found->second;
        }
    }
    for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        uint16_t a = remap[mesh.indices[t]];
        uint16_t b = remap[mesh.indices[t + 1]];
        uint16_t c = remap[mesh.indices[t + 2]];
        if (a == b || b == c || a == c)
            continue;
        out.indices.push_back(a);
        out.indices.push_back(b);
        out.indices.push_back(c);
    }
    return out;
}

// A white ribbon, opaque along its centre line and fading to the edges (across: U) and the ends (along: V).
static ImageData MakeStreakImage()
{
    ImageData image;
    image.width = STREAK_SIZE;
    image.height = STREAK_SIZE;
    image.pixels.resize(STREAK_SIZE * STREAK_SIZE);
    for (int y = 0; y < STREAK_SIZE; y++) {
        for (int x = 0; x < STREAK_SIZE; x++) {
            float u = fabsf((x + 0.5f) / STREAK_SIZE * 2.0f - 1.0f);
            float v = fabsf((y + 0.5f) / STREAK_SIZE * 2.0f - 1.0f);
            float across = Clamp(1.0f - u * u, 0.0f, 1.0f);
            float along = Clamp((1.0f - v) * 4.0f, 0.0f, 1.0f);
            image.pixels[y * STREAK_SIZE + x] = PackARGB(1.0f, 1.0f, 1.0f, across * across * along);
        }
    }
    return image;
}

float GroundHeight(float x, float z)
{
    const content::Terrain* terrain = assets.terrain;
    if (!terrain)
        return 0.0f;
    float half = terrain->size * 0.5f;
    if (fabsf(x) >= half || fabsf(z) >= half)
        return 0.0f;
    return fmaxf(terrain->HeightAt(x, z), 0.0f);
}

// --- Loading

// The loading's timeline in the debug log: the milliseconds since the step before, on the loading thread (the main
// thread's uploads and the sound bank share the processor, so it is the wall clock), for finding what loads slowly.
static void LoadStep(const char* what)
{
    using Clock = std::chrono::steady_clock;
    static Clock::time_point last = Clock::now();
    Clock::time_point now = Clock::now();
    int ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(now - last).count());
    last = now;
    char line[96];
    snprintf(line, sizeof(line), "load: %s %d ms", what, ms);
    platform::Log(line);
}

// For each triangle of a terrain mesh, whether the ground under it has no rock (`rock`: the island map's texels with
// some), counting the texels around it that its texture's filter may reach.
static std::vector<uint8_t> WithoutRock(const MeshData& mesh, const std::vector<uint8_t>& rock, int side)
{
    constexpr int BORDER = 5;
    float size = assets.terrain->size;
    float scale = static_cast<float>(side) / size;
    auto texel = [&](float metres) {
        return static_cast<int>(floorf((metres + size * 0.5f) * scale));
    };
    std::vector<uint8_t> without(mesh.indices.size() / 3, 0);
    for (size_t t = 0; t < without.size(); t++) {
        const Vertex& a = mesh.vertices[mesh.indices[t * 3]];
        const Vertex& b = mesh.vertices[mesh.indices[t * 3 + 1]];
        const Vertex& c = mesh.vertices[mesh.indices[t * 3 + 2]];
        int x0 = std::max(texel(fminf(a.px, fminf(b.px, c.px))) - BORDER, 0);
        int x1 = std::min(texel(fmaxf(a.px, fmaxf(b.px, c.px))) + BORDER, side - 1);
        int z0 = std::max(texel(fminf(a.pz, fminf(b.pz, c.pz))) - BORDER, 0);
        int z1 = std::min(texel(fmaxf(a.pz, fmaxf(b.pz, c.pz))) + BORDER, side - 1);
        bool found = false;
        for (int z = z0; z <= z1 && !found; z++)
            found = memchr(rock.data() + static_cast<size_t>(z) * side + x0, 1,
                           static_cast<size_t>(x1 - x0 + 1)) != nullptr;
        without[t] = found ? 0 : 1;
    }
    return without;
}

// The terrain tiles, gathered into blocks of BLOCK_TILES x BLOCK_TILES: three meshes a block, its tiles at full, half
// and quarter resolution, each tile a part (the coarser ones' surface a part and their skirts the next: the sea's
// reflection needs no skirts), so the tiles drawn of a block go in a few draws.
static void LoadTerrainBlocks(ProgressFunction progress, const std::vector<uint8_t>& rock, int rockSide)
{
    assets.tileCount = std::min(content::TerrainTileCount(), MAX_TILES);
    int side = static_cast<int>(lroundf(sqrtf(static_cast<float>(assets.tileCount))));
    int blocksPerSide = (side + BLOCK_TILES - 1) / BLOCK_TILES;
    assets.terrainBlockCount = std::min(blocksPerSide * blocksPerSide, MAX_TERRAIN_BLOCKS);
    int made = 0;
    for (int block = 0; block < assets.terrainBlockCount; block++) {
        int bx = block % blocksPerSide;
        int bz = block / blocksPerSide;
        std::vector<int> tiles;
        for (int tz = bz * BLOCK_TILES; tz < std::min((bz + 1) * BLOCK_TILES, side); tz++) {
            for (int tx = bx * BLOCK_TILES; tx < std::min((bx + 1) * BLOCK_TILES, side); tx++)
                tiles.push_back(tz * side + tx);
        }
        MeshData mesh;
        std::vector<int> partStarts;
        std::vector<MeshData> lods[2];
        std::vector<int> surfaces[2];
        auto append = [&](MeshData& to, std::vector<int>& starts, const MeshData& part) {
            starts.push_back(static_cast<int>(to.indices.size()));
            uint16_t base = static_cast<uint16_t>(to.vertices.size());
            to.vertices.insert(to.vertices.end(), part.vertices.begin(), part.vertices.end());
            for (uint16_t index : part.indices)
                to.indices.push_back(static_cast<uint16_t>(base + index));
        };
        for (size_t k = 0; k < tiles.size(); k++) {
            int i = tiles[k];
            if (progress && made % 8 == 0)
                progress("Island", 0.45f * made / assets.tileCount);
            made++;
            MeshData tile = content::MakeTerrainTile(i);
            for (int level = 0; level < 2; level++) {
                int surface = 0;
                lods[level].push_back(MakeTileLod(tile, level == 0 ? 2 : 4, surface));
                surfaces[level].push_back(surface);
            }
            // Full resolution blends into half before half takes over (a deep tile, coarse already, does not).
            int side = TileGridSide(tile);
            SetMorphTargets(tile, side, side - 1 >= 16 ? TILE_LOD_DISTANCE : 0.0f);
            assets.tileBlock[i] = block;
            assets.tilePart[i] = static_cast<int>(partStarts.size());
            append(mesh, partStarts, tile);
            assets.tileCenter[i] = content::TerrainTileCenter(i);
            assets.tileRadius[i] = content::TerrainTileRadius(i);
        }
        assets.terrainBlock[block] = render::CreateTerrainMesh(mesh, partStarts, WithoutRock(mesh, rock, rockSide));
        // A tile that is coarse already (far under the sea) has no coarser versions (-1): it is its own.
        for (int level = 0; level < 2; level++) {
            MeshData coarse;
            std::vector<int> starts;
            for (size_t k = 0; k < tiles.size(); k++) {
                int i = tiles[k];
                int& part = level == 0 ? assets.tileHalfPart[i] : assets.tileFarPart[i];
                part = -1;
                if (lods[level][k].indices.empty())
                    continue;
                part = static_cast<int>(starts.size());
                append(coarse, starts, lods[level][k]);
                starts.push_back(starts.back() + surfaces[level][k]);
            }
            render::MeshId id = render::NO_MESH;
            if (!starts.empty())
                id = render::CreateTerrainMesh(coarse, starts, WithoutRock(coarse, rock, rockSide));
            (level == 0 ? assets.terrainBlockHalf : assets.terrainBlockFar)[block] = id;
        }
    }
}

static void LoadLevel(ProgressFunction progress)
{
    LoadStep("start");
    assets.terrain = &content::BuildTerrain();
    render::SetTerrainOccluder(assets.terrain->heights.data(), assets.terrain->resolution, assets.terrain->size,
                               TILE_LOD_DISTANCE, TILE_FAR_DISTANCE, content::TERRAIN_CLIFF_PUSH);
    MakeLoadingMap(*assets.terrain);
    LoadStep("height field and survey map");
    // The terrain's textures first, while the most memory is free (the island map's mip chain is about 5 MB until
    // it is compressed on upload).
    // Where the island map has rock, kept until the terrain's triangles are sorted by it.
    std::vector<uint8_t> rock;
    int rockSide = 0;
    {
        ImageData island = content::MakeTerrainIslandMap();
        rockSide = island.width;
        rock.resize(island.pixels.size());
        for (size_t i = 0; i < rock.size(); i++)
            rock[i] = (island.pixels[i] >> 24) != 0 ? 1 : 0;
        assets.terrainIsland = render::CreateTexture(island, true, false, true, false, false);
    }
    LoadStep("island map");
    assets.terrainGround = render::CreateTexture(content::MakeTerrainGroundDetail(), true, true, true, false, false);
    LoadStep("ground detail");
    assets.terrainRock = render::CreateTexture(content::MakeTerrainRockDetail(), true, true, true, false, false);
    LoadStep("rock detail");
    assets.volcano = content::VolcanoCraterPosition();
    assets.harbour = content::HarbourPosition();
    assets.wharf = content::HarbourWharfPosition();
    assets.pirateBase = content::PirateBasePosition();
    assets.lighthouseLamp = content::LighthouseLampPosition();
    assets.canyonArch = content::CanyonArchPosition();
    LoadTerrainBlocks(progress, rock, rockSide);
    std::vector<uint8_t>().swap(rock);
    LoadStep("terrain blocks");
    if (progress)
        progress("Palms", 0.45f);
    assets.propGroupCount = content::PropGroupCount();
    if (assets.propGroupCount > MAX_PROP_GROUPS)
        assets.propGroupCount = MAX_PROP_GROUPS;
    for (int i = 0; i < assets.propGroupCount; i++) {
        assets.propGroupCenter[i] = content::PropGroupCenter(i);
        assets.propGroupRadius[i] = content::PropGroupRadius(i);
    }
    // Each layer's groups go into as few meshes as the 16-bit indices allow, a part each, so the groups in view draw
    // together.
    for (int layer = 0; layer < PROP_LAYERS; layer++) {
        MeshData merged;
        std::vector<int> partStarts;
        auto upload = [&]() {
            if (partStarts.empty() || assets.propMeshCount == MAX_PROP_MESHES)
                return;
            assets.propMeshLayer[assets.propMeshCount] = layer;
            assets.propMesh[assets.propMeshCount++] = render::CreateMesh(merged, false, partStarts);
            merged = MeshData();
            partStarts.clear();
        };
        for (int i = 0; i < assets.propGroupCount; i++)
            assets.propGroupMesh[layer][i] = -1;
        for (int i = 0; i < assets.propGroupCount; i++) {
            MeshData group = content::MakePropLayer(i, static_cast<content::PropLayer>(layer));
            if (group.indices.empty())
                continue;
            BakeLighting(group);
            if (merged.vertices.size() + group.vertices.size() > 65535 ||
                static_cast<int>(partStarts.size()) == render::MAX_PARTS)
                upload();
            if (assets.propMeshCount == MAX_PROP_MESHES)
                break;
            assets.propGroupMesh[layer][i] = assets.propMeshCount;
            assets.propGroupPart[layer][i] = static_cast<int>(partStarts.size());
            partStarts.push_back(static_cast<int>(merged.indices.size()));
            uint16_t base = static_cast<uint16_t>(merged.vertices.size());
            merged.vertices.insert(merged.vertices.end(), group.vertices.begin(), group.vertices.end());
            for (uint16_t index : group.indices)
                merged.indices.push_back(static_cast<uint16_t>(base + index));
        }
        upload();
    }
    assets.palmClusterCount = content::PalmClusterCount();
    if (assets.palmClusterCount > MAX_PALM_CLUSTERS)
        assets.palmClusterCount = MAX_PALM_CLUSTERS;
    int palms = 0;
    for (int i = 0; i < assets.palmClusterCount; i++) {
        assets.palmCluster[i] = UploadBaked(content::MakePalmCluster(i));
        assets.palmClusterCenter[i] = content::PalmClusterCenter(i);
        assets.palmClusterRadius[i] = content::PalmClusterRadius(i);
        assets.palmClusterFirst[i] = palms;
        int first = content::PalmClusterFirst(i);
        for (int k = 0; k < content::PalmClusterSize(i) && palms < MAX_PALMS; k++) {
            // The impostor's centre and size as content specifies them.
            content::PalmInstance palm = content::Palm(first + k);
            render::Billboard& b = assets.palmBoard[palms++];
            b.position = (palm.base + palm.top) * 0.5f + WORLD_UP * (0.15f * palm.height);
            b.size = 1.3f * palm.height;
            b.color = 0xFFC8C8C8;
        }
        assets.palmClusterSize[i] = palms - assets.palmClusterFirst[i];
    }
    assets.palmImpostor = render::CreateTexture(content::MakePalmImpostorTexture(), true, false);
    LoadStep("props and palms");
    if (progress)
        progress("Sea", 0.55f);
    assets.sea = render::CreateMesh(content::MakeSea());
}

static void LoadPlanes()
{
    for (int i = 0; i < LIVERIES; i++) {
        content::Livery livery = static_cast<content::Livery>(i);
        assets.plane[i] = render::CreateMesh(content::MakePlane(livery, 0), true);
        assets.planeMid[i] = render::CreateMesh(content::MakePlane(livery, 1), true);
        assets.planeDistant[i] = render::CreateMesh(content::MakePlane(livery, 2));
        render::SetReflectionMesh(assets.plane[i], assets.planeDistant[i]);
        render::SetReflectionMesh(assets.planeMid[i], assets.planeDistant[i]);
        assets.canopy[i] = render::CreateMesh(content::MakeCanopyGlass(livery));
        assets.propeller[i] = render::CreateMesh(content::MakePropeller(livery));
        assets.propellerDisc[i] = render::CreateMesh(content::MakePropellerDisc(livery));
        // The albedo and the normal map come from one painting: asked for one after the other, the second is free.
        assets.planeTexture[i] = render::CreateTexture(content::MakePlaneTexture(livery), true, false, true);
        assets.planeNormal[i] = render::CreateTexture(content::MakePlaneNormalMap(livery), true, false, true);
        assets.propellerHub[i] = content::PropellerHub(livery);
        assets.gunMuzzle[i][0] = content::GunMuzzle(livery, 0);
        assets.gunMuzzle[i][1] = content::GunMuzzle(livery, 1);
    }
    assets.propellerTexture = render::CreateTexture(content::MakePropellerTexture(), true, false);
    assets.damage = render::CreateTexture(content::MakeDamageTexture(), true, true, true);
    assets.scarfCount = content::ScarfSegmentCount();
    if (assets.scarfCount > MAX_SCARF)
        assets.scarfCount = MAX_SCARF;
    assets.scarfLength = content::ScarfSegmentLength();
    assets.scarfAnchor = content::ScarfAnchor();
    for (int i = 0; i < assets.scarfCount; i++)
        assets.scarf[i] = content::MakeScarfSegment(i);
}

static void LoadZeppelin()
{
    MeshData zeppelin = content::MakeZeppelin();
    assets.zeppelin = render::CreateMesh(zeppelin, true);
    assets.zeppelinDistant = render::CreateMesh(MakeDistantMesh(zeppelin, ZEPPELIN_LOD_CELL), true);
    render::SetReflectionMesh(assets.zeppelin, assets.zeppelinDistant);
    assets.zeppelinBody = render::CreateMesh(content::MakeZeppelinBody(), true);
    assets.zeppelinFrame = render::CreateMesh(content::MakeZeppelinFrame(), true);
    assets.hullSectionCount = content::ZeppelinHullSectionCount();
    if (assets.hullSectionCount > MAX_HULL_SECTIONS)
        assets.hullSectionCount = MAX_HULL_SECTIONS;
    for (int i = 0; i < assets.hullSectionCount; i++)
        assets.hullSectionCenter[i] = content::ZeppelinHullSectionCenter(i);
    BuildZeppelinStages();
    assets.turret = render::CreateMesh(content::MakeTurret());
    assets.zeppelinEngine = render::CreateMesh(content::MakeZeppelinEngine());
    assets.zeppelinTexture = render::CreateTexture(content::MakeZeppelinTexture(), true, true, true);
    assets.zeppelinNormal = render::CreateTexture(content::MakeZeppelinNormalMap(), true, true, true);
    assets.rocket = render::CreateMesh(content::MakeBananaRocket());
    assets.crate = render::CreateMesh(content::MakeCrate());
    assets.crateChute = render::CreateMesh(content::MakeCrateChute());
    MeshData ring = content::MakeRing();
    assets.ring = render::CreateMesh(ring);
    assets.ringDistant = render::CreateMesh(MakeDistantMesh(ring, RING_LOD_CELL));
    render::SetReflectionMesh(assets.ring, assets.ringDistant);
}

void LoadLogo()
{
    if (assets.title == render::NO_TEXTURE)
        assets.title = render::CreateTexture(content::MakeTitleTexture(), false, false);
}

bool LoadAssets(ProgressFunction progress)
{
    LoadLogo();
    if (progress)
        progress("Island", 0.0f);
    LoadLevel(progress);
    LoadStep("sea");
    if (progress)
        progress("Planes", 0.6f);
    LoadPlanes();
    LoadStep("planes");
    if (progress)
        progress("Zeppelin", 0.72f);
    LoadZeppelin();
    LoadStep("zeppelin");
    if (progress)
        progress("Textures", 0.85f);
    assets.propsTexture = render::CreateTexture(content::MakePropsTexture(), true, false, true);
    assets.particles = render::CreateTexture(content::MakeParticleAtlas(), true, false);
    assets.clouds = render::CreateTexture(content::MakeCloudTexture(), true, false);
    assets.cirrus = render::CreateTexture(content::MakeCirrusTexture(), true, false);
    assets.cloudWisp = render::CreateTexture(content::MakeCloudWispTexture(), true, false);
    assets.seaWaves = render::CreateTexture(content::MakeSeaNormalMap(), true, true, true, true, false);
    LoadStep("world textures");
    assets.torchCount = std::min(content::TorchCount(), MAX_TORCHES);
    for (int i = 0; i < assets.torchCount; i++)
        assets.torches[i] = content::TorchPosition(i);
    assets.mistCount = std::min(content::MistSourceCount(), MAX_MIST);
    for (int i = 0; i < assets.mistCount; i++)
        assets.mist[i] = content::MistSource(i);
    assets.hud = render::CreateTexture(content::MakeHudTexture(), false, false);
    assets.streak = render::CreateTexture(MakeStreakImage(), false, false);
    CreateHudArt();
    CreateMenuArt();
    CreateControlsArt();
    LoadStep("HUD");
    BuildClouds();
    BuildWeather();
    LoadStep("clouds and weather");
    if (progress)
        progress("Ready", 1.0f);
    return assets.terrainBlock[0] != render::NO_MESH && assets.plane[0] != render::NO_MESH;
}

} // namespace game
