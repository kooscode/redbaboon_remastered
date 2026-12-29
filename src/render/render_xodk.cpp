// Renderer on XODK's OpenGL 1.5 (render.h; docs/design.md §5): lit, textured, fogged meshes, the sky dome with the
// sun, the moon and the stars, billboards, streaks and beams, rain and the 2D overlay, in 16-bit colour (R5G6B5,
// dithered by the GPU) with a 24-bit depth buffer and 8 of stencil (Z24S8, for the GPU's Z-cull).
//
// How it drives the GPU:
//   - Three ARB vertex programs (lit 3D, unlit 3D, 2D) do the transform, sun lighting, rim and the fog toward the
//     horizon colour of the view direction; NV register combiners do the pixels (texture x lit colour x 2 + the
//     specular/fog colour, and a detail texture at 4x on terrain and sea). Frame constants are program environment
//     parameters set once per pass, a draw sets its model matrix and material.
//   - The frame is recorded, not drawn, as the game calls DrawMesh, DrawBillboards and the rest; EndFrame plays it
//     back. The 3D scene plays in two depth ranges, each with its own projection and half of the depth buffer (the
//     near one in front): one 1 m to 7 km range spreads the depth buffer's steps far too thinly at a distance; two
//     ranges keep both the plane in front of the camera and the shoreline 3 km away free of z-fighting. The near
//     range's opaque draws go first, so the far range's pixels behind them are never shaded; then the far range, then
//     the near range's blended draws. A draw goes to each range its bounding sphere reaches.
//   - Meshes are vertex buffer objects (the 36-byte Vertex as it is) cut into chunks of about 1000 triangles, each
//     culled on its own and ordered for the post-transform vertex cache. Billboards, streaks, beams, the sky and 2D
//     quads are built on the CPU into one dynamic vertex buffer per frame. The stars are a mesh, and the rain a fixed
//     buffer of drops its own vertex program moves, so neither costs the processor anything per star or drop.
//   - Textures are A8R8G8B8 with box-filtered, alpha-weighted mip chains, sampled trilinear.
#include "render/render.h"

#include "render/font_deco.h"
#include "render/mesh_chunks.h"
#include "render/bloom.h"
#include "render/occlusion.h"

#include <GL/gl.h>
#include <GL/glext.h>
#include <SDL3/SDL.h>
#include <xodk.hpp>
#include <xodk/graphics/gl/frame_statistics.hpp>
#include <xodk/graphics/gl/transitions.hpp>

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

namespace render {

namespace {

// --- Constants

// The overlay's height in units, whatever the mode (render.h).
constexpr int OVERLAY_HEIGHT = 480;

// The video modes' pixel sizes, in platform::VideoMode's order.
constexpr int MODE_WIDTHS[static_cast<int>(platform::VideoMode::COUNT)] = {640, 1280, 1920};
constexpr int MODE_HEIGHTS[static_cast<int>(platform::VideoMode::COUNT)] = {480, 720, 1080};
constexpr const char* MODE_NAMES[static_cast<int>(platform::VideoMode::COUNT)] = {"480p", "720p", "1080i"};

// The staging ring for client arrays (XODK_GL_STAGING_BYTES): the smallest XODK keeps a whole region for, as no draw
// uses client arrays.
constexpr const char* STAGING_BYTES = "524288";
#if defined(REDBABOON_TRACE) || defined(REDBABOON_PROFILE)
// A trace build's frame statistics report (frame, CPU and GPU time by pass, draws, free memory): one line this often.
#ifdef REDBABOON_PROFILE
constexpr float STATISTICS_REPORT_SECONDS = 1.5f; // (a still scene changes state every few seconds: autoplay's swap=)
#else
constexpr float STATISTICS_REPORT_SECONDS = 5.0f;
#endif
#endif
// The start: the previous title's last frame (the dashboard's, or the game's own before a restart) opens onto the
// loading reel in an iris, as a 1930s serial opens its scenes, over this many seconds.
constexpr float START_TRANSITION_SECONDS = 1.2f;
constexpr xodk::graphics::gl::TransitionEffect START_TRANSITION_EFFECT = xodk::graphics::gl::TransitionEffect::IRIS;

// The depth ranges (metres in front of the camera) the 3D scene is drawn in (PlayScene). The far range starts a little
// before the near one ends, so no crack opens at the seam.
constexpr float NEAR_RANGE_START = 1.0f;
constexpr float RANGE_SPLIT = 140.0f;
constexpr float RANGE_OVERLAP = 0.985f;


// Sky dome: rings by elevation (degrees; dense near the horizon where the colour changes fastest).
constexpr float SKY_RING_ELEVATIONS[] = {-90.0f, -20.0f, -5.0f, 0.0f, 1.5f, 3.5f, 6.0f, 10.0f, 15.0f, 21.0f,
                                         29.0f, 39.0f, 52.0f, 68.0f, 90.0f};
constexpr int SKY_RINGS = sizeof(SKY_RING_ELEVATIONS) / sizeof(SKY_RING_ELEVATIONS[0]);
constexpr int SKY_SEGMENTS = 64;
constexpr int SKY_VERTICES = SKY_RINGS * (SKY_SEGMENTS + 1);
constexpr float SKY_MID_ELEVATION = 20.0f * DEG;

// The sun glow reaches 25 degrees from the sun's centre.
constexpr float COS_GLOW_RADIUS = 0.906308f;

// The sun sprite: disc and corona, as an angular half-size.
constexpr float SUN_SPRITE_HALF_ANGLE = 9.0f * DEG;
constexpr int SUN_TEXTURE_SIZE = 128;

// The moon sprite: disc and halo as an angular half-size, the disc's share of the sprite's radius.
constexpr float MOON_SPRITE_HALF_ANGLE = 9.0f * DEG;
constexpr int MOON_TEXTURE_SIZE = 128;
constexpr float MOON_DISC_RADIUS = 0.2f;

// The stars: how many, the size of a star's quad (an angle; about two pixels at 720p), and the lowest elevation.
constexpr int STAR_COUNT = 1100;
constexpr float STAR_ANGLE = 0.16f * DEG;
constexpr float STAR_LOWEST = 3.0f * DEG;
constexpr int STAR_TEXTURE_SIZE = 16;

// Raindrops on the lens: how much of the frame a drop shows (the frame image's width per overlay unit of radius: a
// drop is a wide-angle lens), and the glint's size and offset (shares of the radius).
constexpr float DROP_VIEW = 0.006f;
constexpr float DROP_HIGHLIGHT_SIZE = 0.32f;
constexpr float DROP_HIGHLIGHT_OFFSET = 0.5f;

// Rain: drops in the buffer, the box around the camera they wrap in (metres), how long a streak's exposure is (s,
// as a camera's shutter: the streak is the drop's path relative to the camera in that time) and its longest length,
// and a streak's width (metres, and per metre of distance, so a far one stays about a pixel wide).
constexpr int RAIN_DROPS = 2400;
constexpr float RAIN_BOX = 44.0f;
constexpr float RAIN_BOX_HEIGHT = 32.0f;
constexpr float RAIN_EXPOSURE = 1.0f / 50.0f;
constexpr float RAIN_LONGEST = 5.0f;
constexpr float RAIN_WIDTH = 0.012f;
constexpr float RAIN_WIDTH_PER_METRE = 0.0022f;

// The sky's reflection map is made again when a sky colour or the sun moves by more than this, a few rows of one
// face per frame (making all six at once costs several milliseconds on the console).
constexpr float SKY_CUBE_CHANGE = 0.015f;
constexpr int SKY_CUBE_ROWS_PER_FRAME = 8;

// Lightning's colour (added to the sky, the fog, the ambient and the unlit light by Environment.lightning).
constexpr Vec3 LIGHTNING_COLOR = Vec3(0.78f, 0.82f, 1.0f);

// Billboards: at most this fraction of the screen height, and faded out from FAR to NEAR metres in front of the
// camera.
constexpr float MAX_BILLBOARD_SCREEN = 0.35f;
constexpr float BILLBOARD_FADE_NEAR = 1.0f;
constexpr float BILLBOARD_FADE_FAR = 6.0f;

// Streaks are drawn at least this many 480-line pixels wide.
constexpr float MIN_STREAK_PIXELS = 1.6f;

// Sea glints: how long one sparkle lasts (s), its size on screen (480-line pixels) and the most per call.
constexpr float GLINT_LIFE = 0.3f;
constexpr float GLINT_PIXELS = 7.0f;
constexpr int MAX_GLINTS = 128;
constexpr int GLINT_TEXTURE_SIZE = 32;

// Dynamic vertices per frame: billboards, streaks, the sky and the overlay share them (about 14000 quads).
constexpr int MAX_DYNAMIC_VERTICES = 60000;

// Resource slots (the game makes about 40 textures and 300 meshes).
constexpr int MAX_TEXTURES = 512;
constexpr int MAX_MESHES = 2048;

// Textures this big or bigger (both sides) may be compressed (CreateTexture).
constexpr int COMPRESS_FROM = 128;

// A thread making content waits while this much is made and not uploaded yet (64 MB is shared by everything), but
// never longer than PENDING_WAIT_MS.
constexpr size_t PENDING_LIMIT_BYTES = 6 * 1024 * 1024;
constexpr float PENDING_WAIT_MS = 5000.0f;

// Uploads per frame take at most this long when the game is running (the loading screen gives them more).
constexpr float FRAME_UPLOAD_MS = 2.0f;

// Width of the distance fade at minDistance/maxDistance, as a fraction of that distance.
constexpr float FADE_BAND = 0.1f;

// Depth bias grows by this fraction per metre of distance (depth precision falls with distance).
constexpr float DEPTH_BIAS_GROWTH = 0.01f;

// Frames longer than this are logged, at most MAX_SLOW_FRAME_LOGS times, once SLOW_FRAME_QUIET_FRAMES frames have
// passed without a texture or mesh upload (so loading screens do not use up the log).
constexpr int SLOW_FRAME_QUIET_FRAMES = 120;
constexpr float SLOW_FRAME_MS = 25.0f;
constexpr int MAX_SLOW_FRAME_LOGS = 20;

// Program environment parameters (the programs below name them).
constexpr int ENV_VIEW_PROJ = 0;    // 0-3: world -> clip space, by columns
constexpr int ENV_FRAME = 4;        // 4-11: camera, sun, horizon and glow
constexpr int ENV_SCREEN = 12;      // overlay units -> clip space
constexpr int ENV_HAZE = 13;        // x: -1 / (2 x haze height), y: 1, z: the thinnest haze (fog factor scale)
constexpr int ENV_POINT_LIGHT = 14; // xyz: the flash's position, w: 1 / radius^2; 15: its colour
constexpr int ENV_DRAW = 16;        // 16-29: model matrix (columns) and material
constexpr int ENV_DRAW_COUNT = 14;
constexpr int ENV_SEA = 30;         // 30-33: world -> reflection texture (projective, by columns); 34: wobble;
                                    // 35, 36: the wave maps' scale and offset
constexpr int ENV_UNLIT_LIGHT = 37; // Environment.unlitLight - 1 (with the lightning), for unlit draws that take it
constexpr int ENV_GLOW = 38;        // the sky glow's direction (unit)
constexpr int ENV_RAIN = 16;        // 16-20 in the rain program: drop phase, box, streak, shape, colour

// The sea's reflection: a mirrored render of the frame into a texture of this size (with its own depth buffer), and
// the reflection's wobble in texture units with its spatial frequency (radians per metre).
constexpr int REFLECTION_WIDTH = 256;
constexpr int REFLECTION_HEIGHT = 128;
constexpr float REFLECTION_WOBBLE = 0.022f;
// The farthest it moves the reflection's image, as the tangent of an angle, for what the island hides of it: a texture
// is about two units of tangent wide; and a few texels for the filter.
constexpr float REFLECTION_SWAY = 0.08f;
constexpr float REFLECTION_WOBBLE_FREQUENCY = 0.045f;
constexpr int WAVE_TEXTURE_SIZE = 256;
// The sky's cube map for reflections on metal and glass (its faces' size), remade when the sun moves.
constexpr int SKY_CUBE_SIZE = 64;

// The sky is drawn after the opaque scene at this share of the far plane's depth (NDC), where only cleared pixels
// pass the depth test; and the terrain's blocks are ordered by their nearest depth in steps of this many per metre.
constexpr float SKY_DEPTH = 0.99999f;
// The share of the depth buffer the near depth range takes (the far range has the rest).
constexpr double NEAR_DEPTH_SHARE = 0.5;
constexpr float TERRAIN_ORDER_STEPS_PER_METRE = 4.0f;

// The vertex units' rate for the counters' estimate: two units at 233 MHz, one instruction a clock each; and the
// post-transform cache the vertex counts assume (first in, first out).
constexpr float VERTEX_INSTRUCTIONS_PER_MS = 2.0f * 233333.0f;
constexpr int POST_TRANSFORM_CACHE = 16;

// --- Programs

// Lit 3D draws: sun diffuse + hemisphere ambient + Blinn-Phong specular + fresnel rim, emissive, linear distance
// fog toward the horizon colour of the view direction. Output for the combiners: primary = vertex colour x tint x
// light x (1 - fog), halved (overbright headroom; the combiners double it), alpha + specular for glass; secondary =
// (specular + emissive + rim) x (1 - fog) + horizon colour x fog.
constexpr const char* LIT_PROGRAM = R"(!!ARBvp1.0
PARAM viewProj[4] = { program.env[0..3] };
PARAM cameraPos = program.env[4];
PARAM sunDir = program.env[5];
PARAM sunColor = program.env[6];
PARAM horizonAway = program.env[7];
PARAM horizonDelta = program.env[8];
PARAM sunFlat = program.env[9];
PARAM glow = program.env[10];
PARAM glowColor = program.env[11];
PARAM haze = program.env[13];
PARAM pointLight = program.env[14];
PARAM pointColor = program.env[15];
PARAM glowDir = program.env[38];
PARAM model[4] = { program.env[16..19] };
PARAM tint = program.env[20];
PARAM emissive = program.env[21];
PARAM material = program.env[22];
PARAM draw = program.env[23];
PARAM rim = program.env[24];
PARAM detail = program.env[25];
PARAM ambientMid = program.env[26];
PARAM ambientHalf = program.env[27];
PARAM underwater = program.env[29];
PARAM k = { 0.0, 1.0, 0.5, 2.0 };
TEMP world, normal, view, halfway, s, lighting, light, color, sky, fog;
DP4 world.x, model[0], vertex.position;
DP4 world.y, model[1], vertex.position;
DP4 world.z, model[2], vertex.position;
MOV world.w, k.y;
DP3 normal.x, model[0], vertex.normal;
DP3 normal.y, model[1], vertex.normal;
DP3 normal.z, model[2], vertex.normal;
MUL normal.xyz, normal, emissive.w;
SUB view.xyz, cameraPos, world;
DP3 s.x, view, view;
RSQ s.y, s.x;
MUL view.xyz, view, s.y;
MUL s.z, s.x, s.y;
ADD halfway.xyz, view, sunDir;
DP3 s.w, halfway, halfway;
RSQ s.w, s.w;
MUL halfway.xyz, halfway, s.w;
DP3 lighting.x, normal, sunDir;
DP3 lighting.y, normal, halfway;
MOV lighting.w, material.y;
LIT lighting, lighting;
MAD light.xyz, ambientHalf, normal.y, ambientMid;
MAD light.xyz, sunColor, lighting.y, light;
SUB halfway.xyz, pointLight, world;
DP3 s.w, halfway, halfway;
RSQ s.x, s.w;
MAD s.w, -s.w, pointLight.w, k.y;
MAX s.w, s.w, k.x;
MUL s.w, s.w, s.w;
MUL halfway.xyz, halfway, s.x;
DP3 s.x, halfway, normal;
MAX s.x, s.x, k.x;
MUL s.w, s.w, s.x;
MAD light.xyz, pointColor, s.w, light;
DP3 s.w, normal, view;
SUB s.w, k.y, s.w;
MUL s.x, s.w, s.w;
MUL s.x, s.x, s.w;
MAD s.y, s.z, rim.w, k.y;
MUL s.x, s.x, s.y;
MAD fog.x, s.z, material.z, material.w;
MAX fog.x, fog.x, k.x;
MIN fog.x, fog.x, k.y;
MAD fog.y, world.y, haze.x, haze.y;
MAX fog.y, fog.y, haze.z;
MIN fog.y, fog.y, k.y;
MUL fog.x, fog.x, fog.y;
SUB fog.y, k.y, fog.x;
DP3 fog.z, view, sunFlat;
MAX fog.z, -fog.z, k.x;
MUL fog.z, fog.z, fog.z;
DP3 fog.w, view, glowDir;
MAD fog.w, -fog.w, glow.x, glow.y;
MAX fog.w, fog.w, k.x;
MIN fog.w, fog.w, k.y;
MUL fog.w, fog.w, fog.w;
MAD sky.xyz, horizonDelta, fog.z, horizonAway;
MAD sky.xyz, glowColor, fog.w, sky;
MUL color, vertex.color.zyxw, tint;
MUL lighting.z, lighting.z, material.x;
MUL light.xyz, light, color;
MUL result.color.primary.xyz, light, fog.y;
ADD color.w, color.w, lighting.z;
MAD s.w, world.y, underwater.x, underwater.y;
MIN s.w, s.w, k.y;
MUL result.color.primary.w, color.w, s.w;
MUL light.xyz, sunColor, lighting.z;
ADD light.xyz, light, emissive;
MAD light.xyz, rim, s.x, light;
MUL light.xyz, light, fog.y;
MUL fog.x, fog.x, draw.z;
MAD result.color.secondary.xyz, sky, fog.x, light;
MOV result.color.secondary.w, k.x;
ADD result.texcoord[0].xy, vertex.texcoord[0], draw;
MOV result.texcoord[0].zw, k.xxxy;
MAD result.texcoord[1].xy, vertex.texcoord[0], detail, detail.zwzw;
MOV result.texcoord[1].zw, k.xxxy;
DP4 result.position.x, viewProj[0], world;
DP4 result.position.y, viewProj[1], world;
DP4 result.position.z, viewProj[2], world;
DP4 result.position.w, viewProj[3], world;
END
)";

// Unlit 3D draws (terrain with baked light, the sky, billboards, streaks, decals): vertex colour x tint x (the
// environment's unlit light, for draws that take it, + the flash), emissive, a depth bias along the view ray, the
// distance fade of prop LODs and the same fog, in about half the instructions.
constexpr const char* UNLIT_PROGRAM = R"(!!ARBvp1.0
PARAM viewProj[4] = { program.env[0..3] };
PARAM cameraPos = program.env[4];
PARAM sunDir = program.env[5];
PARAM horizonAway = program.env[7];
PARAM horizonDelta = program.env[8];
PARAM sunFlat = program.env[9];
PARAM glow = program.env[10];
PARAM glowColor = program.env[11];
PARAM haze = program.env[13];
PARAM pointLight = program.env[14];
PARAM pointColor = program.env[15];
PARAM model[4] = { program.env[16..19] };
PARAM tint = program.env[20];
PARAM emissive = program.env[21];
PARAM material = program.env[22];
PARAM draw = program.env[23];
PARAM rim = program.env[24];
PARAM detail = program.env[25];
PARAM fade = program.env[28];
PARAM underwater = program.env[29];
PARAM unlitLight = program.env[37];
PARAM glowDir = program.env[38];
PARAM k = { 0.0, 1.0, 0.5, 2.0 };
TEMP world, view, s, fog, sky, color, point, light;
DP4 world.x, model[0], vertex.position;
DP4 world.y, model[1], vertex.position;
DP4 world.z, model[2], vertex.position;
MOV world.w, k.y;
SUB view.xyz, cameraPos, world;
DP3 s.x, view, view;
RSQ s.y, s.x;
MUL view.xyz, view, s.y;
MUL s.z, s.x, s.y;
MAD s.w, s.z, rim.w, draw.w;
MAD world.xyz, view, s.w, world;
MAD fog.x, s.z, material.z, material.w;
MAX fog.x, fog.x, k.x;
MIN fog.x, fog.x, k.y;
MAD fog.y, world.y, haze.x, haze.y;
MAX fog.y, fog.y, haze.z;
MIN fog.y, fog.y, k.y;
MUL fog.x, fog.x, fog.y;
SUB fog.y, k.y, fog.x;
DP3 fog.z, view, sunFlat;
MAX fog.z, -fog.z, k.x;
MUL fog.z, fog.z, fog.z;
DP3 fog.w, view, glowDir;
MAD fog.w, -fog.w, glow.x, glow.y;
MAX fog.w, fog.w, k.x;
MIN fog.w, fog.w, k.y;
MUL fog.w, fog.w, fog.w;
MAD sky.xyz, horizonDelta, fog.z, horizonAway;
MAD sky.xyz, glowColor, fog.w, sky;
MUL color, vertex.color.zyxw, tint;
SUB point.xyz, pointLight, world;
DP3 s.w, point, point;
MAD s.w, -s.w, pointLight.w, k.y;
MAX s.w, s.w, k.x;
MUL s.w, s.w, s.w;
MAD light.xyz, unlitLight, underwater.z, k.y;
MAD point.xyz, pointColor, s.w, light;
MUL color.xyz, color, point;
MUL result.color.primary.xyz, color, fog.y;
MAD s.x, s.z, fade.x, fade.y;
MAX s.x, s.x, k.x;
MIN s.x, s.x, k.y;
MAD s.y, s.z, fade.z, fade.w;
MAX s.y, s.y, k.x;
MIN s.y, s.y, k.y;
MUL s.x, s.x, s.y;
MAD s.y, world.y, underwater.x, underwater.y;
MIN s.y, s.y, k.y;
MUL s.x, s.x, s.y;
MUL result.color.primary.w, color.w, s.x;
MUL fog.x, fog.x, draw.z;
MUL color.xyz, emissive, fog.y;
MAD result.color.secondary.xyz, sky, fog.x, color;
MOV result.color.secondary.w, k.x;
ADD result.texcoord[0].xy, vertex.texcoord[0], draw;
MOV result.texcoord[0].zw, k.xxxy;
MAD result.texcoord[1].xy, vertex.texcoord[0], detail, detail.zwzw;
MOV result.texcoord[1].zw, k.xxxy;
MAD result.texcoord[2].xy, vertex.texcoord[0], detail, detail.zwzw;
MOV result.texcoord[2].zw, k.xxxy;
DP4 result.position.x, viewProj[0], world;
DP4 result.position.y, viewProj[1], world;
DP4 result.position.z, viewProj[2], world;
DP4 result.position.w, viewProj[3], world;
END
)";

// Static scenery with baked light (Material.baked): the unlit program less what such meshes never use: in world
// space, no emissive, depth bias, uv offset, detail coordinates or underwater fade; the environment's unlit light
// always. The fog, the horizon colour, the flash and the distance fade are the unlit program's.
constexpr const char* PROP_PROGRAM = R"(!!ARBvp1.0
PARAM viewProj[4] = { program.env[0..3] };
PARAM cameraPos = program.env[4];
PARAM horizonAway = program.env[7];
PARAM horizonDelta = program.env[8];
PARAM sunFlat = program.env[9];
PARAM glow = program.env[10];
PARAM glowColor = program.env[11];
PARAM haze = program.env[13];
PARAM pointLight = program.env[14];
PARAM pointColor = program.env[15];
PARAM tint = program.env[20];
PARAM material = program.env[22];
PARAM fade = program.env[28];
PARAM unlitLight = program.env[37];
PARAM glowDir = program.env[38];
PARAM k = { 0.0, 1.0, 0.5, 2.0 };
TEMP view, s, fog, sky, color, point;
SUB view.xyz, cameraPos, vertex.position;
DP3 s.x, view, view;
RSQ s.y, s.x;
MUL view.xyz, view, s.y;
MUL s.z, s.x, s.y;
MAD fog.x, s.z, material.z, material.w;
MAX fog.x, fog.x, k.x;
MIN fog.x, fog.x, k.y;
MAD fog.y, vertex.position.y, haze.x, haze.y;
MAX fog.y, fog.y, haze.z;
MIN fog.y, fog.y, k.y;
MUL fog.x, fog.x, fog.y;
SUB fog.y, k.y, fog.x;
DP3 fog.z, view, sunFlat;
MAX fog.z, -fog.z, k.x;
MUL fog.z, fog.z, fog.z;
DP3 fog.w, view, glowDir;
MAD fog.w, -fog.w, glow.x, glow.y;
MAX fog.w, fog.w, k.x;
MIN fog.w, fog.w, k.y;
MUL fog.w, fog.w, fog.w;
MAD sky.xyz, horizonDelta, fog.z, horizonAway;
MAD sky.xyz, glowColor, fog.w, sky;
MUL color, vertex.color.zyxw, tint;
SUB point.xyz, pointLight, vertex.position;
DP3 s.w, point, point;
MAD s.w, -s.w, pointLight.w, k.y;
MAX s.w, s.w, k.x;
MUL s.w, s.w, s.w;
ADD point.xyz, unlitLight, k.y;
MAD point.xyz, pointColor, s.w, point;
MUL color.xyz, color, point;
MUL result.color.primary.xyz, color, fog.y;
MAD s.x, s.z, fade.x, fade.y;
MAX s.x, s.x, k.x;
MIN s.x, s.x, k.y;
MAD s.y, s.z, fade.z, fade.w;
MAX s.y, s.y, k.x;
MIN s.y, s.y, k.y;
MUL s.x, s.x, s.y;
MUL result.color.primary.w, color.w, s.x;
MUL result.color.secondary.xyz, sky, fog.x;
MOV result.color.secondary.w, k.x;
MOV result.texcoord[0], vertex.texcoord[0];
DP4 result.position.x, viewProj[0], vertex.position;
DP4 result.position.y, viewProj[1], vertex.position;
DP4 result.position.z, viewProj[2], vertex.position;
DP4 result.position.w, viewProj[3], vertex.position;
END
)";

// The 2D overlay: positions in overlay units, scaled to clip space; the colour halved as the 3D programs do.
constexpr const char* SCREEN_PROGRAM = R"(!!ARBvp1.0
PARAM screen = program.env[12];
PARAM k = { 0.0, 1.0, 0.5, 2.0 };
TEMP color;
MAD result.position.xy, vertex.position, screen, screen.zwzw;
MOV result.position.zw, k.xxxy;
MUL color, vertex.color.zyxw, k.z;
MOV result.color.primary.xyz, color;
MOV result.color.primary.w, vertex.color.w;
MOV result.color.secondary, k.x;
MOV result.texcoord[0], vertex.texcoord[0];
END
)";

// Raindrops on the lens: the overlay's program with a second set of texture coordinates (from the vertex normal's x
// and y) for the frame image the drop shows.
constexpr const char* LENS_PROGRAM = R"(!!ARBvp1.0
PARAM screen = program.env[12];
PARAM k = { 0.0, 1.0, 0.5, 2.0 };
TEMP color;
MAD result.position.xy, vertex.position, screen, screen.zwzw;
MOV result.position.zw, k.xxxy;
MUL color, vertex.color.zyxw, k.z;
MOV result.color.primary.xyz, color;
MOV result.color.primary.w, vertex.color.w;
MOV result.color.secondary, k.x;
MOV result.texcoord[0], vertex.texcoord[0];
MOV result.texcoord[1].xy, vertex.normal;
MOV result.texcoord[1].zw, k.xxxy;
END
)";

// The sea, everything per vertex that the combiners cannot afford: primary = the water's colour lit by the sky,
// already weighted by (1 - Fresnel) x (1 - fog), and its opacity; secondary = the fog colour x the fog amount;
// texture coordinate set 3 (passed through as a colour) = the sun's half vector in the sea's tangent frame (x east,
// y south, z up) and Fresnel x (1 - fog); sets 0 and 1 the wave maps', set 2 the reflection's projective
// coordinates, wobbled by two travelling sine waves (ARB_vertex_program has no SIN: a wrapped parabola).
constexpr const char* SEA_PROGRAM = R"(!!ARBvp1.0
PARAM viewProj[4] = { program.env[0..3] };
PARAM cameraPos = program.env[4];
PARAM sunDir = program.env[5];
PARAM sunColor = program.env[6];
PARAM horizonAway = program.env[7];
PARAM horizonDelta = program.env[8];
PARAM sunFlat = program.env[9];
PARAM glow = program.env[10];
PARAM glowColor = program.env[11];
PARAM haze = program.env[13];
PARAM tint = program.env[20];
PARAM material = program.env[22];
PARAM ambientMid = program.env[26];
PARAM ambientHalf = program.env[27];
PARAM underwater = program.env[29];
PARAM glowDir = program.env[38];
PARAM reflection[4] = { program.env[30..33] };
PARAM wobble = program.env[34];
PARAM wavesA = program.env[35];
PARAM wavesB = program.env[36];
PARAM k = { 0.0, 1.0, 0.5, 2.0 };
PARAM fresnel = { 0.72, 0.08, 0.45, 0.0 };
PARAM wrap = { 0.15915494, 0.5, 6.2831853, -3.1415927 };
PARAM sine = { 1.2732395, -0.40528473, 0.225, 0.0 };
TEMP view, s, fog, sky, color, light, halfway, coords, phase, magnitude;
SUB view.xyz, cameraPos, vertex.position;
DP3 s.x, view, view;
RSQ s.y, s.x;
MUL view.xyz, view, s.y;
MUL s.z, s.x, s.y;
MAD fog.x, s.z, material.z, material.w;
MAX fog.x, fog.x, k.x;
MIN fog.x, fog.x, k.y;
MAD fog.y, vertex.position.y, haze.x, haze.y;
MAX fog.y, fog.y, haze.z;
MIN fog.y, fog.y, k.y;
MUL fog.x, fog.x, fog.y;
DP3 fog.z, view, sunFlat;
MAX fog.z, -fog.z, k.x;
MUL fog.z, fog.z, fog.z;
DP3 fog.w, view, glowDir;
MAD fog.w, -fog.w, glow.x, glow.y;
MAX fog.w, fog.w, k.x;
MIN fog.w, fog.w, k.y;
MUL fog.w, fog.w, fog.w;
MAD sky.xyz, horizonDelta, fog.z, horizonAway;
MAD sky.xyz, glowColor, fog.w, sky;
MUL result.color.secondary.xyz, sky, fog.x;
MOV result.color.secondary.w, k.x;
SUB fog.y, k.y, fog.x;
MAX s.w, view.y, k.x;
SUB s.w, k.y, s.w;
MUL s.x, s.w, s.w;
MUL s.x, s.x, s.x;
MUL s.x, s.x, s.w;
MAD s.x, s.x, fresnel.x, fresnel.y;
SUB s.y, k.y, s.x;
MAD s.x, s.y, underwater.z, s.x;
MUL result.texcoord[3].w, s.x, fog.y;
SUB s.y, k.y, s.x;
MUL s.y, s.y, fog.y;
MUL color, vertex.color.zyxw, tint;
ADD light.xyz, ambientMid, ambientHalf;
MUL s.w, sunDir.y, fresnel.z;
MAD light.xyz, sunColor, s.w, light;
MUL light.xyz, light, color;
MUL result.color.primary.xyz, light, s.y;
MOV result.color.primary.w, color.w;
ADD halfway.xyz, view, sunDir;
DP3 halfway.w, halfway, halfway;
RSQ halfway.w, halfway.w;
MUL halfway.xyz, halfway, halfway.w;
MAD result.texcoord[3].xyz, halfway.xzyw, k.z, k.z;
MAD result.texcoord[0].xy, vertex.position.xzxz, wavesA, wavesA.zwzw;
MOV result.texcoord[0].zw, k.xxxy;
MAD result.texcoord[1].xy, vertex.position.xzxz, wavesB, wavesB.zwzw;
MOV result.texcoord[1].zw, k.xxxy;
DP4 coords.x, reflection[0], vertex.position;
DP4 coords.y, reflection[1], vertex.position;
DP4 coords.w, reflection[3], vertex.position;
MOV coords.z, k.x;
MAD phase, vertex.position.xzxz, wobble.w, wobble.yzzy;
MAD phase, phase, wrap.x, wrap.y;
FRC phase, phase;
MAD phase, phase, wrap.z, wrap.w;
ABS magnitude, phase;
MUL magnitude, phase, magnitude;
MUL magnitude, magnitude, sine.y;
MAD phase, phase, sine.x, magnitude;
MUL phase, phase, wobble.x;
MUL phase, phase, coords.w;
ADD coords.xy, coords, phase;
MOV result.texcoord[2], coords;
DP4 result.position.x, viewProj[0], vertex.position;
DP4 result.position.y, viewProj[1], vertex.position;
DP4 result.position.z, viewProj[2], vertex.position;
DP4 result.position.w, viewProj[3], vertex.position;
END
)";

