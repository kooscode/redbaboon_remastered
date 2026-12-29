// Renderer: draws lit, textured, fogged meshes, the sky, billboards and the 2D overlay on the Xbox GPU, in 16-bit
// colour with the GPU's dithering. render_xodk.cpp is the implementation on XODK's OpenGL (vertex programs and
// register combiners); tests/host/render_null.cpp is a no-op version for host tests. See docs/design.md §5.
#pragma once

#include <stdint.h>

#include "core/geometry.h"
#include "core/vmath.h"
#include "platform/platform.h"

namespace render {

// --- Resources (create once at start-up; they live until exit)

using MeshId = int;
using TextureId = int;

constexpr MeshId NO_MESH = -1;
constexpr TextureId NO_TEXTURE = -1;

// CreateTexture and CreateMesh may be called from any thread (the loading thread makes the content while the main
// thread draws the loading screen). They prepare the data on the calling thread and return the id at once; the GPU
// gets it on the main thread (at once when called there, else in ServiceUploads or EndFrame). Until then a draw with
// it draws nothing (a texture not there yet draws white).

// Uploads a texture. mipmaps: builds the mip chain (use for anything seen at a distance).
// wrap: repeat; otherwise clamp to edge. Opaque textures of 128 x 128 and more are kept compressed (DXT1);
// compressAlpha: compress one with alpha too (DXT5: normal maps with gloss, soft-edged atlases).
// alphaWeighted: the mip chain averages colour weighted by alpha (cut-out edges do not darken); false for textures
// whose alpha is data of its own (the terrain's maps), so each channel averages on its own.
// blendMips: false takes each pixel from its nearest mip level instead of blending two (half the texture cost where
// several textures meet: the terrain); only for textures that show no line where the level changes.
TextureId CreateTexture(const ImageData& image, bool mipmaps, bool wrap, bool compressAlpha = false,
                        bool alphaWeighted = true, bool blendMips = true);

// Gives a texture's memory back (main thread, between frames; nothing drawn after may use it). For textures of one
// screen only (the loading screen's portrait); the id is not reused.
void DestroyTexture(TextureId texture);

// Uploads a mesh into GPU memory; the MeshData can be freed afterwards. tangents: keeps a tangent frame per vertex
// (from the UVs), which Material.normalMap needs; it costs 16 more bytes a vertex.
MeshId CreateMesh(const MeshData& mesh, bool tangents = false);

// A mesh made of parts that a draw picks from (DrawTerrain's parts): partStarts holds where each part's triangles
// start in mesh.indices, in order (the first at 0; at most MAX_PARTS parts). Each part is cut into chunks of its own.
constexpr int MAX_PARTS = 32;
constexpr uint32_t ALL_PARTS = 0xFFFFFFFFu;
MeshId CreateMesh(const MeshData& mesh, bool tangents, const std::vector<int>& partStarts);
// A terrain mesh (DrawTerrain) with parts. groundOnly: for each triangle, whether the island map has no rock anywhere
// on it (its alpha 0 there and a few texels around), so it is lit without the rock's textures, to the same colours.
MeshId CreateTerrainMesh(const MeshData& mesh, const std::vector<int>& partStarts,
                         const std::vector<uint8_t>& groundOnly);

// A coarser copy of a mesh for the sea's reflection (a blurred, wobbling mirror needs no detail): draws of `mesh`
// use `coarse` there. Any thread, after both are made.
void SetReflectionMesh(MeshId mesh, MeshId coarse);

// Main thread: uploads waiting textures and meshes for about `milliseconds` (EndFrame does 2 ms of it by itself).
void ServiceUploads(float milliseconds);

// Textures and meshes made and not uploaded yet.
int PendingUploads();

// --- Frame set-up

enum class Blend {
    OPAQUE,      // no blending, depth write on
    ALPHA,       // src*a + dst*(1-a), depth test on, no depth write
    ADDITIVE,    // src*a + dst, depth test on, no depth write
    ALPHA_TEST,  // opaque, but pixels with alpha < 0.5 are discarded (foliage, cut-outs)
    SHADOW,      // src*a + dst*(1-a) where nothing nearer or at the same depth is drawn yet, writing depth: a
                 // flattened mesh (a planar shadow) darkens each pixel once, however its triangles overlap
};

struct Camera {
    Vec3 position;
    Quat rotation;            // looks along its local -Z
    float fovY = 60.0f * DEG; // vertical field of view in radians
    float nearZ = 1.0f;
    float farZ = 7000.0f;     // keep it beyond fogEnd so nothing pops at the far plane
};

// Lighting, fog and sky for the frame (defaults: golden hour, the sun 20 degrees high in the south-west, a warm
// smoky haze over the sea).
// Fog fades to the sky's horizon colour in the view direction: skyHorizon away from the sun, skyHorizonSun toward
// it, weighted by max(0, cosine of the angle between the two on the ground plane)^2, plus the sun glow. The sky
// dome uses the same formula, so fogged terrain and sea meet the sky without a seam.
struct Environment {
    Vec3 sunDirection = Vec3(-0.604f, 0.342f, 0.720f); // unit vector pointing TOWARD the sun
    Vec3 sunColor = Vec3(1.05f, 0.86f, 0.64f);         // direct light, warm and low
    Vec3 ambient = Vec3(0.30f, 0.35f, 0.45f);          // sky fill, on surfaces facing up
    Vec3 groundAmbient = Vec3(0.19f, 0.16f, 0.12f);    // bounce light, on surfaces facing down
    Vec3 fogColor = Vec3(0.72f, 0.72f, 0.70f);         // unused by the Xbox renderer (see the comment above)
    float fogStart = 200.0f;
    float fogEnd = 6200.0f;
    Vec3 skyZenith = Vec3(0.165f, 0.275f, 0.427f);     // 2A466D, deep and dusky
    Vec3 skyMid = Vec3(0.380f, 0.471f, 0.596f);        // 617898, about 20 degrees up
    Vec3 skyHorizon = Vec3(0.706f, 0.698f, 0.671f);    // B4B2AB, smoky haze away from the sun
    Vec3 skyHorizonSun = Vec3(0.937f, 0.749f, 0.502f); // EFBF80, gold under the sun
    Vec3 sunDisc = Vec3(1.0f, 0.95f, 0.84f);           // FFF2D6
    Vec3 sunGlow = Vec3(1.0f, 0.70f, 0.38f);           // FFB361, added to sky and fog within 25 degrees of the sun
    float sunGlowStrength = 0.6f;
    float hazeHeight = 1400.0f;                        // the haze thins to half by this height (fog is lighter up high)
    float hazeFloor = 0.4f;                            // and never below this share of the fog (low: mist banks)
    // Where the sky's glow and the warm side of the horizon are (zero: the sun's direction). At dusk they stay where
    // the sun went down while the light (sunDirection) turns to the moon; at night they are the moon's halo.
    Vec3 glowDirection = Vec3();
    // The sun's disc in the sky (zero: sunDirection); sunDisc black hides it.
    Vec3 sunDiscDirection = Vec3();
    // The moon: its disc and halo in the sky (moonColor black hides it), and the stars' brightness (0 none .. 1).
    Vec3 moonDirection = Vec3(0.66f, 0.5f, -0.56f);
    Vec3 moonColor = Vec3();
    float stars = 0.0f;
    // Multiplies the colour of unlit draws that are lit by the scene (baked terrain, props, smoke, mist; not the sky,
    // additive light or Material.environmentLight = false), so the baked golden-hour light can go to dusk and night.
    Vec3 unlitLight = Vec3(1.0f, 1.0f, 1.0f);
    // The sea's sun (or moon) glitter colour (zero: from sunColor) and the sparkles' colour (zero: sunDisc).
    Vec3 seaGlitter = Vec3();
    Vec3 glintColor = Vec3();
    // A lightning flash, 0..1 (and a little more): added to the ambient, the sky, the fog and the unlit light for
    // the frame (the sky's reflection map leaves it out).
    float lightning = 0.0f;
};

// Starts a frame: clears colour and depth, sets the camera and environment. Call once per frame first.
void BeginFrame(const Camera& camera, const Environment& environment);

// A flash of light for this frame (an explosion): lights everything within `radius` metres of `position`, falling
// off smoothly, in `color` (added to the sun and sky; up to about 2 for a blinding flash). One per frame; BeginFrame
// turns it off.
void SetFlash(const Vec3& position, float radius, const Vec3& color);

// Draws the sky dome (zenith-to-horizon gradient with a sun glow), the stars, the sun and the moon behind
// everything. Call right after BeginFrame.
void DrawSky();

// --- 3D drawing

constexpr uint8_t REFLECT_NEVER = 0;
constexpr uint8_t REFLECT_ALWAYS = 1;
constexpr uint8_t REFLECT_DETAIL = 2;

struct Material {
    TextureId texture = NO_TEXTURE; // NO_TEXTURE = vertex colour only
    uint32_t tint = 0xFFFFFFFF;     // multiplies vertex colour and texture (0xAARRGGBB)
    float specular = 0.0f;          // 0..1 sun highlight strength (painted metal ~0.5)
    float shininess = 24.0f;        // highlight exponent
    bool unlit = false;             // ignore sun/ambient (sky objects, muzzle flashes, glowing things); also the fast
                                    // path for static geometry with lighting baked into its vertex colours
                                    // (terrain): about half the vertex cost of a lit draw
    bool fog = true;
    float fogDensity = 1.0f;        // > 1 reaches the horizon colour sooner (the sea: ~1.6)
    bool cullBackFaces = true;
    Blend blend = Blend::OPAQUE;
    Vec2 uvOffset = {0.0f, 0.0f};   // added to texture coordinates (scrolling water)
    Vec3 emissive = Vec3();         // added light colour (damage glow, hit flash)
    float rim = 0.0f;               // fresnel rim, (1 - n.v)^3, on silhouettes; lit draws only (0.25-0.35)
    Vec3 rimColor = Vec3(1.0f, 0.949f, 0.816f); // FFF2D0
    float rimDistance = 0.0f;       // > 0: the rim grows with distance, x (1 + distance / rimDistance), so far
                                    // planes stay readable (enemies: ~250 m: x3 at 500 m)
    // Hemisphere ambient of its own (lit draws), instead of the environment's ambient and groundAmbient, so a
    // backlit silver hull stays light. The defaults are the zeppelin's: sky 9DB8D8 from above and a sea-lit
    // 999EA6 from below, so its albedo B4BAC0 never goes darker than 6A7078.
    bool hemisphere = false;
    Vec3 hemisphereSky = Vec3(0.616f, 0.722f, 0.847f);
    Vec3 hemisphereGround = Vec3(0.600f, 0.620f, 0.650f);
    // Distance LOD (unlit draws): the alpha fades in around minDistance and out around maxDistance (0 = none);
    // with Blend::ALPHA_TEST the switch is at exactly those distances. Parts of a mesh entirely outside are not
    // drawn at all. For prop LODs: full mesh maxDistance 150, impostor minDistance 150 and maxDistance 600.
    float minDistance = 0.0f;
    float maxDistance = 0.0f;
    // > 0: the alpha fades to 0 over this many metres below the sea (y = 0); with Blend::ALPHA_TEST the geometry
    // disappears at half that depth (sunken wreck parts: 6 -> gone 3 m down). The sea is translucent, so without
    // this sunken objects stay visible through it.
    float underwaterFade = 0.0f;
    float depthBias = 0.0f;         // unlit draws: metres toward the camera, times (1 + distance / 100 m); for
                                    // decals, shadows, foam (0.1-0.5). The drawn pixels do not move.
    // Second texture on its own uv scale (terrain detail, sea ripples). When set, BOTH textures modulate at 2x:
    // mid grey 0x80 leaves the colour unchanged, so the textures should average mid grey, and their mip chains then
    // fade to neutral with distance. Costs a third combiner stage on those pixels.
    TextureId detail = NO_TEXTURE;
    Vec2 detailScale = {1.0f, 1.0f};  // detail uv = uv * detailScale + detailOffset
    Vec2 detailOffset = {0.0f, 0.0f};
    // Whether the sea reflects this draw: always, only with reflections at HIGH (small things: props, planes'
    // details), or never.
    uint8_t reflect = REFLECT_ALWAYS;
    // Per-pixel shading (lit draws; when normalMap is set): a tangent-space normal map on the texture's UVs (rgb,
    // flat = 0x8080FF) with gloss in its alpha; the sun's diffuse and Blinn-Phong specular per pixel, the sky's
    // reflection (a cube map of the frame's sky and sea) by Fresnel x gloss x reflectivity, and damage: where
    // damageMap's alpha (the order damage appears in) is below `damage` (0..1), its rgb (soot, scorched paint)
    // takes over. Uses all four texture stages and all eight combiner stages; the rim and per-vertex colour are
    // not used on this path.
    TextureId normalMap = NO_TEXTURE;
    TextureId damageMap = NO_TEXTURE;
    float damage = 0.0f;
    Vec2 damageScale = {1.0f, 1.0f};
    float reflectivity = 0.6f;
    // Unlit draws: false leaves them out of Environment.unlitLight (things that give light or are tinted for the
    // time of day by the game itself).
    bool environmentLight = true;
    // Unlit draws of static scenery (the props, the palms): the mesh is in world space (the model matrix is the
    // identity) with its light baked into its colours and takes the environment's unlit light; no emissive, depth
    // bias, uv offset, detail texture or underwater fade. Drawn with a vertex program about a quarter shorter.
    bool baked = false;
};

// Draws a mesh with a model matrix (local -> world). Any number of calls per frame. Meshes, and parts of big
// meshes (about 1000 triangles each), outside the view or entirely beyond the fog are skipped. Lit draws assume a
// uniform scale in the model matrix (normals are rescaled, not renormalised).
// parts: the mesh's parts drawn (a bit each, CreateMesh with parts).
void DrawMesh(MeshId mesh, const Mat4& model, const Material& material, uint32_t parts = ALL_PARTS);

// A small mesh made anew every frame (the CPU moves its vertices: a scarf's segments), drawn like DrawMesh from the
// frame's dynamic vertices. indices refer to vertices[0 .. vertexCount - 1].
void DrawDynamicMesh(const Vertex* vertices, int vertexCount, const uint16_t* indices, int indexCount,
                     const Mat4& model, const Material& material);

// The terrain, lit per pixel by the environment's sun and ambient (so it follows the time of day): the island map's
// normals (finer than the mesh) and its sky occlusion, with two tiling detail textures over it, each a normal map with
// luminance in alpha (content.h): the ground's seen from above, the rock's on cliff faces seen from the side (two
// projections, along x and along z, blended by which way the face looks, so walls are not smeared), chosen by the
// island map's rock alpha. The mesh's vertex colours are the albedo (unlit), in world space (no model matrix). A
// wet sheen of the sun at the waterline (and everywhere with wetness), the fog toward the horizon as other draws.
// Uses all four texture stages and all eight combiner stages. Levels of detail blend into each other (geomorphing):
// a vertex's texture coordinates are not read as such: u is the height it has at the next coarser level, v is
// 1 / (TERRAIN_MORPH_SHARE x the distance its level is drawn to), or 0; its height goes to u over the last
// TERRAIN_MORPH_SHARE of that distance.
constexpr float TERRAIN_MORPH_SHARE = 0.25f;

// The island's height field, for leaving out what it hides: resolution x resolution heights over [-size / 2, size / 2]
// in X and Z (copied), drawn at half and at a quarter of its resolution from these distances on, its vertices moved
// aside by up to `push` metres. Called once, on any thread.
void SetTerrainOccluder(const float* heights, int resolution, float size, float halfDistance, float quarterDistance,
                        float push);

struct TerrainMaterial {
    TextureId islandMap = NO_TEXTURE;
    TextureId groundDetail = NO_TEXTURE;
    TextureId rockDetail = NO_TEXTURE;
    float islandSize = 8000.0f;   // metres the island map covers, centred on the origin
    float groundTile = 32.0f;     // metres a tile of the ground detail covers
    float rockWidth = 32.0f;      // and of the rock detail, across the face
    float rockHeight = 64.0f;     // and up it
    float relief = 1.0f;          // the detail normals' strength, 0..2
    float wetness = 0.0f;         // 0..1: the sun's sheen on the ground everywhere (rain), besides the waterline
    uint32_t tint = 0xFFFFFFFF;
};

// parts: the mesh's parts drawn (a bit each, CreateMesh with parts); reflectionParts: those the sea reflects.
void DrawTerrain(MeshId mesh, const TerrainMaterial& material, uint32_t parts = ALL_PARTS,
                 uint32_t reflectionParts = ALL_PARTS);

// The sea: per-pixel waves from two scrolling normal maps (waves and ripples; NO_TEXTURE: the renderer's own), the
// sun's glitter on them, a Fresnel blend toward the reflection of everything else drawn this frame (a mirrored
// render: sky, clouds, island, planes, zeppelin, fire and smoke) and the fog toward the horizon. The mesh's vertex
// colours are the water's colour (times tint) and opacity (alpha; shallows let the sea floor through).
struct SeaMaterial {
    TextureId waves = NO_TEXTURE;
    TextureId ripples = NO_TEXTURE;
    Vec2 wavesScale = {1.0f / 90.0f, 1.0f / 90.0f};    // texture repeats per metre
    Vec2 ripplesScale = {1.0f / 23.0f, 1.0f / 23.0f};
    Vec2 wavesOffset = {0.0f, 0.0f};                    // scroll (texture units)
    Vec2 ripplesOffset = {0.0f, 0.0f};
    uint32_t tint = 0xFFFFFFFF;
    float fogDensity = 1.0f;
    float time = 0.0f;                                  // seconds, for the reflection's wobble
    float wetness = 0.0f;                               // 0..1: more of the reflection everywhere (rain's sheen)
};

void DrawSea(MeshId mesh, const SeaMaterial& material);

// Camera-facing quad (smoke, fire, flashes, clouds, sprites). The atlas texture is split into a grid of
// atlasColumns x atlasRows frames; frame counts left to right, top to bottom.
struct Billboard {
    Vec3 position;
    float size = 1.0f;     // world-space width and height
    float rotation = 0.0f; // radians, around the view axis
    uint32_t color = 0xFFFFFFFF;
    int frame = 0;
};

// Blend::ALPHA billboards are sorted back to front within the call. Near the camera a billboard is capped at 35 % of
// the screen height and fades out between 6 m and 1 m. Billboards, streaks and the 2D overlay share
// a per-frame budget of about 14000 quads; what does not fit is dropped.
// fog: how strongly the fog fades them (1 as meshes, 0.5 half, 0 not at all: things as far as the sky itself).
// environmentLight: Blend::ALPHA billboards take Environment.unlitLight unless false (the game tints them itself);
// additive ones never do.
void DrawBillboards(TextureId atlas, int atlasColumns, int atlasRows, const Billboard* billboards, int count,
                    Blend blend, float fog = 1.0f, bool environmentLight = true);

// Camera-facing ribbon between two points (tracers, contrails segments, speed lines).
struct Streak {
    Vec3 from;
    Vec3 to;
    float width = 0.5f;
    uint32_t color = 0xFFFFFFFF;
};

// Texture u runs across the width (0..1), v from `from` (0) to `to` (1). NO_TEXTURE = plain colour. A streak is
// never drawn thinner than about 1.6 pixels, so distant tracers stay visible.
void DrawStreaks(TextureId texture, const Streak* streaks, int count, Blend blend);

// A camera-facing ribbon that widens from one end to the other, with a colour at each end (searchlight beams, glowing
// rocket trails, lightning, rain curtains). Texture u runs across, v from `from` to `to`.
struct Beam {
    Vec3 from;
    Vec3 to;
    float fromWidth = 1.0f;
    float toWidth = 1.0f;
    uint32_t fromColor = 0xFFFFFFFF;
    uint32_t toColor = 0xFFFFFFFF;
};

// One draw for all of them. Blend::ALPHA beams take Environment.unlitLight, additive ones do not.
void DrawBeams(TextureId texture, const Beam* beams, int count, Blend blend, float fog = 1.0f);

// Rain around the camera: streaks drawn entirely by a vertex program from a fixed buffer of drops in a box that
// follows the camera (no work per drop on the processor), one draw. amount 0..1 is the share of the drops drawn;
// fall is the drops' velocity (m/s, with the wind), viewerVelocity the camera's, so the streaks lean and stretch as
// the plane flies through them; time in seconds moves the drops; color's alpha is a streak's opacity.
struct Rain {
    float amount = 0.0f;
    Vec3 fall = Vec3(0.0f, -10.0f, 0.0f);
    Vec3 viewerVelocity = Vec3();
    float time = 0.0f;
    uint32_t color = 0x60C0C8D0;
};

void DrawRain(const Rain& rain);

// Sparkles of sunlight on the sea along the sun's reflection (additive). Call after drawing the sea; time in
// seconds drives the twinkle. At most 128.
void DrawSeaGlints(float time, int count = 64, float seaLevel = 0.0f);

// --- 2D overlay (origin top-left, ScreenWidth() x ScreenHeight()). Draw after all 3D.
// The overlay is 480 units high whatever the video mode, and as wide as the picture's aspect ratio makes it (640 at
// 4:3, 853 at 16:9), so the HUD keeps its layout and size at 480p, 720p and 1080i; the renderer scales it to the
// screen's pixels. A unit is a pixel at 480p, 1.5 pixels at 720p.

int ScreenWidth();
int ScreenHeight();

// Projects a world point to the screen. Returns false when it is behind the camera; sx/sy may be off-screen.
bool Project(const Vec3& world, float& sx, float& sy);

void DrawRect(float x, float y, float w, float h, uint32_t color);
void DrawImage(TextureId texture, float x, float y, float w, float h, float u0, float v0, float u1, float v1,
               uint32_t color, Blend blend);

// DrawImage turned by `angle` radians (clockwise on screen) around its centre (cx, cy).
void DrawImageRotated(TextureId texture, float cx, float cy, float w, float h, float angle, float u0, float v0,
                      float u1, float v1, uint32_t color, Blend blend);

// Built-in art-deco font (upper case, digits, punctuation; lower case prints as upper case), anti-aliased and sharp at
// any scale. Each glyph is 6x8 units times scale with a 7 * scale advance; lines are 10 * scale apart. '\n' starts a
// new line.
void DrawText(float x, float y, float scale, uint32_t color, const char* text);
int TextWidth(float scale, const char* text);

// Raindrops on the lens of the camera following the plane (2D, overlay units): each a small lens showing the frame
// behind it flipped and shrunk (the sea's mirrored render of the frame, blurred, stands in for it) through the drop
// texture (content::MakeLensDropTexture: a resting bead, and a teardrop with its head at the bottom), and a glint on
// its upper side toward the light. (x, y) is the bead's centre, or the bottom of a teardrop's head less its radius;
// a teardrop is `stretch` (at least 1.5) times as long as it is wide, its tail up the screen. Two draws for all.
struct LensDrop {
    float x = 0.0f;
    float y = 0.0f;
    float radius = 4.0f;
    float stretch = 1.0f;
    int shape = 0;      // 0 a resting bead, 1 a teardrop
    float alpha = 1.0f;
};

// highlight: the glints' colour (alpha their strength); light: the side the glint sits on (overlay units, a
// direction); brightness scales what the drops show (above 1 in a lightning flash).
void DrawLensDrops(TextureId texture, const LensDrop* drops, int count, uint32_t highlight, Vec2 light,
                   float brightness);

// DrawText with a drop shadow one font pixel (scale screen pixels) down and right; the shadow takes the text's
// alpha.
constexpr uint32_t INK = 0xFF1A1410;
void DrawTextShadow(float x, float y, float scale, uint32_t color, const char* text, uint32_t shadow = INK);

// Ends the frame: the draws recorded since BeginFrame go to the GPU (the 3D scene in two depth ranges, near and far,
// so depth stays precise from the cockpit to the horizon, then the overlay), and the frame is shown at a
// vertical blank (never tears, never shows a half-drawn frame).
void EndFrame();

// The start's transition (from the previous title's last frame, the dashboard's or this game's own before a restart,
// into the loading reel) is still playing: its render targets hold 7.2 MB at 720p until it ends, about 1.2 s in.
bool StartTransitionPlaying();

// What the draws recorded from now on belong to, for the frame's counters by stage (FrameStats.stages). The game
// sets it before each part of the world; BeginFrame starts at OTHER. REFLECTION is not set by the game: it holds
// whatever the sea's mirrored render draws.
enum class Stage : uint8_t {
    OTHER,
    SKY,         // dome, stars, sun, moon, horizon banks, cirrus, the lens flare
    CLOUDS,      // the cumulus field, the overcast deck, the volcano's plume, mist, the fly-through
    TERRAIN,
    SEA,         // the sea and its glints
    PROPS,       // the island's buildings, ruins and rocks
    PALMS,       // palm clusters and their impostors
    PLANES_NEAR, // planes' full meshes
    PLANES_MID,  // their middle level of detail
    PLANES_FAR,  // their silhouettes
    PLANE_PARTS, // propellers, discs, canopies, the scarf
    ZEPPELIN,
    OBJECTS,     // rings, crates, rockets
    PARTICLES,   // effects, tracers, torches, air streaks
    LIGHTS,      // halos and beams
    WEATHER,     // rain, rain shafts, lens drops
    SHADOWS,
    HUD,         // the 2D overlay
    REFLECTION,  // the sea's mirrored render (all its draws)
    COUNT,
};

constexpr int STAGE_COUNT = static_cast<int>(Stage::COUNT);

void SetStage(Stage stage);

// A short name for the log ("terrain", "planes_mid", ...).
const char* StageName(Stage stage);

// The stage whose draws EndFrame is sending to the GPU at this moment (for the host's GPU model, tools/gpu_model).
Stage PlayingStage();

// GPU profiling (autoplay.txt `gpuprofile=1`): EndFrame waits for the GPU before and after each recorded draw and
// counts its pixels with an occlusion query, so StageStats.gpuMs and pixels are the GPU's own time and fill by stage.
// The frame rate drops while it is on (the processor and the GPU take turns).
void SetGpuProfile(bool on);
// The renderer's shortcuts that change no pixel: what the island hides or what faces away is not drawn, ground without
// rock is lit without the rock's textures. Off, to measure them and to check that.
void SetOcclusion(bool on);
// A change being tried out (nothing in between trials), to measure it against the picture without it.
void SetTrial(int number);
bool GpuProfile();

// A stage's share of the frame: draws recorded (DrawMesh and the like), the GL draw calls they took (a mesh draws
// each visible chunk of about 1000 triangles with a call of its own, and a draw that spans both depth ranges is
// played in each), triangles, the processor time in EndFrame playing them, and the GL state changes on the way
// (program, combiner set-up, texture binds, constant writes).
struct StageStats {
    int draws = 0;
    int glDraws = 0;
    int triangles = 0;
    int indices = 0;
    int vertices = 0;        // vertices the vertex program runs for (a 16-entry post-transform cache counted per chunk)
    int stateChanges = 0;
    int constants = 0;
    float ms = 0.0f;         // processor time sending them (push buffer waits included)
    float vertexMs = 0.0f;   // the vertex units' time: vertices x program length at the NV2A's rate (an estimate)
    float gpuMs = 0.0f;      // GPU time measured with SetGpuProfile, else 0
    float pixels = 0.0f;     // pixels drawn (occlusion query) with SetGpuProfile, else 0
};

// Counters of the last finished frame, for a debug overlay.
struct FrameStats {
    int drawCalls = 0;
    int triangles = 0;
    int culled = 0;          // DrawMesh calls skipped as outside the view
    float gpuWaitMs = 0.0f;  // EndFrame waiting for the GPU and the display (the swap)
    float flipWaitMs = 0.0f; // the same (kept for the log's format)
    float submitMs = 0.0f;   // EndFrame sending the frame's commands to the GPU (processor time)
    float pushWaitMs = 0.0f; // of submitMs, the time spent waiting for room in the GPU's push buffer (GPU time)
    int glDraws = 0;         // GL draw calls (every chunk and depth range, the reflection's too)
    int indices = 0;         // indices sent (they go into the push buffer, two to a word)
    int vertices = 0;        // vertices transformed (StageStats.vertices)
    float vertexMs = 0.0f;   // the vertex units' estimated time (StageStats.vertexMs)
    int stateChanges = 0;    // programs, combiner set-ups, blend and cull changes, texture binds
    int constants = 0;       // vertex program constants written (four floats each)
    StageStats stages[STAGE_COUNT];
};

FrameStats LastFrameStats();

// Logs the GPU heap's use and the memory left (after loading).
void LogMemory();

// --- Lifetime

// Sets the video mode (the settings' one when the console offers it, else 720p, else 480p) and initialises the GPU and
// the effects the settings turn on. Returns false on failure.
bool Init(const platform::Settings& settings);

// Turns effects on and off as the settings say (the video mode needs a restart: platform::RestartGame).
void ApplySettings(const platform::Settings& settings);

// The video mode in use.
platform::VideoMode CurrentVideoMode();

} // namespace render
