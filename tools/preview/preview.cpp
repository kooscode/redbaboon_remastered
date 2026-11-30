// Content preview: generates every mesh and texture of src/content, renders the meshes from three angles and some
// level views with a software rasteriser, writes the textures, and reports triangle counts and generation times.
// Usage: preview OUT_DIR (make preview: build/preview/), or preview --profile. docs/design.md §7.
#include "content/content.h"
#include "content/terrain_shape.h"
#include "game/world.h"
#include "raster.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <string>
#include <vector>

using namespace content;
using preview::Blend;
using preview::DrawOptions;
using preview::Raster;
using preview::MipImage;
using preview::TerrainShading;
using preview::MakeMips;

// Output folder (the command line's OUT_DIR).
static std::string g_out;

// --- Timing and reporting

static double Now()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

// Total generation time of everything timed.
static double g_totalTime = 0.0;

template <typename F>
static auto Timed(const char* name, F f)
{
    double t0 = Now();
    auto r = f();
    double dt = Now() - t0;
    g_totalTime += dt;
    printf("  %-28s %7.2f ms", name, dt * 1000.0);
    return r;
}

static MeshData TimedMesh(const char* name, MeshData (*f)())
{
    MeshData m = Timed(name, f);
    printf("  %6d tris %6d verts\n", static_cast<int>(m.indices.size() / 3), static_cast<int>(m.vertices.size()));
    return m;
}

static ImageData TimedImage(const char* name, ImageData (*f)())
{
    ImageData img = Timed(name, f);
    printf("  %dx%d\n", img.width, img.height);
    return img;
}

// --- Output

static void SaveTexture(const char* name, const ImageData& img)
{
    int w = img.width;
    int h = img.height;
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * 2 * h * 3);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t p = img.pixels[static_cast<size_t>(y) * w + x];
            float a = ((p >> 24) & 0xFF) / 255.0f;
            float checker = ((x / 8 + y / 8) % 2) ? 0.35f : 0.55f;
            uint8_t* o = &rgb[(static_cast<size_t>(y) * w * 2 + x) * 3];
            for (int c = 0; c < 3; c++) {
                float v = ((p >> (16 - c * 8)) & 0xFF) / 255.0f;
                o[c] = static_cast<uint8_t>((v * a + checker * (1.0f - a)) * 255.0f + 0.5f);
            }
            uint8_t* q = &rgb[(static_cast<size_t>(y) * w * 2 + w + x) * 3];
            q[0] = q[1] = q[2] = static_cast<uint8_t>(a * 255.0f + 0.5f);
        }
    }
    std::string path = g_out + "/tex_" + name + ".png";
    preview::WritePng(path.c_str(), w * 2, h, rgb.data(), 3);
}

static void Save(const std::string& name, Raster& r)
{
    int w = 0;
    int h = 0;
    std::vector<uint8_t> px = r.Resolve(w, h);
    std::string path = g_out + "/" + name + ".png";
    preview::WritePng(path.c_str(), w, h, px.data(), 3);
}

// Pastes several resolved views side by side into one PNG.
static void SaveSheet(const std::string& name, std::vector<Raster*> views)
{
    int w = 0;
    int h = 0;
    std::vector<std::vector<uint8_t>> parts;
    for (Raster* r : views)
        parts.push_back(r->Resolve(w, h));
    int total = w * static_cast<int>(parts.size());
    std::vector<uint8_t> out(static_cast<size_t>(total) * h * 3);
    for (size_t i = 0; i < parts.size(); i++) {
        for (int y = 0; y < h; y++)
            memcpy(&out[(static_cast<size_t>(y) * total + i * w) * 3], &parts[i][static_cast<size_t>(y) * w * 3],
                   static_cast<size_t>(w) * 3);
    }
    std::string path = g_out + "/" + name + ".png";
    preview::WritePng(path.c_str(), total, h, out.data(), 3);
}

// --- Mesh views

struct Part {
    const MeshData* mesh;
    Mat4 model;
    DrawOptions options;
};

static void Bounds(const std::vector<Part>& parts, Vec3& center, float& radius)
{
    Vec3 lo(1e30f, 1e30f, 1e30f);
    Vec3 hi(-1e30f, -1e30f, -1e30f);
    for (const Part& p : parts) {
        for (const Vertex& v : p.mesh->vertices) {
            Vec3 w = TransformPoint(p.model, Vec3(v.px, v.py, v.pz));
            lo = Vec3(fminf(lo.x, w.x), fminf(lo.y, w.y), fminf(lo.z, w.z));
            hi = Vec3(fmaxf(hi.x, w.x), fmaxf(hi.y, w.y), fmaxf(hi.z, w.z));
        }
    }
    center = (lo + hi) * 0.5f;
    radius = Length(hi - lo) * 0.5f;
}

// Renders the parts from three angles (front three-quarter from above, side, rear three-quarter from below).
// focusRadius > 0 frames a sphere around focus instead of the whole model.
static void ViewParts(const std::string& name, const std::vector<Part>& parts, float zoom = 1.0f,
                      Vec3 focus = Vec3(), float focusRadius = 0.0f)
{
    Vec3 center;
    float radius = 0.0f;
    Bounds(parts, center, radius);
    if (focusRadius > 0.0f) {
        center = focus;
        radius = focusRadius;
    }
    static const float ANGLES[3][2] = {{-35.0f, 22.0f}, {-90.0f, 4.0f}, {150.0f, 25.0f}};
    std::vector<Raster*> views;
    for (int i = 0; i < 3; i++) {
        Raster* r = new Raster(1024, 1024);
        float yaw = ANGLES[i][0] * DEG;
        float pitch = ANGLES[i][1] * DEG;
        Vec3 dir(sinf(yaw) * cosf(pitch), sinf(pitch), -cosf(yaw) * cosf(pitch));
        float fov = 40.0f * DEG;
        float dist = radius / sinf(fov * 0.5f) * 0.8f / zoom;
        Vec3 eye = center + dir * dist;
        r->SetCamera(eye, QuatLook(center - eye, Vec3(0, 1, 0)), fov, 0.05f * radius, dist + radius * 4.0f);
        preview::Light light;
        light.fogStart = 1e6f;
        light.fogEnd = 2e6f;
        r->SetLight(light);
        r->ClearSky(Vec3(0.16f, 0.38f, 0.72f), Vec3(0.79f, 0.87f, 0.92f));
        for (const Part& p : parts) {
            if (p.options.blend == Blend::OPAQUE || p.options.blend == Blend::ALPHA_TEST)
                r->Draw(*p.mesh, p.model, p.options);
        }
        for (const Part& p : parts) {
            if (p.options.blend == Blend::ALPHA || p.options.blend == Blend::ADDITIVE)
                r->Draw(*p.mesh, p.model, p.options);
        }
        views.push_back(r);
    }
    SaveSheet("mesh_" + name, views);
    for (Raster* r : views)
        delete r;
}

static DrawOptions Opts(const ImageData* tex, Blend blend = Blend::OPAQUE, float specular = 0.3f)
{
    DrawOptions o;
    o.texture = tex;
    o.blend = blend;
    o.specular = specular;
    return o;
}

// --- Material maps

// The albedo lit through its normal map by a light from the upper left (in texture space), with the gloss as a
// specular highlight: a quick way to judge a normal map and its gloss next to the albedo.
static void SaveLitTexture(const char* name, const ImageData& albedo, const ImageData& normal)
{
    int w = albedo.width;
    int h = albedo.height;
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3);
    Vec3 l = Normalize(Vec3(-0.45f, -0.45f, 0.75f));
    Vec3 half = Normalize(l + Vec3(0, 0, 1));
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            size_t i = static_cast<size_t>(y) * w + x;
            uint32_t a = albedo.pixels[i];
            uint32_t n = normal.pixels[(static_cast<size_t>(y) * normal.height / h) * normal.width +
                                       static_cast<size_t>(x) * normal.width / w];
            Vec3 nv(((n >> 16) & 0xFF) / 127.5f - 1.0f, ((n >> 8) & 0xFF) / 127.5f - 1.0f, (n & 0xFF) / 127.5f - 1.0f);
            nv = Normalize(nv);
            float gloss = ((n >> 24) & 0xFF) / 255.0f;
            float diffuse = 0.3f + 0.8f * fmaxf(Dot(nv, l), 0.0f);
            float spec = gloss * powf(fmaxf(Dot(nv, half), 0.0f), 8.0f + 56.0f * gloss) * 0.6f;
            for (int c = 0; c < 3; c++) {
                float v = ((a >> (16 - c * 8)) & 0xFF) / 255.0f * diffuse + spec;
                rgb[i * 3 + c] = static_cast<uint8_t>(fminf(v, 1.0f) * 255.0f + 0.5f);
            }
        }
    }
    std::string path = g_out + "/tex_" + name + ".png";
    preview::WritePng(path.c_str(), w, h, rgb.data(), 3);
}

// Decodes a texel's rgb as a vector (x 2 - 1).
static Vec3 DecodeNormal(uint32_t p)
{
    return Vec3(((p >> 16) & 0xFF) / 127.5f - 1.0f, ((p >> 8) & 0xFF) / 127.5f - 1.0f, (p & 0xFF) / 127.5f - 1.0f);
}