// Per-pixel lit draws (planes, the zeppelin up close): the sun's direction and the half vector turned into the
// surface's tangent frame (primary and secondary colours, 0.5 + 0.5 v), the Fresnel term (primary alpha), the
// reflection vector in world space for the sky's cube map (set 2), the texture's UVs (sets 0, 1; set 3 scaled for
// the damage map) and the fog amount as the fog coordinate (GL's linear fog from 0 to 1).
constexpr const char* BUMP_PROGRAM = R"(!!ARBvp1.0
PARAM viewProj[4] = { program.env[0..3] };
PARAM cameraPos = program.env[4];
PARAM sunDir = program.env[5];
PARAM haze = program.env[13];
PARAM model[4] = { program.env[16..19] };
PARAM emissive = program.env[21];
PARAM material = program.env[22];
PARAM detail = program.env[25];
PARAM k = { 0.0, 1.0, 0.5, 2.0 };
PARAM fresnel = { 0.85, 0.15, 0.0, 0.0 };
TEMP world, normal, tangent, bitangent, view, s, frame, halfway, mirror;
DP4 world.x, model[0], vertex.position;
DP4 world.y, model[1], vertex.position;
DP4 world.z, model[2], vertex.position;
MOV world.w, k.y;
DP3 normal.x, model[0], vertex.normal;
DP3 normal.y, model[1], vertex.normal;
DP3 normal.z, model[2], vertex.normal;
MUL normal.xyz, normal, emissive.w;
DP3 tangent.x, model[0], vertex.texcoord[1];
DP3 tangent.y, model[1], vertex.texcoord[1];
DP3 tangent.z, model[2], vertex.texcoord[1];
MUL tangent.xyz, tangent, emissive.w;
XPD bitangent.xyz, normal, tangent;
MUL bitangent.xyz, bitangent, vertex.texcoord[1].w;
SUB view.xyz, cameraPos, world;
DP3 s.x, view, view;
RSQ s.y, s.x;
MUL view.xyz, view, s.y;
MUL s.z, s.x, s.y;
DP3 frame.x, tangent, sunDir;
DP3 frame.y, bitangent, sunDir;
DP3 frame.z, normal, sunDir;
MAD result.color.primary.xyz, frame, k.z, k.z;
ADD halfway.xyz, view, sunDir;
DP3 halfway.w, halfway, halfway;
RSQ halfway.w, halfway.w;
MUL halfway.xyz, halfway, halfway.w;
DP3 frame.x, tangent, halfway;
DP3 frame.y, bitangent, halfway;
DP3 frame.z, normal, halfway;
MAD result.color.secondary.xyz, frame, k.z, k.z;
MOV result.color.secondary.w, k.y;
DP3 s.w, normal, view;
MUL mirror.xyz, normal, s.w;
MAD mirror.xyz, mirror, k.w, -view;
MOV result.texcoord[2].xyz, mirror;
MOV result.texcoord[2].w, k.y;
MAX s.w, s.w, k.x;
SUB s.w, k.y, s.w;
MUL s.x, s.w, s.w;
MUL s.x, s.x, s.x;
MAD s.x, s.x, fresnel.x, fresnel.y;
MUL result.color.primary.w, s.x, detail.z;
MOV result.texcoord[0], vertex.texcoord[0];
MOV result.texcoord[1], vertex.texcoord[0];
MUL result.texcoord[3].xy, vertex.texcoord[0], detail;
MOV result.texcoord[3].zw, k.xxxy;
MAD s.x, s.z, material.z, material.w;
MAX s.x, s.x, k.x;
MIN s.x, s.x, k.y;
MAD s.y, world.y, haze.x, haze.y;
MAX s.y, s.y, haze.z;
MIN s.y, s.y, k.y;
MUL result.fogcoord.x, s.x, s.y;
DP4 result.position.x, viewProj[0], world;
DP4 result.position.y, viewProj[1], world;
DP4 result.position.z, viewProj[2], world;
DP4 result.position.w, viewProj[3], world;
END
)";


// The terrain (DrawTerrain), lit per pixel in the combiners; in world space (no model matrix). First the height
// blends toward the next coarser level's (texture coordinate u) by the distance (v: 1 / the morph's length; the morph
// ends where the level does, render.h). Primary = the albedo
// (vertex colour x tint x the flash) x (1 - fog), its alpha the weight of the rock's x projection (how much the face
// looks along z: nz^2 / (nx^2 + nz^2)); secondary = the fog colour x the fog amount + the wet sheen (the sun's
// highlight on the vertex normal, at the waterline and with the material's wetness) x (1 - fog). Texture
// coordinates: 0 the rock on (x, y), 1 the island map, 2 the ground (rotated off the axes), 3 the rock on (z, y);
// the rock's v climbs with the height and dips a little across the island, so the beds tilt.
constexpr const char* TERRAIN_PROGRAM = R"(!!ARBvp1.0
PARAM viewProj[4] = { program.env[0..3] };
PARAM cameraPos = program.env[4];
PARAM sunDir = program.env[5];
PARAM sunColor = program.env[6];
PARAM horizonAway = program.env[7];
PARAM horizonDelta = program.env[8];
PARAM sunFlat = program.env[9];
PARAM glow = program.env[10];
PARAM glowColor = program.env[11];
PARAM haze = program.env[13];
PARAM pointLight = program.env[14];
PARAM pointColor = program.env[15];
PARAM tint = program.env[20];
PARAM material = program.env[22];
PARAM island = program.env[25];
PARAM ground = program.env[28];
PARAM wet = program.env[29];
PARAM glowDir = program.env[38];
PARAM k = { 0.0, 1.0, 0.5, 2.0 };
PARAM morph = { 3.0, 0.0, 0.0, 0.0 };
TEMP view, s, fog, sky, color, point, halfway, coords, position;
SUB view.xyz, cameraPos, vertex.position;
DP3 s.x, view, view;
RSQ s.y, s.x;
MUL view.xyz, view, s.y;
MUL s.z, s.x, s.y;
MAD s.w, s.z, vertex.texcoord[0].y, -morph.x;
MAX s.w, s.w, k.x;
MIN s.w, s.w, k.y;
MOV position, vertex.position;
SUB s.x, vertex.texcoord[0].x, position.y;
MAD position.y, s.x, s.w, position.y;
MAD fog.x, s.z, material.z, material.w;
MAX fog.x, fog.x, k.x;
MIN fog.x, fog.x, k.y;
MAD fog.y, position.y, haze.x, haze.y;
MAX fog.y, fog.y, haze.z;
MIN fog.y, fog.y, k.y;
MUL fog.x, fog.x, fog.y;
SUB fog.y, k.y, fog.x;
DP3 fog.z, view, sunFlat;
MAX fog.z, -fog.z, k.x;
MUL fog.z, fog.z, fog.z;
DP3 fog.w, view, glowDir;
MAD fog.w, -fog.w, glow.x, glow.y;
MAX fog.w, fog.w, k.x;
MIN fog.w, fog.w, k.y;
MUL fog.w, fog.w, fog.w;
MAD sky.xyz, horizonDelta, fog.z, horizonAway;
MAD sky.xyz, glowColor, fog.w, sky;
MUL color, vertex.color.zyxw, tint;
SUB point.xyz, pointLight, position;
DP3 s.w, point, point;
MAD s.w, -s.w, pointLight.w, k.y;
MAX s.w, s.w, k.x;
MUL s.w, s.w, s.w;
MAD point.xyz, pointColor, s.w, k.y;
MUL color.xyz, color, point;
MUL result.color.primary.xyz, color, fog.y;
MUL s.x, vertex.normal.x, vertex.normal.x;
MUL s.y, vertex.normal.z, vertex.normal.z;
ADD s.w, s.x, s.y;
ADD s.w, s.w, island.w;
RCP s.w, s.w;
MUL result.color.primary.w, s.y, s.w;
ADD halfway.xyz, view, sunDir;
DP3 halfway.w, halfway, halfway;
RSQ halfway.w, halfway.w;
MUL halfway.xyz, halfway, halfway.w;
DP3 point.x, vertex.normal, sunDir;
DP3 point.y, vertex.normal, halfway;
MOV point.w, wet.w;
LIT point, point;
MAD s.x, position.y, wet.x, wet.y;
MIN s.x, s.x, k.y;
MAX s.y, position.y, k.x;
MUL s.y, s.y, k.w;
MIN s.y, s.y, k.y;
MUL s.x, s.x, s.y;
MAX s.x, s.x, wet.z;
MUL s.x, s.x, point.z;
MUL s.x, s.x, fog.y;
MUL s.x, s.x, material.x;
MUL point.xyz, sunColor, s.x;
MAD result.color.secondary.xyz, sky, fog.x, point;
MOV result.color.secondary.w, k.x;
MUL coords, position.xyzx, island.zyzz;
MAD coords.y, position.x, ground.w, coords.y;
MOV result.texcoord[0].xy, coords.xyxx;
MOV result.texcoord[3].xy, coords.zyxx;
MOV result.texcoord[0].zw, k.xxxy;
MOV result.texcoord[3].zw, k.xxxy;
MAD result.texcoord[1].xy, position.xzxz, island.x, k.z;
MOV result.texcoord[1].zw, k.xxxy;
DP3 result.texcoord[2].x, position, ground;
MUL s.x, position.x, -ground.z;
MAD result.texcoord[2].y, position.z, ground.x, s.x;
MOV result.texcoord[2].zw, k.xxxy;
DP4 result.position.x, viewProj[0], position;
DP4 result.position.y, viewProj[1], position;
DP4 result.position.z, viewProj[2], position;
DP4 result.position.w, viewProj[3], position;
END
)";

// The terrain in the sea's reflection: the terrain program's outputs for the same combiners, less what the reflection
// never shows: no geomorph (it draws one level, half resolution) and no wet sheen (the waterline is where the
// reflection is clipped).
constexpr const char* REFLECTED_TERRAIN_PROGRAM = R"(!!ARBvp1.0
PARAM viewProj[4] = { program.env[0..3] };
PARAM cameraPos = program.env[4];
PARAM horizonAway = program.env[7];
PARAM horizonDelta = program.env[8];
PARAM sunFlat = program.env[9];
PARAM glow = program.env[10];
PARAM glowColor = program.env[11];
PARAM haze = program.env[13];
PARAM pointLight = program.env[14];
PARAM pointColor = program.env[15];
PARAM tint = program.env[20];
PARAM material = program.env[22];
PARAM island = program.env[25];
PARAM ground = program.env[28];
PARAM glowDir = program.env[38];
PARAM k = { 0.0, 1.0, 0.5, 2.0 };
TEMP view, s, fog, sky, color, point, coords;
SUB view.xyz, cameraPos, vertex.position;
DP3 s.x, view, view;
RSQ s.y, s.x;
MUL view.xyz, view, s.y;
MUL s.z, s.x, s.y;
MAD fog.x, s.z, material.z, material.w;
MAX fog.x, fog.x, k.x;
MIN fog.x, fog.x, k.y;
MAD fog.y, vertex.position.y, haze.x, haze.y;
MAX fog.y, fog.y, haze.z;
MIN fog.y, fog.y, k.y;
MUL fog.x, fog.x, fog.y;
SUB fog.y, k.y, fog.x;
DP3 fog.z, view, sunFlat;
MAX fog.z, -fog.z, k.x;
MUL fog.z, fog.z, fog.z;
DP3 fog.w, view, glowDir;
MAD fog.w, -fog.w, glow.x, glow.y;
MAX fog.w, fog.w, k.x;
MIN fog.w, fog.w, k.y;
MUL fog.w, fog.w, fog.w;
MAD sky.xyz, horizonDelta, fog.z, horizonAway;
MAD sky.xyz, glowColor, fog.w, sky;
MUL color, vertex.color.zyxw, tint;
SUB point.xyz, pointLight, vertex.position;
DP3 s.w, point, point;
MAD s.w, -s.w, pointLight.w, k.y;
MAX s.w, s.w, k.x;
MUL s.w, s.w, s.w;
MAD point.xyz, pointColor, s.w, k.y;
MUL color.xyz, color, point;
MUL result.color.primary.xyz, color, fog.y;
MUL s.x, vertex.normal.x, vertex.normal.x;
MUL s.y, vertex.normal.z, vertex.normal.z;
ADD s.w, s.x, s.y;
ADD s.w, s.w, island.w;
RCP s.w, s.w;
MUL result.color.primary.w, s.y, s.w;
MUL result.color.secondary.xyz, sky, fog.x;
MOV result.color.secondary.w, k.x;
MUL coords, vertex.position.xyzx, island.zyzz;
MAD coords.y, vertex.position.x, ground.w, coords.y;
MOV result.texcoord[0].xy, coords.xyxx;
MOV result.texcoord[3].xy, coords.zyxx;
MOV result.texcoord[0].zw, k.xxxy;
MOV result.texcoord[3].zw, k.xxxy;
MAD result.texcoord[1].xy, vertex.position.xzxz, island.x, k.z;
MOV result.texcoord[1].zw, k.xxxy;
DP3 result.texcoord[2].x, vertex.position, ground;
MUL s.x, vertex.position.x, -ground.z;
MAD result.texcoord[2].y, vertex.position.z, ground.x, s.x;
MOV result.texcoord[2].zw, k.xxxy;
DP4 result.position.x, viewProj[0], vertex.position;
DP4 result.position.y, viewProj[1], vertex.position;
DP4 result.position.z, viewProj[2], vertex.position;
DP4 result.position.w, viewProj[3], vertex.position;
END
)";


// Rain: each drop's position in its buffer is a fixed point in the unit cube (its normal's x a random share, its
// colour's alpha a brightness); the program moves it by the frame's phase, wraps it into a box around the camera
// (FRC), stretches it into a streak along the drops' velocity seen from the moving camera (texture v: 0 the head,
// 1 the tail), widens it across the line of sight (texture u: -0.5 .. 0.5) at least a pixel or so, and fades it
// toward the box's edge and within 3 m of the camera (a drop that close would streak across the whole screen).
// Drops whose share is over the amount are drawn with no alpha.
constexpr const char* RAIN_PROGRAM = R"(!!ARBvp1.0
PARAM viewProj[4] = { program.env[0..3] };
PARAM cameraPos = program.env[4];
PARAM phase = program.env[16];
PARAM box = program.env[17];
PARAM streak = program.env[18];
PARAM shape = program.env[19];
PARAM color = program.env[20];
PARAM k = { 0.0, 1.0, 0.5, 0.0001 };
PARAM near = { 0.33, 0.0, 0.0, 0.0 };
TEMP offset, side, s, world;
ADD offset.xyz, vertex.position, phase;
FRC offset.xyz, offset;
SUB offset.xyz, offset, k.z;
MUL offset.xyz, offset, box;
DP3 s.w, offset, offset;
MAX s.w, s.w, k.w;
RSQ s.z, s.w;
MUL s.w, s.w, s.z;
MAD offset.xyz, -streak, vertex.texcoord[0].y, offset;
XPD side.xyz, streak, offset;
DP3 s.x, side, side;
MAX s.x, s.x, k.w;
RSQ s.x, s.x;
MUL side.xyz, side, s.x;
MAD s.y, s.w, shape.y, shape.x;
MUL s.y, s.y, vertex.texcoord[0].x;
MAD world.xyz, side, s.y, offset;
ADD world.xyz, world, cameraPos;
MOV world.w, k.y;
MAD s.x, -s.w, shape.w, k.y;
MAX s.x, s.x, k.x;
MUL s.y, s.w, near.x;
MIN s.y, s.y, k.y;
MUL s.x, s.x, s.y;
SLT s.y, vertex.normal.x, shape.z;
MUL s.x, s.x, s.y;
MUL s.x, s.x, vertex.color.w;
MUL result.color.primary.w, color.w, s.x;
MOV result.color.primary.xyz, color;
MOV result.color.secondary, k.x;
ADD result.texcoord[0].x, vertex.texcoord[0].x, k.z;
MOV result.texcoord[0].y, vertex.texcoord[0].y;
MOV result.texcoord[0].zw, k.xxxy;
DP4 result.position.x, viewProj[0], world;
DP4 result.position.y, viewProj[1], world;
DP4 result.position.z, viewProj[2], world;
DP4 result.position.w, viewProj[3], world;
END
)";

// --- Types

enum class Program {
    NONE,
    LIT,
    UNLIT,
    SCREEN,
    SEA,
    BUMP,
    TERRAIN,
    RAIN,
    LENS,
    PROP,
    REFLECTED_TERRAIN,
    COUNT,
};

enum class Combiner {
    NONE,
    PLAIN,  // rgb = texture x primary x 2 + secondary, a = texture.a x primary.a
    DETAIL, // rgb = texture x primary x 2 x detail x 4 + secondary
    SEA,    // all eight stages and the texture shader (SetSeaStages)
    BUMP,   // all eight stages, per-stage constants, a cube map on stage 2 (SetBumpStages)
    TERRAIN, // all eight stages, per-stage constants, four textures (SetTerrainStages)
    TERRAIN_GROUND, // the same light where there is no rock: six stages, two textures (SetTerrainGroundStages)
};

// A texture slot. Made on any thread (its mip levels prepared there), uploaded on the GL thread.
struct GpuTexture {
    GLuint name = 0;
    bool ready = false;
    int width = 0;
    int height = 0;
    bool wrap = false;
    GLenum minFilter = GL_LINEAR;
    GLenum magFilter = GL_LINEAR;
    GLenum internalFormat = GL_RGBA8;          // A8R8G8B8, or S3TC that the GL compresses on upload
    size_t storedBytes = 0;                    // GPU memory it takes once uploaded
    std::vector<std::vector<uint32_t>> levels; // the mip chain until it is uploaded
};

// A mesh vertex in its buffer object: the game's Vertex and the tangent (the direction texture u grows in) with
// the handedness of the texture frame in w, for normal mapping.
struct MeshVertex {
    Vertex vertex;
    float tx;
    float ty;
    float tz;
    float tw;
};

// Part of a mesh with its own bounding sphere and index range, so big meshes are culled piece by piece. Its indices
// are a range of the mesh's, so a run of visible chunks is one draw.
struct MeshChunk {
    int first = 0;
    int count = 0;
    int part = 0;           // the mesh part it belongs to
    int transforms = 0;     // vertex program runs to draw it (CountVertexTransforms)
    bool alone = true;      // the only chunk of its part (culled with the draw, not on its own)
    uint16_t lowest = 0;
    uint16_t highest = 0;
    Vec3 center;
    float radius = 0.0f;
    // Its triangles all face within an angle of `facing` (the angle's cosine and sine), for FacesAway; no such cone
    // when the cosine is 0.
    Vec3 facing;
    float facingCosine = 0.0f;
    float facingSine = 1.0f;
    bool ground = false;    // terrain with no rock on it (CreateTerrainMesh)
};

// What FindChunks reads of every chunk, apart from the rest: a chunk's whole record for each took most of its time in
// cache misses.
struct ChunkBounds {
    Vec3 center;
    float radius;
    // For the horizon (IslandHides), in a mesh placed where it was made: how far its vertices are from the centre along
    // the ground, its lowest and its highest; the terrain's vertices also reach their next level's height.
    float across;
    float bottom;
    float top;
};

// A mesh slot. Prepared on any thread (chunks, triangle order, tangents), uploaded on the GL thread.
struct GpuMesh {
    GLuint buffer = 0;
    bool ready = false;
    std::vector<MeshChunk> chunks;     // each part's follow the part's before
    std::vector<ChunkBounds> bounds;   // one for each chunk
    std::vector<int> partFirst;        // each part's first chunk, and the end
    std::vector<uint16_t> indices;     // every chunk's, one after the other
    Vec3 center;
    float radius = 0.0f;
    bool tangents = false;             // vertices are MeshVertex (with tangents), else plain Vertex
    std::vector<uint8_t> vertices;     // until it is uploaded
    MeshId reflectionMesh = NO_MESH;   // drawn instead in the sea's reflection
};

enum class CommandKind {
    MESH,   // a mesh's visible chunks
    SEA,    // the sea mesh with its own program, combiners and the reflection
    TERRAIN, // a terrain mesh's visible chunks with its own program and combiners
    QUADS,  // dynamic quads (billboards, streaks, the sun)
    DYNAMIC, // a dynamic mesh: vertices in the dynamic buffer, indices in dynamicIndices
    SKY,    // the sky dome from the dynamic buffer
    RAIN,   // the rain's drop buffer with its own program
};

// The stage the draws recorded now belong to (SetStage).
Stage currentStage = Stage::OTHER;

// One recorded draw. depthNear and depthFar are the view depths its geometry spans, to find the ranges it is
// drawn in.
struct Command {
    CommandKind kind = CommandKind::MESH;
    Stage stage = currentStage;
    MeshId mesh = NO_MESH;
    uint32_t parts = ALL_PARTS;           // the mesh's parts drawn
    uint32_t reflectionParts = ALL_PARTS; // and in the sea's reflection
    int first = 0;
    int count = 0;
    bool depthTest = true;
    float depthNear = 0.0f;
    float depthFar = 0.0f;
    float scale = 1.0f;     // the model matrix's largest axis scale
    bool background = false; // the sky dome, the stars, the sun and the moon (drawn behind everything: PlayScene)
    Mat4 model;
    Material material;
    SeaMaterial sea;        // CommandKind::SEA
    TerrainMaterial terrain; // CommandKind::TERRAIN
    Rain rain;              // CommandKind::RAIN
};

// A depth range of the 3D scene.
struct DepthRange {
    float nearZ;
    float farZ;
};

// One batch of the overlay: quads in the dynamic buffer with one texture and blend.
struct OverlayBatch {
    Stage stage = currentStage;
    TextureId texture = NO_TEXTURE;
    Blend blend = Blend::ALPHA;
    bool lens = false;        // raindrops: the lens program, the frame's image as the second texture
    int first = 0;
    int count = 0;
};

// GL state as last set; draws set only what changes.
struct StateCache {
    Program program = Program::NONE;
    Combiner combiner = Combiner::NONE;
    int blend = -1;           // Blend * 2 + depth test, -1 unknown
    int cull = -1;
    GLuint texture0 = 0xFFFFFFFFu;
    GLuint texture1 = 0xFFFFFFFFu;
    GLuint arrayBuffer = 0xFFFFFFFFu;
};

// --- State

// The window, its GL context and the mode.
SDL_Window* window = nullptr;
SDL_GLContext context = nullptr;
platform::VideoMode videoMode = platform::VideoMode::P480;
int pixelWidth = 640;
int pixelHeight = 480;
int overlayWidth = 640;
float aspect = 4.0f / 3.0f;

// Programs and resources; each program's length in instructions (for the vertex counters' estimate).
GLuint programs[static_cast<int>(Program::COUNT)] = {};
int programLengths[static_cast<int>(Program::COUNT)] = {};
std::vector<GpuTexture> textures; // MAX_TEXTURES slots, of which textureCount are taken
std::vector<GpuMesh> meshes;       // MAX_MESHES slots, of which meshCount are taken
int textureCount = 0;
int meshCount = 0;
// Resources made but not uploaded yet, in the order they were made; the mutex guards them and the counts.
std::mutex uploadMutex;
std::vector<TextureId> pendingTextures;
std::vector<MeshId> pendingMeshes;
size_t pendingBytes = 0; // the CPU copies waiting for the GL thread
// What the uploads have given the GPU heap (for the memory log): vertex buffers and textures (as stored).
size_t vertexBytes = 0;
size_t textureBytes = 0;
std::thread::id glThread;
TextureId whiteTexture = NO_TEXTURE;
TextureId fontTexture = NO_TEXTURE;
TextureId sunTexture = NO_TEXTURE;
TextureId moonTexture = NO_TEXTURE;
TextureId starTexture = NO_TEXTURE;
TextureId glintTexture = NO_TEXTURE;
GLuint dynamicBuffer = 0;
// The stars (a mesh of quads on a sphere around the origin, drawn around the camera) and the rain's drops (a
// buffer of their own and the quads' indices).
MeshId starMesh = NO_MESH;
GLuint rainBuffer = 0;
std::vector<uint16_t> rainIndices;

// The sea's reflection target (none while reflections are off), the built-in wave normal map, and the texture the
// sea reflects without a reflection render: a hazy sky colour.
GLuint reflectionFramebuffer = 0;
GLuint reflectionTexture = 0;
GLuint reflectionDepth = 0;
TextureId waveTexture = NO_TEXTURE;
TextureId plainSkyTexture = NO_TEXTURE;
GLuint skyCube = 0;
// What the cube map was made for (the sky's directions and colours), the frame's, and the face and row being made
// again (face 6: nothing to do).
float skyCubeKey[24] = {};
int skyCubeFace = 6;
int skyCubeRow = 0;
std::vector<uint32_t> skyCubeTexels;
platform::Quality reflectionQuality = platform::Quality::HIGH;
Mat4 reflectionTextureMatrix; // world -> reflection texture, projective

// Sky dome: unit directions, their elevations (radians) and the triangle list.
Vec3 skyDirections[SKY_VERTICES];
float skyElevations[SKY_VERTICES];
std::vector<uint16_t> skyIndices;

// The frame: its camera and environment, the recorded draws and the dynamic vertices.
Camera camera;
Environment environment;
Mat4 view;
Mat4 viewProjClip; // world -> clip space over the whole depth range, for culling and Project
Vec4 frustumPlanes[6];
Vec3 cameraRight;
Vec3 cameraUp;
Vec3 cameraForward;
Vec3 sunFlat;  // sun direction on the ground plane, unit length
Vec3 glowDirection; // the sky glow's direction, and on the ground plane
Vec3 glowFlat;
// The environment as the game gave it (before the lightning), for the sky's reflection map.
Environment skyEnvironment;
// The frame's flash of light (an explosion), none when its colour is black.
Vec3 flashPosition;
float flashRadius = 1.0f;
Vec3 flashColor;
std::vector<Command> commands;
// The order the commands are played in (SortOpaqueRuns): they are big, so their numbers are sorted.
std::vector<uint16_t> playOrder;
std::vector<OverlayBatch> overlay;
std::vector<Vertex> dynamicVertices;
std::vector<uint16_t> dynamicIndices; // DrawDynamicMesh's, already offset to the vertices' place in the buffer
bool frameOpen = false;

StateCache state;
// The terrain set-up (its textures and combiner constants) is in place for this material, until the combiners
// change or the frame ends.
bool terrainSetUp = false;
TerrainMaterial terrainSetUpFor;
FrameStats frameStats;
FrameStats lastStats;
// The stage being played (PlayingStage); GPU profiling (SetGpuProfile) and its occlusion query.
Stage playingStage = Stage::OTHER;
bool gpuProfile = false;
GLuint profileQuery = 0;
// The sea's reflection is being drawn: parts are culled against the view mirrored in the sea (PartVisible).
bool mirrored = false;
// What the island hides from the camera this frame; not used in the reflection, nor when it is switched off
// (SetOcclusion). It is ready once SetTerrainOccluder, on the loading thread, has filled it.
Horizon horizon;
std::atomic<bool> horizonReady = false;
bool occlusion = true;
int trial = 0;
bool bloomMade = false; // CreateBloom succeeded
bool bloom = false;     // and the settings want it

// XODK's frame statistics, in a trace build (make trace): frame, CPU and GPU time (by pass: GL_TIMESTAMP queries, read
// frames later, so nothing waits), draws, push buffer waits and free memory, logged every STATISTICS_REPORT_SECONDS.
// Null in a release build, or if it could not be made.
xodk::graphics::gl::FrameStatistics* frameStatistics = nullptr;

// The start's transition from the previous title's last frame (null when there was none, or once it has played) and
// how far it has gone (0 to 1), stepped by the time between frames.
xodk::graphics::gl::Transition* startTransition = nullptr;
float startTransitionProgress = 0.0f;
uint64_t startTransitionLast = 0;

// A pass of the frame statistics (a string literal) starts, or the open one ends; nothing without the statistics.
void BeginPass(const char* name)
{
    if (frameStatistics != nullptr)
        xodk::graphics::gl::BeginPass(frameStatistics, name);
}

void EndPass()
{
    if (frameStatistics != nullptr)
        xodk::graphics::gl::EndPass(frameStatistics);
}

// Slow-frame log and load times.
uint64_t lastFrameEnd = 0;
int slowFrameLogs = 0;
int framesSinceUpload = 0;
float loadTextureMs = 0.0f;
float loadMeshMs = 0.0f;
int loggedResources = 0;

// Billboard sorting and the glints' buffer.
std::vector<int> billboardOrder;
std::vector<float> billboardDepth;
std::vector<Billboard> glints;

// --- Helpers

void Log(const char* text)
{
    platform::Log(text);
}

float MillisecondsSince(uint64_t start)
{
    return static_cast<float>(SDL_GetTicksNS() - start) / 1e6f;
}

// Adds the lifetime of the object to a millisecond counter.
class LoadTimer {
public:
    explicit LoadTimer(float& counter) : total(counter), start(SDL_GetTicksNS()) {}

    ~LoadTimer()
    {
        total += MillisecondsSince(start);
    }

private:
    float& total;
    uint64_t start;
};

void UnpackColor(uint32_t argb, float* out)
{
    constexpr float SCALE = 1.0f / 255.0f;
    out[0] = ((argb >> 16) & 0xFF) * SCALE;
    out[1] = ((argb >> 8) & 0xFF) * SCALE;
    out[2] = (argb & 0xFF) * SCALE;
    out[3] = (argb >> 24) * SCALE;
}

void SetVertex(Vertex& v, const Vec3& p, float u, float tv, uint32_t color)
{
    v.px = p.x;
    v.py = p.y;
    v.pz = p.z;
    v.nx = 0.0f;
    v.ny = 1.0f;
    v.nz = 0.0f;
    v.u = u;
    v.v = tv;
    v.color = color;
}

// Reserves count vertices in this frame's dynamic buffer; nullptr when the frame's budget is used up.
Vertex* AllocDynamic(int count, int& first)
{
    if (static_cast<int>(dynamicVertices.size()) + count > MAX_DYNAMIC_VERTICES)
        return nullptr;
    first = static_cast<int>(dynamicVertices.size());
    dynamicVertices.resize(dynamicVertices.size() + count);
    return dynamicVertices.data() + first;
}

// The view depth of a world point (metres in front of the camera).
float ViewDepth(const Vec3& world)
{
    return Dot(world - camera.position, cameraForward);
}

