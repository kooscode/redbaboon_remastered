// A renderer that draws nothing, for host tests (render/render.h). Resources get ids, the camera is kept, and
// Project uses the real perspective projection so HUD code paths run as on the Xbox.
#include "render/render.h"

#include <string.h>

namespace render {

constexpr int WIDTH = 640;
constexpr int HEIGHT = 480;

// Ids handed out so far and the camera of the current frame.
static int nextTexture = 0;
static int nextMesh = 0;
static Camera frameCamera;

TextureId CreateTexture(const ImageData& image, bool mipmaps, bool wrap, bool compressAlpha, bool alphaWeighted,
                        bool blendMips)
{
    (void)blendMips;
    (void)compressAlpha;
    (void)alphaWeighted;
    (void)image;
    (void)mipmaps;
    (void)wrap;
    return nextTexture++;
}

void DestroyTexture(TextureId texture)
{
    (void)texture;
}

MeshId CreateMesh(const MeshData& mesh, bool tangents)
{
    (void)mesh;
    (void)tangents;
    return nextMesh++;
}

MeshId CreateMesh(const MeshData& mesh, bool tangents, const std::vector<int>& partStarts)
{
    (void)partStarts;
    return CreateMesh(mesh, tangents);
}

MeshId CreateTerrainMesh(const MeshData& mesh, const std::vector<int>& partStarts,
                         const std::vector<uint8_t>& groundOnly)
{
    (void)groundOnly;
    return CreateMesh(mesh, false, partStarts);
}

void SetReflectionMesh(MeshId mesh, MeshId coarse)
{
    (void)mesh;
    (void)coarse;
}

void ServiceUploads(float milliseconds)
{
    (void)milliseconds;
}

int PendingUploads()
{
    return 0;
}

void BeginFrame(const Camera& camera, const Environment& environment)
{
    (void)environment;
    frameCamera = camera;
}

void SetFlash(const Vec3& position, float radius, const Vec3& color)
{
    (void)position;
    (void)radius;
    (void)color;
}

void DrawSky()
{
    // Nothing to draw on the host.
}

void DrawMesh(MeshId mesh, const Mat4& model, const Material& material, uint32_t parts)
{
    (void)parts;
    (void)mesh;
    (void)model;
    (void)material;
}

void DrawDynamicMesh(const Vertex* vertices, int vertexCount, const uint16_t* indices, int indexCount,
                     const Mat4& model, const Material& material)
{
    (void)vertices;
    (void)vertexCount;
    (void)indices;
    (void)indexCount;
    (void)model;
    (void)material;
}

void DrawTerrain(MeshId mesh, const TerrainMaterial& material, uint32_t parts, uint32_t reflectionParts)
{
    (void)mesh;
    (void)material;
    (void)parts;
    (void)reflectionParts;
}

void DrawSea(MeshId mesh, const SeaMaterial& material)
{
    (void)mesh;
    (void)material;
}

void DrawSeaGlints(float time, int count, float seaLevel)
{
    (void)time;
    (void)count;
    (void)seaLevel;
}

void DrawBillboards(TextureId atlas, int atlasColumns, int atlasRows, const Billboard* billboards, int count,
                    Blend blend, float fog, bool environmentLight)
{
    (void)environmentLight;
    (void)fog;
    (void)atlas;
    (void)atlasColumns;
    (void)atlasRows;
    (void)billboards;
    (void)count;
    (void)blend;
}

void DrawStreaks(TextureId texture, const Streak* streaks, int count, Blend blend)
{
    (void)texture;
    (void)streaks;
    (void)count;
    (void)blend;
}

void DrawBeams(TextureId texture, const Beam* beams, int count, Blend blend, float fog)
{
    (void)texture;
    (void)beams;
    (void)count;
    (void)blend;
    (void)fog;
}

void DrawRain(const Rain& rain)
{
    (void)rain;
}

void DrawLensDrops(TextureId texture, const LensDrop* drops, int count, uint32_t highlight, Vec2 light,
                   float brightness)
{
    (void)texture;
    (void)drops;
    (void)count;
    (void)highlight;
    (void)light;
    (void)brightness;
}

int ScreenWidth()
{
    return WIDTH;
}

int ScreenHeight()
{
    return HEIGHT;
}

bool Project(const Vec3& world, float& sx, float& sy)
{
    Vec3 rel = Rotate(QuatConjugate(frameCamera.rotation), world - frameCamera.position);
    float depth = -rel.z;
    if (depth <= frameCamera.nearZ)
        return false;
    float f = 1.0f / tanf(frameCamera.fovY * 0.5f);
    float aspect = static_cast<float>(WIDTH) / HEIGHT;
    sx = (rel.x / depth * f / aspect * 0.5f + 0.5f) * WIDTH;
    sy = (0.5f - rel.y / depth * f * 0.5f) * HEIGHT;
    return true;
}

void DrawRect(float x, float y, float w, float h, uint32_t color)
{
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    (void)color;
}

void DrawImage(TextureId texture, float x, float y, float w, float h, float u0, float v0, float u1, float v1,
               uint32_t color, Blend blend)
{
    (void)texture;
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    (void)u0;
    (void)v0;
    (void)u1;
    (void)v1;
    (void)color;
    (void)blend;
}

void DrawImageRotated(TextureId texture, float cx, float cy, float w, float h, float angle, float u0, float v0,
                      float u1, float v1, uint32_t color, Blend blend)
{
    (void)texture;
    (void)cx;
    (void)cy;
    (void)w;
    (void)h;
    (void)angle;
    (void)u0;
    (void)v0;
    (void)u1;
    (void)v1;
    (void)color;
    (void)blend;
}

void DrawText(float x, float y, float scale, uint32_t color, const char* text)
{
    (void)x;
    (void)y;
    (void)scale;
    (void)color;
    (void)text;
}

int TextWidth(float scale, const char* text)
{
    return static_cast<int>(strlen(text) * 7 * scale);
}

void DrawTextShadow(float x, float y, float scale, uint32_t color, const char* text, uint32_t shadow)
{
    (void)x;
    (void)y;
    (void)scale;
    (void)color;
    (void)text;
    (void)shadow;
}

void SetStage(Stage stage)
{
    (void)stage;
}

const char* StageName(Stage stage)
{
    (void)stage;
    return "";
}

Stage PlayingStage()
{
    return Stage::OTHER;
}

void SetTerrainOccluder(const float* heights, int resolution, float size, float halfDistance, float quarterDistance,
                        float push)
{
    (void)heights;
    (void)resolution;
    (void)size;
    (void)halfDistance;
    (void)quarterDistance;
    (void)push;
}

void SetOcclusion(bool on)
{
    (void)on;
}

void SetTrial(int number)
{
    (void)number;
}

void SetGpuProfile(bool on)
{
    (void)on;
}

bool GpuProfile()
{
    return false;
}

FrameStats LastFrameStats()
{
    return FrameStats();
}

void LogMemory()
{
}

bool StartTransitionPlaying()
{
    return false;
}

void EndFrame()
{
    // Nothing to present on the host.
}

bool Init(const platform::Settings& settings)
{
    (void)settings;
    return true;
}

void ApplySettings(const platform::Settings& settings)
{
    (void)settings;
}

platform::VideoMode CurrentVideoMode()
{
    return platform::VideoMode::P480;
}

} // namespace render