// The island map shaded as the terrain's combiners light it (sun x N.L + ambient x occlusion, N shortened by the
// occlusion), grey, with the rock alpha tinting red: a check of the map's relief and occlusion.
static void SaveIslandShaded(const char* name, const ImageData& island, const Vec3& sun)
{
    int w = island.width;
    int h = island.height;
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            size_t i = static_cast<size_t>(y) * w + x;
            uint32_t p = island.pixels[i];
            Vec3 n = DecodeNormal(p);
            float rock = ((p >> 24) & 0xFF) / 255.0f;
            float light = 0.75f * fmaxf(Dot(n, sun), 0.0f) + 0.4f * Dot(n, n);
            float v = fminf(light, 1.0f);
            rgb[i * 3 + 0] = static_cast<uint8_t>(fminf(v * (1.0f + 0.3f * rock), 1.0f) * 255.0f);
            rgb[i * 3 + 1] = static_cast<uint8_t>(v * (1.0f - 0.15f * rock) * 255.0f);
            rgb[i * 3 + 2] = static_cast<uint8_t>(v * (1.0f - 0.15f * rock) * 255.0f);
        }
    }
    std::string path = g_out + "/tex_" + name + ".png";
    preview::WritePng(path.c_str(), w, h, rgb.data(), 3);
}

// A detail tile (normal + luminance) lit as the terrain's combiners light it on a flat face: luminance x 2 x (sun x
// (flat N.L + the bump's L) + ambient), the light `l` in the tile's frame (x along u, y along v, z out).
static void SaveDetailLit(const char* name, const ImageData& detail, const Vec3& l)
{
    int w = detail.width;
    int h = detail.height;
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            size_t i = static_cast<size_t>(y) * w + x;
            uint32_t p = detail.pixels[i];
            Vec3 n = DecodeNormal(p);
            float lum = ((p >> 24) & 0xFF) / 255.0f;
            float bump = n.x * l.x + n.y * l.y;
            float light = 0.8f * fmaxf(l.z + bump * 2.0f, 0.0f) + 0.35f;
            float v = fminf(lum * 2.0f * light * 0.6f, 1.0f);
            rgb[i * 3 + 0] = static_cast<uint8_t>(v * 255.0f);
            rgb[i * 3 + 1] = static_cast<uint8_t>(v * 0.96f * 255.0f);
            rgb[i * 3 + 2] = static_cast<uint8_t>(v * 0.9f * 255.0f);
        }
    }
    std::string path = g_out + "/tex_" + name + ".png";
    preview::WritePng(path.c_str(), w, h, rgb.data(), 3);
}

// The albedo with the damage texture applied (tiled twice over the atlas) at three damage levels side by side.
static void SaveDamaged(const char* name, const ImageData& albedo, const ImageData& damage)
{
    int w = albedo.width;
    int h = albedo.height;
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * 3 * h * 3);
    static const float LEVELS[3] = {0.15f, 0.45f, 0.8f};
    for (int k = 0; k < 3; k++) {
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                uint32_t a = albedo.pixels[static_cast<size_t>(y) * w + x];
                uint32_t d = damage.pixels[static_cast<size_t>((y * 2) % damage.height) * damage.width +
                                           (x * 2) % damage.width];
                bool shown = ((d >> 24) & 0xFF) / 255.0f < LEVELS[k];
                uint32_t p = shown ? d : a;
                uint8_t* o = &rgb[(static_cast<size_t>(y) * w * 3 + k * w + x) * 3];
                o[0] = (p >> 16) & 0xFF;
                o[1] = (p >> 8) & 0xFF;
                o[2] = p & 0xFF;
            }
        }
    }
    std::string path = g_out + "/tex_" + name + ".png";
    preview::WritePng(path.c_str(), w * 3, h, rgb.data(), 3);
}

// Triangles with real area whose UVs have (almost) none: the renderer cannot derive a tangent for them.
static int DegenerateUvTriangles(const MeshData& mesh)
{
    int count = 0;
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const Vertex& a = mesh.vertices[mesh.indices[i]];
        const Vertex& b = mesh.vertices[mesh.indices[i + 1]];
        const Vertex& c = mesh.vertices[mesh.indices[i + 2]];
        Vec3 e1(b.px - a.px, b.py - a.py, b.pz - a.pz);
        Vec3 e2(c.px - a.px, c.py - a.py, c.pz - a.pz);
        float area = Length(Cross(e1, e2));
        float uvArea = fabsf((b.u - a.u) * (c.v - a.v) - (c.u - a.u) * (b.v - a.v));
        if (area > 1e-6f && uvArea < 1e-9f)
            count++;
    }
    return count;
}

// --- Planes

// Renders the levels of detail from the same angle side by side.
static void ViewLods(const std::string& name, const MeshData* lods, int count, const ImageData* tex)
{
    std::vector<Raster*> views;
    for (int i = 0; i < count; i++) {
        Raster* r = new Raster(1024, 1024);
        Vec3 center(0, 0, 0);
        float yaw = -35.0f * DEG;
        float pitch = 22.0f * DEG;
        Vec3 dir(sinf(yaw) * cosf(pitch), sinf(pitch), -cosf(yaw) * cosf(pitch));
        float dist = 18.0f;
        Vec3 eye = center + dir * dist;
        r->SetCamera(eye, QuatLook(center - eye, Vec3(0, 1, 0)), 40.0f * DEG, 0.5f, 100.0f);
        preview::Light light;
        light.fogStart = 1e6f;
        light.fogEnd = 2e6f;
        r->SetLight(light);
        r->ClearSky(Vec3(0.16f, 0.38f, 0.72f), Vec3(0.79f, 0.87f, 0.92f));
        DrawOptions o;
        o.texture = tex;
        o.specular = 0.4f;
        r->Draw(lods[i], MatIdentity(), o);
        views.push_back(r);
    }
    SaveSheet("mesh_" + name, views);
    for (Raster* r : views)
        delete r;
}

static void PreviewPlanes()
{
    printf("planes\n");
    static const Livery LIVERIES[3] = {Livery::PLAYER_RED, Livery::PIRATE_GREEN, Livery::PIRATE_PURPLE};
    static const char* NAMES[3] = {"player", "pirate", "ace"};
    ImageData damage = TimedImage("MakeDamageTexture", MakeDamageTexture);
    SaveTexture("damage", damage);
    for (int i = 0; i < 3; i++) {
        Livery l = LIVERIES[i];
        double t0 = Now();
        MeshData lods[PLANE_LODS];
        for (int k = 0; k < PLANE_LODS; k++)
            lods[k] = MakePlane(l, k);
        MeshData glass = MakeCanopyGlass(l);
        MeshData prop = MakePropeller(l);
        MeshData disc = MakePropellerDisc(l);
        double t1 = Now();
        ImageData tex = MakePlaneTexture(l);
        double t2 = Now();
        ImageData normal = MakePlaneNormalMap(l);
        double t3 = Now();
        g_totalTime += t3 - t0;
        printf("  plane %-8s meshes %6.2f ms, texture %6.2f ms, normal map %6.2f ms\n", NAMES[i], (t1 - t0) * 1000.0,
               (t2 - t1) * 1000.0, (t3 - t2) * 1000.0);
        printf("    lods %d / %d / %d tris (max %d verts), glass %d, propeller %d, disc %d\n",
               static_cast<int>(lods[0].indices.size() / 3), static_cast<int>(lods[1].indices.size() / 3),
               static_cast<int>(lods[2].indices.size() / 3), static_cast<int>(lods[0].vertices.size()),
               static_cast<int>(glass.indices.size() / 3), static_cast<int>(prop.indices.size() / 3),
               static_cast<int>(disc.indices.size() / 3));
        printf("    degenerate UV triangles: lods %d / %d / %d, glass %d, propeller %d\n",
               DegenerateUvTriangles(lods[0]), DegenerateUvTriangles(lods[1]), DegenerateUvTriangles(lods[2]),
               DegenerateUvTriangles(glass), DegenerateUvTriangles(prop));
        std::string base = std::string("plane_") + NAMES[i];
        SaveTexture(base.c_str(), tex);
        SaveTexture((base + "_normal").c_str(), normal);
        SaveLitTexture((base + "_lit").c_str(), tex, normal);
        if (i == 0)
            SaveDamaged((base + "_damaged").c_str(), tex, damage);
        const MeshData& plane = lods[0];
        std::vector<Part> parts;
        parts.push_back(Part{&plane, MatIdentity(), Opts(&tex, Blend::OPAQUE, 0.5f)});
        Mat4 propModel = MatRotate(QuatAxisAngle(Vec3(0, 0, 1), 0.3f)) * MatTranslate(PropellerHub(l));
        parts.push_back(Part{&prop, propModel, Opts(&tex, Blend::OPAQUE, 0.6f)});
        parts.push_back(Part{&glass, MatIdentity(), Opts(&tex, Blend::ALPHA, 0.9f)});
        MeshData scarf;
        if (l == Livery::PLAYER_RED) {
            scarf = MakeScarf();
            parts.push_back(Part{&scarf, MatIdentity(), Opts(&tex)});
        }
        ViewParts(base, parts);
        ViewLods(base + "_lods", lods, PLANE_LODS, &tex);
        // Close-ups: the cockpit and pilot, the nose, the tail.
        float scale = l == Livery::PLAYER_RED ? 1.0f : 1.15f;
        Vec3 head = (l == Livery::PLAYER_RED ? Vec3(0.0f, 0.93f, 0.44f) : Vec3(0.0f, 0.91f, 0.55f)) * scale;
        ViewParts(std::string("pilot_") + NAMES[i], parts, 1.0f, head, 0.7f);
        ViewParts(std::string("nose_") + NAMES[i], parts, 1.0f, PropellerHub(l) + Vec3(0, 0, 1.2f), 2.0f);
        ViewParts(std::string("tail_") + NAMES[i], parts, 1.0f, Vec3(0, 0.6f, 3.9f) * scale, 2.2f);
        if (i == 0) {
            ImageData discTex = MakePropellerTexture();
            SaveTexture("propeller_disc", discTex);
            std::vector<Part> spin;
            spin.push_back(Part{&plane, MatIdentity(), Opts(&tex, Blend::OPAQUE, 0.5f)});
            spin.push_back(Part{&disc, MatTranslate(PropellerHub(l)), Opts(&discTex, Blend::ALPHA)});
            spin.push_back(Part{&glass, MatIdentity(), Opts(&tex, Blend::ALPHA, 0.9f)});
            spin.push_back(Part{&scarf, MatIdentity(), Opts(&tex)});
            ViewParts("plane_player_spinning", spin);
        }
    }
}