// --- Programs

GLuint LoadProgram(const char* name, const char* text)
{
    GLuint program = 0;
    glGenProgramsARB(1, &program);
    glBindProgramARB(GL_VERTEX_PROGRAM_ARB, program);
    glProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, static_cast<GLsizei>(strlen(text)), text);
    GLint errorAt = -1;
    glGetIntegerv(GL_PROGRAM_ERROR_POSITION_ARB, &errorAt);
    if (errorAt >= 0) {
        char line[256];
        snprintf(line, sizeof(line), "render: the %s program did not assemble at %d: %s", name, errorAt,
                 reinterpret_cast<const char*>(glGetString(GL_PROGRAM_ERROR_STRING_ARB)));
        Log(line);
        return 0;
    }
    return program;
}

// A program's instructions: its statements, less the declarations.
int ProgramLength(const char* text)
{
    int length = 0;
    const char* line = text;
    while (*line != '\0') {
        const char* end = strchr(line, '\n');
        if (end == nullptr)
            end = line + strlen(line);
        bool statement = memchr(line, ';', static_cast<size_t>(end - line)) != nullptr;
        bool declaration = strncmp(line, "PARAM", 5) == 0 || strncmp(line, "TEMP", 4) == 0 ||
                           strncmp(line, "ATTRIB", 6) == 0 || strncmp(line, "OUTPUT", 6) == 0 ||
                           strncmp(line, "OPTION", 6) == 0 || strncmp(line, "ADDRESS", 7) == 0;
        if (statement && !declaration)
            length++;
        line = *end == '\0' ? end : end + 1;
    }
    return length;
}

// Counts a GL draw in the frame's counters: its triangles, indices, the vertices the program runs for and the vertex
// units' time for them with the program in use.
void CountDraw(int triangles, int indices, int vertices)
{
    frameStats.glDraws++;
    frameStats.triangles += triangles;
    frameStats.indices += indices;
    frameStats.vertices += vertices;
    frameStats.vertexMs += vertices * programLengths[static_cast<int>(state.program)] / VERTEX_INSTRUCTIONS_PER_MS;
}

void SetProgram(Program program)
{
    if (state.program == program)
        return;
    state.program = program;
    frameStats.stateChanges++;
    glBindProgramARB(GL_VERTEX_PROGRAM_ARB, programs[static_cast<int>(program)]);
}

// --- Register combiners

// One combiner input: stage (GL_COMBINER0_NV + n), portion (GL_RGB or GL_ALPHA), variable, register, mapping and
// component usage.
void In(GLenum stage, GLenum portion, GLenum variable, GLenum input, GLenum mapping, GLenum usage)
{
    glCombinerInputNV(stage, portion, variable, input, mapping, usage);
}

// A stage's outputs: AB (or A.B), CD (or C.D) and their sum (or mux), with a scale.
void Out(GLenum stage, GLenum portion, GLenum ab, GLenum cd, GLenum sum, GLenum scale, bool abDot = false,
         bool cdDot = false)
{
    glCombinerOutputNV(stage, portion, ab, cd, sum, scale, GL_NONE, abDot ? GL_TRUE : GL_FALSE,
                       cdDot ? GL_TRUE : GL_FALSE, GL_FALSE);
}