// --- Zeppelin

static void PreviewZeppelin()
{
    printf("zeppelin\n");
    MeshData zep = TimedMesh("MakeZeppelin", MakeZeppelin);
    MeshData body = TimedMesh("MakeZeppelinBody", MakeZeppelinBody);
    MeshData frame = TimedMesh("MakeZeppelinFrame", MakeZeppelinFrame);
    MeshData engine = TimedMesh("MakeZeppelinEngine", MakeZeppelinEngine);
    MeshData turret = TimedMesh("MakeTurret", MakeTurret);
    MeshData section = TimedMesh("MakeZeppelinHullSection(0)", []() {
        return MakeZeppelinHullSection(0);
    });
    printf("  degenerate UV triangles: zeppelin %d, frame %d, engine %d, turret %d\n", DegenerateUvTriangles(zep),
           DegenerateUvTriangles(frame), DegenerateUvTriangles(engine), DegenerateUvTriangles(turret));
    ImageData tex = TimedImage("MakeZeppelinTexture", MakeZeppelinTexture);
    ImageData normal = TimedImage("MakeZeppelinNormalMap", MakeZeppelinNormalMap);
    SaveTexture("zeppelin", tex);
    SaveTexture("zeppelin_normal", normal);
    SaveLitTexture("zeppelin_lit", tex, normal);
    std::vector<Part> parts;
    parts.push_back(Part{&zep, MatIdentity(), Opts(&tex, Blend::OPAQUE, 0.4f)});
    std::vector<MeshData*> keep;
    for (int i = 0; i < ZeppelinEngineCount(); i++)
        parts.push_back(Part{&engine, MatTranslate(ZeppelinEngine(i)), Opts(&tex)});
    for (int i = 0; i < ZeppelinTurretCount(); i++) {
        Vec3 t = ZeppelinTurret(i);
        Quat q = QuatAxisAngle(Vec3(0, 1, 0), t.x > 0 ? -0.9f : 0.9f);
        parts.push_back(Part{&turret, MatRotate(q) * MatTranslate(t), Opts(&tex)});
    }
    ViewParts("zeppelin", parts);
    // Close-ups: the control gondola with the forward turrets, the tail with the rear engines.
    ViewParts("zeppelin_gondola", parts, 1.0f, Vec3(0, -20.0f, -32.0f), 30.0f);
    ViewParts("zeppelin_tail", parts, 1.0f, Vec3(0, -4.0f, 55.0f), 40.0f);
    // Burning apart: sections 2 and 3 gone, the frame shows.
    std::vector<MeshData> sections;
    for (int i = 0; i < ZeppelinHullSectionCount(); i++)
        sections.push_back(MakeZeppelinHullSection(i));
    std::vector<Part> burnt;
    burnt.push_back(Part{&body, MatIdentity(), Opts(&tex)});
    burnt.push_back(Part{&frame, MatIdentity(), Opts(&tex)});
    for (int i = 0; i < ZeppelinHullSectionCount(); i++) {
        if (i < 4 || i > 6)
            burnt.push_back(Part{&sections[i], MatIdentity(), Opts(&tex, Blend::OPAQUE, 0.4f)});
    }
    for (int i = 0; i < ZeppelinEngineCount(); i++)
        burnt.push_back(Part{&engine, MatTranslate(ZeppelinEngine(i)), Opts(&tex)});
    ViewParts("zeppelin_burnt", burnt);
    std::vector<Part> one;
    one.push_back(Part{&engine, MatIdentity(), Opts(&tex)});
    one.push_back(Part{&turret, MatTranslate(Vec3(0, 0, -12.0f)), Opts(&tex)});
    ViewParts("zeppelin_engine_turret", one);
}

// --- Level views

// The game's light bake (src/game/assets.cpp): vertex colour times hemisphere ambient plus sun diffuse, clamped;
// the level is then drawn unlit, as on the Xbox.
static void BakeLighting(MeshData& mesh)
{
    Vec3 sun(-0.545f, 0.530f, 0.650f);
    Vec3 sunColor(1.0f, 0.92f, 0.78f);
    Vec3 sky(0.36f, 0.42f, 0.52f);
    Vec3 ground(0.26f, 0.23f, 0.18f);
    for (Vertex& v : mesh.vertices) {
        Vec3 n(v.nx, v.ny, v.nz);
        Vec3 light = Lerp(ground, sky, n.y * 0.5f + 0.5f) + sunColor * fmaxf(Dot(n, sun), 0.0f);
        float a = ((v.color >> 24) & 0xFF) / 255.0f;
        v.color = PackARGB(((v.color >> 16) & 0xFF) / 255.0f * light.x, ((v.color >> 8) & 0xFF) / 255.0f * light.y,
                           (v.color & 0xFF) / 255.0f * light.z, a);
    }
}

// Everything of the level, generated once.
struct Level {
    std::vector<MeshData> tiles;
    MeshData sea;
    ImageData waterTex;
    MipImage island;
    MipImage ground;
    MipImage rock;
    TerrainShading terrain;
    ImageData seaDetailTex;
    std::vector<MeshData> propGroups;
    std::vector<MeshData> palmClusters;
    MeshData ring;
    ImageData propsTex;
    std::vector<Part> extra;
};

static Level* g_level = nullptr;

static void BuildLevel()
{
    printf("terrain\n");
    g_level = new Level();
    Timed("BuildTerrain", []() {
        return &BuildTerrain();
    });
    printf("\n");
    double t0 = Now();
    int tris = 0;
    for (int i = 0; i < TerrainTileCount(); i++) {
        g_level->tiles.push_back(MakeTerrainTile(i));
        BakeLighting(g_level->tiles.back());
        tris += static_cast<int>(g_level->tiles.back().indices.size() / 3);
    }
    double dt = Now() - t0;
    g_totalTime += dt;
    printf("  %-28s %7.2f ms  %6d tris (64 tiles)\n", "MakeTerrainTile x64", dt * 1000.0, tris);
    g_level->sea = TimedMesh("MakeSea", MakeSea);
    double tp = Now();
    int propTris = 0;
    for (int i = 0; i < PropGroupCount(); i++) {
        g_level->propGroups.push_back(MakePropGroup(i));
        BakeLighting(g_level->propGroups.back());
        propTris += static_cast<int>(g_level->propGroups.back().indices.size() / 3);
    }
    double dtp = Now() - tp;
    g_totalTime += dtp;
    printf("  %-28s %7.2f ms  %6d tris (%d groups)\n", "MakePropGroup x16", dtp * 1000.0, propTris,
           PropGroupCount());
    // The biggest group (16-bit indices: at most 65535 vertices each).
    size_t maxVerts = 0;
    size_t maxTris = 0;
    for (const MeshData& m : g_level->propGroups) {
        maxVerts = m.vertices.size() > maxVerts ? m.vertices.size() : maxVerts;
        maxTris = m.indices.size() / 3 > maxTris ? m.indices.size() / 3 : maxTris;
    }
    printf("  %-28s %zu verts, %zu tris\n", "largest prop group", maxVerts, maxTris);
    double tq = Now();
    int palmTris = 0;
    for (int i = 0; i < PalmClusterCount(); i++) {
        g_level->palmClusters.push_back(MakePalmCluster(i));
        BakeLighting(g_level->palmClusters.back());
        palmTris += static_cast<int>(g_level->palmClusters.back().indices.size() / 3);
    }
    double dtq = Now() - tq;
    g_totalTime += dtq;
    printf("  %-28s %7.2f ms  %6d tris (%d clusters, %d palms)\n", "MakePalmCluster", dtq * 1000.0, palmTris,
           PalmClusterCount(), PalmCount());
    SaveTexture("palm_impostor", MakePalmImpostorTexture());
    {
        static ImageData props = MakePropsTexture();
        std::vector<Part> cluster;
        cluster.push_back(Part{&g_level->palmClusters[0], MatIdentity(), Opts(&props, Blend::ALPHA_TEST, 0.0f)});
        cluster.back().options.unlit = true;
        ViewParts("palm_cluster", cluster);
    }
    g_level->ring = MakeRing();
    g_level->propsTex = TimedImage("MakePropsTexture", MakePropsTexture);
    SaveTexture("props", g_level->propsTex);
    for (const MeshData& m : g_level->palmClusters) {
        DrawOptions o = Opts(&g_level->propsTex, Blend::ALPHA_TEST, 0.0f);
        o.unlit = true;
        g_level->extra.push_back(Part{&m, MatIdentity(), o});
    }
    for (const MeshData& m : g_level->propGroups) {
        DrawOptions o = Opts(&g_level->propsTex, Blend::ALPHA_TEST, 0.0f);
        o.unlit = true;
        g_level->extra.push_back(Part{&m, MatIdentity(), o});
    }
    for (int i = 0; i < RingCount(); i++)
        g_level->extra.push_back(
            Part{&g_level->ring, MatRotate(RingRotation(i)) * MatTranslate(RingPosition(i)), Opts(&g_level->propsTex)});
    g_level->waterTex = TimedImage("MakeSeaTexture", MakeSeaTexture);
    g_level->seaDetailTex = TimedImage("MakeSeaDetailTexture", MakeSeaDetailTexture);
    SaveTexture("sea_detail", g_level->seaDetailTex);
    SaveTexture("water", g_level->waterTex);
    ImageData island = TimedImage("MakeTerrainIslandMap", MakeTerrainIslandMap);
    SaveTexture("terrain_island", island);
    SaveIslandShaded("terrain_island_lit", island, Normalize(Vec3(-0.604f, 0.342f, 0.720f)));
    SaveIslandShaded("terrain_island_low_sun", island, Normalize(Vec3(-0.604f, 0.11f, 0.720f)));
    ImageData ground = TimedImage("MakeTerrainGroundDetail", MakeTerrainGroundDetail);
    ImageData rock = TimedImage("MakeTerrainRockDetail", MakeTerrainRockDetail);
    SaveTexture("terrain_ground", ground);
    SaveTexture("terrain_rock", rock);
    SaveDetailLit("terrain_ground_lit", ground, Normalize(Vec3(-0.8f, -0.3f, 0.25f)));
    SaveDetailLit("terrain_rock_lit", rock, Normalize(Vec3(-0.6f, 0.45f, 0.5f)));
    g_level->island = MakeMips(island);
    g_level->ground = MakeMips(ground);
    g_level->rock = MakeMips(rock);
    g_level->terrain.island = &g_level->island;
    g_level->terrain.ground = &g_level->ground;
    g_level->terrain.rock = &g_level->rock;
    g_level->terrain.islandSize = BuildTerrain().size;
}

// Renders the level from eye toward target.
static void LevelShot(const char* name, const Vec3& eye, const Vec3& target, float fovDeg = 60.0f, int size = 1280,
                      bool fog = true, float sunDegrees = 0.0f)
{
    Raster r(size, size * 3 / 4);
    r.SetCamera(eye, QuatLook(target - eye, Vec3(0, 1, 0)), fovDeg * DEG, 2.0f, 16000.0f);
    preview::Light light;
    if (!fog) {
        light.fogStart = 1e6f;
        light.fogEnd = 2e6f;
    }
    r.SetLight(light);
    r.ClearSky(Vec3(0.165f, 0.384f, 0.722f), Vec3(0.79f, 0.87f, 0.92f));
    // The terrain lit per pixel as the game's combiners light it, by the game's default sun (or one lower).
    TerrainShading shading = g_level->terrain;
    if (sunDegrees > 0.0f) {
        Vec3 flat = Normalize(Vec3(shading.sunDir.x, 0.0f, shading.sunDir.z));
        shading.sunDir = flat * cosf(sunDegrees * DEG) + Vec3(0.0f, sinf(sunDegrees * DEG), 0.0f);
    }
    DrawOptions terrain = Opts(nullptr, Blend::OPAQUE, 0.0f);
    terrain.terrain = &shading;
    for (const MeshData& t : g_level->tiles)
        r.Draw(t, MatIdentity(), terrain);
    for (const Part& p : g_level->extra) {
        if (p.options.blend == Blend::OPAQUE || p.options.blend == Blend::ALPHA_TEST)
            r.Draw(*p.mesh, p.model, p.options);
    }
    DrawOptions sea = Opts(&g_level->waterTex, Blend::ALPHA, 0.9f);
    sea.detail = &g_level->seaDetailTex;
    sea.detailScale = 0.2f;
    sea.shininess = 90.0f;
    r.Draw(g_level->sea, MatIdentity(), sea);
    for (const Part& p : g_level->extra) {
        if (p.options.blend == Blend::ALPHA || p.options.blend == Blend::ADDITIVE)
            r.Draw(*p.mesh, p.model, p.options);
    }
    Save(std::string("level_") + name, r);
}

// A view of the terrain from (x, z) at `height` above the ground toward (tx, tz) at `targetHeight` above it: the
// same views as the game's terrain views (game/terrain_views.cpp), for judging the ground without the Xbox.
static void TerrainShot(const char* name, float x, float z, float height, float tx, float tz, float targetHeight,
                        float sunDegrees)
{
    const Terrain& t = BuildTerrain();
    Vec3 eye(x, fmaxf(t.HeightAt(x, z), 0.0f) + height, z);
    Vec3 target(tx, fmaxf(t.HeightAt(tx, tz), 0.0f) + targetHeight, tz);
    LevelShot(name, eye, target, 60.0f, 1280, true, sunDegrees);
}