// Stage 0 of the plain and detail setups: spare0 = texture 0 x primary (rgb doubled), alpha = their alphas.
void SetFirstStage()
{
    In(GL_COMBINER0_NV, GL_RGB, GL_VARIABLE_A_NV, GL_TEXTURE0_ARB, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER0_NV, GL_RGB, GL_VARIABLE_B_NV, GL_PRIMARY_COLOR_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    Out(GL_COMBINER0_NV, GL_RGB, GL_SPARE0_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_SCALE_BY_TWO_NV);
    In(GL_COMBINER0_NV, GL_ALPHA, GL_VARIABLE_A_NV, GL_TEXTURE0_ARB, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER0_NV, GL_ALPHA, GL_VARIABLE_B_NV, GL_PRIMARY_COLOR_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    Out(GL_COMBINER0_NV, GL_ALPHA, GL_SPARE0_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);
}

// The final combiner of the plain and detail setups: rgb = spare0 + secondary colour, alpha = spare0's.
void SetFinalCombiner()
{
    glFinalCombinerInputNV(GL_VARIABLE_A_NV, GL_ZERO, GL_UNSIGNED_INVERT_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_B_NV, GL_SPARE0_PLUS_SECONDARY_COLOR_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_C_NV, GL_ZERO, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_D_NV, GL_ZERO, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_E_NV, GL_ZERO, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_F_NV, GL_ZERO, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_G_NV, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
}

// Stage 1 of the detail setup: spare0 = spare0 x texture 1 x 4 (the detail texture, neutral at mid grey).
void SetDetailStage()
{
    In(GL_COMBINER1_NV, GL_RGB, GL_VARIABLE_A_NV, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER1_NV, GL_RGB, GL_VARIABLE_B_NV, GL_TEXTURE1_ARB, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    Out(GL_COMBINER1_NV, GL_RGB, GL_SPARE0_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_SCALE_BY_FOUR_NV);
    In(GL_COMBINER1_NV, GL_ALPHA, GL_VARIABLE_A_NV, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER1_NV, GL_ALPHA, GL_VARIABLE_B_NV, GL_ZERO, GL_UNSIGNED_INVERT_NV, GL_ALPHA);
    Out(GL_COMBINER1_NV, GL_ALPHA, GL_SPARE0_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);
}

// The sea's eight stages (texture 0 and 1: two wave normal maps; 2: the reflection; 3: passed through from texture
// coordinate set 3: the sun's half vector and the reflection's weight; primary: the water's weighted colour and its
// opacity; secondary: the fog's colour x amount):
//   0: spare0 = (wave normal A + wave normal B) / 2 (signed); spare0.a = water opacity
//   1: spare1 = spare0 . half vector; spare1.a = the reflection's weight
//   2-6: spare1 = spare1 squared, five times: (N.H)^32, the sun's glitter
//   7: spare0 = reflection x its weight + water; spare0.a = weight + opacity x (1 - weight)
//   final: spare0 + fog + glitter x the sun's colour (constant 0)
void SetSeaStages()
{
    const GLenum ZERO = GL_ZERO;
    In(GL_COMBINER0_NV, GL_RGB, GL_VARIABLE_A_NV, GL_TEXTURE0_ARB, GL_EXPAND_NORMAL_NV, GL_RGB);
    In(GL_COMBINER0_NV, GL_RGB, GL_VARIABLE_B_NV, ZERO, GL_UNSIGNED_INVERT_NV, GL_RGB);
    In(GL_COMBINER0_NV, GL_RGB, GL_VARIABLE_C_NV, GL_TEXTURE1_ARB, GL_EXPAND_NORMAL_NV, GL_RGB);
    In(GL_COMBINER0_NV, GL_RGB, GL_VARIABLE_D_NV, ZERO, GL_UNSIGNED_INVERT_NV, GL_RGB);
    Out(GL_COMBINER0_NV, GL_RGB, GL_DISCARD_NV, GL_DISCARD_NV, GL_SPARE0_NV, GL_SCALE_BY_ONE_HALF_NV);
    In(GL_COMBINER0_NV, GL_ALPHA, GL_VARIABLE_A_NV, GL_PRIMARY_COLOR_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER0_NV, GL_ALPHA, GL_VARIABLE_B_NV, ZERO, GL_UNSIGNED_INVERT_NV, GL_ALPHA);
    Out(GL_COMBINER0_NV, GL_ALPHA, GL_SPARE0_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);

    In(GL_COMBINER1_NV, GL_RGB, GL_VARIABLE_A_NV, GL_SPARE0_NV, GL_SIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER1_NV, GL_RGB, GL_VARIABLE_B_NV, GL_TEXTURE3_ARB, GL_EXPAND_NORMAL_NV, GL_RGB);
    Out(GL_COMBINER1_NV, GL_RGB, GL_SPARE1_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE, true);
    In(GL_COMBINER1_NV, GL_ALPHA, GL_VARIABLE_A_NV, GL_TEXTURE3_ARB, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER1_NV, GL_ALPHA, GL_VARIABLE_B_NV, ZERO, GL_UNSIGNED_INVERT_NV, GL_ALPHA);
    Out(GL_COMBINER1_NV, GL_ALPHA, GL_SPARE1_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);

    for (int i = 2; i <= 6; i++) {
        GLenum stage = GL_COMBINER0_NV + i;
        In(stage, GL_RGB, GL_VARIABLE_A_NV, GL_SPARE1_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
        In(stage, GL_RGB, GL_VARIABLE_B_NV, GL_SPARE1_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
        Out(stage, GL_RGB, GL_SPARE1_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);
        Out(stage, GL_ALPHA, GL_DISCARD_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);
    }

    In(GL_COMBINER7_NV, GL_RGB, GL_VARIABLE_A_NV, GL_TEXTURE2_ARB, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER7_NV, GL_RGB, GL_VARIABLE_B_NV, GL_SPARE1_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER7_NV, GL_RGB, GL_VARIABLE_C_NV, GL_PRIMARY_COLOR_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER7_NV, GL_RGB, GL_VARIABLE_D_NV, ZERO, GL_UNSIGNED_INVERT_NV, GL_RGB);
    Out(GL_COMBINER7_NV, GL_RGB, GL_DISCARD_NV, GL_DISCARD_NV, GL_SPARE0_NV, GL_NONE);
    In(GL_COMBINER7_NV, GL_ALPHA, GL_VARIABLE_A_NV, GL_SPARE1_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER7_NV, GL_ALPHA, GL_VARIABLE_B_NV, ZERO, GL_UNSIGNED_INVERT_NV, GL_ALPHA);
    In(GL_COMBINER7_NV, GL_ALPHA, GL_VARIABLE_C_NV, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER7_NV, GL_ALPHA, GL_VARIABLE_D_NV, GL_SPARE1_NV, GL_UNSIGNED_INVERT_NV, GL_ALPHA);
    Out(GL_COMBINER7_NV, GL_ALPHA, GL_DISCARD_NV, GL_DISCARD_NV, GL_SPARE0_NV, GL_NONE);

    glFinalCombinerInputNV(GL_VARIABLE_A_NV, ZERO, GL_UNSIGNED_INVERT_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_B_NV, GL_SPARE0_PLUS_SECONDARY_COLOR_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_C_NV, ZERO, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_E_NV, GL_SPARE1_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_F_NV, GL_CONSTANT_COLOR0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_D_NV, GL_E_TIMES_F_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_G_NV, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
}

// The per-pixel lit setup (texture 0: albedo; 1: normal map + gloss; 2: the sky's cube map; 3: the damage map;
// primary: the sun's direction in the tangent frame and the Fresnel term; secondary: the half vector; per-stage
// constants: ambient, the sun's colour, the damage amount; the global constant 0: emissive):
//   0: spare0 = N.L, spare1 = N.H; spare0.a = gloss
//   1: spare0 = N.L x sun + ambient; spare1.a = (N.H)^2 (read from spare1's blue)
//   2: spare0 = spare0 x albedo; spare1.a ^4
//   3: spare1 = (damage - mask) x 4 (the burnt area, sharp-edged); spare1.a ^8
//   4: spare0 = damage colour x burnt + spare0 x (1 - burnt); spare1.a ^16
//   5: spare1.a = specular x gloss
//   6: spare0 += specular x the sun's colour; spare0.a = gloss x Fresnel x reflectivity
//   7: spare0 += sky reflection x spare0.a
//   final: fog (GL's fog colour and factor) + emissive
void SetBumpStages()
{
    const GLenum ZERO = GL_ZERO;
    glEnable(GL_PER_STAGE_CONSTANTS_NV);
    In(GL_COMBINER0_NV, GL_RGB, GL_VARIABLE_A_NV, GL_TEXTURE1_ARB, GL_EXPAND_NORMAL_NV, GL_RGB);
    In(GL_COMBINER0_NV, GL_RGB, GL_VARIABLE_B_NV, GL_PRIMARY_COLOR_NV, GL_EXPAND_NORMAL_NV, GL_RGB);
    In(GL_COMBINER0_NV, GL_RGB, GL_VARIABLE_C_NV, GL_TEXTURE1_ARB, GL_EXPAND_NORMAL_NV, GL_RGB);
    In(GL_COMBINER0_NV, GL_RGB, GL_VARIABLE_D_NV, GL_SECONDARY_COLOR_NV, GL_EXPAND_NORMAL_NV, GL_RGB);
    Out(GL_COMBINER0_NV, GL_RGB, GL_SPARE0_NV, GL_SPARE1_NV, GL_DISCARD_NV, GL_NONE, true, true);
    In(GL_COMBINER0_NV, GL_ALPHA, GL_VARIABLE_A_NV, GL_TEXTURE1_ARB, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER0_NV, GL_ALPHA, GL_VARIABLE_B_NV, ZERO, GL_UNSIGNED_INVERT_NV, GL_ALPHA);
    Out(GL_COMBINER0_NV, GL_ALPHA, GL_SPARE0_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);

    In(GL_COMBINER1_NV, GL_RGB, GL_VARIABLE_A_NV, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER1_NV, GL_RGB, GL_VARIABLE_B_NV, GL_CONSTANT_COLOR1_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER1_NV, GL_RGB, GL_VARIABLE_C_NV, GL_CONSTANT_COLOR0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER1_NV, GL_RGB, GL_VARIABLE_D_NV, ZERO, GL_UNSIGNED_INVERT_NV, GL_RGB);
    Out(GL_COMBINER1_NV, GL_RGB, GL_DISCARD_NV, GL_DISCARD_NV, GL_SPARE0_NV, GL_NONE);
    In(GL_COMBINER1_NV, GL_ALPHA, GL_VARIABLE_A_NV, GL_SPARE1_NV, GL_UNSIGNED_IDENTITY_NV, GL_BLUE);
    In(GL_COMBINER1_NV, GL_ALPHA, GL_VARIABLE_B_NV, GL_SPARE1_NV, GL_UNSIGNED_IDENTITY_NV, GL_BLUE);
    Out(GL_COMBINER1_NV, GL_ALPHA, GL_SPARE1_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);

    In(GL_COMBINER2_NV, GL_RGB, GL_VARIABLE_A_NV, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER2_NV, GL_RGB, GL_VARIABLE_B_NV, GL_TEXTURE0_ARB, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    Out(GL_COMBINER2_NV, GL_RGB, GL_SPARE0_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);

    In(GL_COMBINER3_NV, GL_RGB, GL_VARIABLE_A_NV, GL_CONSTANT_COLOR0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER3_NV, GL_RGB, GL_VARIABLE_B_NV, ZERO, GL_UNSIGNED_INVERT_NV, GL_RGB);
    In(GL_COMBINER3_NV, GL_RGB, GL_VARIABLE_C_NV, GL_TEXTURE3_ARB, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER3_NV, GL_RGB, GL_VARIABLE_D_NV, ZERO, GL_EXPAND_NORMAL_NV, GL_RGB);
    Out(GL_COMBINER3_NV, GL_RGB, GL_DISCARD_NV, GL_DISCARD_NV, GL_SPARE1_NV, GL_SCALE_BY_FOUR_NV);

    In(GL_COMBINER4_NV, GL_RGB, GL_VARIABLE_A_NV, GL_TEXTURE3_ARB, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER4_NV, GL_RGB, GL_VARIABLE_B_NV, GL_SPARE1_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER4_NV, GL_RGB, GL_VARIABLE_C_NV, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER4_NV, GL_RGB, GL_VARIABLE_D_NV, GL_SPARE1_NV, GL_UNSIGNED_INVERT_NV, GL_RGB);
    Out(GL_COMBINER4_NV, GL_RGB, GL_DISCARD_NV, GL_DISCARD_NV, GL_SPARE0_NV, GL_NONE);

    // The specular power in the alpha portions of stages 2-4.
    for (int i = 2; i <= 4; i++) {
        GLenum stage = GL_COMBINER0_NV + i;
        In(stage, GL_ALPHA, GL_VARIABLE_A_NV, GL_SPARE1_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
        In(stage, GL_ALPHA, GL_VARIABLE_B_NV, GL_SPARE1_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
        Out(stage, GL_ALPHA, GL_SPARE1_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);
    }

    Out(GL_COMBINER5_NV, GL_RGB, GL_DISCARD_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);
    In(GL_COMBINER5_NV, GL_ALPHA, GL_VARIABLE_A_NV, GL_SPARE1_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER5_NV, GL_ALPHA, GL_VARIABLE_B_NV, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    Out(GL_COMBINER5_NV, GL_ALPHA, GL_SPARE1_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);

    In(GL_COMBINER6_NV, GL_RGB, GL_VARIABLE_A_NV, GL_SPARE1_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER6_NV, GL_RGB, GL_VARIABLE_B_NV, GL_CONSTANT_COLOR1_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER6_NV, GL_RGB, GL_VARIABLE_C_NV, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER6_NV, GL_RGB, GL_VARIABLE_D_NV, ZERO, GL_UNSIGNED_INVERT_NV, GL_RGB);
    Out(GL_COMBINER6_NV, GL_RGB, GL_DISCARD_NV, GL_DISCARD_NV, GL_SPARE0_NV, GL_NONE);
    In(GL_COMBINER6_NV, GL_ALPHA, GL_VARIABLE_A_NV, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER6_NV, GL_ALPHA, GL_VARIABLE_B_NV, GL_PRIMARY_COLOR_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER6_NV, GL_ALPHA, GL_VARIABLE_C_NV, ZERO, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER6_NV, GL_ALPHA, GL_VARIABLE_D_NV, ZERO, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    Out(GL_COMBINER6_NV, GL_ALPHA, GL_SPARE0_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);

    In(GL_COMBINER7_NV, GL_RGB, GL_VARIABLE_A_NV, GL_TEXTURE2_ARB, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER7_NV, GL_RGB, GL_VARIABLE_B_NV, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER7_NV, GL_RGB, GL_VARIABLE_C_NV, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER7_NV, GL_RGB, GL_VARIABLE_D_NV, ZERO, GL_UNSIGNED_INVERT_NV, GL_RGB);
    Out(GL_COMBINER7_NV, GL_RGB, GL_DISCARD_NV, GL_DISCARD_NV, GL_SPARE0_NV, GL_NONE);
    Out(GL_COMBINER7_NV, GL_ALPHA, GL_DISCARD_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);

    glFinalCombinerInputNV(GL_VARIABLE_A_NV, GL_FOG, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    glFinalCombinerInputNV(GL_VARIABLE_B_NV, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_C_NV, GL_FOG, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_D_NV, GL_CONSTANT_COLOR0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_E_NV, ZERO, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_F_NV, ZERO, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_G_NV, ZERO, GL_UNSIGNED_INVERT_NV, GL_ALPHA);
}

// The terrain's per-pixel light (texture 0: the rock on (x, y); 1: the island map; 2: the ground; 3: the rock on
// (z, y); primary: the albedo x (1 - fog) / 2 and the x projection's weight w; secondary: fog + sheen; per-stage
// constants: the sun's direction in the island map's frame and in each detail's, the relief, the sun and the ambient,
// halved). Signed values stay in the registers between stages; r is the island map's rock alpha.
//   0: spare0 = N.L (the island map's normal, shortened by the sky's occlusion), spare1 = the ground's bump . L;
//      spare0.a = rock luminance (the two projections by w)
//   1: texture0 = the rock's bump . L on (x, y), texture3 = on (z, y); spare0.a = luminance (ground or rock by r)
//   2: texture2 = N.N (the ambient's occlusion, squared); spare1.a = the rock's bump (the two projections by w)
//   3: spare1 = ground bump x (1 - r) + rock bump x r, doubled
//   4: spare0 = N.L + bump x relief
//   5: spare0 = max(spare0, 0) x sun + occlusion x ambient
//   6: spare0 = spare0 x luminance x 2
//   7: spare0 = spare0 x primary x 4
//   final: spare0 + secondary (the plain setup's)
void SetTerrainStages()
{
    const GLenum ZERO = GL_ZERO;
    const GLenum A = GL_VARIABLE_A_NV;
    const GLenum B = GL_VARIABLE_B_NV;
    const GLenum C = GL_VARIABLE_C_NV;
    const GLenum D = GL_VARIABLE_D_NV;
    glEnable(GL_PER_STAGE_CONSTANTS_NV);
    In(GL_COMBINER0_NV, GL_RGB, A, GL_TEXTURE1_ARB, GL_EXPAND_NORMAL_NV, GL_RGB);
    In(GL_COMBINER0_NV, GL_RGB, B, GL_CONSTANT_COLOR0_NV, GL_EXPAND_NORMAL_NV, GL_RGB);
    In(GL_COMBINER0_NV, GL_RGB, C, GL_TEXTURE2_ARB, GL_EXPAND_NORMAL_NV, GL_RGB);
    In(GL_COMBINER0_NV, GL_RGB, D, GL_CONSTANT_COLOR1_NV, GL_EXPAND_NORMAL_NV, GL_RGB);
    Out(GL_COMBINER0_NV, GL_RGB, GL_SPARE0_NV, GL_SPARE1_NV, GL_DISCARD_NV, GL_NONE, true, true);
    In(GL_COMBINER0_NV, GL_ALPHA, A, GL_TEXTURE0_ARB, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER0_NV, GL_ALPHA, B, GL_PRIMARY_COLOR_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER0_NV, GL_ALPHA, C, GL_TEXTURE3_ARB, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER0_NV, GL_ALPHA, D, GL_PRIMARY_COLOR_NV, GL_UNSIGNED_INVERT_NV, GL_ALPHA);
    Out(GL_COMBINER0_NV, GL_ALPHA, GL_DISCARD_NV, GL_DISCARD_NV, GL_SPARE0_NV, GL_NONE);

    In(GL_COMBINER1_NV, GL_RGB, A, GL_TEXTURE0_ARB, GL_EXPAND_NORMAL_NV, GL_RGB);
    In(GL_COMBINER1_NV, GL_RGB, B, GL_CONSTANT_COLOR0_NV, GL_EXPAND_NORMAL_NV, GL_RGB);
    In(GL_COMBINER1_NV, GL_RGB, C, GL_TEXTURE3_ARB, GL_EXPAND_NORMAL_NV, GL_RGB);
    In(GL_COMBINER1_NV, GL_RGB, D, GL_CONSTANT_COLOR1_NV, GL_EXPAND_NORMAL_NV, GL_RGB);
    Out(GL_COMBINER1_NV, GL_RGB, GL_TEXTURE0_ARB, GL_TEXTURE3_ARB, GL_DISCARD_NV, GL_NONE, true, true);
    In(GL_COMBINER1_NV, GL_ALPHA, A, GL_TEXTURE2_ARB, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER1_NV, GL_ALPHA, B, GL_TEXTURE1_ARB, GL_UNSIGNED_INVERT_NV, GL_ALPHA);
    In(GL_COMBINER1_NV, GL_ALPHA, C, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER1_NV, GL_ALPHA, D, GL_TEXTURE1_ARB, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    Out(GL_COMBINER1_NV, GL_ALPHA, GL_DISCARD_NV, GL_DISCARD_NV, GL_SPARE0_NV, GL_NONE);

    In(GL_COMBINER2_NV, GL_RGB, A, GL_TEXTURE1_ARB, GL_EXPAND_NORMAL_NV, GL_RGB);
    In(GL_COMBINER2_NV, GL_RGB, B, GL_TEXTURE1_ARB, GL_EXPAND_NORMAL_NV, GL_RGB);
    Out(GL_COMBINER2_NV, GL_RGB, GL_TEXTURE2_ARB, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE, true);
    In(GL_COMBINER2_NV, GL_ALPHA, A, GL_TEXTURE0_ARB, GL_SIGNED_IDENTITY_NV, GL_BLUE);
    In(GL_COMBINER2_NV, GL_ALPHA, B, GL_PRIMARY_COLOR_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER2_NV, GL_ALPHA, C, GL_TEXTURE3_ARB, GL_SIGNED_IDENTITY_NV, GL_BLUE);
    In(GL_COMBINER2_NV, GL_ALPHA, D, GL_PRIMARY_COLOR_NV, GL_UNSIGNED_INVERT_NV, GL_ALPHA);
    Out(GL_COMBINER2_NV, GL_ALPHA, GL_DISCARD_NV, GL_DISCARD_NV, GL_SPARE1_NV, GL_NONE);

    In(GL_COMBINER3_NV, GL_RGB, A, GL_SPARE1_NV, GL_SIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER3_NV, GL_RGB, B, GL_TEXTURE1_ARB, GL_UNSIGNED_INVERT_NV, GL_ALPHA);
    In(GL_COMBINER3_NV, GL_RGB, C, GL_SPARE1_NV, GL_SIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER3_NV, GL_RGB, D, GL_TEXTURE1_ARB, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    Out(GL_COMBINER3_NV, GL_RGB, GL_DISCARD_NV, GL_DISCARD_NV, GL_SPARE1_NV, GL_SCALE_BY_TWO_NV);
    Out(GL_COMBINER3_NV, GL_ALPHA, GL_DISCARD_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);

    In(GL_COMBINER4_NV, GL_RGB, A, GL_SPARE0_NV, GL_SIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER4_NV, GL_RGB, B, ZERO, GL_UNSIGNED_INVERT_NV, GL_RGB);
    In(GL_COMBINER4_NV, GL_RGB, C, GL_SPARE1_NV, GL_SIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER4_NV, GL_RGB, D, GL_CONSTANT_COLOR0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    Out(GL_COMBINER4_NV, GL_RGB, GL_DISCARD_NV, GL_DISCARD_NV, GL_SPARE0_NV, GL_NONE);
    Out(GL_COMBINER4_NV, GL_ALPHA, GL_DISCARD_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);

    In(GL_COMBINER5_NV, GL_RGB, A, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER5_NV, GL_RGB, B, GL_CONSTANT_COLOR0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER5_NV, GL_RGB, C, GL_TEXTURE2_ARB, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER5_NV, GL_RGB, D, GL_CONSTANT_COLOR1_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    Out(GL_COMBINER5_NV, GL_RGB, GL_DISCARD_NV, GL_DISCARD_NV, GL_SPARE0_NV, GL_NONE);
    Out(GL_COMBINER5_NV, GL_ALPHA, GL_DISCARD_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);

    In(GL_COMBINER6_NV, GL_RGB, A, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER6_NV, GL_RGB, B, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    Out(GL_COMBINER6_NV, GL_RGB, GL_SPARE0_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_SCALE_BY_TWO_NV);
    Out(GL_COMBINER6_NV, GL_ALPHA, GL_DISCARD_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);

    In(GL_COMBINER7_NV, GL_RGB, A, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER7_NV, GL_RGB, B, GL_PRIMARY_COLOR_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    Out(GL_COMBINER7_NV, GL_RGB, GL_SPARE0_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_SCALE_BY_FOUR_NV);
    Out(GL_COMBINER7_NV, GL_ALPHA, GL_DISCARD_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);

    SetFinalCombiner();
}

// The terrain's light where the island map's rock alpha is 0 all over: SetTerrainStages' arithmetic without the rock's
// two projections (textures 0 and 3), so the colours are the same.
//   0: spare0 = N.L, spare1 = the ground's bump . L
//   1: texture1 = N.N; spare1.a = the bump, doubled
//   2: spare0 = N.L + bump x relief
//   3: spare0 = max(spare0, 0) x sun + occlusion x ambient
//   4: spare0 = spare0 x the ground's luminance x 2
//   5: spare0 = spare0 x primary x 4
void SetTerrainGroundStages()
{
    const GLenum ZERO = GL_ZERO;
    const GLenum A = GL_VARIABLE_A_NV;
    const GLenum B = GL_VARIABLE_B_NV;
    const GLenum C = GL_VARIABLE_C_NV;
    const GLenum D = GL_VARIABLE_D_NV;
    glEnable(GL_PER_STAGE_CONSTANTS_NV);
    In(GL_COMBINER0_NV, GL_RGB, A, GL_TEXTURE1_ARB, GL_EXPAND_NORMAL_NV, GL_RGB);
    In(GL_COMBINER0_NV, GL_RGB, B, GL_CONSTANT_COLOR0_NV, GL_EXPAND_NORMAL_NV, GL_RGB);
    In(GL_COMBINER0_NV, GL_RGB, C, GL_TEXTURE2_ARB, GL_EXPAND_NORMAL_NV, GL_RGB);
    In(GL_COMBINER0_NV, GL_RGB, D, GL_CONSTANT_COLOR1_NV, GL_EXPAND_NORMAL_NV, GL_RGB);
    Out(GL_COMBINER0_NV, GL_RGB, GL_SPARE0_NV, GL_SPARE1_NV, GL_DISCARD_NV, GL_NONE, true, true);
    Out(GL_COMBINER0_NV, GL_ALPHA, GL_DISCARD_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);

    In(GL_COMBINER1_NV, GL_RGB, A, GL_TEXTURE1_ARB, GL_EXPAND_NORMAL_NV, GL_RGB);
    In(GL_COMBINER1_NV, GL_RGB, B, GL_TEXTURE1_ARB, GL_EXPAND_NORMAL_NV, GL_RGB);
    Out(GL_COMBINER1_NV, GL_RGB, GL_TEXTURE1_ARB, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE, true);
    In(GL_COMBINER1_NV, GL_ALPHA, A, GL_SPARE1_NV, GL_SIGNED_IDENTITY_NV, GL_BLUE);
    In(GL_COMBINER1_NV, GL_ALPHA, B, ZERO, GL_UNSIGNED_INVERT_NV, GL_ALPHA);
    Out(GL_COMBINER1_NV, GL_ALPHA, GL_SPARE1_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_SCALE_BY_TWO_NV);

    In(GL_COMBINER2_NV, GL_RGB, A, GL_SPARE0_NV, GL_SIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER2_NV, GL_RGB, B, ZERO, GL_UNSIGNED_INVERT_NV, GL_RGB);
    In(GL_COMBINER2_NV, GL_RGB, C, GL_SPARE1_NV, GL_SIGNED_IDENTITY_NV, GL_ALPHA);
    In(GL_COMBINER2_NV, GL_RGB, D, GL_CONSTANT_COLOR0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    Out(GL_COMBINER2_NV, GL_RGB, GL_DISCARD_NV, GL_DISCARD_NV, GL_SPARE0_NV, GL_NONE);
    Out(GL_COMBINER2_NV, GL_ALPHA, GL_DISCARD_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);

    In(GL_COMBINER3_NV, GL_RGB, A, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER3_NV, GL_RGB, B, GL_CONSTANT_COLOR0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER3_NV, GL_RGB, C, GL_TEXTURE1_ARB, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER3_NV, GL_RGB, D, GL_CONSTANT_COLOR1_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    Out(GL_COMBINER3_NV, GL_RGB, GL_DISCARD_NV, GL_DISCARD_NV, GL_SPARE0_NV, GL_NONE);
    Out(GL_COMBINER3_NV, GL_ALPHA, GL_DISCARD_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);

    In(GL_COMBINER4_NV, GL_RGB, A, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER4_NV, GL_RGB, B, GL_TEXTURE2_ARB, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
    Out(GL_COMBINER4_NV, GL_RGB, GL_SPARE0_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_SCALE_BY_TWO_NV);
    Out(GL_COMBINER4_NV, GL_ALPHA, GL_DISCARD_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);

    In(GL_COMBINER5_NV, GL_RGB, A, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    In(GL_COMBINER5_NV, GL_RGB, B, GL_PRIMARY_COLOR_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    Out(GL_COMBINER5_NV, GL_RGB, GL_SPARE0_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_SCALE_BY_FOUR_NV);
    Out(GL_COMBINER5_NV, GL_ALPHA, GL_DISCARD_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE);

    SetFinalCombiner();
}

// Texture units 0 and 3, the rock's, on or off (between the terrain's two setups).
void SetRockUnits(bool on)
{
    for (int unit = 0; unit < 4; unit += 3) {
        glActiveTextureARB(GL_TEXTURE0_ARB + unit);
        if (on)
            glEnable(GL_TEXTURE_2D);
        else
            glDisable(GL_TEXTURE_2D);
    }
    glActiveTextureARB(GL_TEXTURE0_ARB);
}

// The texture shader stages: on for the sea (2D, 2D, projective 2D, pass-through), off for everything else.
void SetTextureShader(bool sea)
{
    if (sea) {
        glEnable(GL_TEXTURE_SHADER_NV);
        const GLenum operations[4] = {GL_TEXTURE_2D, GL_TEXTURE_2D, GL_TEXTURE_2D, GL_PASS_THROUGH_NV};
        for (int unit = 0; unit < 4; unit++) {
            glActiveTextureARB(GL_TEXTURE0_ARB + unit);
            glTexEnvi(GL_TEXTURE_SHADER_NV, GL_SHADER_OPERATION_NV, operations[unit]);
        }
        glActiveTextureARB(GL_TEXTURE0_ARB);
        return;
    }
    glDisable(GL_TEXTURE_SHADER_NV);
}

void SetCombiner(Combiner combiner)
{
    if (state.combiner == combiner)
        return;
    Combiner before = state.combiner;
    state.combiner = combiner;
    frameStats.stateChanges++;
    // The terrain's two setups share their textures and constants.
    if (before == Combiner::TERRAIN && combiner == Combiner::TERRAIN_GROUND) {
        SetTerrainGroundStages();
        glCombinerParameteriNV(GL_NUM_GENERAL_COMBINERS_NV, 6);
        SetRockUnits(false);
        return;
    }
    if (before == Combiner::TERRAIN_GROUND) {
        SetRockUnits(true);
        if (combiner == Combiner::TERRAIN) {
            SetTerrainStages();
            glCombinerParameteriNV(GL_NUM_GENERAL_COMBINERS_NV, 8);
            return;
        }
        before = Combiner::TERRAIN;
    }
    terrainSetUp = false;
    if (before == Combiner::NONE)
        glEnable(GL_REGISTER_COMBINERS_NV);
    if (before == Combiner::TERRAIN) {
        glDisable(GL_PER_STAGE_CONSTANTS_NV);
        glActiveTextureARB(GL_TEXTURE2_ARB);
        glDisable(GL_TEXTURE_2D);
        glActiveTextureARB(GL_TEXTURE3_ARB);
        glDisable(GL_TEXTURE_2D);
        glActiveTextureARB(GL_TEXTURE0_ARB);
        state.texture1 = 0xFFFFFFFFu;
    }
    if (combiner == Combiner::TERRAIN) {
        if (before == Combiner::SEA)
            SetTextureShader(false);
        if (before == Combiner::BUMP) {
            glDisable(GL_FOG);
            glActiveTextureARB(GL_TEXTURE2_ARB);
            glDisable(GL_TEXTURE_CUBE_MAP_ARB);
        }
        SetTerrainStages();
        glCombinerParameteriNV(GL_NUM_GENERAL_COMBINERS_NV, 8);
        for (int unit = 1; unit < 4; unit++) {
            glActiveTextureARB(GL_TEXTURE0_ARB + unit);
            glEnable(GL_TEXTURE_2D);
        }
        glActiveTextureARB(GL_TEXTURE0_ARB);
        state.texture1 = 0xFFFFFFFFu;
        return;
    }
    if (before == Combiner::BUMP) {
        glDisable(GL_PER_STAGE_CONSTANTS_NV);
        glDisable(GL_FOG);
        glActiveTextureARB(GL_TEXTURE2_ARB);
        glDisable(GL_TEXTURE_CUBE_MAP_ARB);
        glActiveTextureARB(GL_TEXTURE3_ARB);
        glDisable(GL_TEXTURE_2D);
        glActiveTextureARB(GL_TEXTURE0_ARB);
    }
    if (combiner == Combiner::SEA) {
        SetTextureShader(true);
        SetSeaStages();
        glCombinerParameteriNV(GL_NUM_GENERAL_COMBINERS_NV, 8);
        return;
    }
    if (combiner == Combiner::BUMP) {
        if (before == Combiner::SEA)
            SetTextureShader(false);
        SetBumpStages();
        glCombinerParameteriNV(GL_NUM_GENERAL_COMBINERS_NV, 8);
        glEnable(GL_FOG);
        glActiveTextureARB(GL_TEXTURE1_ARB);
        glEnable(GL_TEXTURE_2D);
        glActiveTextureARB(GL_TEXTURE2_ARB);
        glEnable(GL_TEXTURE_CUBE_MAP_ARB);
        glActiveTextureARB(GL_TEXTURE3_ARB);
        glEnable(GL_TEXTURE_2D);
        glActiveTextureARB(GL_TEXTURE0_ARB);
        state.texture1 = 0xFFFFFFFFu;
        return;
    }
    if (before == Combiner::SEA || before == Combiner::BUMP || before == Combiner::TERRAIN ||
        before == Combiner::NONE) {
        SetTextureShader(false);
        SetFirstStage();
        SetFinalCombiner();
        // The detail stage's enable is set again by SetTextures.
        state.texture1 = 0xFFFFFFFFu;
    }
    if (combiner == Combiner::PLAIN) {
        glCombinerParameteriNV(GL_NUM_GENERAL_COMBINERS_NV, 1);
        return;
    }
    SetDetailStage();
    glCombinerParameteriNV(GL_NUM_GENERAL_COMBINERS_NV, 2);
}

// --- State changes

void SetBlend(Blend blend, bool depthTest)
{
    int key = static_cast<int>(blend) * 2 + (depthTest ? 1 : 0);
    if (state.blend == key)
        return;
    state.blend = key;
    frameStats.stateChanges++;
    bool shadow = blend == Blend::SHADOW;
    bool blending = blend == Blend::ALPHA || blend == Blend::ADDITIVE || shadow;
    if (blending)
        glEnable(GL_BLEND);
    else
        glDisable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, blend == Blend::ADDITIVE ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA);
    if (depthTest)
        glEnable(GL_DEPTH_TEST);
    else
        glDisable(GL_DEPTH_TEST);
    glDepthFunc(shadow ? GL_LESS : GL_LEQUAL);
    glDepthMask(depthTest && (!blending || shadow) ? GL_TRUE : GL_FALSE);
    // Alpha test: cut-outs at 0.5; blended pixels with zero alpha are skipped to save fill rate.
    if (blend == Blend::OPAQUE) {
        glDisable(GL_ALPHA_TEST);
    } else {
        glEnable(GL_ALPHA_TEST);
        glAlphaFunc(GL_GREATER, blend == Blend::ALPHA_TEST ? 0.5f : 0.0f);
    }
}

void SetCull(bool cull)
{
    int value = cull ? 1 : 0;
    if (state.cull == value)
        return;
    state.cull = value;
    frameStats.stateChanges++;
    if (cull)
        glEnable(GL_CULL_FACE);
    else
        glDisable(GL_CULL_FACE);
}

bool TextureReady(TextureId id)
{
    return id >= 0 && id < MAX_TEXTURES && textures[id].ready;
}

GLuint TextureName(TextureId id)
{
    if (!TextureReady(id))
        id = whiteTexture;
    return textures[id].name;
}

void SetTextures(TextureId base, TextureId detail)
{
    bool useDetail = TextureReady(detail);
    SetCombiner(useDetail ? Combiner::DETAIL : Combiner::PLAIN);
    GLuint name0 = TextureName(base);
    if (state.texture0 != name0) {
        state.texture0 = name0;
        frameStats.stateChanges++;
        glActiveTextureARB(GL_TEXTURE0_ARB);
        glBindTexture(GL_TEXTURE_2D, name0);
    }
    GLuint name1 = useDetail ? textures[detail].name : 0;
    if (state.texture1 != name1) {
        state.texture1 = name1;
        frameStats.stateChanges++;
        glActiveTextureARB(GL_TEXTURE1_ARB);
        if (useDetail) {
            glBindTexture(GL_TEXTURE_2D, name1);
            glEnable(GL_TEXTURE_2D);
        } else {
            glDisable(GL_TEXTURE_2D);
        }
        glActiveTextureARB(GL_TEXTURE0_ARB);
    }
}

// Points the vertex arrays at a buffer object of MeshVertex (with the tangent as texture coordinate set 1) or of
// plain Vertex (meshes without tangents, the dynamic buffer).
void SetVertexArrays(GLuint buffer, bool meshLayout)
{
    if (state.arrayBuffer == buffer)
        return;
    state.arrayBuffer = buffer;
    glBindBufferARB(GL_ARRAY_BUFFER_ARB, buffer);
    GLsizei stride = meshLayout ? sizeof(MeshVertex) : sizeof(Vertex);
    const char* base = nullptr;
    glVertexPointer(3, GL_FLOAT, stride, base + offsetof(Vertex, px));
    glNormalPointer(GL_FLOAT, stride, base + offsetof(Vertex, nx));
    glColorPointer(4, GL_UNSIGNED_BYTE, stride, base + offsetof(Vertex, color));
    glClientActiveTextureARB(GL_TEXTURE0_ARB);
    glTexCoordPointer(2, GL_FLOAT, stride, base + offsetof(Vertex, u));
    glClientActiveTextureARB(GL_TEXTURE1_ARB);
    if (meshLayout) {
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glTexCoordPointer(4, GL_FLOAT, stride, base + offsetof(MeshVertex, tx));
    } else {
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    }
    glClientActiveTextureARB(GL_TEXTURE0_ARB);
}

// --- Draw constants

// The vertex program constants as last written: one the same as before is not sent again (most draws share the
// material and the identity matrix with the draw before).
constexpr int ENV_CACHED = 48;
float envValues[ENV_CACHED][4];
bool envKnown[ENV_CACHED] = {};

void SetEnv(int index, float x, float y, float z, float w)
{
    const float value[4] = {x, y, z, w};
    if (index >= 0 && index < ENV_CACHED) {
        if (envKnown[index] && memcmp(envValues[index], value, sizeof(value)) == 0)
            return;
        memcpy(envValues[index], value, sizeof(value));
        envKnown[index] = true;
    }
    frameStats.constants++;
    glProgramEnvParameter4fARB(GL_VERTEX_PROGRAM_ARB, index, x, y, z, w);
}

// Four environment parameters from a matrix's columns (the programs multiply a row vector by them with DP4).
void SetEnvMatrix(int index, const Mat4& m)
{
    for (int column = 0; column < 4; column++)
        SetEnv(index + column, m.m[0][column], m.m[1][column], m.m[2][column], m.m[3][column]);
}

// The model matrix and the material: env 16-29 (the programs' names for them).
void SetDrawConstants(const Mat4& model, float scale, const Material& material)
{
    float c[ENV_DRAW_COUNT * 4];
    for (int column = 0; column < 4; column++) {
        for (int row = 0; row < 4; row++)
            c[column * 4 + row] = model.m[row][column];
    }
    UnpackColor(material.tint, c + 16);
    c[16] *= 0.5f; // the programs output half the colour; the combiners double it (overbright headroom)
    c[17] *= 0.5f;
    c[18] *= 0.5f;
    c[20] = material.emissive.x;
    c[21] = material.emissive.y;
    c[22] = material.emissive.z;
    c[23] = scale > 0.0f ? 1.0f / scale : 1.0f; // undoes the model's scale on normals
    c[24] = material.unlit ? 0.0f : material.specular;
    c[25] = material.shininess;
    // Linear fog per draw: saturate(distance * c[26] + c[27]), steeper with the fog density, none when off.
    float fogRange = std::max(environment.fogEnd - environment.fogStart, 1.0f);
    float density = material.fog ? material.fogDensity : 0.0f;
    c[26] = density / fogRange;
    c[27] = -environment.fogStart * density / fogRange;
    c[28] = material.uvOffset.x;
    c[29] = material.uvOffset.y;
    c[30] = material.blend == Blend::ADDITIVE ? 0.0f : 1.0f; // additive light fades to nothing, not to the fog
    c[31] = material.depthBias;
    float rim = material.unlit ? 0.0f : material.rim;
    c[32] = material.rimColor.x * rim;
    c[33] = material.rimColor.y * rim;
    c[34] = material.rimColor.z * rim;
    // w: the lit program's rim growth per metre, the unlit program's depth-bias growth per metre.
    float rimGrowth = material.rimDistance > 0.0f ? 1.0f / material.rimDistance : 0.0f;
    c[35] = material.unlit ? material.depthBias * DEPTH_BIAS_GROWTH : rimGrowth;
    c[36] = material.detailScale.x;
    c[37] = material.detailScale.y;
    c[38] = material.detailOffset.x;
    c[39] = material.detailOffset.y;
    Vec3 sky = material.hemisphere ? material.hemisphereSky : environment.ambient;
    Vec3 ground = material.hemisphere ? material.hemisphereGround : environment.groundAmbient;
    Vec3 mid = (sky + ground) * 0.5f;
    Vec3 half = (sky - ground) * 0.5f;
    c[40] = mid.x;
    c[41] = mid.y;
    c[42] = mid.z;
    c[43] = 0.0f;
    c[44] = half.x;
    c[45] = half.y;
    c[46] = half.z;
    c[47] = 0.0f;
    // Distance fade: alpha rises through 0.5 at minDistance and falls through 0.5 at maxDistance.
    c[48] = 0.0f;
    c[49] = 1.0f;
    c[50] = 0.0f;
    c[51] = 1.0f;
    if (material.minDistance > 0.0f) {
        float band = material.minDistance * FADE_BAND;
        c[48] = 1.0f / band;
        c[49] = 0.5f - material.minDistance / band;
    }
    if (material.maxDistance > 0.0f) {
        float band = material.maxDistance * FADE_BAND;
        c[50] = -1.0f / band;
        c[51] = 0.5f + material.maxDistance / band;
    }
    // Underwater fade: alpha *= min(y * c[52] + c[53], 1), reaching 0 at underwaterFade metres below the sea.
    c[52] = material.underwaterFade > 0.0f ? 1.0f / material.underwaterFade : 0.0f;
    c[53] = 1.0f;
    // Whether the unlit program multiplies the colour by Environment.unlitLight.
    c[54] = material.unlit && material.environmentLight && material.blend != Blend::ADDITIVE ? 1.0f : 0.0f;
    c[55] = 0.0f;
    for (int i = 0; i < ENV_DRAW_COUNT; i++)
        SetEnv(ENV_DRAW + i, c[i * 4], c[i * 4 + 1], c[i * 4 + 2], c[i * 4 + 3]);
}

// The frame's constants, seen from `eye` (the camera, or its mirror image for the reflection).
void SetFrameConstants(const Vec3& eye)
{
    const Environment& e = environment;
    Vec3 horizonDelta = e.skyHorizonSun - e.skyHorizon;
    Vec3 glow = e.sunGlow * e.sunGlowStrength;
    SetEnv(ENV_FRAME + 0, eye.x, eye.y, eye.z, 1.0f);
    SetEnv(ENV_FRAME + 1, e.sunDirection.x, e.sunDirection.y, e.sunDirection.z, 0.0f);
    SetEnv(ENV_FRAME + 2, e.sunColor.x, e.sunColor.y, e.sunColor.z, 1.0f);
    SetEnv(ENV_FRAME + 3, e.skyHorizon.x, e.skyHorizon.y, e.skyHorizon.z, 1.0f);
    SetEnv(ENV_FRAME + 4, horizonDelta.x, horizonDelta.y, horizonDelta.z, 0.0f);
    SetEnv(ENV_FRAME + 5, glowFlat.x, glowFlat.y, glowFlat.z, 0.0f);
    SetEnv(ENV_FRAME + 6, 1.0f / (1.0f - COS_GLOW_RADIUS), -COS_GLOW_RADIUS / (1.0f - COS_GLOW_RADIUS), 0.0f, 0.0f);
    SetEnv(ENV_FRAME + 7, glow.x, glow.y, glow.z, 1.0f);
    SetEnv(ENV_HAZE, -0.5f / std::max(e.hazeHeight, 1.0f), 1.0f, Clamp(e.hazeFloor, 0.0f, 1.0f), 0.0f);
    SetEnv(ENV_POINT_LIGHT, flashPosition.x, flashPosition.y, flashPosition.z, 1.0f / (flashRadius * flashRadius));
    SetEnv(ENV_POINT_LIGHT + 1, flashColor.x, flashColor.y, flashColor.z, 0.0f);
    SetEnv(ENV_UNLIT_LIGHT, e.unlitLight.x - 1.0f, e.unlitLight.y - 1.0f, e.unlitLight.z - 1.0f, 0.0f);
    SetEnv(ENV_GLOW, glowDirection.x, glowDirection.y, glowDirection.z, 0.0f);
    // Overlay units to clip space: x 0..width -> -1..1, y 0..480 -> 1..-1.
    SetEnv(ENV_SCREEN, 2.0f / overlayWidth, -2.0f / OVERLAY_HEIGHT, -1.0f, 1.0f);
}

// --- Textures

// Halves an image (box filter). Colour is averaged weighted by alpha so cut-out edges do not darken, unless the
// alpha is data of its own (alphaWeighted false).
void Downsample(const std::vector<uint32_t>& source, int width, int height, std::vector<uint32_t>& out,
                bool alphaWeighted)
{
    int w = std::max(width / 2, 1);
    int h = std::max(height / 2, 1);
    out.assign(w * h, 0);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t sumA = 0;
            uint32_t sumR = 0;
            uint32_t sumG = 0;
            uint32_t sumB = 0;
            for (int i = 0; i < 4; i++) {
                int sx = std::min(x * 2 + (i & 1), width - 1);
                int sy = std::min(y * 2 + (i >> 1), height - 1);
                uint32_t c = source[sy * width + sx];
                uint32_t a = alphaWeighted ? (c >> 24) + 1 : 1;
                sumA += c >> 24;
                sumR += ((c >> 16) & 0xFF) * a;
                sumG += ((c >> 8) & 0xFF) * a;
                sumB += (c & 0xFF) * a;
            }
            uint32_t weight = alphaWeighted ? sumA + 4 : 4;
            uint32_t r = (sumR + weight / 2) / weight;
            uint32_t g = (sumG + weight / 2) / weight;
            uint32_t b = (sumB + weight / 2) / weight;
            uint32_t a = (sumA + 2) / 4;
            out[y * w + x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
}

// Off the GL thread: waits until the GL thread has caught up with what was made (bounded).
void WaitForUploads()
{
    if (std::this_thread::get_id() == glThread)
        return;
    uint64_t start = SDL_GetTicksNS();
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(uploadMutex);
            if (pendingBytes < PENDING_LIMIT_BYTES)
                return;
        }
        if (MillisecondsSince(start) > PENDING_WAIT_MS)
            return;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

// Takes a texture slot and prepares its mip chain (any thread); the GL thread uploads it later.
TextureId PrepareTexture(const ImageData& image, bool mipmaps, bool wrap, GLenum minFilter, GLenum magFilter,
                         GLenum internalFormat = GL_RGBA8, bool alphaWeighted = true)
{
    if (image.width <= 0 || image.height <= 0 ||
        static_cast<int>(image.pixels.size()) < image.width * image.height)
        return NO_TEXTURE;
    std::vector<std::vector<uint32_t>> levels;
    levels.push_back(image.pixels);
    int w = image.width;
    int h = image.height;
    while (mipmaps && (w > 1 || h > 1)) {
        std::vector<uint32_t> next;
        Downsample(levels.back(), w, h, next, alphaWeighted);
        levels.push_back(std::move(next));
        w = std::max(w / 2, 1);
        h = std::max(h / 2, 1);
    }
    WaitForUploads();
    std::lock_guard<std::mutex> lock(uploadMutex);
    if (textureCount >= MAX_TEXTURES)
        return NO_TEXTURE;
    TextureId id = textureCount++;
    for (const std::vector<uint32_t>& level : levels)
        pendingBytes += level.size() * 4;
    GpuTexture& t = textures[id];
    t.width = image.width;
    t.height = image.height;
    t.wrap = wrap;
    t.minFilter = minFilter;
    t.magFilter = magFilter;
    t.internalFormat = internalFormat;
    t.levels = std::move(levels);
    pendingTextures.push_back(id);
    return id;
}

// GL thread: makes the texture object of a prepared slot and frees the CPU copy.
void UploadTexture(GpuTexture& t)
{
    glGenTextures(1, &t.name);
    glActiveTextureARB(GL_TEXTURE0_ARB);
    glBindTexture(GL_TEXTURE_2D, t.name);
    state.texture0 = 0xFFFFFFFFu;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, t.minFilter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, t.magFilter);
    GLenum mode = t.wrap ? GL_REPEAT : GL_CLAMP_TO_EDGE;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, mode);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, mode);
    // 0xAARRGGBB words are B, G, R, A bytes in memory.
    int w = t.width;
    int h = t.height;
    for (size_t i = 0; i < t.levels.size(); i++) {
        glTexImage2D(GL_TEXTURE_2D, static_cast<GLint>(i), t.internalFormat, w, h, 0, GL_BGRA, GL_UNSIGNED_BYTE,
                     t.levels[i].data());
        w = std::max(w / 2, 1);
        h = std::max(h / 2, 1);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(t.levels.size()) - 1);
    size_t bytes = 0;
    for (const std::vector<uint32_t>& level : t.levels)
        bytes += level.size() * 4;
    size_t stored = bytes;
    if (t.internalFormat == GL_COMPRESSED_RGB_S3TC_DXT1_EXT)
        stored = bytes / 8;
    else if (t.internalFormat == GL_COMPRESSED_RGBA_S3TC_DXT5_EXT || t.internalFormat == GL_LUMINANCE8_ALPHA8)
        stored = bytes / (t.internalFormat == GL_LUMINANCE8_ALPHA8 ? 2 : 4);
    textureBytes += stored;
    t.storedBytes = stored;
    std::vector<std::vector<uint32_t>>().swap(t.levels);
    std::lock_guard<std::mutex> lock(uploadMutex);
    pendingBytes -= std::min(pendingBytes, bytes);
    t.ready = true;
}

// GL thread: makes the buffer object of a prepared mesh and frees the CPU copy.
void UploadMesh(GpuMesh& m)
{
    glGenBuffersARB(1, &m.buffer);
    glBindBufferARB(GL_ARRAY_BUFFER_ARB, m.buffer);
    state.arrayBuffer = 0xFFFFFFFFu;
    glBufferDataARB(GL_ARRAY_BUFFER_ARB, static_cast<GLsizeiptrARB>(m.vertices.size()), m.vertices.data(),
                    GL_STATIC_DRAW_ARB);
    size_t bytes = m.vertices.size();
    vertexBytes += bytes;
    std::vector<uint8_t>().swap(m.vertices);
    std::lock_guard<std::mutex> lock(uploadMutex);
    pendingBytes -= std::min(pendingBytes, bytes);
    m.ready = true;
}

// GL thread: uploads what was made, oldest first, for at most `milliseconds` (at least one item).
void ServicePending(float milliseconds)
{
    uint64_t start = SDL_GetTicksNS();
    for (;;) {
        TextureId texture = NO_TEXTURE;
        MeshId mesh = NO_MESH;
        {
            std::lock_guard<std::mutex> lock(uploadMutex);
            if (!pendingTextures.empty()) {
                texture = pendingTextures.front();
                pendingTextures.erase(pendingTextures.begin());
            } else if (!pendingMeshes.empty()) {
                mesh = pendingMeshes.front();
                pendingMeshes.erase(pendingMeshes.begin());
            }
        }
        if (texture != NO_TEXTURE)
            UploadTexture(textures[texture]);
        else if (mesh != NO_MESH)
            UploadMesh(meshes[mesh]);
        else
            return;
        if (MillisecondsSince(start) > milliseconds)
            return;
    }
}

// Tangents from the texture coordinates (per triangle, summed per vertex, made orthogonal to the normal), with
// the handedness of the u, v frame in w.
void ComputeTangents(const MeshData& mesh, std::vector<MeshVertex>& out)
{
    size_t count = mesh.vertices.size();
    std::vector<Vec3> tangents(count, Vec3());
    std::vector<Vec3> bitangents(count, Vec3());
    for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        const uint16_t index[3] = {mesh.indices[t], mesh.indices[t + 1], mesh.indices[t + 2]};
        const Vertex& a = mesh.vertices[index[0]];
        const Vertex& b = mesh.vertices[index[1]];
        const Vertex& c = mesh.vertices[index[2]];
        Vec3 e1(b.px - a.px, b.py - a.py, b.pz - a.pz);
        Vec3 e2(c.px - a.px, c.py - a.py, c.pz - a.pz);
        float du1 = b.u - a.u;
        float dv1 = b.v - a.v;
        float du2 = c.u - a.u;
        float dv2 = c.v - a.v;
        float det = du1 * dv2 - du2 * dv1;
        if (fabsf(det) < 1e-12f)
            continue;
        float r = 1.0f / det;
        Vec3 tangent = (e1 * dv2 - e2 * dv1) * r;
        Vec3 bitangent = (e2 * du1 - e1 * du2) * r;
        for (uint16_t i : index) {
            tangents[i] = tangents[i] + tangent;
            bitangents[i] = bitangents[i] + bitangent;
        }
    }
    out.resize(count);
    for (size_t i = 0; i < count; i++) {
        const Vertex& v = mesh.vertices[i];
        Vec3 n(v.nx, v.ny, v.nz);
        Vec3 t = tangents[i] - n * Dot(n, tangents[i]);
        if (LengthSq(t) < 1e-12f) {
            // No usable texture frame: any direction across the normal.
            t = Cross(n, fabsf(n.y) < 0.9f ? Vec3(0.0f, 1.0f, 0.0f) : Vec3(1.0f, 0.0f, 0.0f));
        }
        t = Normalize(t);
        float handedness = Dot(Cross(n, t), bitangents[i]) < 0.0f ? -1.0f : 1.0f;
        out[i].vertex = v;
        out[i].tx = t.x;
        out[i].ty = t.y;
        out[i].tz = t.z;
        out[i].tw = handedness;
    }
}

void CreateBuiltInTextures()
{
    ImageData white;
    white.width = 4;
    white.height = 4;
    white.pixels.assign(16, 0xFFFFFFFFu);
    whiteTexture = PrepareTexture(white, false, true, GL_NEAREST, GL_NEAREST);

    // White glyphs: luminance and alpha, two bytes a texel instead of four.
    fontTexture = PrepareTexture(BuildDecoFont(), true, false, GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR,
                                 GL_LUMINANCE8_ALPHA8);

    // Sun: a bright disc with a soft edge inside a corona that falls off to nothing at the sprite's edge.
    ImageData sun;
    sun.width = SUN_TEXTURE_SIZE;
    sun.height = SUN_TEXTURE_SIZE;
    sun.pixels.resize(SUN_TEXTURE_SIZE * SUN_TEXTURE_SIZE);
    constexpr float DISC_RADIUS = 0.17f;
    constexpr float DISC_EDGE = 0.03f;
    for (int y = 0; y < SUN_TEXTURE_SIZE; y++) {
        for (int x = 0; x < SUN_TEXTURE_SIZE; x++) {
            float dx = (x + 0.5f) / SUN_TEXTURE_SIZE * 2.0f - 1.0f;
            float dy = (y + 0.5f) / SUN_TEXTURE_SIZE * 2.0f - 1.0f;
            float r = sqrtf(dx * dx + dy * dy);
            float disc = Clamp((DISC_RADIUS + DISC_EDGE - r) / DISC_EDGE, 0.0f, 1.0f);
            float corona = Clamp(1.0f - r, 0.0f, 1.0f);
            corona = corona * corona * corona * 0.55f;
            float a = Clamp(disc + corona, 0.0f, 1.0f);
            sun.pixels[y * SUN_TEXTURE_SIZE + x] = PackARGB(1.0f, 1.0f, Lerp(0.75f, 1.0f, disc), a);
        }
    }
    sunTexture = PrepareTexture(sun, true, false, GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR);

    // Moon: a pale disc with darker seas and a little limb darkening, inside a soft halo that fades out at the
    // sprite's edge (the glow of moonlight in a hazy sky).
    ImageData moon;
    moon.width = MOON_TEXTURE_SIZE;
    moon.height = MOON_TEXTURE_SIZE;
    moon.pixels.resize(MOON_TEXTURE_SIZE * MOON_TEXTURE_SIZE);
    for (int y = 0; y < MOON_TEXTURE_SIZE; y++) {
        for (int x = 0; x < MOON_TEXTURE_SIZE; x++) {
            float dx = (x + 0.5f) / MOON_TEXTURE_SIZE * 2.0f - 1.0f;
            float dy = (y + 0.5f) / MOON_TEXTURE_SIZE * 2.0f - 1.0f;
            float r = sqrtf(dx * dx + dy * dy);
            float disc = Clamp((MOON_DISC_RADIUS + 0.012f - r) / 0.024f, 0.0f, 1.0f);
            float u = dx / MOON_DISC_RADIUS;
            float v = dy / MOON_DISC_RADIUS;
            float seas = 0.5f + 0.25f * sinf(u * 3.1f + 1.3f) * sinf(v * 2.6f - 0.4f) +
                         0.2f * sinf(u * 7.3f - v * 5.1f);
            float shade = Lerp(1.0f, 0.72f, Clamp(seas - 0.45f, 0.0f, 0.4f) * 2.5f);
            float limb = sqrtf(Clamp(1.0f - (u * u + v * v), 0.0f, 1.0f));
            shade *= 0.78f + 0.22f * limb;
            float halo = Clamp(1.0f - r, 0.0f, 1.0f);
            halo = halo * halo * (0.12f + 0.3f * halo * halo);
            float a = Clamp(disc * shade + (1.0f - disc) * halo, 0.0f, 1.0f);
            moon.pixels[y * MOON_TEXTURE_SIZE + x] = PackARGB(1.0f, 1.0f, 1.0f, a);
        }
    }
    moonTexture = PrepareTexture(moon, true, false, GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR);

    // Star: a small soft dot (a star's quad is about two pixels).
    ImageData star;
    star.width = STAR_TEXTURE_SIZE;
    star.height = STAR_TEXTURE_SIZE;
    star.pixels.resize(STAR_TEXTURE_SIZE * STAR_TEXTURE_SIZE);
    for (int y = 0; y < STAR_TEXTURE_SIZE; y++) {
        for (int x = 0; x < STAR_TEXTURE_SIZE; x++) {
            float dx = (x + 0.5f) / STAR_TEXTURE_SIZE * 2.0f - 1.0f;
            float dy = (y + 0.5f) / STAR_TEXTURE_SIZE * 2.0f - 1.0f;
            float a = expf(-(dx * dx + dy * dy) * 4.5f);
            star.pixels[y * STAR_TEXTURE_SIZE + x] = PackARGB(1.0f, 1.0f, 1.0f, a);
        }
    }
    starTexture = PrepareTexture(star, true, false, GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR);


    // Glint: a four-pointed star with a soft core.
    ImageData glint;
    glint.width = GLINT_TEXTURE_SIZE;
    glint.height = GLINT_TEXTURE_SIZE;
    glint.pixels.resize(GLINT_TEXTURE_SIZE * GLINT_TEXTURE_SIZE);
    for (int y = 0; y < GLINT_TEXTURE_SIZE; y++) {
        for (int x = 0; x < GLINT_TEXTURE_SIZE; x++) {
            float dx = (x + 0.5f) / GLINT_TEXTURE_SIZE * 2.0f - 1.0f;
            float dy = (y + 0.5f) / GLINT_TEXTURE_SIZE * 2.0f - 1.0f;
            float core = expf(-(dx * dx + dy * dy) * 30.0f);
            float rays = std::max(expf(-fabsf(dx) * 22.0f) * (1.0f - fabsf(dy)),
                                  expf(-fabsf(dy) * 22.0f) * (1.0f - fabsf(dx)));
            float a = Clamp(core + rays * 0.8f, 0.0f, 1.0f);
            glint.pixels[y * GLINT_TEXTURE_SIZE + x] = PackARGB(1.0f, 1.0f, 1.0f, a);
        }
    }
    glintTexture = PrepareTexture(glint, true, false, GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR);

    // Waves: a tangent-space normal map of wind waves from a sum of directional sines with whole numbers of
    // wavelengths across the tile (so it repeats), long swells and short chop, x along u and y along v.
    struct Wave {
        int kx;
        int ky;
        float amplitude;
        float phase;
    };
    static const Wave WAVES[] = {{1, 2, 0.9f, 0.3f}, {3, -1, 0.55f, 1.7f}, {-2, 3, 0.4f, 4.1f}, {5, 2, 0.22f, 2.2f},
                                 {-4, -5, 0.16f, 0.9f}, {7, -3, 0.12f, 5.0f}, {2, 9, 0.08f, 3.3f}, {-9, 4, 0.06f, 1.1f},
                                 {11, 7, 0.04f, 0.4f}, {-6, 13, 0.035f, 2.8f}};
    ImageData waves;
    waves.width = WAVE_TEXTURE_SIZE;
    waves.height = WAVE_TEXTURE_SIZE;
    waves.pixels.resize(WAVE_TEXTURE_SIZE * WAVE_TEXTURE_SIZE);
    for (int y = 0; y < WAVE_TEXTURE_SIZE; y++) {
        for (int x = 0; x < WAVE_TEXTURE_SIZE; x++) {
            float u = static_cast<float>(x) / WAVE_TEXTURE_SIZE;
            float v = static_cast<float>(y) / WAVE_TEXTURE_SIZE;
            float du = 0.0f;
            float dv = 0.0f;
            for (const Wave& w : WAVES) {
                // Sharper crests than a sine: the slope of sin with a little of its second harmonic.
                float a = 2.0f * PI * (w.kx * u + w.ky * v) + w.phase;
                float slope = w.amplitude * (cosf(a) + 0.35f * cosf(2.0f * a));
                du += slope * w.kx;
                dv += slope * w.ky;
            }
            Vec3 n = Normalize(Vec3(-du * 0.09f, -dv * 0.09f, 1.0f));
            waves.pixels[y * WAVE_TEXTURE_SIZE + x] = PackARGB(n.x * 0.5f + 0.5f, n.y * 0.5f + 0.5f, n.z * 0.5f + 0.5f);
        }
    }
    waveTexture = PrepareTexture(waves, true, true, GL_LINEAR_MIPMAP_NEAREST, GL_LINEAR);

    ImageData sky;
    sky.width = 4;
    sky.height = 4;
    sky.pixels.assign(16, PackARGB(0.55f, 0.58f, 0.62f));
    plainSkyTexture = PrepareTexture(sky, false, true, GL_LINEAR, GL_LINEAR);
}

// --- Sky

void BuildSkyDome()
{
    for (int ring = 0; ring < SKY_RINGS; ring++) {
        float elevation = SKY_RING_ELEVATIONS[ring] * DEG;
        for (int s = 0; s <= SKY_SEGMENTS; s++) {
            float azimuth = 2.0f * PI * s / SKY_SEGMENTS;
            int i = ring * (SKY_SEGMENTS + 1) + s;
            skyDirections[i] = Vec3(cosf(elevation) * sinf(azimuth), sinf(elevation), cosf(elevation) * cosf(azimuth));
            skyElevations[i] = elevation;
        }
    }
    skyIndices.clear();
    for (int ring = 0; ring + 1 < SKY_RINGS; ring++) {
        for (int s = 0; s < SKY_SEGMENTS; s++) {
            uint16_t a = static_cast<uint16_t>(ring * (SKY_SEGMENTS + 1) + s);
            uint16_t b = static_cast<uint16_t>(a + 1);
            uint16_t c = static_cast<uint16_t>(a + SKY_SEGMENTS + 1);
            uint16_t d = static_cast<uint16_t>(c + 1);
            skyIndices.insert(skyIndices.end(), {a, b, c, b, d, c});
        }
    }
    // A ring of the dome is more vertices than the post-transform cache holds: ordered for it, each is transformed
    // about once instead of twice.
    OptimizeTriangleOrder(skyIndices, SKY_VERTICES);
}

// The stars: a quad facing the origin for each, on a sphere (drawn around the camera), most of them faint, a third
// gathered along a band across the sky; dimmer toward the horizon, where the haze is thicker.
void BuildStars()
{
    constexpr float RADIUS = 3000.0f;
    Rng rng(0x57A25u);
    MeshData mesh;
    mesh.vertices.reserve(STAR_COUNT * 4);
    mesh.indices.reserve(STAR_COUNT * 6);
    const Vec3 bandAxis = Normalize(Vec3(0.35f, 0.55f, 0.76f));
    for (int i = 0; i < STAR_COUNT; i++) {
        Vec3 d;
        for (int tries = 0; tries < 16; tries++) {
            float y = rng.Range(sinf(STAR_LOWEST), 1.0f);
            float a = rng.Range(0.0f, 2.0f * PI);
            float r = sqrtf(1.0f - y * y);
            d = Vec3(cosf(a) * r, y, sinf(a) * r);
            // The band: keep a third of the stars only near the great circle around bandAxis.
            if (i % 3 != 0 || fabsf(Dot(d, bandAxis)) < 0.18f)
                break;
        }
        float bright = rng.Uniform();
        bright = 0.22f + 0.78f * bright * bright * bright * bright;
        float elevation = asinf(Clamp(d.y, -1.0f, 1.0f));
        bright *= Clamp(elevation / (18.0f * DEG), 0.3f, 1.0f);
        float warmth = rng.Uniform();
        Vec3 tint(1.0f, 1.0f, 1.0f);
        if (warmth < 0.2f)
            tint = Vec3(1.0f, 0.86f, 0.72f);
        else if (warmth > 0.75f)
            tint = Vec3(0.78f, 0.86f, 1.0f);
        uint32_t color = PackARGB(tint.x, tint.y, tint.z, bright);
        Vec3 side = Normalize(Cross(d, Vec3(0.0f, 1.0f, 0.0f)));
        if (LengthSq(side) < 0.5f)
            side = Vec3(1.0f, 0.0f, 0.0f);
        Vec3 up = Cross(side, d);
        float half = RADIUS * tanf(STAR_ANGLE) * (0.8f + 0.7f * bright);
        Vec3 center = d * RADIUS;
        uint16_t first = static_cast<uint16_t>(mesh.vertices.size());
        Vertex v;
        SetVertex(v, center - side * half + up * half, 0.0f, 0.0f, color);
        mesh.vertices.push_back(v);
        SetVertex(v, center + side * half + up * half, 1.0f, 0.0f, color);
        mesh.vertices.push_back(v);
        SetVertex(v, center + side * half - up * half, 1.0f, 1.0f, color);
        mesh.vertices.push_back(v);
        SetVertex(v, center - side * half - up * half, 0.0f, 1.0f, color);
        mesh.vertices.push_back(v);
        const uint16_t second = static_cast<uint16_t>(first + 1);
        const uint16_t third = static_cast<uint16_t>(first + 2);
        const uint16_t fourth = static_cast<uint16_t>(first + 3);
        mesh.indices.insert(mesh.indices.end(), {first, second, third, first, third, fourth});
    }
    starMesh = CreateMesh(mesh);
}

// The rain's drops: four vertices each at one random point of the unit cube (the program moves and wraps them),
// with a random share in the normal's x (which drops a lighter rain draws) and a random brightness.
void BuildRain()
{
    Rng rng(0x2A1Du);
    std::vector<Vertex> vertices(RAIN_DROPS * 4);
    rainIndices.clear();
    rainIndices.reserve(RAIN_DROPS * 6);
    for (int i = 0; i < RAIN_DROPS; i++) {
        Vec3 p(rng.Uniform(), rng.Uniform(), rng.Uniform());
        float share = static_cast<float>(i) / RAIN_DROPS;
        uint32_t color = PackARGB(1.0f, 1.0f, 1.0f, rng.Range(0.45f, 1.0f));
        const float corners[4][2] = {{-0.5f, 0.0f}, {0.5f, 0.0f}, {0.5f, 1.0f}, {-0.5f, 1.0f}};
        for (int c = 0; c < 4; c++) {
            Vertex& v = vertices[i * 4 + c];
            SetVertex(v, p, corners[c][0], corners[c][1], color);
            v.nx = share;
        }
        uint16_t first = static_cast<uint16_t>(i * 4);
        const uint16_t second = static_cast<uint16_t>(first + 1);
        const uint16_t third = static_cast<uint16_t>(first + 2);
        const uint16_t fourth = static_cast<uint16_t>(first + 3);
        rainIndices.insert(rainIndices.end(), {first, second, third, first, third, fourth});
    }
    glGenBuffersARB(1, &rainBuffer);
    glBindBufferARB(GL_ARRAY_BUFFER_ARB, rainBuffer);
    glBufferDataARB(GL_ARRAY_BUFFER_ARB, static_cast<GLsizeiptrARB>(vertices.size() * sizeof(Vertex)), vertices.data(),
                    GL_STATIC_DRAW_ARB);
    state.arrayBuffer = 0xFFFFFFFFu;
    vertexBytes += vertices.size() * sizeof(Vertex);
}

// The sky's colour in a direction; at and below the horizon it is the fog colour of that direction, as the vertex
// programs compute it (with the unflattened direction, as they do).
Vec3 SkyColor(const Environment& e, const Vec3& direction, float elevation)
{
    float sunward = std::max(Dot(direction, glowFlat), 0.0f);
    Vec3 horizon = Lerp(e.skyHorizon, e.skyHorizonSun, sunward * sunward);

    float glow = Clamp((Dot(direction, glowDirection) - COS_GLOW_RADIUS) / (1.0f - COS_GLOW_RADIUS), 0.0f, 1.0f);
    Vec3 glowColor = e.sunGlow * (e.sunGlowStrength * glow * glow);

    Vec3 sky = horizon;
    if (elevation > 0.0f && elevation < SKY_MID_ELEVATION) {
        float t = elevation / SKY_MID_ELEVATION;
        sky = Lerp(horizon, e.skyMid, t * (2.0f - t));
    } else if (elevation >= SKY_MID_ELEVATION) {
        float t = (elevation - SKY_MID_ELEVATION) / (PI * 0.5f - SKY_MID_ELEVATION);
        sky = Lerp(e.skyMid, e.skyZenith, t);
    }
    return sky + glowColor;
}

// --- Projection and culling

// World -> clip space for a depth range (z 0 at nearZ to 1 at farZ).
Mat4 Projection(float nearZ, float farZ)
{
    float sy = 1.0f / tanf(camera.fovY * 0.5f);
    float sx = sy / aspect;
    float a = farZ / (nearZ - farZ);
    Mat4 m = {};
    m.m[0][0] = sx;
    m.m[1][1] = sy;
    m.m[2][2] = a;
    m.m[2][3] = -1.0f;
    m.m[3][2] = a * nearZ;
    return m;
}

// Planes (xyz = normal, w = distance) whose positive side is inside the view.
void ExtractFrustum(const Mat4& m)
{
    auto column = [&](int c) {
        return Vec4{m.m[0][c], m.m[1][c], m.m[2][c], m.m[3][c]};
    };
    auto combine = [](const Vec4& a, const Vec4& b, float s) {
        Vec4 r = {a.x + b.x * s, a.y + b.y * s, a.z + b.z * s, a.w + b.w * s};
        float l = sqrtf(r.x * r.x + r.y * r.y + r.z * r.z);
        return Vec4{r.x / l, r.y / l, r.z / l, r.w / l};
    };
    Vec4 x = column(0);
    Vec4 y = column(1);
    Vec4 z = column(2);
    Vec4 w = column(3);
    frustumPlanes[0] = combine(w, x, 1.0f);
    frustumPlanes[1] = combine(w, x, -1.0f);
    frustumPlanes[2] = combine(w, y, 1.0f);
    frustumPlanes[3] = combine(w, y, -1.0f);
    frustumPlanes[4] = combine(z, z, 0.0f);
    frustumPlanes[5] = combine(w, z, -1.0f);
}

bool SphereVisible(const Vec3& center, float radius)
{
    for (const Vec4& plane : frustumPlanes) {
        if (plane.x * center.x + plane.y * center.y + plane.z * center.z + plane.w < -radius)
            return false;
    }
    return true;
}

// Beyond this distance a fogged draw is entirely the horizon colour of its direction, the same colour as the sky
// dome behind it, so it can be skipped. Additive and unfogged draws have no such distance.
float FullFogDistance(const Material& material)
{
    if (!material.fog || material.blend == Blend::ADDITIVE || material.fogDensity <= 0.0f)
        return 1e30f;
    return environment.fogStart + (environment.fogEnd - environment.fogStart) / material.fogDensity;
}

// Distances a draw is visible between: the fog limit and the material's distance fade (where the alpha has
// crossed 0.5 for good).
struct DistanceRange {
    float nearest = 0.0f;
    float farthest = 1e30f;
};

DistanceRange VisibleRange(const Material& material)
{
    DistanceRange range;
    range.farthest = FullFogDistance(material);
    if (material.minDistance > 0.0f)
        range.nearest = material.minDistance * (1.0f - FADE_BAND * 0.5f);
    if (material.maxDistance > 0.0f)
        range.farthest = std::min(range.farthest, material.maxDistance * (1.0f + FADE_BAND * 0.5f));
    return range;
}

// A bounding sphere (local centre, world radius) is in the view and not entirely outside the visible range.
bool SphereInRange(Vec3 world, float radius, const DistanceRange& range)
{
    // In the sea's reflection a part is seen mirrored in the sea (y = 0), and not at all when it is under the sea.
    if (mirrored) {
        if (world.y + radius < 0.0f)
            return false;
        world.y = -world.y;
    }
    float distance = Length(world - camera.position);
    if (distance - radius > range.farthest || distance + radius < range.nearest)
        return false;
    return SphereVisible(world, radius);
}

// The same for a sphere in a model's space.
bool PartVisible(const Mat4& model, const Vec3& center, float radius, const DistanceRange& range)
{
    return SphereInRange(TransformPoint(model, center), radius, range);
}

// Takes a point of the world to a model matrix's own space; false when the matrix flattens or mirrors.
bool ToModelSpace(const Mat4& model, Vec3& point)
{
    Vec3 x(model.m[0][0], model.m[0][1], model.m[0][2]);
    Vec3 y(model.m[1][0], model.m[1][1], model.m[1][2]);
    Vec3 z(model.m[2][0], model.m[2][1], model.m[2][2]);
    Vec3 yz = Cross(y, z);
    float volume = Dot(x, yz);
    if (volume < 1e-6f)
        return false;
    Vec3 from = point - Vec3(model.m[3][0], model.m[3][1], model.m[3][2]);
    float inverse = 1.0f / volume;
    point = Vec3(Dot(from, yz), Dot(from, Cross(z, x)), Dot(from, Cross(x, y))) * inverse;
    return true;
}

// Every triangle of a chunk faces away from the eye (in the mesh's space).
bool FacesAway(const MeshChunk& chunk, const Vec3& eye)
{
    if (chunk.facingCosine <= 0.0f)
        return false;
    Vec3 to = chunk.center - eye;
    float along = Dot(to, chunk.facing);
    float acrossSq = std::max(LengthSq(to) - along * along, 0.0f);
    // The least any of its normals points along the way to it, less what its size may turn that by.
    return along * chunk.facingCosine - sqrtf(acrossSq) * chunk.facingSine > chunk.radius * 1.01f;
}

// A chunk of a draw is wholly behind the island. `placed`: the mesh is drawn where it was made (no model matrix).
bool IslandHides(const ChunkBounds& chunk, bool placed, const Vec3& world, float radius)
{
    if (placed) {
        if (mirrored)
            return horizon.HidesReflection(chunk.center.x, chunk.center.z, chunk.across, chunk.bottom, chunk.top,
                                           REFLECTION_SWAY);
        return horizon.Hides(chunk.center.x, chunk.center.z, chunk.across, chunk.top);
    }
    if (mirrored)
        return horizon.HidesReflection(world.x, world.z, radius, world.y - radius, world.y + radius, REFLECTION_SWAY);
    return horizon.Hides(world.x, world.z, radius, world.y + radius);
}

float LargestScale(const Mat4& model)
{
    float scaleSq = 0.0f;
    for (int row = 0; row < 3; row++) {
        Vec3 axis(model.m[row][0], model.m[row][1], model.m[row][2]);
        scaleSq = std::max(scaleSq, LengthSq(axis));
    }
    return sqrtf(scaleSq);
}

// --- Playback

// Records a draw of dynamic quads (unlit, fogged, identity model) spanning the view depths given.
void RecordQuads(TextureId texture, Blend blend, int first, int count, float depthNear, float depthFar)
{
    Command c;
    c.kind = CommandKind::QUADS;
    c.first = first;
    c.count = count;
    c.depthNear = depthNear;
    c.depthFar = depthFar;
    c.model = MatIdentity();
    c.material.texture = texture;
    c.material.unlit = true;
    c.material.blend = blend;
    c.material.cullBackFaces = false;
    c.material.environmentLight = blend != Blend::ADDITIVE;
    commands.push_back(c);
}

// The visible chunks of the draw being played (PlayMesh).
std::vector<int> visibleChunks;

// Which of a terrain mesh's chunks a DrawChunks call draws.
enum class ChunkKind {
    ALL,
    ROCKY,  // with rock on them somewhere
    GROUND, // without
};

// A run of chunks goes on through ones that would not show (~index in visibleChunks) of up to this many indices: they
// cost the GPU less than another draw costs the CPU.
constexpr int BRIDGE_INDICES = 300;

// Finds the chunks of a draw to be drawn (visibleChunks): those of the parts asked for, less those outside the depth
// range, outside the view or the visible distances (a part's only chunk was tested with the draw), facing away or
// behind the island.
void FindChunks(const Command& c, const DepthRange& range)
{
    const GpuMesh& mesh = meshes[c.mesh];
    DistanceRange visible = VisibleRange(c.material);
    // The sea is all there is under the horizon: past its full fog it still covers what lies beyond (the sky dome's
    // lower half, far clouds), so it is culled against the view only.
    if (c.kind == CommandKind::SEA)
        visible.farthest = 1e30f;
    visibleChunks.clear();
    // (A planar shadow lies flattened on the ground: its spheres say nothing about it.)
    bool hideable = !c.background && c.material.blend != Blend::SHADOW;
    // (Most that is moved is moved along x: the whole matrix is seldom compared.)
    static const Mat4 identity = MatIdentity();
    bool placed = c.model.m[3][0] == 0.0f && memcmp(&c.model, &identity, sizeof(Mat4)) == 0;
    // The eye in the mesh's space (its mirror image for the reflection), where a chunk's facing is known. The
    // terrain's faces turn as they blend between their levels.
    Vec3 eye = camera.position;
    if (mirrored)
        eye.y = -eye.y;
    bool turnable = occlusion && c.material.cullBackFaces && c.kind == CommandKind::MESH && ToModelSpace(c.model, eye);
    bool several = mesh.chunks.size() > 1;
    int parts = static_cast<int>(mesh.partFirst.size()) - 1;
    for (int part = 0; part < parts; part++) {
        if (((c.parts >> part) & 1u) == 0)
            continue;
        int first = mesh.partFirst[part];
        int end = mesh.partFirst[part + 1];
        bool alone = end - first == 1 && !mirrored;
        for (int i = first; i < end; i++) {
            const ChunkBounds& bounds = mesh.bounds[i];
            Vec3 world = placed ? bounds.center : TransformPoint(c.model, bounds.center);
            float radius = bounds.radius * c.scale;
            if (several) {
                float depth = ViewDepth(world);
                if (depth + radius < range.nearZ || depth - radius > range.farZ) {
                    visibleChunks.push_back(~i);
                    continue;
                }
                if (!alone && !SphereInRange(world, radius, visible))
                    continue;
            }
            const MeshChunk& chunk = mesh.chunks[i];
            bool hidden = (turnable && FacesAway(chunk, eye)) ||
                          (hideable && IslandHides(bounds, placed, world, radius));
            visibleChunks.push_back(hidden ? ~i : i);
        }
    }
}

// Draws the chunks found, of the kind asked for.
void DrawChunks(const Command& c, ChunkKind kind)
{
    const GpuMesh& mesh = meshes[c.mesh];
    SetVertexArrays(mesh.buffer, mesh.tangents);
    // Runs of chunks whose indices follow each other go as one draw each.
    int runFirst = 0;
    int runCount = 0;
    int runLowest = 0;
    int runHighest = 0;
    int runTransforms = 0;
    int runLast = -2;
    bool drew = false;
    auto drawRun = [&]() {
        if (runCount == 0)
            return;
        glDrawRangeElements(GL_TRIANGLES, static_cast<GLuint>(runLowest), static_cast<GLuint>(runHighest),
                            static_cast<GLsizei>(runCount), GL_UNSIGNED_SHORT, mesh.indices.data() + runFirst);
        CountDraw(runCount / 3, runCount, runTransforms);
        runCount = 0;
        runTransforms = 0;
        drew = true;
    };
    // The chunks that do not show since the run's last one.
    int gapChunks = 0;
    int gapCount = 0;
    for (int entry : visibleChunks) {
        int index = entry < 0 ? ~entry : entry;
        const MeshChunk& chunk = mesh.chunks[index];
        if (entry < 0) {
            if (runCount > 0 && index == runLast + gapChunks + 1 && gapCount + chunk.count <= BRIDGE_INDICES) {
                gapChunks++;
                gapCount += chunk.count;
            }
            continue;
        }
        if (kind != ChunkKind::ALL && chunk.ground != (kind == ChunkKind::GROUND))
            continue;
        if (index != runLast + gapChunks + 1) {
            drawRun();
        } else {
            for (int i = runLast + 1; i < index && runCount > 0; i++) {
                const MeshChunk& between = mesh.chunks[i];
                runCount += between.count;
                runTransforms += between.transforms;
                runLowest = std::min(runLowest, static_cast<int>(between.lowest));
                runHighest = std::max(runHighest, static_cast<int>(between.highest));
            }
        }
        gapChunks = 0;
        gapCount = 0;
        runLast = index;
        if (runCount == 0) {
            runFirst = chunk.first;
            runLowest = chunk.lowest;
            runHighest = chunk.highest;
        }
        runCount += chunk.count;
        runTransforms += chunk.transforms;
        runLowest = std::min(runLowest, static_cast<int>(chunk.lowest));
        runHighest = std::max(runHighest, static_cast<int>(chunk.highest));
    }
    drawRun();
    if (drew)
        frameStats.drawCalls++;
}

void PlayMesh(const Command& c, const DepthRange& range)
{
    FindChunks(c, range);
    DrawChunks(c, ChunkKind::ALL);
}

// What the sky's cube map depends on: the directions and colours SkyColor reads (the game's environment, without
// the lightning).
void SkyCubeKey(float* key)
{
    const Environment& e = skyEnvironment;
    const Vec3 values[8] = {e.sunDirection, glowDirection, e.skyZenith, e.skyMid, e.skyHorizon, e.skyHorizonSun,
                            e.sunGlow * e.sunGlowStrength, e.sunDisc};
    for (int i = 0; i < 8; i++) {
        key[i * 3 + 0] = values[i].x;
        key[i * 3 + 1] = values[i].y;
        key[i * 3 + 2] = values[i].z;
    }
}

// Rows [first, last) of one face of the sky's cube map: each texel the sky's colour in its direction (the sea's deep
// colour below the horizon, the sun's disc).
void SkyCubeRows(int face, int first, int last)
{
    const Environment& e = skyEnvironment;
    const Vec3 deepSea(0.05f, 0.13f, 0.14f);
    float night = Clamp(1.0f - (e.skyZenith.x + e.skyZenith.y + e.skyZenith.z) * 2.0f, 0.0f, 1.0f);
    Vec3 sea = deepSea * (1.0f - 0.8f * night);
    for (int j = first; j < last; j++) {
        for (int i = 0; i < SKY_CUBE_SIZE; i++) {
            float sc = (i + 0.5f) / SKY_CUBE_SIZE * 2.0f - 1.0f;
            float tc = (j + 0.5f) / SKY_CUBE_SIZE * 2.0f - 1.0f;
            // GL's cube map face layout (ARB_texture_cube_map, table 3.19).
            const Vec3 directions[6] = {Vec3(1.0f, -tc, -sc), Vec3(-1.0f, -tc, sc), Vec3(sc, 1.0f, tc),
                                        Vec3(sc, -1.0f, -tc), Vec3(sc, -tc, 1.0f), Vec3(-sc, -tc, -1.0f)};
            Vec3 d = Normalize(directions[face]);
            Vec3 c = SkyColor(e, d, asinf(Clamp(d.y, -1.0f, 1.0f)));
            if (d.y < 0.0f)
                c = Lerp(c, sea, Clamp(-d.y * 5.0f, 0.0f, 1.0f));
            if (Dot(d, e.sunDirection) > 0.9993f)
                c = Vec3(1.0f, 0.95f, 0.85f) * std::max(std::max(e.sunColor.x, e.sunColor.y), e.sunColor.z);
            skyCubeTexels[j * SKY_CUBE_SIZE + i] = PackARGB(Clamp(c.x, 0.0f, 1.0f), Clamp(c.y, 0.0f, 1.0f),
                                                            Clamp(c.z, 0.0f, 1.0f));
        }
    }
}

void UploadSkyCubeFace(int face)
{
    glActiveTextureARB(GL_TEXTURE2_ARB);
    glBindTexture(GL_TEXTURE_CUBE_MAP_ARB, skyCube);
    glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X_ARB + face, 0, GL_RGBA8, SKY_CUBE_SIZE, SKY_CUBE_SIZE, 0, GL_BGRA,
                 GL_UNSIGNED_BYTE, skyCubeTexels.data());
    glActiveTextureARB(GL_TEXTURE0_ARB);
}

// The angle the ground detail's tiles are turned by off the world's axes (so its repeat does not line up with the
// island's), and how far the rock's beds rise per metre east.
constexpr float GROUND_DETAIL_ANGLE = 0.52f;
constexpr float ROCK_BED_DIP = 0.06f;
// The wet sheen: the band above the sea it covers (fully wet below WET_FULL metres, dry from WET_DRY), its strength
// and the highlight's power.
constexpr float WET_FULL = 0.6f;
constexpr float WET_DRY = 2.8f;
constexpr float WET_SHEEN = 0.55f;
constexpr float WET_POWER = 24.0f;
// The terrain's ambient over the environment's: the occlusion (squared in the combiners) takes some of it back on open
// ground.
constexpr float TERRAIN_AMBIENT = 1.25f;
// The sky's cube map for reflections on metal and glass. Made whole the first time; after that, when the sky has
// changed by more than SKY_CUBE_CHANGE, made again a few rows a frame, one face after the other (the sky changes
// slowly: the time of day, the weather).
void BuildSkyCube()
{
    skyCubeTexels.resize(SKY_CUBE_SIZE * SKY_CUBE_SIZE);
    float key[24];
    SkyCubeKey(key);
    if (skyCube == 0) {
        glGenTextures(1, &skyCube);
        glActiveTextureARB(GL_TEXTURE2_ARB);
        glBindTexture(GL_TEXTURE_CUBE_MAP_ARB, skyCube);
        glTexParameteri(GL_TEXTURE_CUBE_MAP_ARB, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_CUBE_MAP_ARB, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_CUBE_MAP_ARB, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_CUBE_MAP_ARB, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        for (int face = 0; face < 6; face++) {
            SkyCubeRows(face, 0, SKY_CUBE_SIZE);
            UploadSkyCubeFace(face);
        }
        memcpy(skyCubeKey, key, sizeof(key));
        return;
    }
    if (skyCubeFace >= 6) {
        float change = 0.0f;
        for (int i = 0; i < 24; i++)
            change = std::max(change, fabsf(key[i] - skyCubeKey[i]));
        if (change < SKY_CUBE_CHANGE)
            return;
        memcpy(skyCubeKey, key, sizeof(key));
        skyCubeFace = 0;
        skyCubeRow = 0;
    }
    int last = std::min(skyCubeRow + SKY_CUBE_ROWS_PER_FRAME, SKY_CUBE_SIZE);
    SkyCubeRows(skyCubeFace, skyCubeRow, last);
    skyCubeRow = last;
    if (skyCubeRow < SKY_CUBE_SIZE)
        return;
    UploadSkyCubeFace(skyCubeFace);
    skyCubeFace++;
    skyCubeRow = 0;
}

// A light direction as a combiner constant for the expand mapping: 0.5 + 0.5 v.
void SetDirectionConstant(GLenum stage, GLenum constant, float x, float y, float z)
{
    const GLfloat value[4] = {0.5f + 0.5f * x, 0.5f + 0.5f * y, 0.5f + 0.5f * z, 1.0f};
    glCombinerStageParameterfvNV(stage, constant, value);
}

// The terrain's four textures and its combiners' constants: the sun in each texture's frame, the relief, the sun's
// colour and the ambient. They stay set for the terrain draws that follow, until another set-up or the next frame.
void SetTerrainTexturesAndLight(const TerrainMaterial& t, float cosine, float sine)
{
    terrainSetUp = true;
    terrainSetUpFor = t;
    const GLuint names[4] = {TextureName(t.rockDetail), TextureName(t.islandMap), TextureName(t.groundDetail),
                             TextureName(t.rockDetail)};
    for (int unit = 0; unit < 4; unit++) {
        glActiveTextureARB(GL_TEXTURE0_ARB + unit);
        glBindTexture(GL_TEXTURE_2D, names[unit]);
    }
    frameStats.stateChanges += 4;
    glActiveTextureARB(GL_TEXTURE0_ARB);
    state.texture0 = 0xFFFFFFFFu;
    state.texture1 = 0xFFFFFFFFu;
    const Vec3& sun = environment.sunDirection;
    // The sun in each texture's frame: the island map's (x east, y up, z south); the ground's (u and v turned off x
    // and z); the rock's on (x, y) and on (z, y). A shadowed face keeps the detail's bumps out of the light.
    SetDirectionConstant(GL_COMBINER0_NV, GL_CONSTANT_COLOR0_NV, sun.x, sun.y, sun.z);
    SetDirectionConstant(GL_COMBINER0_NV, GL_CONSTANT_COLOR1_NV, sun.x * cosine + sun.z * sine,
                         -sun.x * sine + sun.z * cosine, 0.0f);
    SetDirectionConstant(GL_COMBINER1_NV, GL_CONSTANT_COLOR0_NV, sun.x, sun.y, 0.0f);
    SetDirectionConstant(GL_COMBINER1_NV, GL_CONSTANT_COLOR1_NV, sun.z, sun.y, 0.0f);
    float relief = Clamp(t.relief * 0.5f, 0.0f, 1.0f);
    const GLfloat reliefValue[4] = {relief, relief, relief, 1.0f};
    glCombinerStageParameterfvNV(GL_COMBINER4_NV, GL_CONSTANT_COLOR0_NV, reliefValue);
    // Halved, as the light is until the last stage: the sun, and the ambient mostly the sky's (the ground's bounce
    // is in the occlusion's shading).
    Vec3 ambient = Lerp(environment.groundAmbient, environment.ambient, 0.85f) * TERRAIN_AMBIENT;
    const Vec3& sunColor = environment.sunColor;
    const GLfloat sunValue[4] = {std::min(sunColor.x * 0.5f, 1.0f), std::min(sunColor.y * 0.5f, 1.0f),
                                 std::min(sunColor.z * 0.5f, 1.0f), 1.0f};
    const GLfloat ambientValue[4] = {std::min(ambient.x * 0.5f, 1.0f), std::min(ambient.y * 0.5f, 1.0f),
                                     std::min(ambient.z * 0.5f, 1.0f), 1.0f};
    glCombinerStageParameterfvNV(GL_COMBINER5_NV, GL_CONSTANT_COLOR0_NV, sunValue);
    glCombinerStageParameterfvNV(GL_COMBINER5_NV, GL_CONSTANT_COLOR1_NV, ambientValue);
    // And where SetTerrainGroundStages reads them (stages whose constants SetTerrainStages does not use).
    glCombinerStageParameterfvNV(GL_COMBINER2_NV, GL_CONSTANT_COLOR0_NV, reliefValue);
    glCombinerStageParameterfvNV(GL_COMBINER3_NV, GL_CONSTANT_COLOR0_NV, sunValue);
    glCombinerStageParameterfvNV(GL_COMBINER3_NV, GL_CONSTANT_COLOR1_NV, ambientValue);
}

// The terrain: its own program, the eight-stage setup and four textures (SetTerrainStages). The light is the
// environment's sun and ambient of this frame.
void PlayTerrain(const Command& c, const DepthRange& range)
{
    const TerrainMaterial& t = c.terrain;
    SetProgram(mirrored ? Program::REFLECTED_TERRAIN : Program::TERRAIN);
    SetBlend(Blend::OPAQUE, c.depthTest);
    SetCull(true);
    SetCombiner(Combiner::TERRAIN);
    // The textures and the combiners' constants stay from the terrain draw before (the tiles follow each other).
    float cosine = cosf(GROUND_DETAIL_ANGLE);
    float sine = sinf(GROUND_DETAIL_ANGLE);
    bool setUp = terrainSetUp && terrainSetUpFor.islandMap == t.islandMap &&
                 terrainSetUpFor.groundDetail == t.groundDetail && terrainSetUpFor.rockDetail == t.rockDetail &&
                 terrainSetUpFor.relief == t.relief;
    if (!setUp)
        SetTerrainTexturesAndLight(t, cosine, sine);
    Material constants;
    constants.tint = t.tint;
    constants.unlit = false;
    constants.specular = WET_SHEEN;
    SetDrawConstants(MatIdentity(), 1.0f, constants);
    float rockScale = 1.0f / std::max(t.rockWidth, 1.0f);
    float groundScale = 1.0f / std::max(t.groundTile, 1.0f);
    float rockHeightScale = 1.0f / std::max(t.rockHeight, 1.0f);
    SetEnv(ENV_DRAW + 9, 1.0f / std::max(t.islandSize, 1.0f), rockHeightScale, rockScale, 1e-4f);
    SetEnv(ENV_DRAW + 12, cosine * groundScale, 0.0f, sine * groundScale, ROCK_BED_DIP * rockHeightScale);
    float wetSlope = -1.0f / (WET_DRY - WET_FULL);
    SetEnv(ENV_DRAW + 13, wetSlope, 1.0f - WET_FULL * wetSlope, Clamp(t.wetness, 0.0f, 1.0f), WET_POWER);
    FindChunks(c, range);
    if (mirrored || !occlusion) {
        DrawChunks(c, ChunkKind::ALL);
        return;
    }
    bool ground = false;
    bool rocky = false;
    for (int index : visibleChunks) {
        if (index < 0)
            continue;
        bool plain = meshes[c.mesh].chunks[index].ground;
        ground = ground || plain;
        rocky = rocky || !plain;
    }
    if (rocky)
        DrawChunks(c, ChunkKind::ROCKY);
    if (!ground)
        return;
    SetCombiner(Combiner::TERRAIN_GROUND);
    DrawChunks(c, ChunkKind::GROUND);
}

// Per-pixel lit draws: their own program, the eight-stage setup and four textures (SetBumpStages).
void PlayBump(const Command& c, const DepthRange& range)
{
    const Material& m = c.material;
    SetProgram(Program::BUMP);
    SetBlend(m.blend, c.depthTest);
    SetCull(m.cullBackFaces);
    SetCombiner(Combiner::BUMP);
    const GLuint names[4] = {TextureName(m.texture), TextureName(m.normalMap), skyCube,
                             TextureName(TextureReady(m.damageMap) ? m.damageMap : whiteTexture)};
    for (int unit = 0; unit < 4; unit++) {
        glActiveTextureARB(GL_TEXTURE0_ARB + unit);
        glBindTexture(unit == 2 ? GL_TEXTURE_CUBE_MAP_ARB : GL_TEXTURE_2D, names[unit]);
    }
    frameStats.stateChanges += 4;
    glActiveTextureARB(GL_TEXTURE0_ARB);
    state.texture0 = 0xFFFFFFFFu;
    state.texture1 = 0xFFFFFFFFu;
    // The light: hemisphere ambient (its middle: the tangent frame has no "up"), the frame's flash where the draw
    // is, the sun's colour, the specular's colour.
    Vec3 center = TransformPoint(c.model, meshes[c.mesh].center);
    Vec3 sky = m.hemisphere ? m.hemisphereSky : environment.ambient;
    Vec3 ground = m.hemisphere ? m.hemisphereGround : environment.groundAmbient;
    Vec3 ambient = (sky + ground) * 0.5f;
    float flashReach = Clamp(1.0f - LengthSq(center - flashPosition) / (flashRadius * flashRadius), 0.0f, 1.0f);
    ambient = ambient + flashColor * (flashReach * flashReach);
    const Vec3& sun = environment.sunColor;
    const GLfloat ambientColor[4] = {ambient.x, ambient.y, ambient.z, 1.0f};
    const GLfloat sunColor[4] = {std::min(sun.x, 1.0f), std::min(sun.y, 1.0f), std::min(sun.z, 1.0f), 1.0f};
    const GLfloat damage[4] = {m.damage, m.damage, m.damage, 1.0f};
    float shine = Clamp(m.specular * 1.6f, 0.0f, 1.0f);
    const GLfloat specular[4] = {sunColor[0] * shine, sunColor[1] * shine, sunColor[2] * shine, 1.0f};
    const GLfloat emissive[4] = {m.emissive.x, m.emissive.y, m.emissive.z, 1.0f};
    glCombinerStageParameterfvNV(GL_COMBINER1_NV, GL_CONSTANT_COLOR0_NV, ambientColor);
    glCombinerStageParameterfvNV(GL_COMBINER1_NV, GL_CONSTANT_COLOR1_NV, sunColor);
    glCombinerStageParameterfvNV(GL_COMBINER3_NV, GL_CONSTANT_COLOR0_NV, damage);
    glCombinerStageParameterfvNV(GL_COMBINER6_NV, GL_CONSTANT_COLOR1_NV, specular);
    glCombinerParameterfvNV(GL_CONSTANT_COLOR0_NV, emissive);
    // Fog: GL's linear fog over the program's fog amount, toward the horizon in the draw's direction.
    Vec3 direction = Normalize(center - camera.position);
    Vec3 fog = SkyColor(environment, Vec3(direction.x, 0.0f, direction.z), 0.0f);
    const GLfloat fogColor[4] = {fog.x, fog.y, fog.z, 1.0f};
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_START, 0.0f);
    glFogf(GL_FOG_END, 1.0f);
    glFogfv(GL_FOG_COLOR, fogColor);
    Material constants = m;
    constants.detailScale = m.damageScale;
    constants.detailOffset = {m.reflectivity, 0.0f};
    SetDrawConstants(c.model, c.scale, constants);
    PlayMesh(c, range);
}

// The sea: its own program, the eight-stage combiner setup and four textures (SetSeaStages).
void PlaySea(const Command& c, const DepthRange& range)
{
    const SeaMaterial& sea = c.sea;
    SetProgram(Program::SEA);
    SetBlend(Blend::ALPHA, true);
    SetCull(false);
    SetCombiner(Combiner::SEA);
    const GLuint names[4] = {TextureName(TextureReady(sea.waves) ? sea.waves : waveTexture),
                             TextureName(TextureReady(sea.ripples) ? sea.ripples : waveTexture),
                             reflectionFramebuffer != 0 ? reflectionTexture : TextureName(plainSkyTexture),
                             TextureName(whiteTexture)};
    for (int unit = 0; unit < 4; unit++) {
        glActiveTextureARB(GL_TEXTURE0_ARB + unit);
        glBindTexture(GL_TEXTURE_2D, names[unit]);
    }
    frameStats.stateChanges += 4;
    glActiveTextureARB(GL_TEXTURE0_ARB);
    state.texture0 = 0xFFFFFFFFu;
    state.texture1 = 0xFFFFFFFFu;
    const Vec3& sun = environment.sunColor;
    Vec3 shine = LengthSq(environment.seaGlitter) > 0.0f ? environment.seaGlitter :
                                                           Vec3(sun.x * 0.9f, sun.y * 0.85f, sun.z * 0.75f);
    const GLfloat glitter[4] = {std::min(shine.x, 1.0f), std::min(shine.y, 1.0f), std::min(shine.z, 1.0f), 1.0f};
    glCombinerParameterfvNV(GL_CONSTANT_COLOR0_NV, glitter);
    Material water = c.material;
    water.tint = sea.tint;
    water.fogDensity = sea.fogDensity;
    water.unlit = true;
    SetDrawConstants(MatIdentity(), 1.0f, water);
    // The tint is not halved here: the sea's colour goes to the combiners as it is.
    float tint[4];
    UnpackColor(sea.tint, tint);
    SetEnv(ENV_DRAW + 4, tint[0], tint[1], tint[2], tint[3]);
    SetEnv(ENV_DRAW + 13, 0.0f, 1.0f, Clamp(sea.wetness, 0.0f, 1.0f), 0.0f);
    SetEnvMatrix(ENV_SEA, reflectionTextureMatrix);
    float time = fmodf(sea.time, 1000.0f);
    SetEnv(ENV_SEA + 4, REFLECTION_WOBBLE, time * 0.9f, time * -0.7f, REFLECTION_WOBBLE_FREQUENCY);
    SetEnv(ENV_SEA + 5, sea.wavesScale.x, sea.wavesScale.y, sea.wavesOffset.x, sea.wavesOffset.y);
    SetEnv(ENV_SEA + 6, sea.ripplesScale.x, sea.ripplesScale.y, sea.ripplesOffset.x, sea.ripplesOffset.y);
    PlayMesh(c, range);
}

// The rain: its own program over the drop buffer, blended, no depth writes (RAIN_PROGRAM).
void PlayRain(const Command& c)
{
    const Rain& rain = c.rain;
    SetProgram(Program::RAIN);
    SetBlend(Blend::ALPHA, true);
    SetCull(false);
    SetTextures(whiteTexture, NO_TEXTURE);
    // Where the drops are: they fall with `fall` from their fixed points, wrapped into the box around the camera.
    const Vec3 box(RAIN_BOX, RAIN_BOX_HEIGHT, RAIN_BOX);
    Vec3 drift = rain.fall * fmodf(rain.time, 1000.0f) - camera.position;
    SetEnv(ENV_RAIN, fmodf(drift.x / box.x, 1.0f) + 1.5f, fmodf(drift.y / box.y, 1.0f) + 1.5f,
           fmodf(drift.z / box.z, 1.0f) + 1.5f, 0.0f);
    SetEnv(ENV_RAIN + 1, box.x, box.y, box.z, 0.0f);
    // A streak is the drop's path seen from the moving camera during the exposure.
    Vec3 streak = (rain.fall - rain.viewerVelocity) * RAIN_EXPOSURE;
    float length = Length(streak);
    if (length > RAIN_LONGEST)
        streak = streak * (RAIN_LONGEST / length);
    SetEnv(ENV_RAIN + 2, streak.x, streak.y, streak.z, 0.0f);
    SetEnv(ENV_RAIN + 3, RAIN_WIDTH, RAIN_WIDTH_PER_METRE, Clamp(rain.amount, 0.0f, 1.0f), 2.0f / box.x);
    float color[4];
    UnpackColor(rain.color, color);
    SetEnv(ENV_RAIN + 4, color[0] * 0.5f, color[1] * 0.5f, color[2] * 0.5f, color[3]);
    SetVertexArrays(rainBuffer, false);
    glDrawRangeElements(GL_TRIANGLES, 0, RAIN_DROPS * 4 - 1, static_cast<GLsizei>(rainIndices.size()),
                        GL_UNSIGNED_SHORT, rainIndices.data());
    int indices = static_cast<int>(rainIndices.size());
    CountDraw(indices / 3, indices, RAIN_DROPS * 4);
    frameStats.drawCalls++;
}

void PlayCommand(const Command& c, const DepthRange& range)
{
    if (c.depthFar < range.nearZ || c.depthNear > range.farZ)
        return;
    if (c.kind == CommandKind::SEA) {
        PlaySea(c, range);
        return;
    }
    if (c.kind == CommandKind::TERRAIN) {
        PlayTerrain(c, range);
        return;
    }
    if (c.kind == CommandKind::RAIN) {
        PlayRain(c);
        return;
    }
    const Material& m = c.material;
    if (c.kind == CommandKind::MESH && !m.unlit && TextureReady(m.normalMap) && skyCube != 0 &&
        meshes[c.mesh].tangents) {
        PlayBump(c, range);
        return;
    }
    bool baked = m.unlit && m.baked && c.kind == CommandKind::MESH;
    SetProgram(baked ? Program::PROP : (m.unlit ? Program::UNLIT : Program::LIT));
    SetBlend(m.blend, c.depthTest);
    SetCull(m.cullBackFaces);
    SetTextures(m.texture, m.detail);
    SetDrawConstants(c.model, c.scale, m);
    if (c.kind == CommandKind::MESH) {
        PlayMesh(c, range);
        return;
    }
    SetVertexArrays(dynamicBuffer, false);
    if (c.kind == CommandKind::DYNAMIC) {
        const uint16_t* indices = dynamicIndices.data() + c.first;
        auto range = std::minmax_element(indices, indices + c.count);
        glDrawRangeElements(GL_TRIANGLES, *range.first, *range.second, static_cast<GLsizei>(c.count),
                            GL_UNSIGNED_SHORT, indices);
        // (Not worth counting its cache's misses each frame: about one vertex a triangle.)
        CountDraw(c.count / 3, c.count, c.count / 3);
    } else if (c.kind == CommandKind::SKY) {
        glDrawRangeElements(GL_TRIANGLES, c.first, c.first + SKY_VERTICES - 1, static_cast<GLsizei>(skyIndices.size()),
                            GL_UNSIGNED_SHORT, skyIndices.data());
        int indices = static_cast<int>(skyIndices.size());
        static const int transforms = CountVertexTransforms(skyIndices.data(), indices, POST_TRANSFORM_CACHE);
        CountDraw(indices / 3, indices, transforms);
    } else {
        glDrawArrays(GL_QUADS, c.first, c.count);
        CountDraw(c.count / 2, 0, c.count);
    }
    frameStats.drawCalls++;
}

// Counters of a stretch of playback (Measure), to add to its stage's.
struct Measurement {
    uint64_t start = 0;
    int glDraws = 0;
    int triangles = 0;
    int indices = 0;
    int vertices = 0;
    float vertexMs = 0.0f;
    int stateChanges = 0;
    int constants = 0;
};

// Starts measuring what is sent from now on for `stage`. With GPU profiling the GPU finishes what came before first
// and an occlusion query counts the pixels.
Measurement BeginMeasure(Stage stage)
{
    playingStage = stage;
    if (gpuProfile) {
        glFinish();
        glBeginQueryARB(GL_SAMPLES_PASSED_ARB, profileQuery);
    }
    Measurement m;
    m.glDraws = frameStats.glDraws;
    m.triangles = frameStats.triangles;
    m.indices = frameStats.indices;
    m.vertices = frameStats.vertices;
    m.vertexMs = frameStats.vertexMs;
    m.stateChanges = frameStats.stateChanges;
    m.constants = frameStats.constants;
    m.start = SDL_GetTicksNS();
    return m;
}

// Adds what was sent since BeginMeasure to the stage's counters (with GPU profiling, once the GPU has drawn it).
void EndMeasure(const Measurement& m, Stage stage)
{
    StageStats& counters = frameStats.stages[static_cast<int>(stage)];
    if (gpuProfile) {
        glEndQueryARB(GL_SAMPLES_PASSED_ARB);
        glFinish();
        counters.gpuMs += MillisecondsSince(m.start);
        GLuint samples = 0;
        glGetQueryObjectuivARB(profileQuery, GL_QUERY_RESULT_ARB, &samples);
        counters.pixels += static_cast<float>(samples);
    }
    counters.glDraws += frameStats.glDraws - m.glDraws;
    counters.triangles += frameStats.triangles - m.triangles;
    counters.indices += frameStats.indices - m.indices;
    counters.vertices += frameStats.vertices - m.vertices;
    counters.vertexMs += frameStats.vertexMs - m.vertexMs;
    counters.stateChanges += frameStats.stateChanges - m.stateChanges;
    counters.constants += frameStats.constants - m.constants;
    counters.ms += MillisecondsSince(m.start);
    playingStage = Stage::OTHER;
}

// PlayCommand, with what it sends added to the stage's counters.
void PlayMeasured(const Command& c, const DepthRange& range, Stage stage)
{
    Measurement m = BeginMeasure(stage);
    PlayCommand(c, range);
    EndMeasure(m, stage);
}

// The reflection camera's projection with its near plane moved onto the water (an oblique near plane), so nothing
// below the sea is mirrored into the sky. mirroredView is the view of the mirrored world.
Mat4 ReflectionProjection(const Mat4& mirroredView, float nearZ, float farZ)
{
    Mat4 p = Projection(nearZ, farZ);
    // The water plane in the reflection camera's view space, its positive side being what is kept (in the
    // mirrored world, the original world's points above the sea are below y = 0).
    Vec3 a = TransformPoint(mirroredView, Vec3(0.0f, 0.0f, 0.0f));
    Vec3 b = TransformPoint(mirroredView, Vec3(1.0f, 0.0f, 0.0f));
    Vec3 c = TransformPoint(mirroredView, Vec3(0.0f, 0.0f, 1.0f));
    Vec3 kept = TransformPoint(mirroredView, Vec3(0.0f, -10.0f, 0.0f));
    Vec3 n = Normalize(Cross(b - a, c - a));
    float d = -Dot(n, a);
    if (Dot(n, kept) + d < 0.0f) {
        n = -n;
        d = -d;
    }
    // The frustum's far corner opposite the plane, in view space (clip (+-1, +-1, 1, 1)); the plane is scaled so
    // that corner keeps depth 1.
    float sx = p.m[0][0];
    float sy = p.m[1][1];
    float az = p.m[2][2];
    float bz = p.m[3][2];
    Vec4 corner = {(n.x > 0.0f ? 1.0f : -1.0f) / sx, (n.y > 0.0f ? 1.0f : -1.0f) / sy, -1.0f, (1.0f + az) / bz};
    float planeAtCorner = n.x * corner.x + n.y * corner.y + n.z * corner.z + d * corner.w;
    if (fabsf(planeAtCorner) < 1e-6f)
        return p;
    float scale = 1.0f / planeAtCorner;
    p.m[0][2] = n.x * scale;
    p.m[1][2] = n.y * scale;
    p.m[2][2] = n.z * scale;
    p.m[3][2] = d * scale;
    return p;
}

// Renders the mirrored frame into the reflection texture, and the matrix the sea reads it with.
void PlayReflection()
{
    Mat4 mirror = MatScale(Vec3(1.0f, -1.0f, 1.0f));
    Mat4 reflected = mirror * view;
    Mat4 viewProj = reflected * ReflectionProjection(reflected, NEAR_RANGE_START * 2.0f, camera.farZ);
    // Clip space to texture space: (x, y, z, w) -> s = (x + w) / 2, t = (y + w) / 2, q = w.
    Mat4 toTexture = {};
    toTexture.m[0][0] = 0.5f;
    toTexture.m[1][1] = 0.5f;
    toTexture.m[3][0] = 0.5f;
    toTexture.m[3][1] = 0.5f;
    toTexture.m[3][3] = 1.0f;
    reflectionTextureMatrix = viewProj * toTexture;
    if (reflectionFramebuffer == 0 || camera.position.y < 0.5f)
        return;

    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, reflectionFramebuffer);
    glViewport(0, 0, REFLECTION_WIDTH, REFLECTION_HEIGHT);
    Vec3 clear = environment.skyHorizon;
    glClearColor(clear.x, clear.y, clear.z, 1.0f);
    glDepthMask(GL_TRUE);
    state.blend = -1;
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    // The mirror turns the triangles' winding over.
    glFrontFace(GL_CW);
    mirrored = true;
    SetFrameConstants(Vec3(camera.position.x, -camera.position.y, camera.position.z));
    SetEnvMatrix(ENV_VIEW_PROJ, viewProj);
    DepthRange all = {0.0f, 1e30f};
    bool detail = reflectionQuality == platform::Quality::HIGH;
    for (uint16_t index : playOrder) {
        const Command& c = commands[index];
        if (c.kind == CommandKind::SEA || c.material.reflect == REFLECT_NEVER)
            continue;
        if (c.material.reflect == REFLECT_DETAIL && !detail)
            continue;
        bool mesh = c.kind == CommandKind::MESH || c.kind == CommandKind::TERRAIN;
        MeshId coarse = mesh ? meshes[c.mesh].reflectionMesh : NO_MESH;
        if (coarse != NO_MESH && meshes[coarse].ready) {
            Command reflected = c;
            reflected.mesh = coarse;
            PlayMeasured(reflected, all, Stage::REFLECTION);
            continue;
        }
        if (c.reflectionParts != c.parts) {
            Command reflected = c;
            reflected.parts = c.reflectionParts;
            PlayMeasured(reflected, all, Stage::REFLECTION);
            continue;
        }
        PlayMeasured(c, all, Stage::REFLECTION);
    }
    mirrored = false;
    glFrontFace(GL_CCW);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    glViewport(0, 0, pixelWidth, pixelHeight);
    SetFrameConstants(camera.position);
}

// The order key of an opaque mesh draw: its program and combiner set-up, then its textures and vertex buffer.
uint64_t StateKey(const Command& c)
{
    const Material& m = c.material;
    uint64_t program = 3;
    if (c.kind == CommandKind::TERRAIN)
        program = 0;
    else if (!m.unlit && TextureReady(m.normalMap) && skyCube != 0 && meshes[c.mesh].tangents)
        program = 1;
    else if (m.unlit && m.baked)
        program = 2;
    else if (m.unlit)
        program = 4;
    uint64_t detail = TextureReady(m.detail) ? 1 : 0;
    uint64_t texture = static_cast<uint64_t>(m.texture + 1) & 0xFFFF;
    uint64_t mesh = static_cast<uint64_t>(c.mesh + 1) & 0xFFFF;
    // The terrain's blocks share all their state: nearest first, so the far ones' hidden pixels fail the depth test
    // before they are shaded.
    if (c.kind == CommandKind::TERRAIN)
        mesh = static_cast<uint64_t>(std::clamp(c.depthNear * TERRAIN_ORDER_STEPS_PER_METRE, 0.0f, 65535.0f));
    return (program << 40) | (detail << 39) | (texture << 16) | mesh;
}

bool Opaque(const Command& c)
{
    if (c.background)
        return false;
    bool kind = c.kind == CommandKind::MESH || c.kind == CommandKind::TERRAIN;
    return kind && (c.material.blend == Blend::OPAQUE || c.material.blend == Blend::ALPHA_TEST);
}

// Each run of opaque mesh draws in the order of their GL state, so the state changes less often. Opaque draws write
// depth and blend nothing: their order does not change the picture.
void SortOpaqueRuns()
{
    static std::vector<uint64_t> keys;
    int count = static_cast<int>(commands.size());
    playOrder.resize(commands.size());
    keys.resize(commands.size());
    int first = 0;
    for (int i = 0; i <= count; i++) {
        bool opaque = i < count && Opaque(commands[i]);
        if (i < count)
            playOrder[i] = static_cast<uint16_t>(i);
        if (opaque) {
            keys[i] = StateKey(commands[i]);
            continue;
        }
        // (Equal keys keep the order they were recorded in.)
        std::sort(playOrder.begin() + first, playOrder.begin() + i, [](uint16_t a, uint16_t b) {
            return keys[a] < keys[b] || (keys[a] == keys[b] && a < b);
        });
        first = i + 1;
    }
}

void PlayScene()
{
    SortOpaqueRuns();
    BuildSkyCube();
    terrainSetUp = false;
    bool hasSea = false;
    for (const Command& c : commands)
        hasSea = hasSea || c.kind == CommandKind::SEA;
    // The ground is drawn as far as its fog lets it be seen; nothing beyond that hides anything.
    if (occlusion && horizonReady.load(std::memory_order_acquire))
        horizon.Begin(camera.position, std::min(VisibleRange(Material()).farthest, camera.farZ) * 0.95f);
    else
        horizon.End();
    // (No reflection while the start's transition draws into its target: the loading reel has no sea, and the
    // reflection pass ends by binding the window.)
    if (hasSea && startTransition == nullptr) {
        BeginPass("reflection");
        PlayReflection();
    }
    // The two depth ranges share the depth buffer, the near one in its front part: the near range's opaque draws go
    // first, so whatever of the far range they hide fails the depth test before it is shaded; then the far range
    // (its opaque draws, the sky behind them where they left the buffer clear, the rest as recorded), then the
    // near range's other draws over it.
    const DepthRange far = {RANGE_SPLIT * RANGE_OVERLAP, camera.farZ};
    const DepthRange near = {NEAR_RANGE_START, RANGE_SPLIT};
    Mat4 farViewProj = view * Projection(far.nearZ, far.farZ);
    Mat4 nearViewProj = view * Projection(near.nearZ, near.farZ);
    BeginPass("opaque");
    glDepthRange(0.0, NEAR_DEPTH_SHARE);
    SetEnvMatrix(ENV_VIEW_PROJ, nearViewProj);
    for (uint16_t index : playOrder) {
        const Command& c = commands[index];
        if (Opaque(c))
            PlayMeasured(c, near, c.stage);
    }
    glDepthRange(NEAR_DEPTH_SHARE, 1.0);
    SetEnvMatrix(ENV_VIEW_PROJ, farViewProj);
    for (uint16_t index : playOrder) {
        const Command& c = commands[index];
        if (Opaque(c))
            PlayMeasured(c, far, c.stage);
    }
    // The sky's depth just short of the far plane: clip z = w x SKY_DEPTH, behind everything drawn.
    BeginPass("sky");
    Mat4 sky = farViewProj;
    for (int row = 0; row < 4; row++)
        sky.m[row][2] = sky.m[row][3] * SKY_DEPTH;
    SetEnvMatrix(ENV_VIEW_PROJ, sky);
    for (uint16_t index : playOrder) {
        const Command& c = commands[index];
        if (!c.background)
            continue;
        Command behind = c;
        behind.depthTest = true;
        PlayMeasured(behind, far, c.stage);
    }
    BeginPass("blended");
    SetEnvMatrix(ENV_VIEW_PROJ, farViewProj);
    for (uint16_t index : playOrder) {
        const Command& c = commands[index];
        if (!Opaque(c) && !c.background)
            PlayMeasured(c, far, c.stage);
    }
    glDepthRange(0.0, NEAR_DEPTH_SHARE);
    SetEnvMatrix(ENV_VIEW_PROJ, nearViewProj);
    for (uint16_t index : playOrder) {
        const Command& c = commands[index];
        if (!Opaque(c) && !c.background)
            PlayMeasured(c, near, c.stage);
    }
    glDepthRange(0.0, 1.0);
    EndPass();
}

void PlayOverlay()
{
    if (overlay.empty())
        return;
    SetCull(false);
    SetVertexArrays(dynamicBuffer, false);
    for (const OverlayBatch& batch : overlay) {
        Measurement m = BeginMeasure(batch.stage);
        SetBlend(batch.blend, false);
        if (batch.lens) {
            // The drop texture x the frame's image: the sea's mirrored render of this frame (or the plain sky).
            SetProgram(Program::LENS);
            SetTextures(batch.texture, whiteTexture);
            GLuint frame = reflectionFramebuffer != 0 ? reflectionTexture : TextureName(plainSkyTexture);
            glActiveTextureARB(GL_TEXTURE1_ARB);
            glBindTexture(GL_TEXTURE_2D, frame);
            glActiveTextureARB(GL_TEXTURE0_ARB);
            state.texture1 = frame;
        } else {
            SetProgram(Program::SCREEN);
            SetTextures(batch.texture, NO_TEXTURE);
        }
        glDrawArrays(GL_QUADS, batch.first, batch.count);
        frameStats.drawCalls++;
        CountDraw(batch.count / 2, 0, batch.count);
        EndMeasure(m, batch.stage);
    }
}

// --- 2D batching

// A rectangle of the overlay (units).
struct OverlayBox {
    float x0 = 1e30f;
    float y0 = 1e30f;
    float x1 = -1e30f;
    float y1 = -1e30f;
};

OverlayBox BoxOf(const OverlayBatch& batch)
{
    OverlayBox box;
    for (int i = batch.first; i < batch.first + batch.count; i++) {
        const Vertex& v = dynamicVertices[i];
        box.x0 = std::min(box.x0, v.px);
        box.y0 = std::min(box.y0, v.py);
        box.x1 = std::max(box.x1, v.px);
        box.y1 = std::max(box.y1, v.py);
    }
    return box;
}

bool Overlap(const OverlayBox& a, const OverlayBox& b)
{
    return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1;
}

OverlayBox Union(const OverlayBox& a, const OverlayBox& b)
{
    return {std::min(a.x0, b.x0), std::min(a.y0, b.y0), std::max(a.x1, b.x1), std::max(a.y1, b.y1)};
}

// The overlay in fewer batches, the picture unchanged: a batch moves up into the latest batch before it with the same
// texture, blend and program when nothing drawn in between overlaps it (blending only mixes what overlaps). The
// batches' quads are copied in their new order to the end of the dynamic vertices.
void MergeOverlayBatches()
{
    if (overlay.size() < 3)
        return;
    std::vector<OverlayBatch> merged;
    std::vector<OverlayBox> boxes;
    std::vector<std::vector<int>> members;
    int vertices = 0;
    for (int i = 0; i < static_cast<int>(overlay.size()); i++) {
        const OverlayBatch& batch = overlay[i];
        OverlayBox box = BoxOf(batch);
        vertices += batch.count;
        int target = -1;
        for (int k = static_cast<int>(merged.size()) - 1; k >= 0; k--) {
            const OverlayBatch& before = merged[k];
            if (before.texture == batch.texture && before.blend == batch.blend && before.lens == batch.lens) {
                target = k;
                break;
            }
            if (Overlap(boxes[k], box))
                break;
        }
        if (target < 0) {
            merged.push_back(batch);
            boxes.push_back(box);
            members.push_back({i});
            continue;
        }
        boxes[target] = Union(boxes[target], box);
        members[target].push_back(i);
    }
    if (merged.size() == overlay.size())
        return;
    int first = 0;
    if (AllocDynamic(vertices, first) == nullptr)
        return;
    for (size_t k = 0; k < merged.size(); k++) {
        merged[k].first = first;
        merged[k].count = 0;
        for (int i : members[k]) {
            const OverlayBatch& source = overlay[i];
            std::copy(dynamicVertices.begin() + source.first, dynamicVertices.begin() + source.first + source.count,
                      dynamicVertices.begin() + first);
            first += source.count;
            merged[k].count += source.count;
        }
    }
    overlay.swap(merged);
}

// An overlay quad from its four corners (clockwise from the top left) and their texture coordinates.
void Quad2DCorners(TextureId texture, Blend blend, const Vec2* corners, const Vec2* uvs, uint32_t color)
{
    int first = 0;
    Vertex* v = AllocDynamic(4, first);
    if (v == nullptr)
        return;
    bool extend = !overlay.empty() && overlay.back().texture == texture && overlay.back().blend == blend &&
                  overlay.back().first + overlay.back().count == first;
    if (extend) {
        overlay.back().count += 4;
    } else {
        OverlayBatch batch;
        batch.texture = texture;
        batch.blend = blend;
        batch.first = first;
        batch.count = 4;
        overlay.push_back(batch);
    }
    for (int i = 0; i < 4; i++)
        SetVertex(v[i], Vec3(corners[i].x, corners[i].y, 0.0f), uvs[i].x, uvs[i].y, color);
}

void Quad2D(TextureId texture, Blend blend, float x, float y, float w, float h, float u0, float v0, float u1,
            float v1, uint32_t color)
{
    const Vec2 corners[4] = {{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}};
    const Vec2 uvs[4] = {{u0, v0}, {u1, v0}, {u1, v1}, {u0, v1}};
    Quad2DCorners(texture, blend, corners, uvs, color);
}

// --- Start-up

// The mode to open: the settings' one when the console offers it, else 720p, else 480p (never 1080i: VideoModeOffered).
platform::VideoMode ChooseMode(platform::VideoMode wanted)
{
    if (platform::VideoModeOffered(wanted))
        return wanted;
    if (platform::VideoModeOffered(platform::VideoMode::P720))
        return platform::VideoMode::P720;
    return platform::VideoMode::P480;
}

bool OpenWindow(platform::VideoMode mode)
{
    // 16-bit colour (R5G6B5, which the GPU dithers: GL_DITHER is on by default): half the memory traffic of 32-bit
    // for every pixel drawn or blended. Depth is 24 bits with 8 of stencil (Z24S8): the NV2A culls hidden pixels
    // before shading them (Z-cull) only on a 24-bit depth buffer (XODK's PERFORMANCE.md section 4; with Z16 XODK
    // turns the culling off, as Z16 culls pixels of equal depth). The scene draws its opaque parts nearest first and
    // the sky last for it. The stencil is never drawn; it costs 1.75 MB more than Z16 at 720p.
    SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 5);
    SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 6);
    SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 5);
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    // Triple buffering.
    SDL_SetHint(SDL_HINT_VIDEO_DOUBLE_BUFFER, "0");
    // Every draw reads a vertex buffer object, so the staging ring for client arrays is never used: 512 KB of it
    // instead of the default 2 MB gives the GPU heap 1.5 MB back (XODK's PERFORMANCE.md section 11).
    SDL_SetHint("XODK_GL_STAGING_BYTES", STAGING_BYTES);
#ifdef REDBABOON_PUSH_BUFFER_KB
    // A larger push buffer, so the processor can build the next frame while the GPU draws this one.
    if (!xodk::graphics::gpu::SetPushBufferSize(static_cast<size_t>(REDBABOON_PUSH_BUFFER_KB) * 1024))
        platform::Log("RedBaboon: the push buffer size was refused");
#endif
    int index = static_cast<int>(mode);
    window = SDL_CreateWindow("RedBaboon Remastered", MODE_WIDTHS[index], MODE_HEIGHTS[index], SDL_WINDOW_OPENGL);
    context = window != nullptr ? SDL_GL_CreateContext(window) : nullptr;
    if (context == nullptr) {
        char line[160];
        snprintf(line, sizeof(line), "render: no %s window or GL context: %s", MODE_NAMES[index], SDL_GetError());
        Log(line);
        if (window != nullptr)
            SDL_DestroyWindow(window);
        window = nullptr;
        return false;
    }
    SDL_GL_SetSwapInterval(1);
    SDL_GetWindowSizeInPixels(window, &pixelWidth, &pixelHeight);
    videoMode = mode;
    bool widescreen = SDL_GetBooleanProperty(SDL_GetDisplayProperties(SDL_GetPrimaryDisplay()),
                                             "XODK.display.widescreen", false);
    // HD modes are 16:9; 480p is 4:3 unless the console is set to widescreen (then anamorphic 16:9).
    bool wide = mode != platform::VideoMode::P480 || widescreen;
    aspect = wide ? 16.0f / 9.0f : 4.0f / 3.0f;
    overlayWidth = static_cast<int>(OVERLAY_HEIGHT * aspect + 0.5f);
    bool interlaced = SDL_GetBooleanProperty(SDL_GetDisplayProperties(SDL_GetPrimaryDisplay()),
                                             "XODK.display.interlaced", false);
    char line[160];
    snprintf(line, sizeof(line), "render: %s, %d x %d %s, 16-bit colour, Z24S8, %s, overlay %d x %d, framebuffers %u KB",
             MODE_NAMES[index], pixelWidth, pixelHeight, interlaced ? "interlaced" : "progressive",
             wide ? "16:9" : "4:3", overlayWidth, OVERLAY_HEIGHT,
             static_cast<unsigned>(xodk::graphics::gpu::GetFramebufferBytes() / 1024));
    Log(line);
    return true;
}

void SetUpGl()
{
    glViewport(0, 0, pixelWidth, pixelHeight);
    glEnable(GL_VERTEX_PROGRAM_ARB);
    glEnable(GL_DITHER);
    glDepthFunc(GL_LEQUAL);
    glFrontFace(GL_CCW);
    glCullFace(GL_BACK);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glActiveTextureARB(GL_TEXTURE0_ARB);
    glEnable(GL_TEXTURE_2D);
    glGenBuffersARB(1, &dynamicBuffer);
}

// Logs a frame that took longer than SLOW_FRAME_MS (at most MAX_SLOW_FRAME_LOGS times).
void LogSlowFrame()
{
    if (lastFrameEnd == 0 || slowFrameLogs >= MAX_SLOW_FRAME_LOGS || framesSinceUpload < SLOW_FRAME_QUIET_FRAMES)
        return;
    float frameMs = MillisecondsSince(lastFrameEnd);
    if (frameMs < SLOW_FRAME_MS)
        return;
    slowFrameLogs++;
    char line[200];
    snprintf(line, sizeof(line), "render: slow frame %d ms (submit %d, swap %d ms): %d draws, %d tris",
             static_cast<int>(frameMs), static_cast<int>(frameStats.submitMs), static_cast<int>(frameStats.gpuWaitMs),
             frameStats.drawCalls, frameStats.triangles);
    Log(line);
}

} // namespace

// --- Resources

TextureId CreateTexture(const ImageData& image, bool mipmaps, bool wrap, bool compressAlpha, bool alphaWeighted,
                        bool blendMips)
{
    LoadTimer timer(loadTextureMs);
    framesSinceUpload = 0;
    // Big textures are kept as S3TC blocks (the GL compresses them on upload): opaque ones as DXT1, an eighth of
    // A8R8G8B8, and those asked for with their alpha as DXT5, a quarter. Less memory and less texture bandwidth.
    GLenum internalFormat = GL_RGBA8;
    if (image.width >= COMPRESS_FROM && image.height >= COMPRESS_FROM) {
        bool opaque = true;
        for (uint32_t pixel : image.pixels) {
            if ((pixel >> 24) != 0xFF) {
                opaque = false;
                break;
            }
        }
        if (opaque)
            internalFormat = GL_COMPRESSED_RGB_S3TC_DXT1_EXT;
        else if (compressAlpha)
            internalFormat = GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
    }
    GLenum mipFilter = blendMips ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR_MIPMAP_NEAREST;
    TextureId id = PrepareTexture(image, mipmaps, wrap, mipmaps ? mipFilter : GL_LINEAR, GL_LINEAR,
                                  internalFormat, alphaWeighted);
    if (std::this_thread::get_id() == glThread)
        ServicePending(1e9f);
    return id;
}

void DestroyTexture(TextureId texture)
{
    if (texture < 0 || texture >= MAX_TEXTURES)
        return;
    {
        // One not uploaded yet just leaves the queue.
        std::lock_guard<std::mutex> lock(uploadMutex);
        auto pending = std::find(pendingTextures.begin(), pendingTextures.end(), texture);
        if (pending != pendingTextures.end()) {
            pendingTextures.erase(pending);
            for (const std::vector<uint32_t>& level : textures[texture].levels)
                pendingBytes -= std::min(pendingBytes, level.size() * 4);
            std::vector<std::vector<uint32_t>>().swap(textures[texture].levels);
            return;
        }
    }
    GpuTexture& t = textures[texture];
    if (!t.ready)
        return;
    // The GPU may still be reading it for the last frame.
    glFinish();
    glDeleteTextures(1, &t.name);
    t.name = 0;
    t.ready = false;
    textureBytes -= std::min(textureBytes, t.storedBytes);
    t.storedBytes = 0;
}

// A mesh with parts; groundOnly: a terrain's triangles without rock (one each, or empty), in chunks of their own.
static MeshId CreateMesh(const MeshData& mesh, bool tangents, const std::vector<int>& partStarts,
                         const std::vector<uint8_t>& groundOnly);

MeshId CreateMesh(const MeshData& mesh, bool tangents)
{
    return CreateMesh(mesh, tangents, std::vector<int>{0});
}

MeshId CreateMesh(const MeshData& mesh, bool tangents, const std::vector<int>& partStarts)
{
    return CreateMesh(mesh, tangents, partStarts, std::vector<uint8_t>());
}

MeshId CreateTerrainMesh(const MeshData& mesh, const std::vector<int>& partStarts,
                         const std::vector<uint8_t>& groundOnly)
{
    return CreateMesh(mesh, false, partStarts, groundOnly);
}

static MeshId CreateMesh(const MeshData& mesh, bool tangents, const std::vector<int>& partStarts,
                         const std::vector<uint8_t>& groundOnly)
{
    LoadTimer timer(loadMeshMs);
    framesSinceUpload = 0;
    if (mesh.vertices.empty() || mesh.indices.empty() || mesh.vertices.size() > 65535)
        return NO_MESH;
    GpuMesh m;
    m.tangents = tangents;
    if (tangents) {
        std::vector<MeshVertex> withTangents;
        ComputeTangents(mesh, withTangents);
        const uint8_t* bytes = reinterpret_cast<const uint8_t*>(withTangents.data());
        m.vertices.assign(bytes, bytes + withTangents.size() * sizeof(MeshVertex));
    } else {
        const uint8_t* bytes = reinterpret_cast<const uint8_t*>(mesh.vertices.data());
        m.vertices.assign(bytes, bytes + mesh.vertices.size() * sizeof(Vertex));
    }
    std::vector<uint16_t> all(mesh.indices.begin(), mesh.indices.begin() + mesh.indices.size() / 3 * 3);
    BoundingSphere(mesh.vertices, all, m.center, m.radius);
    m.indices.reserve(all.size());
    int parts = std::min(static_cast<int>(partStarts.size()), MAX_PARTS);
    for (int part = 0; part < parts; part++) {
        int from = std::clamp(partStarts[part] / 3 * 3, 0, static_cast<int>(all.size()));
        int to = part + 1 < parts ? std::clamp(partStarts[part + 1] / 3 * 3, from, static_cast<int>(all.size())) :
                                    static_cast<int>(all.size());
        if (to <= from)
            continue;
        std::vector<std::vector<uint16_t>> chunks;
        size_t rockyChunks = 0;
        if (!groundOnly.empty()) {
            std::vector<uint16_t> kinds[2];
            for (int i = from; i < to; i += 3)
                kinds[groundOnly[i / 3] != 0 ? 1 : 0].insert(kinds[groundOnly[i / 3] != 0 ? 1 : 0].end(),
                                                             all.begin() + i, all.begin() + i + 3);
            for (int kind = 0; kind < 2; kind++) {
                if (!kinds[kind].empty()) {
                    std::vector<std::vector<uint16_t>> split = SplitIntoChunks(mesh.vertices, kinds[kind]);
                    chunks.insert(chunks.end(), split.begin(), split.end());
                }
                if (kind == 0)
                    rockyChunks = chunks.size();
            }
        } else {
            std::vector<uint16_t> partIndices(all.begin() + from, all.begin() + to);
            chunks = SplitIntoChunks(mesh.vertices, partIndices);
            rockyChunks = chunks.size();
        }
        for (size_t made = 0; made < chunks.size(); made++) {
            std::vector<uint16_t>& indices = chunks[made];
            MeshChunk chunk;
            chunk.ground = made >= rockyChunks;
            FacingCone(mesh.vertices, indices, chunk.facing, chunk.facingCosine, chunk.facingSine);
            BoundingSphere(mesh.vertices, indices, chunk.center, chunk.radius);
            OptimizeTriangleOrder(indices, static_cast<int>(mesh.vertices.size()));
            ChunkBounds bounds = {chunk.center, chunk.radius, 0.0f, 1e9f, -1e9f};
            for (uint16_t index : indices) {
                const Vertex& v = mesh.vertices[index];
                float dx = v.px - chunk.center.x;
                float dz = v.pz - chunk.center.z;
                // (A terrain vertex keeps its next level's height in u.)
                float other = groundOnly.empty() ? v.py : v.u;
                bounds.across = std::max(bounds.across, sqrtf(dx * dx + dz * dz));
                bounds.bottom = std::min(bounds.bottom, std::min(v.py, other));
                bounds.top = std::max(bounds.top, std::max(v.py, other));
            }
            auto range = std::minmax_element(indices.begin(), indices.end());
            chunk.lowest = *range.first;
            chunk.highest = *range.second;
            chunk.first = static_cast<int>(m.indices.size());
            chunk.count = static_cast<int>(indices.size());
            chunk.part = part;
            chunk.transforms = CountVertexTransforms(indices.data(), static_cast<int>(indices.size()),
                                                     POST_TRANSFORM_CACHE);
            chunk.alone = chunks.size() == 1;
            m.indices.insert(m.indices.end(), indices.begin(), indices.end());
            m.chunks.push_back(chunk);
            m.bounds.push_back(bounds);
        }
    }
    int partsMade = m.chunks.empty() ? 0 : m.chunks.back().part + 1;
    m.partFirst.assign(static_cast<size_t>(partsMade) + 1, static_cast<int>(m.chunks.size()));
    for (int i = static_cast<int>(m.chunks.size()) - 1; i >= 0; i--)
        m.partFirst[m.chunks[i].part] = i;
    // (A part without triangles starts where the next one does.)
    for (int part = partsMade - 1; part >= 0; part--)
        m.partFirst[part] = std::min(m.partFirst[part], m.partFirst[part + 1]);
    MeshId id = NO_MESH;
    WaitForUploads();
    {
        std::lock_guard<std::mutex> lock(uploadMutex);
        if (meshCount >= MAX_MESHES)
            return NO_MESH;
        id = meshCount++;
        pendingBytes += m.vertices.size();
        meshes[id] = std::move(m);
        pendingMeshes.push_back(id);
    }
    if (std::this_thread::get_id() == glThread)
        ServicePending(1e9f);
    return id;
}

void SetReflectionMesh(MeshId mesh, MeshId coarse)
{
    std::lock_guard<std::mutex> lock(uploadMutex);
    if (mesh >= 0 && mesh < meshCount && coarse >= 0 && coarse < meshCount)
        meshes[mesh].reflectionMesh = coarse;
}

void ServiceUploads(float milliseconds)
{
    ServicePending(milliseconds);
}

int PendingUploads()
{
    std::lock_guard<std::mutex> lock(uploadMutex);
    return static_cast<int>(pendingTextures.size() + pendingMeshes.size());
}

// --- Frame set-up

void BeginFrame(const Camera& cam, const Environment& env)
{
    // The resources' preparation time, once whatever was made has reached the GPU (not every loading frame).
    int resources = textureCount + meshCount;
    static uint64_t lastResourceLog = 0;
    uint64_t now = SDL_GetTicksNS();
    if (resources != loggedResources && PendingUploads() == 0 && now - lastResourceLog > 1000000000ull) {
        lastResourceLog = now;
        char line[128];
        snprintf(line, sizeof(line), "render: CreateTexture %d textures %d ms, CreateMesh %d meshes %d ms",
                 textureCount, static_cast<int>(loadTextureMs), meshCount, static_cast<int>(loadMeshMs));
        Log(line);
        loggedResources = resources;
    }
    camera = cam;
    environment = env;
    environment.sunDirection = Normalize(env.sunDirection);
    sunFlat = Normalize(Vec3(environment.sunDirection.x, 0.0f, environment.sunDirection.z));
    if (LengthSq(sunFlat) < 0.5f)
        sunFlat = Vec3(0.0f, 0.0f, 1.0f);
    glowDirection = LengthSq(env.glowDirection) > 0.01f ? Normalize(env.glowDirection) : environment.sunDirection;
    glowFlat = Normalize(Vec3(glowDirection.x, 0.0f, glowDirection.z));
    if (LengthSq(glowFlat) < 0.5f)
        glowFlat = sunFlat;
    skyEnvironment = environment;
    // A lightning flash lights the whole scene for the frame: the sky, the fog, the ambient and the baked light.
    if (env.lightning > 0.0f) {
        Vec3 flash = LIGHTNING_COLOR * env.lightning;
        environment.skyZenith += flash * 0.35f;
        environment.skyMid += flash * 0.45f;
        environment.skyHorizon += flash * 0.5f;
        environment.skyHorizonSun += flash * 0.5f;
        environment.ambient += flash * 0.7f;
        environment.groundAmbient += flash * 0.35f;
        environment.unlitLight += flash * 0.8f;
    }
    commands.clear();
    overlay.clear();
    dynamicVertices.clear();
    dynamicIndices.clear();
    frameStats = FrameStats();
    frameOpen = true;
    currentStage = Stage::OTHER;
    flashColor = Vec3();

    view = MatView(camera.position, camera.rotation);
    viewProjClip = view * Projection(camera.nearZ, camera.farZ);
    ExtractFrustum(viewProjClip);
    cameraRight = QuatRight(camera.rotation);
    cameraUp = QuatUp(camera.rotation);
    cameraForward = QuatForward(camera.rotation);
}

// A sprite facing the camera in a direction of the sky, `halfAngle` big, as a dome-following command.
void SkySprite(const Command& dome, const Vec3& direction, float halfAngle, TextureId texture, const Vec3& color)
{
    int first = 0;
    Vertex* v = AllocDynamic(4, first);
    if (v == nullptr)
        return;
    float radius = camera.farZ * 0.5f;
    Vec3 d = Normalize(direction);
    Vec3 center = d * radius;
    Vec3 side = Normalize(Cross(d, Vec3(0.0f, 1.0f, 0.0f)));
    if (LengthSq(side) < 0.5f)
        side = Vec3(1.0f, 0.0f, 0.0f);
    Vec3 up = Cross(side, d);
    float half = radius * tanf(halfAngle);
    uint32_t packed = PackARGB(Clamp(color.x, 0.0f, 1.0f), Clamp(color.y, 0.0f, 1.0f), Clamp(color.z, 0.0f, 1.0f));
    SetVertex(v[0], center - side * half + up * half, 0.0f, 0.0f, packed);
    SetVertex(v[1], center + side * half + up * half, 1.0f, 0.0f, packed);
    SetVertex(v[2], center + side * half - up * half, 1.0f, 1.0f, packed);
    SetVertex(v[3], center - side * half - up * half, 0.0f, 1.0f, packed);
    Command sprite = dome;
    sprite.kind = CommandKind::QUADS;
    sprite.first = first;
    sprite.count = 4;
    sprite.material.texture = texture;
    sprite.material.blend = Blend::ADDITIVE;
    commands.push_back(sprite);
}

void DrawSky()
{
    int first = 0;
    Vertex* v = AllocDynamic(SKY_VERTICES, first);
    if (v == nullptr)
        return;
    float radius = camera.farZ * 0.5f;
    for (int i = 0; i < SKY_VERTICES; i++) {
        Vec3 c = SkyColor(environment, skyDirections[i], skyElevations[i]);
        SetVertex(v[i], skyDirections[i] * radius, 0.5f, 0.5f, PackARGB(c.x, c.y, c.z));
    }

    // The dome, the stars, the sun and the moon follow the camera; they are in the far range only and need no depth
    // test.
    const Environment& e = environment;
    Command dome;
    dome.kind = CommandKind::SKY;
    dome.first = first;
    dome.depthTest = false;
    dome.depthNear = radius;
    dome.depthFar = radius;
    dome.model = MatTranslate(camera.position);
    dome.material.unlit = true;
    dome.material.fog = false;
    dome.material.cullBackFaces = false;
    dome.material.texture = whiteTexture;
    dome.material.environmentLight = false;
    dome.background = true;
    commands.push_back(dome);
    if (e.stars > 0.01f && starMesh != NO_MESH && meshes[starMesh].ready) {
        Command stars = dome;
        stars.kind = CommandKind::MESH;
        stars.mesh = starMesh;
        stars.scale = 1.0f;
        stars.material.texture = starTexture;
        stars.material.blend = Blend::ADDITIVE;
        stars.material.tint = PackARGB(1.0f, 1.0f, 1.0f, Clamp(e.stars, 0.0f, 1.0f));
        stars.material.reflect = REFLECT_NEVER;
        commands.push_back(stars);
    }
    Vec3 sunDirection = LengthSq(e.sunDiscDirection) > 0.01f ? e.sunDiscDirection : e.sunDirection;
    if (e.sunDisc.x + e.sunDisc.y + e.sunDisc.z > 0.01f)
        SkySprite(dome, sunDirection, SUN_SPRITE_HALF_ANGLE, sunTexture, e.sunDisc);
    if (e.moonColor.x + e.moonColor.y + e.moonColor.z > 0.01f)
        SkySprite(dome, e.moonDirection, MOON_SPRITE_HALF_ANGLE, moonTexture, e.moonColor);
}

// --- Frame statistics

void SetStage(Stage stage)
{
    currentStage = stage;
}

const char* StageName(Stage stage)
{
    static constexpr const char* NAMES[STAGE_COUNT] = {
        "other", "sky", "clouds", "terrain", "sea", "props", "palms", "planes_near", "planes_mid", "planes_far",
        "plane_parts", "zeppelin", "objects", "particles", "lights", "weather", "shadows", "hud", "reflection",
    };
    int index = static_cast<int>(stage);
    return index >= 0 && index < STAGE_COUNT ? NAMES[index] : "?";
}

Stage PlayingStage()
{
    return playingStage;
}

void SetTerrainOccluder(const float* heights, int resolution, float size, float halfDistance, float quarterDistance,
                        float push)
{
    // (A height blends into the next level's over the last TERRAIN_MORPH_SHARE of its own level's distance.)
    TerrainOccluder occluder;
    occluder.heights = heights;
    occluder.resolution = resolution;
    occluder.size = size;
    occluder.halfDistance = halfDistance * (1.0f - TERRAIN_MORPH_SHARE);
    occluder.quarterDistance = quarterDistance * (1.0f - TERRAIN_MORPH_SHARE);
    occluder.push = push;
    horizon.SetTerrain(occluder);
    horizonReady.store(true, std::memory_order_release);
}

void SetOcclusion(bool on)
{
    occlusion = on;
}

void SetTrial(int number)
{
    trial = number;
}

void SetGpuProfile(bool on)
{
    gpuProfile = on && profileQuery != 0;
}

bool GpuProfile()
{
    return gpuProfile;
}

// --- 3D drawing

void DrawMesh(MeshId id, const Mat4& model, const Material& material, uint32_t parts)
{
    if (id < 0 || id >= MAX_MESHES || !meshes[id].ready)
        return;
    const GpuMesh& mesh = meshes[id];
    float scale = LargestScale(model);
    DistanceRange range = VisibleRange(material);
    if (!PartVisible(model, mesh.center, mesh.radius * scale, range)) {
        frameStats.culled++;
        return;
    }
    Command c;
    c.kind = CommandKind::MESH;
    c.mesh = id;
    c.parts = parts;
    c.reflectionParts = parts;
    c.scale = scale;
    c.model = model;
    c.material = material;
    float depth = ViewDepth(TransformPoint(model, mesh.center));
    c.depthNear = depth - mesh.radius * scale;
    c.depthFar = depth + mesh.radius * scale;
    commands.push_back(c);
}

void DrawDynamicMesh(const Vertex* vertices, int vertexCount, const uint16_t* indices, int indexCount,
                     const Mat4& model, const Material& material)
{
    if (vertexCount <= 0 || indexCount < 3 || vertices == nullptr || indices == nullptr)
        return;
    Vec3 lo(1e30f, 1e30f, 1e30f);
    Vec3 hi(-1e30f, -1e30f, -1e30f);
    for (int i = 0; i < vertexCount; i++) {
        lo = Vec3(std::min(lo.x, vertices[i].px), std::min(lo.y, vertices[i].py), std::min(lo.z, vertices[i].pz));
        hi = Vec3(std::max(hi.x, vertices[i].px), std::max(hi.y, vertices[i].py), std::max(hi.z, vertices[i].pz));
    }
    Vec3 center = (lo + hi) * 0.5f;
    float scale = LargestScale(model);
    float radius = Length(hi - center) * scale;
    if (!PartVisible(model, center, radius, VisibleRange(material))) {
        frameStats.culled++;
        return;
    }
    int first = 0;
    Vertex* v = AllocDynamic(vertexCount, first);
    if (v == nullptr)
        return;
    std::copy(vertices, vertices + vertexCount, v);
    Command c;
    c.kind = CommandKind::DYNAMIC;
    c.first = static_cast<int>(dynamicIndices.size());
    c.count = indexCount / 3 * 3;
    for (int i = 0; i < c.count; i++)
        dynamicIndices.push_back(static_cast<uint16_t>(first + std::min<int>(indices[i], vertexCount - 1)));
    c.scale = scale;
    c.model = model;
    c.material = material;
    float depth = ViewDepth(TransformPoint(model, center));
    c.depthNear = depth - radius;
    c.depthFar = depth + radius;
    commands.push_back(c);
}

void DrawTerrain(MeshId id, const TerrainMaterial& material, uint32_t parts, uint32_t reflectionParts)
{
    if (id < 0 || id >= MAX_MESHES || !meshes[id].ready)
        return;
    if (!TextureReady(material.islandMap) || !TextureReady(material.groundDetail) ||
        !TextureReady(material.rockDetail))
        return;
    const GpuMesh& mesh = meshes[id];
    Material visibility;
    DistanceRange range = VisibleRange(visibility);
    if (!PartVisible(MatIdentity(), mesh.center, mesh.radius, range)) {
        frameStats.culled++;
        return;
    }
    Command c;
    c.kind = CommandKind::TERRAIN;
    c.mesh = id;
    c.parts = parts;
    c.reflectionParts = reflectionParts;
    c.model = MatIdentity();
    c.terrain = material;
    float depth = ViewDepth(mesh.center);
    c.depthNear = depth - mesh.radius;
    c.depthFar = depth + mesh.radius;
    commands.push_back(c);
}

void SetFlash(const Vec3& position, float radius, const Vec3& color)
{
    flashPosition = position;
    flashRadius = std::max(radius, 1.0f);
    flashColor = color;
}

void DrawSea(MeshId id, const SeaMaterial& material)
{
    if (id < 0 || id >= MAX_MESHES || !meshes[id].ready)
        return;
    const GpuMesh& mesh = meshes[id];
    Command c;
    c.kind = CommandKind::SEA;
    c.mesh = id;
    c.model = MatIdentity();
    c.material.blend = Blend::ALPHA;
    c.material.fogDensity = material.fogDensity;
    c.material.reflect = REFLECT_NEVER;
    c.material.cullBackFaces = false;
    c.sea = material;
    float depth = ViewDepth(mesh.center);
    c.depthNear = depth - mesh.radius;
    c.depthFar = depth + mesh.radius;
    commands.push_back(c);
}

void DrawBillboards(TextureId atlas, int atlasColumns, int atlasRows, const Billboard* billboards, int count,
                    Blend blend, float fog, bool environmentLight)
{
    if (count <= 0 || billboards == nullptr)
        return;
    int first = 0;
    Vertex* v = AllocDynamic(count * 4, first);
    if (v == nullptr) {
        count = (MAX_DYNAMIC_VERTICES - static_cast<int>(dynamicVertices.size())) / 4;
        v = AllocDynamic(count * 4, first);
        if (v == nullptr || count == 0)
            return;
    }
    billboardOrder.resize(count);
    billboardDepth.resize(count);
    for (int i = 0; i < count; i++) {
        billboardOrder[i] = i;
        billboardDepth[i] = ViewDepth(billboards[i].position);
    }
    if (blend == Blend::ALPHA) {
        std::sort(billboardOrder.begin(), billboardOrder.end(), [&](int a, int b) {
            return billboardDepth[a] > billboardDepth[b];
        });
    }
    int columns = std::max(atlasColumns, 1);
    int rows = std::max(atlasRows, 1);
    float du = 1.0f / columns;
    float dv = 1.0f / rows;
    float pixelAngle = 2.0f * tanf(camera.fovY * 0.5f) / OVERLAY_HEIGHT; // world size of a 480-line pixel at 1 m
    float depthNear = 1e30f;
    float depthFar = -1e30f;
    for (int i = 0; i < count; i++) {
        const Billboard& b = billboards[billboardOrder[i]];
        // Close to the camera a sprite is capped at MAX_BILLBOARD_SCREEN of the screen height and fades out
        // (a screen-filling smoke puff costs a frame's fill rate and hides everything).
        float depth = billboardDepth[billboardOrder[i]];
        float maxSize = std::max(depth, 0.0f) * pixelAngle * OVERLAY_HEIGHT * MAX_BILLBOARD_SCREEN;
        float half = std::min(b.size, maxSize) * 0.5f;
        depthNear = std::min(depthNear, depth - half);
        depthFar = std::max(depthFar, depth + half);
        float nearFade = Clamp((depth - BILLBOARD_FADE_NEAR) / (BILLBOARD_FADE_FAR - BILLBOARD_FADE_NEAR), 0.0f, 1.0f);
        uint32_t alpha = static_cast<uint32_t>((b.color >> 24) * nearFade);
        uint32_t color = (b.color & 0x00FFFFFFu) | (alpha << 24);
        float c = cosf(b.rotation) * half;
        float s = sinf(b.rotation) * half;
        Vec3 right = cameraRight * c + cameraUp * s;
        Vec3 up = cameraUp * c - cameraRight * s;
        int frame = std::max(b.frame, 0) % (columns * rows);
        float u0 = (frame % columns) * du;
        float v0 = (frame / columns) * dv;
        Vertex* q = v + i * 4;
        SetVertex(q[0], b.position - right + up, u0, v0, color);
        SetVertex(q[1], b.position + right + up, u0 + du, v0, color);
        SetVertex(q[2], b.position + right - up, u0 + du, v0 + dv, color);
        SetVertex(q[3], b.position - right - up, u0, v0 + dv, color);
    }
    RecordQuads(atlas, blend, first, count * 4, depthNear, depthFar);
    commands.back().material.fogDensity = fog;
    commands.back().material.fog = fog > 0.0f;
    commands.back().material.environmentLight = environmentLight && blend != Blend::ADDITIVE;
}

void DrawStreaks(TextureId texture, const Streak* streaks, int count, Blend blend)
{
    if (count <= 0 || streaks == nullptr)
        return;
    int first = 0;
    Vertex* v = AllocDynamic(count * 4, first);
    if (v == nullptr) {
        count = (MAX_DYNAMIC_VERTICES - static_cast<int>(dynamicVertices.size())) / 4;
        v = AllocDynamic(count * 4, first);
        if (v == nullptr || count == 0)
            return;
    }
    float pixelAngle = 2.0f * tanf(camera.fovY * 0.5f) / OVERLAY_HEIGHT;
    float depthNear = 1e30f;
    float depthFar = -1e30f;
    for (int i = 0; i < count; i++) {
        const Streak& s = streaks[i];
        Vec3 along = s.to - s.from;
        Vec3 middle = (s.from + s.to) * 0.5f;
        Vec3 side = Normalize(Cross(along, middle - camera.position));
        if (LengthSq(side) < 0.5f)
            side = cameraRight;
        // Never thinner than MIN_STREAK_PIXELS on screen, so distant tracers stay visible.
        float distance = Length(middle - camera.position);
        float width = std::max(s.width, distance * pixelAngle * MIN_STREAK_PIXELS);
        side = side * (width * 0.5f);
        float a = ViewDepth(s.from);
        float b = ViewDepth(s.to);
        depthNear = std::min(depthNear, std::min(a, b) - width);
        depthFar = std::max(depthFar, std::max(a, b) + width);
        Vertex* q = v + i * 4;
        SetVertex(q[0], s.from - side, 0.0f, 0.0f, s.color);
        SetVertex(q[1], s.from + side, 1.0f, 0.0f, s.color);
        SetVertex(q[2], s.to + side, 1.0f, 1.0f, s.color);
        SetVertex(q[3], s.to - side, 0.0f, 1.0f, s.color);
    }
    RecordQuads(texture, blend, first, count * 4, depthNear, depthFar);
}

void DrawBeams(TextureId texture, const Beam* beams, int count, Blend blend, float fog)
{
    if (count <= 0 || beams == nullptr)
        return;
    int first = 0;
    Vertex* v = AllocDynamic(count * 4, first);
    if (v == nullptr) {
        count = (MAX_DYNAMIC_VERTICES - static_cast<int>(dynamicVertices.size())) / 4;
        v = AllocDynamic(count * 4, first);
        if (v == nullptr || count == 0)
            return;
    }
    float pixelAngle = 2.0f * tanf(camera.fovY * 0.5f) / OVERLAY_HEIGHT;
    float depthNear = 1e30f;
    float depthFar = -1e30f;
    for (int i = 0; i < count; i++) {
        const Beam& b = beams[i];
        Vec3 along = b.to - b.from;
        Vec3 middle = (b.from + b.to) * 0.5f;
        Vec3 side = Normalize(Cross(along, middle - camera.position));
        if (LengthSq(side) < 0.5f)
            side = cameraRight;
        float fromWidth = std::max(b.fromWidth, Length(b.from - camera.position) * pixelAngle * MIN_STREAK_PIXELS);
        float toWidth = std::max(b.toWidth, Length(b.to - camera.position) * pixelAngle * MIN_STREAK_PIXELS);
        float a = ViewDepth(b.from);
        float c = ViewDepth(b.to);
        float widest = std::max(fromWidth, toWidth);
        depthNear = std::min(depthNear, std::min(a, c) - widest);
        depthFar = std::max(depthFar, std::max(a, c) + widest);
        Vertex* q = v + i * 4;
        SetVertex(q[0], b.from - side * (fromWidth * 0.5f), 0.0f, 0.0f, b.fromColor);
        SetVertex(q[1], b.from + side * (fromWidth * 0.5f), 1.0f, 0.0f, b.fromColor);
        SetVertex(q[2], b.to + side * (toWidth * 0.5f), 1.0f, 1.0f, b.toColor);
        SetVertex(q[3], b.to - side * (toWidth * 0.5f), 0.0f, 1.0f, b.toColor);
    }
    RecordQuads(texture, blend, first, count * 4, depthNear, depthFar);
    commands.back().material.fogDensity = fog;
    commands.back().material.fog = fog > 0.0f;
}

void DrawRain(const Rain& rain)
{
    if (rain.amount <= 0.0f || rainBuffer == 0)
        return;
    Command c;
    c.kind = CommandKind::RAIN;
    c.depthNear = 0.0f;
    c.depthFar = RAIN_BOX;
    c.material.reflect = REFLECT_NEVER;
    c.rain = rain;
    commands.push_back(c);
}

void DrawSeaGlints(float time, int count, float seaLevel)
{
    const Vec3& sun = environment.sunDirection;
    float height = camera.position.y - seaLevel;
    if (count <= 0 || height < 0.5f || sun.y < 0.05f)
        return;
    count = std::min(count, MAX_GLINTS);

    // The sun's reflection on the sea: where the ray toward the sun's mirror image meets the water. The glint path
    // runs from there toward the camera and away to the horizon, widening with distance.
    float reach = height / sun.y * sqrtf(sun.x * sun.x + sun.z * sun.z);
    Vec3 across(-sunFlat.z, 0.0f, sunFlat.x);
    float pixelAngle = 2.0f * tanf(camera.fovY * 0.5f) / OVERLAY_HEIGHT;
    Vec3 tint = LengthSq(environment.glintColor) > 0.0f ? environment.glintColor : environment.sunDisc;
    uint32_t color = PackARGB(tint.x, tint.y, tint.z);
    glints.resize(count);
    int used = 0;
    for (int i = 0; i < count; i++) {
        // Each sparkle lives GLINT_LIFE seconds, then reappears elsewhere; their phases are spread out.
        float phase = static_cast<float>(i) / count;
        float cycles = time / GLINT_LIFE + phase;
        float cycle = floorf(cycles);
        Rng rng(static_cast<uint32_t>(cycle) * 2654435761u + static_cast<uint32_t>(i) * 40503u + 1u);
        float along = 0.3f + 2.2f * rng.Uniform() * rng.Uniform();
        float side = (rng.Uniform() - 0.5f) * 0.35f * along;
        float distance = std::min(reach * along, camera.farZ * 0.8f);
        Vec3 position = Vec3(camera.position.x, seaLevel + 0.05f, camera.position.z) + sunFlat * distance +
                        across * (side * reach);
        float centre = (along - 1.0f) * 1.2f;
        float strength = expf(-centre * centre) * sinf((cycles - cycle) * PI);
        if (strength < 0.05f)
            continue;
        float range = Length(position - camera.position);
        Billboard& g = glints[used++];
        g.position = position;
        g.size = range * pixelAngle * GLINT_PIXELS * (0.6f + 0.8f * rng.Uniform());
        g.rotation = rng.Uniform() * 0.5f;
        g.color = (color & 0x00FFFFFFu) | (static_cast<uint32_t>(strength * 255.0f) << 24);
        g.frame = 0;
    }
    DrawBillboards(glintTexture, 1, 1, glints.data(), used, Blend::ADDITIVE);
}

// --- 2D overlay

int ScreenWidth()
{
    return overlayWidth;
}

int ScreenHeight()
{
    return OVERLAY_HEIGHT;
}

bool Project(const Vec3& world, float& sx, float& sy)
{
    const Mat4& m = viewProjClip;
    float x = world.x * m.m[0][0] + world.y * m.m[1][0] + world.z * m.m[2][0] + m.m[3][0];
    float y = world.x * m.m[0][1] + world.y * m.m[1][1] + world.z * m.m[2][1] + m.m[3][1];
    float w = world.x * m.m[0][3] + world.y * m.m[1][3] + world.z * m.m[2][3] + m.m[3][3];
    if (w <= 1e-4f) {
        sx = 0.0f;
        sy = 0.0f;
        return false;
    }
    sx = (x / w * 0.5f + 0.5f) * overlayWidth;
    sy = (0.5f - y / w * 0.5f) * OVERLAY_HEIGHT;
    return true;
}

void DrawRect(float x, float y, float w, float h, uint32_t color)
{
    float u = ((FONT_SOLID_CELL % FONT_COLUMNS) + 0.5f) * FONT_CELL_PIXELS / FONT_TEXTURE_WIDTH;
    float v = ((FONT_SOLID_CELL / FONT_COLUMNS) + 0.5f) * FONT_CELL_PIXELS / FONT_TEXTURE_HEIGHT;
    Quad2D(fontTexture, Blend::ALPHA, x, y, w, h, u, v, u, v, color);
}

void DrawImage(TextureId texture, float x, float y, float w, float h, float u0, float v0, float u1, float v1,
               uint32_t color, Blend blend)
{
    Quad2D(texture, blend, x, y, w, h, u0, v0, u1, v1, color);
}

void DrawImageRotated(TextureId texture, float cx, float cy, float w, float h, float angle, float u0, float v0,
                      float u1, float v1, uint32_t color, Blend blend)
{
    float c = cosf(angle);
    float s = sinf(angle);
    Vec2 corners[4];
    const float signs[4][2] = {{-1.0f, -1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f}, {-1.0f, 1.0f}};
    for (int i = 0; i < 4; i++) {
        float x = signs[i][0] * w * 0.5f;
        float y = signs[i][1] * h * 0.5f;
        corners[i] = {cx + x * c - y * s, cy + x * s + y * c};
    }
    const Vec2 uvs[4] = {{u0, v0}, {u1, v0}, {u1, v1}, {u0, v1}};
    Quad2DCorners(texture, blend, corners, uvs, color);
}

void DrawLensDrops(TextureId texture, const LensDrop* drops, int count, uint32_t highlight, Vec2 light,
                   float brightness)
{
    if (count <= 0 || drops == nullptr || !TextureReady(texture))
        return;
    int first = 0;
    Vertex* v = AllocDynamic(count * 4, first);
    if (v == nullptr)
        return;
    OverlayBatch batch;
    batch.texture = texture;
    batch.blend = Blend::ALPHA;
    batch.lens = true;
    batch.first = first;
    batch.count = count * 4;
    overlay.push_back(batch);
    float shade = Clamp(brightness, 0.0f, 2.0f) * 0.5f;
    for (int i = 0; i < count; i++) {
        const LensDrop& d = drops[i];
        // Down the screen: the texture's u runs from the top of the quad (a teardrop's tail) to its bottom; v
        // across. A bead is a square around its place; a teardrop's head is at its place, its tail above.
        bool teardrop = d.shape != 0;
        float length = teardrop ? d.radius * fmaxf(d.stretch, 1.5f) : d.radius;
        float bottom = d.y + d.radius;
        float top = bottom - 2.0f * length;
        float u0 = teardrop ? 0.25f : 0.0f;
        float span = teardrop ? 0.5f : 0.25f;
        // The frame image around the drop's place, turned upside down and shrunk (a drop is a tiny wide-angle lens).
        float u = d.x / overlayWidth;
        float t = 1.0f - d.y / OVERLAY_HEIGHT;
        float view = d.radius * DROP_VIEW;
        uint32_t color = PackARGB(shade, shade, shade, Clamp(d.alpha, 0.0f, 1.0f));
        const float xs[4] = {d.x - d.radius, d.x + d.radius, d.x + d.radius, d.x - d.radius};
        const float ys[4] = {top, top, bottom, bottom};
        const float along[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        const float across[4] = {0.0f, 1.0f, 1.0f, 0.0f};
        for (int k = 0; k < 4; k++) {
            Vertex& q = v[i * 4 + k];
            SetVertex(q, Vec3(xs[k], ys[k], 0.0f), u0 + along[k] * span, across[k], color);
            float ax = (xs[k] - d.x) / d.radius;
            float ay = (ys[k] - d.y) / d.radius;
            q.nx = u - ax * view;
            q.ny = t + ay * view;
        }
    }
    // The glints: one tiny bright spot on each drop's upper side, toward the light.
    float reach = sqrtf(light.x * light.x + light.y * light.y);
    float side = reach > 0.0f ? Clamp(light.x / reach, -0.7f, 0.7f) : -0.5f;
    for (int i = 0; i < count; i++) {
        const LensDrop& d = drops[i];
        float size = d.radius * DROP_HIGHLIGHT_SIZE;
        float x = d.x + side * d.radius * DROP_HIGHLIGHT_OFFSET - size * 0.5f;
        float y = d.y - d.radius * DROP_HIGHLIGHT_OFFSET - size * 0.5f;
        uint32_t alpha = static_cast<uint32_t>(Clamp(d.alpha, 0.0f, 1.0f) * static_cast<float>(highlight >> 24));
        Quad2D(starTexture, Blend::ADDITIVE, x, y, size, size, 0.0f, 0.0f, 1.0f, 1.0f,
               (highlight & 0x00FFFFFFu) | (alpha << 24));
    }
}

void DrawText(float x, float y, float scale, uint32_t color, const char* text)
{
    if (text == nullptr)
        return;
    float penX = x;
    float penY = y;
    for (const char* c = text; *c != '\0'; c++) {
        int code = static_cast<unsigned char>(*c);
        if (code == '\n') {
            penX = x;
            penY += GLYPH_LINE_HEIGHT * scale;
            continue;
        }
        if (code >= 'a' && code <= 'z')
            code -= 'a' - 'A';
        if (code > ' ' && code < FONT_SOLID_CELL) {
            // The glyph with its margin: (GLYPH_WIDTH + 2 margins) x (GLYPH_HEIGHT + 2 margins) units.
            constexpr float CELL_W = (GLYPH_WIDTH + 2.0f * FONT_MARGIN) * FONT_UNIT_PIXELS;
            constexpr float CELL_H = (GLYPH_HEIGHT + 2.0f * FONT_MARGIN) * FONT_UNIT_PIXELS;
            float u0 = static_cast<float>((code % FONT_COLUMNS) * FONT_CELL_PIXELS) / FONT_TEXTURE_WIDTH;
            float v0 = static_cast<float>((code / FONT_COLUMNS) * FONT_CELL_PIXELS) / FONT_TEXTURE_HEIGHT;
            float u1 = u0 + CELL_W / FONT_TEXTURE_WIDTH;
            float v1 = v0 + CELL_H / FONT_TEXTURE_HEIGHT;
            Quad2D(fontTexture, Blend::ALPHA, penX - FONT_MARGIN * scale, penY - FONT_MARGIN * scale,
                   (GLYPH_WIDTH + 2.0f * FONT_MARGIN) * scale, (GLYPH_HEIGHT + 2.0f * FONT_MARGIN) * scale, u0, v0, u1,
                   v1, color);
        }
        penX += GLYPH_ADVANCE * scale;
    }
}

void DrawTextShadow(float x, float y, float scale, uint32_t color, const char* text, uint32_t shadow)
{
    uint32_t shadowColor = (shadow & 0x00FFFFFFu) | (color & 0xFF000000u);
    DrawText(x + scale, y + scale, scale, shadowColor, text);
    DrawText(x, y, scale, color, text);
}

int TextWidth(float scale, const char* text)
{
    if (text == nullptr)
        return 0;
    int longest = 0;
    int length = 0;
    for (const char* c = text; *c != '\0'; c++) {
        if (*c == '\n') {
            length = 0;
            continue;
        }
        length++;
        longest = std::max(longest, length);
    }
    if (longest == 0)
        return 0;
    return static_cast<int>((longest * GLYPH_ADVANCE - (GLYPH_ADVANCE - GLYPH_WIDTH)) * scale + 0.5f);
}

namespace {

// The frame statistics' report as one line through Log (the debug output and the log file).
void LogFrameReport()
{
    char line[512];
    xodk::graphics::gl::FormatFrameReport(xodk::graphics::gl::GetLastFrameReport(frameStatistics), "render: frames",
                                          line, sizeof(line));
    Log(line);
}

// The start's transition at this frame: the effect from the previous title's last frame to the frame just drawn into
// its new screen, eased in and out, stepped by the time between frames (at most 0.1 s, so a slow first frame does not
// skip it); freed, with its 7.2 MB (at 720p) of render targets, once it has played.
void DrawStartTransition()
{
    xodk::graphics::gl::EndScreen(startTransition);
    uint64_t now = SDL_GetTicksNS();
    if (startTransitionLast != 0) {
        float dt = std::min(static_cast<float>(now - startTransitionLast) / 1e9f, 0.1f);
        startTransitionProgress = std::min(startTransitionProgress + dt / START_TRANSITION_SECONDS, 1.0f);
    }
    startTransitionLast = now;
    float t = startTransitionProgress;
    float eased = t * t * (3.0f - 2.0f * t);
    xodk::graphics::gl::DrawTransition(startTransition, START_TRANSITION_EFFECT, eased);
    if (startTransitionProgress >= 1.0f) {
        xodk::graphics::gl::DestroyTransition(startTransition);
        startTransition = nullptr;
        Log("render: start transition done");
    }
}

} // namespace

// How much of the bloom this frame gets: all with the sun ahead and in sight or a blast's flash near, none when nothing
// glows (it would cost its time and not be seen), and none for a while when the frames come late: the frame rate goes
// first. It follows with a lag, so it fades in and out.
static float BloomAmount()
{
    // The cosines of the angles between the view and the sun where it starts and where it is whole.
    constexpr float COS_START = 0.42f;
    constexpr float COS_WHOLE = 0.72f;
    constexpr float RISE = 3.0f; // a second
    constexpr float FALL = 1.2f;
    // Late: a mean of more than LATE_MS a frame over about LATE_SECONDS (60 a second is 16.7 ms).
    constexpr float LATE_MS = 17.1f;
    constexpr float LATE_SECONDS = 0.4f;
    constexpr float REST_SECONDS = 5.0f;
    static float meanMs = 0.0f;
    static float rest = 0.0f;
    static float amount = 0.0f;
    static uint64_t last = 0;
    const Environment& e = environment;
    float ahead = Clamp((Dot(cameraForward, e.sunDirection) - COS_START) / (COS_WHOLE - COS_START), 0.0f, 1.0f);
    float light = (e.sunColor.x + e.sunColor.y + e.sunColor.z) / 3.0f;
    float wanted = ahead * Clamp(light * 2.0f - 0.6f, 0.0f, 1.0f);
    if (wanted > 0.0f && horizon.HidesDirection(e.sunDirection))
        wanted = 0.0f;
    float flash = std::max(flashColor.x, std::max(flashColor.y, flashColor.z));
    wanted = std::max(wanted, Clamp(flash * 2.0f, 0.0f, 1.0f));
    uint64_t now = SDL_GetTicksNS();
    float dt = std::min(static_cast<float>(now - last) / 1e9f, 0.1f);
    last = now;
    // (One long frame, a load or a pause, is no sign of a heavy scene.)
    meanMs += (std::min(dt * 1000.0f, 34.0f) - meanMs) * std::min(dt / LATE_SECONDS, 1.0f);
    rest = meanMs > LATE_MS ? REST_SECONDS : std::max(rest - dt, 0.0f);
    if (rest > 0.0f)
        wanted = 0.0f;
    amount = wanted > amount ? std::min(amount + RISE * dt, wanted) : std::max(amount - FALL * dt, wanted);
    return amount > 0.02f ? amount : 0.0f;
}

bool StartTransitionPlaying()
{
    return startTransition != nullptr;
}

void EndFrame()
{
    ServicePending(FRAME_UPLOAD_MS);
    MergeOverlayBatches();
    for (const Command& c : commands)
        frameStats.stages[static_cast<int>(c.stage)].draws++;
    for (const OverlayBatch& batch : overlay)
        frameStats.stages[static_cast<int>(batch.stage)].draws++;
    uint64_t submitStart = SDL_GetTicksNS();
    uint64_t pushWaitStart = xodk::graphics::gpu::GetPushBufferStatistics().waitCycles;
    if (!dynamicVertices.empty()) {
        glBindBufferARB(GL_ARRAY_BUFFER_ARB, dynamicBuffer);
        glBufferDataARB(GL_ARRAY_BUFFER_ARB, static_cast<GLsizeiptrARB>(dynamicVertices.size() * sizeof(Vertex)),
                        dynamicVertices.data(), GL_STREAM_DRAW_ARB);
        state.arrayBuffer = 0xFFFFFFFFu;
    }
    // While the start's transition plays, the frame is drawn into its new screen, and the effect into the window.
    if (startTransition != nullptr)
        xodk::graphics::gl::BeginNewScreen(startTransition);
    Vec3 clear = environment.skyHorizon;
    glClearColor(clear.x, clear.y, clear.z, 1.0f);
    glDepthMask(GL_TRUE);
    state.blend = -1;
    // The sky dome covers every pixel the scene leaves, so a frame with it needs only its depth cleared.
    bool sky = false;
    for (const Command& c : commands)
        sky = sky || c.background;
    glClear(sky ? GL_DEPTH_BUFFER_BIT : GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    SetFrameConstants(camera.position);
    if (frameOpen)
        PlayScene();
    // (Not over the start's transition: its new screen is no window, and the loading reel is a flat picture.)
    float glow = frameOpen && sky && bloom && trial != 1 && startTransition == nullptr ? BloomAmount() : 0.0f;
    if (glow > 0.0f) {
        BeginPass("bloom");
        SetCombiner(Combiner::PLAIN);
        SetTextures(whiteTexture, NO_TEXTURE);
        DrawBloom(glow);
        EndPass();
        // What it set is not in the cache.
        state = StateCache();
    }
    BeginPass("overlay");
    PlayOverlay();
    EndPass();
    if (startTransition != nullptr)
        DrawStartTransition();
    frameStats.submitMs = MillisecondsSince(submitStart);
    // The push buffer's wait counter is in processor cycles (733 MHz).
    constexpr float CYCLES_PER_MILLISECOND = 733000.0f;
    frameStats.pushWaitMs =
        static_cast<float>(xodk::graphics::gpu::GetPushBufferStatistics().waitCycles - pushWaitStart) / CYCLES_PER_MILLISECOND;
    if (frameStatistics != nullptr && xodk::graphics::gl::EndFrame(frameStatistics))
        LogFrameReport();
    uint64_t swapStart = SDL_GetTicksNS();
    SDL_GL_SwapWindow(window);
    frameStats.gpuWaitMs = MillisecondsSince(swapStart);
    if (frameStatistics != nullptr)
        xodk::graphics::gl::BeginFrame(frameStatistics);
    frameStats.flipWaitMs = frameStats.gpuWaitMs;
    lastStats = frameStats;
    LogSlowFrame();
    lastFrameEnd = SDL_GetTicksNS();
    if (framesSinceUpload < SLOW_FRAME_QUIET_FRAMES)
        framesSinceUpload++;
    commands.clear();
    overlay.clear();
    dynamicVertices.clear();
    dynamicIndices.clear();
    frameOpen = false;
}

void LogMemory()
{
    xodk::graphics::gpu::MemoryStatistics gpu = xodk::graphics::gpu::GetMemoryStatistics();
    char line[256];
    snprintf(line, sizeof(line), "render: memory: GPU heap %u KB used of %u KB (vertices %u KB, textures %u KB), "
             "framebuffers %u KB, free %u KB; %d textures, %d meshes", static_cast<unsigned>(gpu.usedBytes / 1024),
             static_cast<unsigned>(gpu.reservedBytes / 1024), static_cast<unsigned>(vertexBytes / 1024),
             static_cast<unsigned>(textureBytes / 1024),
             static_cast<unsigned>(xodk::graphics::gpu::GetFramebufferBytes() / 1024),
             static_cast<unsigned>(xodk::runtime::memory::GetAvailableMemoryBytes() / 1024), textureCount, meshCount);
    Log(line);
}

FrameStats LastFrameStats()
{
    return lastStats;
}

// --- Lifetime

bool Init(const platform::Settings& settings)
{
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        char line[160];
        snprintf(line, sizeof(line), "render: SDL video: %s", SDL_GetError());
        Log(line);
        return false;
    }
    // The previous title's last frame, for the start's transition: taken before the window, which frees it.
    xodk::graphics::video::PreviousTitleFrame previousFrame = {};
    bool hasPreviousFrame = xodk::graphics::video::TakePreviousTitleFrame(&previousFrame);
    platform::VideoMode mode = ChooseMode(settings.video);
    if (!OpenWindow(mode) && (mode == platform::VideoMode::P480 || !OpenWindow(platform::VideoMode::P480)))
        return false;
    const char* extensions = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
    if (extensions == nullptr || strstr(extensions, "GL_ARB_vertex_program") == nullptr ||
        strstr(extensions, "GL_NV_register_combiners") == nullptr) {
        Log("render: the GL lacks GL_ARB_vertex_program or GL_NV_register_combiners");
        return false;
    }
    if (hasPreviousFrame) {
        startTransition = xodk::graphics::gl::CreateTransition();
        if (startTransition != nullptr && !xodk::graphics::gl::SetPreviousTitleScreen(startTransition, previousFrame)) {
            xodk::graphics::gl::DestroyTransition(startTransition);
            startTransition = nullptr;
        }
        char line[160];
        snprintf(line, sizeof(line), "render: previous title's frame %d x %d at %d bits: %s", previousFrame.width,
                 previousFrame.height, previousFrame.bitsPerPixel,
                 startTransition != nullptr ? "start transition" : "no memory for the start transition");
        xodk::graphics::video::ReleasePreviousTitleFrame();
        Log(line);
        // The previous title's frame at once, so the screen holds it (rather than black) while the sound starts and the
        // loading reel's first textures load: the transition at 0, its new screen cleared.
        if (startTransition != nullptr) {
            xodk::graphics::gl::BeginNewScreen(startTransition);
            glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            xodk::graphics::gl::EndScreen(startTransition);
            xodk::graphics::gl::DrawTransition(startTransition, START_TRANSITION_EFFECT, 0.0f);
            SDL_GL_SwapWindow(window);
        }
    }
    programs[static_cast<int>(Program::LIT)] = LoadProgram("lit", LIT_PROGRAM);
    programs[static_cast<int>(Program::UNLIT)] = LoadProgram("unlit", UNLIT_PROGRAM);
    programs[static_cast<int>(Program::SCREEN)] = LoadProgram("screen", SCREEN_PROGRAM);
    programs[static_cast<int>(Program::SEA)] = LoadProgram("sea", SEA_PROGRAM);
    programs[static_cast<int>(Program::BUMP)] = LoadProgram("bump", BUMP_PROGRAM);
    programs[static_cast<int>(Program::TERRAIN)] = LoadProgram("terrain", TERRAIN_PROGRAM);
    programs[static_cast<int>(Program::RAIN)] = LoadProgram("rain", RAIN_PROGRAM);
    programs[static_cast<int>(Program::LENS)] = LoadProgram("lens", LENS_PROGRAM);
    programs[static_cast<int>(Program::PROP)] = LoadProgram("prop", PROP_PROGRAM);
    programs[static_cast<int>(Program::REFLECTED_TERRAIN)] =
        LoadProgram("reflected terrain", REFLECTED_TERRAIN_PROGRAM);
    const char* texts[static_cast<int>(Program::COUNT)] = {"", LIT_PROGRAM, UNLIT_PROGRAM, SCREEN_PROGRAM, SEA_PROGRAM,
                                                            BUMP_PROGRAM, TERRAIN_PROGRAM, RAIN_PROGRAM, LENS_PROGRAM,
                                                            PROP_PROGRAM, REFLECTED_TERRAIN_PROGRAM};
    for (int i = 1; i < static_cast<int>(Program::COUNT); i++) {
        if (programs[i] == 0)
            return false;
        programLengths[i] = ProgramLength(texts[i]);
    }
    glGenQueriesARB(1, &profileQuery);
    glThread = std::this_thread::get_id();
    textures.resize(MAX_TEXTURES);
    meshes.resize(MAX_MESHES);
    SetUpGl();
    CreateBuiltInTextures();
    ServicePending(1e9f);
    BuildSkyDome();
    BuildStars();
    BuildRain();
    bloomMade = CreateBloom(pixelWidth, pixelHeight);
    if (!bloomMade)
        Log("render: no bloom (its targets were not made)");
    state = StateCache();
    ApplySettings(settings);
    commands.reserve(512);
    playOrder.reserve(512);
    dynamicVertices.reserve(MAX_DYNAMIC_VERTICES);
#if defined(REDBABOON_TRACE) || defined(REDBABOON_PROFILE)
    // A trace or profile build only (make trace, make profile_build): the timer queries and the line every 5 s are
    // for measuring.
    xodk::graphics::gl::FrameStatisticsSettings statisticsSettings;
    statisticsSettings.reportSeconds = STATISTICS_REPORT_SECONDS;
    statisticsSettings.printToDebugOutput = false;  // LogFrameReport writes it, to the log file as well
    frameStatistics = xodk::graphics::gl::CreateFrameStatistics(statisticsSettings);
    if (frameStatistics != nullptr)
        xodk::graphics::gl::BeginFrame(frameStatistics);
#endif
    return whiteTexture != NO_TEXTURE && fontTexture != NO_TEXTURE && sunTexture != NO_TEXTURE &&
           glintTexture != NO_TEXTURE;
}

// Makes or frees the reflection's render target as the reflections setting asks.
void SetReflections(platform::Quality quality)
{
    reflectionQuality = quality;
    bool wanted = quality != platform::Quality::OFF;
    if (wanted == (reflectionFramebuffer != 0))
        return;
    if (!wanted) {
        glDeleteFramebuffersEXT(1, &reflectionFramebuffer);
        glDeleteRenderbuffersEXT(1, &reflectionDepth);
        glDeleteTextures(1, &reflectionTexture);
        reflectionFramebuffer = 0;
        reflectionDepth = 0;
        reflectionTexture = 0;
        return;
    }
    glGenTextures(1, &reflectionTexture);
    glActiveTextureARB(GL_TEXTURE0_ARB);
    glBindTexture(GL_TEXTURE_2D, reflectionTexture);
    state.texture0 = 0xFFFFFFFFu;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, REFLECTION_WIDTH, REFLECTION_HEIGHT, 0, GL_BGRA, GL_UNSIGNED_BYTE,
                 nullptr);
    glGenFramebuffersEXT(1, &reflectionFramebuffer);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, reflectionFramebuffer);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, reflectionTexture, 0);
    glGenRenderbuffersEXT(1, &reflectionDepth);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, reflectionDepth);
    // A colour texture renders as A8R8G8B8, and the NV2A pairs it only with a depth buffer of the same pixel size.
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH24_STENCIL8_EXT, REFLECTION_WIDTH, REFLECTION_HEIGHT);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, reflectionDepth);
    GLenum status = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    if (status != GL_FRAMEBUFFER_COMPLETE_EXT) {
        char line[96];
        snprintf(line, sizeof(line), "render: the reflection target is not complete (%04x); no reflections",
                 static_cast<unsigned>(status));
        Log(line);
        SetReflections(platform::Quality::OFF);
    }
}

void ApplySettings(const platform::Settings& settings)
{
    SetReflections(settings.reflections);
    bloom = settings.bloom && bloomMade;
}

platform::VideoMode CurrentVideoMode()
{
    return videoMode;
}

} // namespace render