// The terrain's views, lit per pixel (the section "terrain").
static void PreviewTerrain()
{
    if (g_level == nullptr)
        BuildLevel();
    TerrainShot("terrain_jungle_low", -1500.0f, -150.0f, 45.0f, -1150.0f, -450.0f, 0.0f, 0.0f);
    TerrainShot("terrain_canyon_close", 0.0f, 770.0f, 70.0f, 0.0f, 600.0f, 140.0f, 0.0f);
    TerrainShot("terrain_canyon_close_low_sun", 0.0f, 770.0f, 70.0f, 0.0f, 600.0f, 140.0f, 7.0f);
    TerrainShot("terrain_canyon_mid", 250.0f, 1350.0f, 160.0f, 0.0f, 560.0f, 60.0f, 0.0f);
    TerrainShot("terrain_volcano", 650.0f, 250.0f, 120.0f, -300.0f, -650.0f, 0.0f, 0.0f);
    TerrainShot("terrain_plain_low_sun", 1640.0f, 1560.0f, 20.0f, 1900.0f, 1250.0f, 0.0f, 6.0f);
    TerrainShot("terrain_plain_low", 1640.0f, 1560.0f, 20.0f, 1900.0f, 1250.0f, 0.0f, 0.0f);
    TerrainShot("terrain_shore_harbour", 250.0f, 1700.0f, 35.0f, 900.0f, 1450.0f, 0.0f, 0.0f);
    TerrainShot("terrain_shore_low_sun", 1300.0f, 1500.0f, 25.0f, 700.0f, 1650.0f, 0.0f, 5.0f);
    TerrainShot("terrain_high_altitude", 600.0f, 3200.0f, 1700.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    TerrainShot("terrain_harbour", 700.0f, 2750.0f, 45.0f, 700.0f, 1900.0f, 0.0f, 0.0f);
    TerrainShot("terrain_open_sea", 800.0f, 3600.0f, 40.0f, 2500.0f, 5600.0f, 0.0f, 0.0f);
}

static void PreviewLevel()
{
    if (g_level == nullptr)
        BuildLevel();
    LevelShot("overview_south", Vec3(400, 1700, 6200), Vec3(0, 100, 0), 55.0f);
    LevelShot("overview_northeast", Vec3(5200, 1500, -5200), Vec3(0, 150, 0), 55.0f);
    LevelShot("map_top", Vec3(0, 15000, 1), Vec3(0, 0, 0), 32.0f, 1024, false);
    Vec3 ring1 = RingPosition(1);
    LevelShot("canyon", ring1 + Vec3(-260, 20, 0), RingPosition(3), 65.0f);
    Vec3 arch = CanyonArchPosition();
    Vec3 archEye(arch.x - 380.0f, 45.0f, CanyonCenterZ(arch.x - 380.0f));
    LevelShot("canyon_arch", archEye, arch + Vec3(0, 20, 0), 65.0f);
    LevelShot("canyon_arch_close", Vec3(arch.x - 120.0f, 30.0f, arch.z + 40.0f), arch + Vec3(0, 50, 0), 65.0f);
    Vec3 h = HarbourPosition();
    LevelShot("harbour", h + Vec3(-250, 140, 950), h + Vec3(0, 0, -250), 60.0f);
    Vec3 pb = PirateBasePosition();
    LevelShot("pirate_base", pb + Vec3(-260, -40, 330), pb + Vec3(0, -60, 0), 60.0f);
    Vec3 v = VolcanoCraterPosition();
    LevelShot("volcano", v + Vec3(900, 250, 1200), v, 60.0f);
    // Chase camera behind the player over the harbour, a pirate ahead, the zeppelin beyond.
    {
        static MeshData player = MakePlane(Livery::PLAYER_RED);
        static MeshData playerGlass = MakeCanopyGlass(Livery::PLAYER_RED);
        static MeshData playerProp = MakePropellerDisc(Livery::PLAYER_RED);
        static MeshData scarf = MakeScarf();
        static MeshData pirate = MakePlane(Livery::PIRATE_GREEN);
        static MeshData ace = MakePlane(Livery::PIRATE_PURPLE);
        static MeshData zep = MakeZeppelin();
        static MeshData engine = MakeZeppelinEngine();
        static ImageData playerTex = MakePlaneTexture(Livery::PLAYER_RED);
        static ImageData pirateTex = MakePlaneTexture(Livery::PIRATE_GREEN);
        static ImageData aceTex = MakePlaneTexture(Livery::PIRATE_PURPLE);
        static ImageData discTex = MakePropellerTexture();
        static ImageData zepTex = MakeZeppelinTexture();
        Vec3 pos = h + Vec3(-300, 140, 700);
        Vec3 fwd = Normalize(Vec3(0.25f, -0.05f, -1.0f));
        Quat q = QuatLook(fwd, Vec3(0.25f, 1.0f, 0.0f));
        Mat4 m = MatRotate(q) * MatTranslate(pos);
        size_t keep = g_level->extra.size();
        g_level->extra.push_back(Part{&player, m, Opts(&playerTex, Blend::OPAQUE, 0.5f)});
        g_level->extra.push_back(Part{&scarf, m, Opts(&playerTex)});
        g_level->extra.push_back(Part{&playerGlass, m, Opts(&playerTex, Blend::ALPHA, 0.9f)});
        g_level->extra.push_back(Part{&playerProp, MatTranslate(PropellerHub()) * m, Opts(&discTex, Blend::ALPHA)});
        Mat4 pm = MatRotate(QuatLook(Vec3(-0.6f, 0.1f, -1.0f), Vec3(-0.5f, 1, 0))) *
                  MatTranslate(pos + fwd * 70.0f + Vec3(12, 6, 0));
        g_level->extra.push_back(Part{&pirate, pm, Opts(&pirateTex, Blend::OPAQUE, 0.5f)});
        Mat4 am = MatRotate(QuatLook(Vec3(0.8f, -0.1f, -1.0f), Vec3(0.6f, 1, 0))) *
                  MatTranslate(pos + fwd * 140.0f + Vec3(-40, 20, 0));
        g_level->extra.push_back(Part{&ace, am, Opts(&aceTex, Blend::OPAQUE, 0.5f)});
        Mat4 zm = MatRotate(QuatAxisAngle(Vec3(0, 1, 0), 1.2f)) * MatTranslate(pos + fwd * 1100.0f + Vec3(0, 260, 0));
        g_level->extra.push_back(Part{&zep, zm, Opts(&zepTex, Blend::OPAQUE, 0.4f)});
        for (int i = 0; i < ZeppelinEngineCount(); i++)
            g_level->extra.push_back(Part{&engine, MatTranslate(ZeppelinEngine(i)) * zm, Opts(&zepTex)});
        Vec3 eye = pos - fwd * 13.0f + Vec3(0, 3.2f, 0);
        LevelShot("chase", eye, pos + fwd * 25.0f, 58.0f);
        g_level->extra.resize(keep);
    }
    // The boss's arrival: the zeppelin sliding out from behind the pirate tower.
    {
        static MeshData zep = MakeZeppelin();
        static ImageData zepTex = MakeZeppelinTexture();
        Vec3 eye;
        Vec3 target;
        PirateTowerShot(eye, target);
        for (int k = 0; k < 2; k++) {
            Vec3 a = ZeppelinEmergePathPoint(k == 0 ? 0 : 1);
            Vec3 b = ZeppelinEmergePathPoint(k == 0 ? 1 : 2);
            Vec3 at = Lerp(a, b, k == 0 ? 0.3f : 0.2f);
            Mat4 zm = MatRotate(QuatLook(b - a, Vec3(0, 1, 0))) * MatTranslate(at);
            size_t keep = g_level->extra.size();
            g_level->extra.push_back(Part{&zep, zm, Opts(&zepTex, Blend::OPAQUE, 0.4f)});
            LevelShot(k == 0 ? "tower_emerge_0" : "tower_emerge_1", eye, target, 55.0f);
            g_level->extra.resize(keep);
        }
    }
    Vec3 lamp = LighthouseLampPosition();
    LevelShot("lighthouse", lamp + Vec3(-60, 5, 90), lamp + Vec3(0, -12, 0), 60.0f);
    LevelShot("village", h + Vec3(-150, 60, -150), h + Vec3(0, 5, -480), 60.0f);
    LevelShot("village_close", h + Vec3(-60, 18, -330), h + Vec3(20, 8, -560), 60.0f);
    Vec3 village = HarbourVillagePosition();
    Vec3 lamp0 = LighthouseLampPosition();
    LevelShot("harbour_intro", village + Vec3(-80, 70, -140), Lerp(village, lamp0, 0.45f), 60.0f);
    Vec3 low = village + Vec3(-1300.0f, 0.0f, -200.0f);
    low.y = BuildTerrain().HeightAt(low.x, low.z) + 50.0f;
    Vec3 lowAt = low + Vec3(-150.0f, -40.0f, -250.0f);
    Vec3 wharf = HarbourWharfPosition();
    LevelShot("intro_wharf", wharf + Vec3(-110, 30, -10), wharf + Vec3(80, -5, 35), 60.0f);
    LevelShot("jungle_low", low, lowAt, 60.0f);
    LevelShot("harbour_300m", village + Vec3(-250, 160, 420), village + Vec3(0, 0, 20), 55.0f);
    // The ruins: torches 0-11 are the idols' braziers, 12-17 the cave fronts', 18 on the temples'.
    printf("  torches %d, mist sources %d\n", TorchCount(), MistSourceCount());
    LevelShot("canyon_idols", Vec3(-1480, 34, CanyonCenterZ(-1480)), Vec3(-1200, 18, CanyonCenterZ(-1200)), 60.0f);
    for (int k = 0; k < 3; k++) {
        static const int TORCH[3] = {2, 12, 14};
        static const char* NAMES[3] = {"idol_close", "cave_close", "cave_close_2"};
        Vec3 tp = TorchPosition(TORCH[k]);
        float zc = CanyonCenterZ(tp.x - 50.0f);
        Vec3 eye(tp.x - 40.0f, tp.y + 12.0f, zc + (zc - tp.z) * 0.3f);
        LevelShot(NAMES[k], eye, tp + Vec3(12.0f, 10.0f, 0.0f), 60.0f);
    }
    for (int k = 0; k < 3; k++) {
        Vec3 tp = TorchPosition(18 + k * 4);
        static const char* NAMES[3] = {"temple_0", "temple_1", "temple_2"};
        Vec3 eye = tp + Vec3(70.0f, 25.0f, 80.0f);
        eye.y = fmaxf(eye.y, BuildTerrain().HeightAt(eye.x, eye.z) + 10.0f);
        LevelShot(NAMES[k], eye, tp + Vec3(0, -10.0f, 0), 60.0f);
    }
    Vec3 rim(-900.0f, 0.0f, CanyonCenterZ(-900.0f) + 260.0f);
    rim.y = BuildTerrain().HeightAt(rim.x, rim.z) + 40.0f;
    LevelShot("jungle_rim", rim, rim + Vec3(300.0f, -60.0f, -150.0f), 60.0f);
}

// --- Small meshes and textures

static void PreviewItems()
{
    printf("items\n");
    ImageData props = MakePropsTexture();
    static MeshData (*const MAKERS[6])() = {MakeBanana, MakeBananaRocket, MakeCrate, MakeRing, MakeCrateChute,
                                            MakeSkyDome};
    static const char* NAMES[6] = {"banana", "banana_rocket", "crate", "ring", "crate_chute", "sky_dome"};
    for (int i = 0; i < 6; i++) {
        MeshData m = TimedMesh(NAMES[i], MAKERS[i]);
        std::vector<Part> parts;
        DrawOptions o = Opts(i == 5 ? nullptr : &props, Blend::OPAQUE, 0.4f);
        if (i == 4)
            o.cull = false;
        if (i == 5) {
            o.unlit = true;
            o.cull = false;
        }
        parts.push_back(Part{&m, MatIdentity(), o});
        ViewParts(NAMES[i], parts);
    }
    static ImageData (*const TEXTURES[11])() = {
        MakeParticleAtlas, MakeCloudTexture,     MakeHudTexture,    MakeTitleTexture,
        MakeShadowTexture, MakeFontTexture,      MakeCirrusTexture, MakeCloudWispTexture,
        MakeSeaNormalMap,  MakeFoamTexture,      MakePalmImpostorTexture};
    static const char* TEX_NAMES[11] = {"particles", "clouds", "hud",        "title",  "shadow", "font",
                                        "cirrus",    "cloud_wisp", "sea_normal", "foam", "palm"};
    for (int i = 0; i < 11; i++)
        SaveTexture(TEX_NAMES[i], TimedImage(TEX_NAMES[i], TEXTURES[i]));
    MeshData scarf = TimedMesh("MakeScarf", MakeScarf);
    MeshData seg = MakeScarfSegment(0);
    printf("  scarf segment %d tris\n", static_cast<int>(seg.indices.size() / 3));
}

// --- Loading screen: the portrait on the broken television

// Bilinear sample of an image (u, v in texels, clamped or wrapped), 0..1 per channel and alpha.
static Vec4 Sample(const ImageData& image, float u, float v, bool wrap)
{
    int w = image.width;
    int h = image.height;
    float x = u - 0.5f;
    float y = v - 0.5f;
    int x0 = static_cast<int>(floorf(x));
    int y0 = static_cast<int>(floorf(y));
    float fx = x - static_cast<float>(x0);
    float fy = y - static_cast<float>(y0);
    Vec4 sum = {0.0f, 0.0f, 0.0f, 0.0f};
    for (int k = 0; k < 4; k++) {
        int sx = x0 + (k & 1);
        int sy = y0 + (k >> 1);
        if (wrap) {
            sx = ((sx % w) + w) % w;
            sy = ((sy % h) + h) % h;
        } else {
            sx = sx < 0 ? 0 : (sx >= w ? w - 1 : sx);
            sy = sy < 0 ? 0 : (sy >= h ? h - 1 : sy);
        }
        float weight = ((k & 1) ? fx : 1.0f - fx) * ((k >> 1) ? fy : 1.0f - fy);
        uint32_t p = image.pixels[static_cast<size_t>(sy) * w + sx];
        sum.x += weight * ((p >> 16) & 0xFF) / 255.0f;
        sum.y += weight * ((p >> 8) & 0xFF) / 255.0f;
        sum.z += weight * (p & 0xFF) / 255.0f;
        sum.w += weight * (p >> 24) / 255.0f;
    }
    return sum;
}

// The overlay's size at 16:9, in overlay units = pixels here, and the portrait's levels (game/intro_screen.cpp).
constexpr int SCREEN_WIDTH = 853;
constexpr int SCREEN_HEIGHT = 480;
constexpr float PICTURE_SCALE = 1.3f;
constexpr float PICTURE_LEVEL = 0.42f;
constexpr float SNOW_LEVEL = 0.22f;
constexpr float SCANLINE_LEVEL = 0.35f;
constexpr float BAR_LEVEL = 0.07f;
constexpr float BLACK_LEVEL = 0.25f;

// A stand-in for the loading screen under the portrait: aged paper, and a survey map on the left with contour-like
// rings and a grid (the real map is drawn by the game from the terrain).
static Vec3 LoadingBackground(float x, float y)
{
    Vec3 paper(0.78f, 0.7f, 0.56f);
    float mapSide = SCREEN_HEIGHT - 60.0f;
    float mapX = SCREEN_WIDTH * 0.04f;
    float u = (x - mapX) / mapSide;
    float v = (y - 30.0f) / mapSide;
    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f)
        return paper;
    float r = sqrtf((u - 0.5f) * (u - 0.5f) + (v - 0.55f) * (v - 0.55f) * 1.4f);
    float contour = fabsf(fmodf(r * 14.0f, 1.0f) - 0.5f) < 0.06f && r < 0.4f ? 0.25f : 0.0f;
    float grid = (fmodf(u * 8.0f, 1.0f) < 0.012f || fmodf(v * 8.0f, 1.0f) < 0.012f) ? 0.15f : 0.0f;
    Vec3 land = r < 0.4f ? Vec3(0.66f, 0.58f, 0.44f) : Vec3(0.72f, 0.68f, 0.58f);
    return land * (1.0f - contour - grid);
}

// One loading screen frame with the portrait as game/intro_screen.cpp draws it (alpha-blended bands, a red and a cyan
// copy in a bleed, the dark bar, snow, a black drop-out, scanlines), quantised to R5G6B5 with a 4x4 ordered dither as
// the console shows it.
static std::vector<uint8_t> LoadingFrame(float time, const ImageData& portrait, const ImageData& snow)
{
    constexpr int BAYER[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    constexpr float SCANLINE[4] = {0.0f, 0.15f, 0.55f, 0.15f};
    const Vec3 PRINT(0.91f, 0.85f, 0.75f);
    const Vec3 RED(1.0f, 0.31f, 0.25f);
    const Vec3 CYAN(0.25f, 0.82f, 1.0f);
    TvFrame f = TvSignalAt(time);
    float size = SCREEN_HEIGHT * PICTURE_SCALE;
    float left = (SCREEN_WIDTH - size) * 0.5f;
    float top = (SCREEN_HEIGHT - size) * 0.5f;
    float band = size / TV_STRIPS;
    std::vector<uint8_t> rgb(static_cast<size_t>(SCREEN_WIDTH) * SCREEN_HEIGHT * 3);
    for (int y = 0; y < SCREEN_HEIGHT; y++) {
        for (int x = 0; x < SCREEN_WIDTH; x++) {
            float px = static_cast<float>(x) + 0.5f;
            float py = static_cast<float>(y) + 0.5f;
            Vec3 c = LoadingBackground(px, py);
            float lv = py - top;
            int i = static_cast<int>(lv / band);
            float v = lv / size - f.roll;
            if (v < 0.0f)
                v += 1.0f;
            float v0 = static_cast<float>(i) / TV_STRIPS - f.roll;
            if (v0 < 0.0f)
                v0 += 1.0f;
            float alpha = f.picture * PICTURE_LEVEL;
            if (alpha > 0.0f && i >= 0 && i < TV_STRIPS && v0 + 1.0f / TV_STRIPS <= 1.0f) {
                float shift = f.shift[i] * size;
                float chroma = f.chroma * size;
                // Each copy blends over what is there: c = c (1 - a) + texel tint a.
                auto blend = [&](float offset, const Vec3& tint, float level) {
                    float u = (px - left - shift - offset) / size;
                    if (u < 0.0f || u >= 1.0f)
                        return;
                    Vec4 s = Sample(portrait, u * portrait.width, v * portrait.height, false);
                    float a = s.w * level;
                    c = c * (1.0f - a) + Mul(Vec3(s.x, s.y, s.z), tint) * a;
                };
                if (chroma < 0.75f) {
                    blend(0.0f, PRINT, alpha);
                } else {
                    blend(-chroma, RED, alpha * 0.6f);
                    blend(chroma, CYAN, alpha * 0.6f);
                }
            }
            if (py >= f.bar * SCREEN_HEIGHT && py < (f.bar + 0.09f) * SCREEN_HEIGHT)
                c = c * (1.0f - BAR_LEVEL);
            if (f.noise > 0.0f) {
                float grain = Sample(snow, static_cast<float>(f.seed & 0xFF) + px / 1.4f,
                                     static_cast<float>((f.seed >> 8) & 0xFF) + py / 1.4f, true).x;
                float a = f.noise * SNOW_LEVEL;
                c = c * (1.0f - a) + Vec3(grain, grain, grain) * a;
            }
            c = c * (1.0f - f.black * BLACK_LEVEL);
            c = c * (1.0f - SCANLINE_LEVEL * SCANLINE[static_cast<int>(py / 3.0f * 4.0f) & 3]);
            uint8_t* o = &rgb[(static_cast<size_t>(y) * SCREEN_WIDTH + x) * 3];
            const int BITS[3] = {5, 6, 5};
            float channel[3] = {c.x, c.y, c.z};
            for (int k = 0; k < 3; k++) {
                float levels = static_cast<float>((1 << BITS[k]) - 1);
                float threshold = (BAYER[y & 3][x & 3] + 0.5f) / 16.0f - 0.5f;
                float q = Clamp(floorf(Clamp(channel[k], 0.0f, 1.0f) * levels + 0.5f + threshold), 0.0f, levels);
                o[k] = static_cast<uint8_t>(q / levels * 255.0f + 0.5f);
            }
        }
    }
    return rgb;
}

// The portrait's textures, and 24 frames of the loading screen with the portrait (every 0.35 s from 0.2 s after
// the set starts tuning in) with a contact sheet of them.
static void PreviewIntro()
{
    printf("intro\n");
    ImageData portrait = TimedImage("MakePortraitTexture", MakePortraitTexture);
    ImageData snow = TimedImage("MakeStaticTexture", MakeStaticTexture);
    SaveTexture("portrait", portrait);
    SaveTexture("static", snow);
    constexpr int FRAMES = 24;
    constexpr int COLUMNS = 4;
    constexpr int THUMB = 3;
    int sheetWidth = SCREEN_WIDTH / THUMB * COLUMNS;
    int sheetHeight = SCREEN_HEIGHT / THUMB * (FRAMES / COLUMNS);
    std::vector<uint8_t> sheet(static_cast<size_t>(sheetWidth) * sheetHeight * 3);
    for (int i = 0; i < FRAMES; i++) {
        float time = 0.2f + 0.35f * static_cast<float>(i);
        std::vector<uint8_t> frame = LoadingFrame(time, portrait, snow);
        char name[64];
        snprintf(name, sizeof(name), "/intro_%02d.png", i);
        preview::WritePng((g_out + name).c_str(), SCREEN_WIDTH, SCREEN_HEIGHT, frame.data(), 3);
        int ox = (i % COLUMNS) * (SCREEN_WIDTH / THUMB);
        int oy = (i / COLUMNS) * (SCREEN_HEIGHT / THUMB);
        for (int y = 0; y < SCREEN_HEIGHT / THUMB; y++) {
            for (int x = 0; x < SCREEN_WIDTH / THUMB; x++) {
                for (int k = 0; k < 3; k++) {
                    sheet[(static_cast<size_t>(oy + y) * sheetWidth + ox + x) * 3 + k] =
                        frame[(static_cast<size_t>(y * THUMB) * SCREEN_WIDTH + x * THUMB) * 3 + k];
                }
            }
        }
    }
    preview::WritePng((g_out + "/intro_sheet.png").c_str(), sheetWidth, sheetHeight, sheet.data(), 3);
}

// --- Sky (the time of day and the weather)

using game::DaylightAt;
using game::SkyLight;
using game::WeatherKind;
using game::WeatherMix;
using game::WeatherOf;

// The 4 x 4 ordered dither the GPU applies when it writes 16-bit colour (GL_DITHER), simulated: one channel to `bits`
// bits at pixel (x, y), back to 0..255.
static uint8_t Dither(float value, int bits, int x, int y)
{
    static const int BAYER[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    float levels = static_cast<float>((1 << bits) - 1);
    float v = Clamp(value, 0.0f, 1.0f) * levels + (BAYER[y & 3][x & 3] + 0.5f) / 16.0f - 0.5f;
    int q = static_cast<int>(floorf(v + 0.5f));
    q = q < 0 ? 0 : (q > static_cast<int>(levels) ? static_cast<int>(levels) : q);
    return static_cast<uint8_t>(q * 255 / static_cast<int>(levels));
}

// One weather's day, left (afternoon) to right (deep night), as the sky dome shows it from zenith to the horizon
// (its glow side on the left half of a column pair, the side away from it on the right), then the baked ground
// and the sea under that light, in rows of a band `height` high, written R5G6B5 with the GPU's dither (dithered)
// or not.
static void SkyBand(std::vector<uint8_t>& rgb, int width, int top, int height, WeatherKind kind, bool dithered)
{
    WeatherMix weather = WeatherOf(kind);
    int skyRows = height * 3 / 4;
    const Vec3 GROUND(0.36f, 0.40f, 0.22f);
    const Vec3 SEA(0.10f, 0.24f, 0.26f);
    for (int x = 0; x < width; x++) {
        float time = static_cast<float>(x) / (width - 1);
        SkyLight sky = DaylightAt(time, weather);
        const render::Environment& e = sky.environment;
        bool sunward = (x / 4) % 2 == 0;
        Vec3 horizon = sunward ? e.skyHorizonSun + e.sunGlow * (e.sunGlowStrength * 0.25f) : e.skyHorizon;
        for (int row = 0; row < height; row++) {
            Vec3 c;
            if (row < skyRows) {
                float up = 1.0f - static_cast<float>(row) / skyRows;
                if (up > 0.22f)
                    c = Lerp(e.skyMid, e.skyZenith, (up - 0.22f) / 0.78f);
                else
                    c = Lerp(horizon, e.skyMid, up / 0.22f);
            } else {
                bool land = row < skyRows + (height - skyRows) / 2;
                c = land ? Mul(GROUND, e.unlitLight) : Mul(SEA, e.ambient * 1.6f + e.sunColor * 0.25f);
            }
            int y = top + row;
            uint8_t* o = &rgb[(static_cast<size_t>(y) * width + x) * 3];
            if (dithered) {
                o[0] = Dither(c.x, 5, x, y);
                o[1] = Dither(c.y, 6, x, y);
                o[2] = Dither(c.z, 5, x, y);
            } else {
                o[0] = static_cast<uint8_t>(Clamp(c.x, 0.0f, 1.0f) * 255.0f + 0.5f);
                o[1] = static_cast<uint8_t>(Clamp(c.y, 0.0f, 1.0f) * 255.0f + 0.5f);
                o[2] = static_cast<uint8_t>(Clamp(c.z, 0.0f, 1.0f) * 255.0f + 0.5f);
            }
        }
    }
}

static void PreviewSky()
{
    printf("Sky\n");
    SaveTexture("overcast", TimedImage("MakeOvercastTexture", MakeOvercastTexture));
    SaveTexture("rain_curtain", TimedImage("MakeRainCurtainTexture", MakeRainCurtainTexture));
    printf("  night lights %d\n", NightLightCount());
    // The day under each weather, plain and as the console's dithered 16-bit colour shows it (look for banding in
    // the night's dark blues).
    const WeatherKind KINDS[] = {WeatherKind::SCATTERED, WeatherKind::OVERCAST, WeatherKind::STORM, WeatherKind::MIST};
    constexpr int WIDTH = 1024;
    constexpr int BAND = 160;
    int count = static_cast<int>(sizeof(KINDS) / sizeof(KINDS[0]));
    for (int pass = 0; pass < 2; pass++) {
        std::vector<uint8_t> rgb(static_cast<size_t>(WIDTH) * BAND * count * 3);
        for (int k = 0; k < count; k++)
            SkyBand(rgb, WIDTH, k * BAND, BAND, KINDS[k], pass == 1);
        std::string path = g_out + (pass == 1 ? "/sky_day_r5g6b5.png" : "/sky_day.png");
        preview::WritePng(path.c_str(), WIDTH, BAND * count, rgb.data(), 3);
    }
}

// --- A raindrop on the lens

// A drop's frame sequence as render::DrawLensDrops draws it, magnified: the drop texture (bead or teardrop) times the
// scene behind it turned upside down and shrunk, blended by the texture's alpha, and a small glint on its upper side;
// the drop lands, swells, rests, runs as a teardrop leaving a trail of tiny beads, catches and relaxes.
struct PreviewDrop {
    float x;
    float y;
    float radius;
    float stretch;
    int shape;
};

static Vec3 DropScene(float x, float y, int width, int height)
{
    // A dusk sky over a dark sea with an island's silhouette, as stand-in for the frame behind the lens.
    float v = y / height;
    float u = x / width;
    Vec3 sky = Lerp(Vec3(0.10f, 0.13f, 0.26f), Vec3(0.75f, 0.45f, 0.30f), Clamp(v / 0.55f, 0.0f, 1.0f));
    float island = 0.5f - 0.12f * expf(-(u - 0.35f) * (u - 0.35f) * 30.0f);
    if (v > 0.55f)
        return Lerp(Vec3(0.18f, 0.16f, 0.2f), Vec3(0.05f, 0.08f, 0.12f), (v - 0.55f) / 0.45f);
    if (v > island)
        return Vec3(0.08f, 0.09f, 0.07f);
    return sky;
}

static void DrawPreviewDrop(std::vector<uint8_t>& rgb, int width, int height, const ImageData& texture,
                            const PreviewDrop& d)
{
    float length = d.shape != 0 ? d.radius * fmaxf(d.stretch, 1.5f) : d.radius;
    float bottom = d.y + d.radius;
    float top = bottom - 2.0f * length;
    constexpr float VIEW = 3.0f; // the scene seen through the drop, shrunk this much
    for (int py = static_cast<int>(top); py <= static_cast<int>(bottom); py++) {
        for (int px = static_cast<int>(d.x - d.radius); px <= static_cast<int>(d.x + d.radius); px++) {
            if (px < 0 || py < 0 || px >= width || py >= height)
                continue;
            float along = (py + 0.5f - top) / (bottom - top);
            float across = (px + 0.5f - (d.x - d.radius)) / (2.0f * d.radius);
            float u = d.shape != 0 ? 0.25f + along * 0.5f : along * 0.25f;
            int tx = Clamp(static_cast<int>(u * texture.width), 0, texture.width - 1);
            int ty = Clamp(static_cast<int>(across * texture.height), 0, texture.height - 1);
            uint32_t t = texture.pixels[static_cast<size_t>(ty) * texture.width + tx];
            float a = (t >> 24) / 255.0f;
            float level = ((t >> 16) & 0xFF) / 255.0f * 4.0f;
            Vec3 seen = DropScene(d.x - (px - d.x) * VIEW, d.y - (py - d.y) * VIEW, width, height) * level;
            uint8_t* o = &rgb[(static_cast<size_t>(py) * width + px) * 3];
            for (int c = 0; c < 3; c++) {
                float back = o[c] / 255.0f;
                float value = c == 0 ? seen.x : (c == 1 ? seen.y : seen.z);
                o[c] = static_cast<uint8_t>(Clamp(Lerp(back, value, a), 0.0f, 1.0f) * 255.0f + 0.5f);
            }
        }
    }
    // The glint on its upper side.
    float gx = d.x - 0.5f * d.radius * 0.5f;
    float gy = d.y - 0.5f * d.radius;
    float size = d.radius * 0.32f;
    for (int py = static_cast<int>(gy - size); py <= static_cast<int>(gy + size); py++) {
        for (int px = static_cast<int>(gx - size); px <= static_cast<int>(gx + size); px++) {
            if (px < 0 || py < 0 || px >= width || py >= height)
                continue;
            float r = ((px - gx) * (px - gx) + (py - gy) * (py - gy)) / (size * size * 0.25f);
            float add = 0.6f * expf(-r * 1.1f);
            uint8_t* o = &rgb[(static_cast<size_t>(py) * width + px) * 3];
            for (int c = 0; c < 3; c++)
                o[c] = static_cast<uint8_t>(Clamp(o[c] / 255.0f + add, 0.0f, 1.0f) * 255.0f + 0.5f);
        }
    }
}

static void PreviewLensDrop()
{
    printf("Lens drop\n");
    ImageData texture = TimedImage("MakeLensDropTexture", MakeLensDropTexture);
    SaveTexture("lens_drop", texture);
    constexpr int WIDTH = 160;
    constexpr int HEIGHT = 240;
    constexpr int FRAMES = 10;
    // The script: lands small, swells and rests, runs as a lengthening teardrop leaving beads, catches and relaxes.
    const PreviewDrop path[FRAMES] = {
        {80, 50, 8, 1.0f, 0},  {80, 50, 13, 1.0f, 0}, {80, 50, 19, 1.0f, 0}, {80, 58, 19, 1.5f, 1},
        {82, 84, 19, 1.7f, 1}, {79, 120, 18, 1.95f, 1}, {80, 160, 18, 2.2f, 1}, {80, 175, 18, 1.5f, 1},
        {80, 178, 18, 1.0f, 0}, {81, 205, 18, 2.0f, 1},
    };
    std::vector<uint8_t> sheet(static_cast<size_t>(WIDTH) * FRAMES * HEIGHT * 3);
    for (int f = 0; f < FRAMES; f++) {
        std::vector<uint8_t> rgb(static_cast<size_t>(WIDTH) * HEIGHT * 3);
        for (int y = 0; y < HEIGHT; y++) {
            for (int x = 0; x < WIDTH; x++) {
                Vec3 c = DropScene(x, y, WIDTH, HEIGHT);
                uint8_t* o = &rgb[(static_cast<size_t>(y) * WIDTH + x) * 3];
                o[0] = static_cast<uint8_t>(c.x * 255.0f);
                o[1] = static_cast<uint8_t>(c.y * 255.0f);
                o[2] = static_cast<uint8_t>(c.z * 255.0f);
            }
        }
        // The trail: tiny beads left above a running drop.
        for (int k = 3; k <= f && k < 7; k++) {
            if (path[k].shape != 1)
                continue;
            for (float y = path[3].y; y < path[k].y - path[k].radius * 2.0f; y += 14.0f)
                DrawPreviewDrop(rgb, WIDTH, HEIGHT, texture, PreviewDrop{80.0f + 1.5f * sinf(y), y, 3.0f, 1.0f, 0});
        }
        DrawPreviewDrop(rgb, WIDTH, HEIGHT, texture, path[f]);
        for (int y = 0; y < HEIGHT; y++)
            memcpy(&sheet[(static_cast<size_t>(y) * WIDTH * FRAMES + f * WIDTH) * 3],
                   &rgb[static_cast<size_t>(y) * WIDTH * 3], WIDTH * 3);
    }
    std::string path_ = g_out + "/lens_drop_sequence.png";
    preview::WritePng(path_.c_str(), WIDTH * FRAMES, HEIGHT, sheet.data(), 3);
}

// --- Load profile

// Runs f a few times and returns the fastest run in milliseconds.
template <typename F>
static double Best(F f)
{
    double best = 1e9;
    for (int i = 0; i < 3; i++) {
        double t0 = Now();
        f();
        double dt = Now() - t0;
        if (dt < best)
            best = dt;
    }
    return best * 1000.0;
}

// Host time of every content call the game makes while loading (src/game/assets.cpp), in its order, with a
// Pentium III 733 MHz estimate. The factor is measured, not guessed: on the 1.6 (2026-11-28) the island map and the
// two detail tiles took about 10 s against about 230 ms here, the generators' float and noise code running some 45
// times slower there (a slower clock, no SIMD, slow divisions, a small cache). It leaves out the uploads (the GL's
// S3TC compression on the main thread) and the sound bank built at the same time, so a console's loading is longer.
static void ProfileLoad()
{
    constexpr double CONSOLE = 45.0;
    double total = 0.0;
    auto row = [&](const char* name, double ms) {
        total += ms;
        printf("  %-30s %8.2f ms   console ~%7.1f ms\n", name, ms, ms * CONSOLE);
    };
    printf("load profile (host, best of 3)\n");
    row("MakeTitleTexture", Best([]() {
        MakeTitleTexture();
    }));
    row("BuildTerrain", Best([]() {
        BuildTerrain();
    }));
    row("MakeTerrainTile x64", Best([]() {
        for (int i = 0; i < TerrainTileCount(); i++)
            MakeTerrainTile(i);
    }));
    row("MakePropGroup x16", Best([]() {
        for (int i = 0; i < PropGroupCount(); i++)
            MakePropGroup(i);
    }));
    row("MakeSea", Best([]() {
        MakeSea();
    }));
    row("planes: meshes x3 (3 lods)", Best([]() {
        for (int i = 0; i < 3; i++) {
            Livery l = static_cast<Livery>(i);
            for (int k = 0; k < PLANE_LODS; k++)
                MakePlane(l, k);
            MakeCanopyGlass(l);
            MakePropeller(l);
            MakePropellerDisc(l);
        }
    }));
    row("MakePlaneTexture+NormalMap x3", Best([]() {
        for (int i = 0; i < 3; i++) {
            MakePlaneTexture(static_cast<Livery>(i));
            MakePlaneNormalMap(static_cast<Livery>(i));
        }
    }));
    row("MakeDamageTexture", Best([]() {
        MakeDamageTexture();
    }));
    row("MakePropellerTexture", Best([]() {
        MakePropellerTexture();
    }));
    row("zeppelin meshes", Best([]() {
        MakeZeppelin();
        MakeZeppelinBody();
        MakeZeppelinFrame();
        for (int i = 0; i < ZeppelinHullSectionCount(); i++)
            MakeZeppelinHullSection(i);
        MakeTurret();
        MakeZeppelinEngine();
    }));
    row("MakeZeppelinTexture+NormalMap", Best([]() {
        MakeZeppelinTexture();
        MakeZeppelinNormalMap();
    }));
    row("rocket, crate, ring, scarf", Best([]() {
        MakeBananaRocket();
        MakeCrate();
        MakeRing();
        for (int i = 0; i < ScarfSegmentCount(); i++)
            MakeScarfSegment(i);
    }));
    row("MakeTerrainIslandMap", Best([]() {
        MakeTerrainIslandMap();
    }));
    row("MakeTerrainGroundDetail", Best([]() {
        MakeTerrainGroundDetail();
    }));
    row("MakeTerrainRockDetail", Best([]() {
        MakeTerrainRockDetail();
    }));
    row("MakePropsTexture", Best([]() {
        MakePropsTexture();
    }));
    row("MakeParticleAtlas", Best([]() {
        MakeParticleAtlas();
    }));
    row("MakeCloudTexture", Best([]() {
        MakeCloudTexture();
    }));
    row("MakeCirrusTexture", Best([]() {
        MakeCirrusTexture();
    }));
    row("MakeCloudWispTexture", Best([]() {
        MakeCloudWispTexture();
    }));
    row("MakeSeaNormalMap", Best([]() {
        MakeSeaNormalMap();
    }));
    row("weather textures", Best([]() {
        MakeOvercastTexture();
        MakeRainCurtainTexture();
        MakeLensDropTexture();
    }));
    row("MakePalmImpostorTexture", Best([]() {
        MakePalmImpostorTexture();
    }));
    row("MakePalmCluster all", Best([]() {
        for (int i = 0; i < PalmClusterCount(); i++)
            MakePalmCluster(i);
    }));
    row("MakeHudTexture", Best([]() {
        MakeHudTexture();
    }));
    printf("  %-30s %8.2f ms   console ~%7.1f ms\n", "total", total, total * CONSOLE);
}

int main(int argc, char** argv)
{
    if (argc > 1 && strcmp(argv[1], "--profile") == 0) {
        ProfileLoad();
        return 0;
    }
    if (argc != 2) {
        fprintf(stderr, "usage: preview OUT_DIR | preview --profile "
                        "(PREVIEW_ONLY=planes,zeppelin,level,terrain,items,intro,sky)\n");
        return 2;
    }
    g_out = argv[1];
    mkdir(g_out.c_str(), 0755);
    // PREVIEW_ONLY=planes,zeppelin,level,terrain,items,intro,sky limits the run to those sections
    // (make preview PREVIEW_ONLY=...).
    const char* only = getenv("PREVIEW_ONLY");
    auto wanted = [&](const char* section) {
        return only == nullptr || only[0] == 0 || strstr(only, section) != nullptr;
    };
    if (wanted("planes"))
        PreviewPlanes();
    if (wanted("zeppelin"))
        PreviewZeppelin();
    if (wanted("level"))
        PreviewLevel();
    if (wanted("terrain"))
        PreviewTerrain();
    if (wanted("items"))
        PreviewItems();
    if (wanted("intro"))
        PreviewIntro();
    if (wanted("sky")) {
        PreviewSky();
        PreviewLensDrop();
    }
    printf("total generation time %.1f ms\n", g_totalTime * 1000.0);
    return 0;
}
