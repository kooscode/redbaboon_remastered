// The GL, SDL and XODK calls the renderer makes (render_xodk.cpp, unchanged), on the host, as a model of the NV2A
// (gpu_model.h). Buffers keep their data; programs are parsed and run on each vertex a draw uses (through a
// first-in, first-out cache of CACHE_ENTRIES); triangles are clipped, culled and rasterized at pixel centres into a
// depth buffer of half the screen's resolution (the reflection's at its own), with the depth test, so the pixels
// counted are those the GPU would draw. Textures, combiners and blending only set what a pixel costs:
//   - clocks per pixel and pipeline: the larger of 1, textures / 2 and general combiner stages / 2 (each pipeline
//     reads two textures and runs two combiner stages a clock);
//   - memory per pixel: colour written (and read when blending), depth read (and written), 2 bytes a texture.
// A pixel failing the depth test costs its depth read only (rejected before it is shaded).
#include "gpu_model.h"

#include "vertex_program.h"

#include <GL/gl.h>
#include <GL/glext.h>
#include <SDL3/SDL.h>
#include <xodk.hpp>

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <chrono>
#include <map>
#include <string>
#include <vector>

namespace gpu_model {

namespace {

constexpr int WINDOW_WIDTH = 1280;
constexpr int WINDOW_HEIGHT = 720;
// The main framebuffer's depth buffer at this share of its size per axis (each of its pixels stands for four).
constexpr float MAIN_DEPTH_SCALE = 0.5f;
constexpr int ENVIRONMENT_PARAMETERS = 96;
constexpr int TEXTURE_UNITS = 4;
constexpr double TEXEL_BYTES = 2.0;

struct ArrayPointer {
    GLuint buffer = 0;
    const uint8_t* client = nullptr; // a client array (no buffer)
    size_t offset = 0;
    int size = 4;
    GLenum type = GL_FLOAT;
    int stride = 0;
    bool enabled = false;
};

// A render target: its pixel sizes and its model depth buffer.
struct Target {
    int width = WINDOW_WIDTH;
    int height = WINDOW_HEIGHT;
    float scale = MAIN_DEPTH_SCALE;
    int colorBytes = 2;
    int depthBytes = 2;
    int depthWidth = 0;
    int depthHeight = 0;
    std::vector<float> depth;
};

// The GL state the model reads.
struct State {
    std::map<GLuint, std::vector<uint8_t>> buffers;
    GLuint arrayBuffer = 0;
    ArrayPointer vertex;
    ArrayPointer normal;
    ArrayPointer color;
    ArrayPointer texcoord[TEXTURE_UNITS];
    int clientUnit = 0;
    int activeUnit = 0;
    std::map<GLuint, VertexProgram> programs;
    std::vector<GLuint> programOrder;
    GLuint program = 0;
    Vector4 environment[ENVIRONMENT_PARAMETERS];
    bool texture2d[TEXTURE_UNITS] = {};
    bool textureCube[TEXTURE_UNITS] = {};
    bool textureShader = false;
    GLenum shaderOperation[TEXTURE_UNITS] = {GL_NONE, GL_NONE, GL_NONE, GL_NONE};
    bool combiners = false;
    int generalCombiners = 1;
    bool blend = false;
    bool depthTest = false;
    bool depthWrite = true;
    GLenum depthFunction = GL_LESS;
    bool cull = false;
    GLenum frontFace = GL_CCW;
    int viewport[4] = {0, 0, WINDOW_WIDTH, WINDOW_HEIGHT};
    float depthRange[2] = {0.0f, 1.0f};
    std::map<GLuint, Target> targets; // 0: the window
    GLuint framebuffer = 0;
    std::map<GLuint, GLuint> framebufferTexture; // framebuffer -> its colour texture
    std::map<GLuint, std::pair<int, int>> textureSizes;
    GLuint boundTexture = 0;
    GLuint nextName = 1;
    GLuint query = 0;
    double queryPixels = 0;
};

State gl;
bool modelling = false;
FrameWork frame;
FrameWork lastFrame;
int framesEnded = 0;
std::string programLengths;

// Vertices of the current draw: computed once each (clip space).
std::vector<Vector4> clipPositions;
std::vector<int> computed;
int drawStamp = 0;

Target& CurrentTarget()
{
    Target& target = gl.targets[gl.framebuffer];
    if (target.depthWidth == 0) {
        target.depthWidth = std::max(1, static_cast<int>(target.width * target.scale));
        target.depthHeight = std::max(1, static_cast<int>(target.height * target.scale));
        target.depth.assign(static_cast<size_t>(target.depthWidth) * target.depthHeight, 1.0f);
    }
    return target;
}

ArrayPointer* ClientArray(GLenum array)
{
    if (array == GL_VERTEX_ARRAY)
        return &gl.vertex;
    if (array == GL_NORMAL_ARRAY)
        return &gl.normal;
    if (array == GL_COLOR_ARRAY)
        return &gl.color;
    if (array == GL_TEXTURE_COORD_ARRAY)
        return &gl.texcoord[gl.clientUnit];
    return nullptr;
}

void SetPointer(ArrayPointer& array, int size, GLenum type, GLsizei stride, const void* pointer)
{
    array.buffer = gl.arrayBuffer;
    array.size = size;
    array.type = type;
    array.stride = stride;
    array.client = gl.arrayBuffer == 0 ? static_cast<const uint8_t*>(pointer) : nullptr;
    array.offset = reinterpret_cast<size_t>(pointer);
}

// One attribute of vertex `index`; unset components are (0, 0, 0, 1).
Vector4 Fetch(const ArrayPointer& array, int index, int defaultSize)
{
    Vector4 v;
    v.w = 1.0f;
    if (!array.enabled)
        return v;
    int size = array.size > 0 ? array.size : defaultSize;
    int elementBytes = array.type == GL_UNSIGNED_BYTE ? 1 : 4;
    int stride = array.stride != 0 ? array.stride : size * elementBytes;
    const uint8_t* base = array.client;
    size_t limit = SIZE_MAX;
    if (base == nullptr) {
        const std::vector<uint8_t>& data = gl.buffers[array.buffer];
        base = data.data() + array.offset;
        limit = data.size() > array.offset ? data.size() - array.offset : 0;
    }
    size_t at = static_cast<size_t>(index) * stride;
    if (at + static_cast<size_t>(size) * elementBytes > limit)
        return v;
    float values[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    for (int i = 0; i < size; i++) {
        if (array.type == GL_UNSIGNED_BYTE) {
            values[i] = base[at + i] / 255.0f;
        } else {
            memcpy(&values[i], base + at + i * 4, 4);
        }
    }
    return {values[0], values[1], values[2], values[3]};
}

const Vector4& ClipPosition(int index)
{
    if (index >= static_cast<int>(computed.size())) {
        computed.resize(index + 1, -1);
        clipPositions.resize(index + 1);
    }
    if (computed[index] == drawStamp)
        return clipPositions[index];
    Vector4 attributes[ATTRIBUTES];
    attributes[ATTRIBUTE_POSITION] = Fetch(gl.vertex, index, 3);
    attributes[ATTRIBUTE_POSITION].w = 1.0f;
    attributes[ATTRIBUTE_NORMAL] = Fetch(gl.normal, index, 3);
    attributes[ATTRIBUTE_COLOR] = Fetch(gl.color, index, 4);
    for (int unit = 0; unit < TEXTURE_UNITS; unit++)
        attributes[ATTRIBUTE_TEXCOORD + unit] = Fetch(gl.texcoord[unit], index, 4);
    const VertexProgram& program = gl.programs[gl.program];
    clipPositions[index] = program.Position(attributes, gl.environment);
    computed[index] = drawStamp;
    return clipPositions[index];
}

// What a pixel of this draw costs: pipeline clocks and memory bytes (passing the depth test).
void PixelCost(const Target& target, double& clocks, double& bytes)
{
    int textures = 0;
    for (int unit = 0; unit < TEXTURE_UNITS; unit++) {
        bool reads = gl.textureShader ? gl.shaderOperation[unit] != GL_NONE &&
                                            gl.shaderOperation[unit] != GL_PASS_THROUGH_NV :
                                        gl.texture2d[unit] || gl.textureCube[unit];
        if (reads)
            textures++;
    }
    int stages = gl.combiners ? gl.generalCombiners : 1;
    clocks = std::max({1.0, ceil(textures / 2.0), ceil(stages / 2.0)});
    bytes = target.colorBytes * (gl.blend ? 2.0 : 1.0) + textures * TEXEL_BYTES;
    if (gl.depthTest)
        bytes += target.depthBytes * (gl.depthWrite ? 2.0 : 1.0);
}

bool DepthPasses(float z, float stored)
{
    if (!gl.depthTest)
        return true;
    if (gl.depthFunction == GL_LESS)
        return z < stored;
    if (gl.depthFunction == GL_LEQUAL)
        return z <= stored;
    if (gl.depthFunction == GL_ALWAYS)
        return true;
    return z <= stored;
}

struct WindowPoint {
    float x;
    float y;
    float z;
};

// Rasterizes one triangle (window coordinates scaled to the depth buffer) at pixel centres: the pixels covered and
// those passing the depth test.
void Rasterize(Target& target, const WindowPoint& a, const WindowPoint& b, const WindowPoint& c, double& covered,
               double& passed)
{
    float area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
    if (fabsf(area) < 1e-12f)
        return;
    int x0 = std::max(0, static_cast<int>(floorf(std::min({a.x, b.x, c.x}))));
    int x1 = std::min(target.depthWidth - 1, static_cast<int>(ceilf(std::max({a.x, b.x, c.x}))));
    int y0 = std::max(0, static_cast<int>(floorf(std::min({a.y, b.y, c.y}))));
    int y1 = std::min(target.depthHeight - 1, static_cast<int>(ceilf(std::max({a.y, b.y, c.y}))));
    float inverse = 1.0f / area;
    bool writes = gl.depthTest && gl.depthWrite;
    for (int y = y0; y <= y1; y++) {
        float py = y + 0.5f;
        for (int x = x0; x <= x1; x++) {
            float px = x + 0.5f;
            float wa = ((b.x - px) * (c.y - py) - (c.x - px) * (b.y - py)) * inverse;
            float wb = ((c.x - px) * (a.y - py) - (a.x - px) * (c.y - py)) * inverse;
            float wc = 1.0f - wa - wb;
            if (wa < 0.0f || wb < 0.0f || wc < 0.0f)
                continue;
            covered += 1.0;
            float z = wa * a.z + wb * b.z + wc * c.z;
            float& stored = target.depth[static_cast<size_t>(y) * target.depthWidth + x];
            if (!DepthPasses(z, stored))
                continue;
            passed += 1.0;
            if (writes)
                stored = z;
        }
    }
}

// Clips a triangle in clip space against the view volume; returns the polygon's corner count.
int Clip(const Vector4* triangle, Vector4* out)
{
    Vector4 a[9];
    Vector4 b[9];
    int count = 3;
    for (int i = 0; i < 3; i++)
        a[i] = triangle[i];
    for (int plane = 0; plane < 6; plane++) {
        auto distance = [&](const Vector4& v) {
            float axis = plane < 2 ? v.x : (plane < 4 ? v.y : v.z);
            return (plane % 2 == 0) ? v.w + axis : v.w - axis;
        };
        int kept = 0;
        for (int i = 0; i < count; i++) {
            const Vector4& p = a[i];
            const Vector4& q = a[(i + 1) % count];
            float dp = distance(p);
            float dq = distance(q);
            if (dp >= 0.0f)
                b[kept++] = p;
            if ((dp >= 0.0f) != (dq >= 0.0f) && kept < 9) {
                float t = dp / (dp - dq);
                b[kept++] = {p.x + (q.x - p.x) * t, p.y + (q.y - p.y) * t, p.z + (q.z - p.z) * t,
                             p.w + (q.w - p.w) * t};
            }
        }
        count = kept;
        if (count < 3)
            return 0;
        for (int i = 0; i < count; i++)
            a[i] = b[i];
    }
    for (int i = 0; i < count; i++)
        out[i] = a[i];
    return count;
}

// One triangle of a draw: clipped, culled and rasterized; adds its pixels to the draw's.
void Triangle(Target& target, int i0, int i1, int i2, double& covered, double& passed, StageWork& work)
{
    Vector4 corners[3] = {ClipPosition(i0), ClipPosition(i1), ClipPosition(i2)};
    int band = 0;
    while (band < 5 && corners[0].w > DEPTH_BANDS[band])
        band++;
    work.byDepth[band]++;
    Vector4 polygon[9];
    int count = Clip(corners, polygon);
    if (count < 3) {
        work.trianglesOutside++;
        return;
    }
    WindowPoint points[9];
    float scaleX = gl.viewport[2] * target.scale * 0.5f;
    float scaleY = gl.viewport[3] * target.scale * 0.5f;
    for (int i = 0; i < count; i++) {
        float w = polygon[i].w > 1e-6f ? polygon[i].w : 1e-6f;
        points[i] = {(polygon[i].x / w + 1.0f) * scaleX + gl.viewport[0] * target.scale,
                     (polygon[i].y / w + 1.0f) * scaleY + gl.viewport[1] * target.scale,
                     gl.depthRange[0] + (gl.depthRange[1] - gl.depthRange[0]) * (polygon[i].z / w + 1.0f) * 0.5f};
    }
    float area = 0.0f;
    for (int i = 0; i < count; i++) {
        const WindowPoint& p = points[i];
        const WindowPoint& q = points[(i + 1) % count];
        area += p.x * q.y - q.x * p.y;
    }
    bool front = (area > 0.0f) == (gl.frontFace == GL_CCW);
    if (gl.cull && !front) {
        work.trianglesBack++;
        return;
    }
    double before = covered;
    for (int i = 1; i + 1 < count; i++)
        Rasterize(target, points[0], points[i], points[i + 1], covered, passed);
    if (covered > before)
        work.trianglesDrawn++;
    else
        work.trianglesTiny++;
}

// A draw of `count` vertices through `indices` (nullptr: first, first + 1, ...) as triangles or quads.
void Draw(GLenum mode, int count, const uint16_t* indices, int first)
{
    if (!modelling || gl.programs.count(gl.program) == 0)
        return;
    StageWork& work = frame.stages[static_cast<int>(render::PlayingStage())];
    const VertexProgram& program = gl.programs[gl.program];
    drawStamp++;
    auto index = [&](int i) {
        return indices != nullptr ? static_cast<int>(indices[i]) : first + i;
    };
    // The vertices the program runs for: misses of the post-transform cache.
    int cache[CACHE_ENTRIES];
    std::fill(cache, cache + CACHE_ENTRIES, -1);
    int next = 0;
    int transforms = 0;
    for (int i = 0; i < count; i++) {
        int v = index(i);
        if (std::find(cache, cache + CACHE_ENTRIES, v) != cache + CACHE_ENTRIES)
            continue;
        cache[next] = v;
        next = (next + 1) % CACHE_ENTRIES;
        transforms++;
    }
    Target& target = CurrentTarget();
    double covered = 0.0;
    double passed = 0.0;
    int triangles = 0;
    if (mode == GL_QUADS) {
        for (int i = 0; i + 3 < count; i += 4) {
            Triangle(target, index(i), index(i + 1), index(i + 2), covered, passed, work);
            Triangle(target, index(i), index(i + 2), index(i + 3), covered, passed, work);
            triangles += 2;
        }
    } else {
        for (int i = 0; i + 2 < count; i += 3) {
            Triangle(target, index(i), index(i + 1), index(i + 2), covered, passed, work);
            triangles++;
        }
    }
    double pixelScale = 1.0 / (target.scale * target.scale);
    covered *= pixelScale;
    passed *= pixelScale;
    double clocks = 0.0;
    double bytes = 0.0;
    PixelCost(target, clocks, bytes);
    double pixelClocks = passed * clocks / PIXEL_PIPELINES;
    double pixelBytes = passed * bytes + (covered - passed) * target.depthBytes;
    double vertexMs = transforms * static_cast<double>(program.Length()) / (VERTEX_UNITS * CLOCKS_PER_MS);
    double pixelMs = std::max(pixelClocks / CLOCKS_PER_MS, pixelBytes / BYTES_PER_MS);
    work.draws++;
    work.triangles += triangles;
    work.indices += indices != nullptr ? count : 0;
    work.vertices += transforms;
    work.instructions += static_cast<double>(transforms) * program.Length();
    work.pixels += covered;
    work.pixelsPassed += passed;
    work.pixelClocks += pixelClocks;
    work.bytes += pixelBytes;
    work.vertexMs += vertexMs;
    work.pixelMs += pixelMs;
    work.gpuMs += std::max(vertexMs, pixelMs);
    work.longestProgram = std::max(work.longestProgram, program.Length());
    gl.queryPixels += passed;
}

void SetEnable(GLenum capability, bool on)
{
    switch (capability) {
    case GL_TEXTURE_2D:
        gl.texture2d[gl.activeUnit] = on;
        break;
    case GL_TEXTURE_CUBE_MAP_ARB:
        gl.textureCube[gl.activeUnit] = on;
        break;
    case GL_TEXTURE_SHADER_NV:
        gl.textureShader = on;
        break;
    case GL_REGISTER_COMBINERS_NV:
        gl.combiners = on;
        break;
    case GL_BLEND:
        gl.blend = on;
        break;
    case GL_DEPTH_TEST:
        gl.depthTest = on;
        break;
    case GL_CULL_FACE:
        gl.cull = on;
        break;
    default:
        break;
    }
}

} // namespace

void SetModelling(bool on)
{
    modelling = on;
}

const FrameWork& LastFrame()
{
    return lastFrame;
}

uint64_t LastDepthHash()
{
    uint64_t hash = 14695981039346656037ull;
    for (float depth : gl.targets[0].depth) {
        uint32_t bits = 0;
        memcpy(&bits, &depth, sizeof(bits));
        hash = (hash ^ bits) * 1099511628211ull;
    }
    return hash;
}

int FramesEnded()
{
    return framesEnded;
}

const char* ProgramLengths()
{
    programLengths.clear();
    for (GLuint name : gl.programOrder) {
        char text[16];
        snprintf(text, sizeof(text), "%s%d", programLengths.empty() ? "" : " ", gl.programs[name].Length());
        programLengths += text;
    }
    return programLengths.c_str();
}

} // namespace gpu_model

using gpu_model::gl;

// --- GL

extern "C" {

void glEnable(GLenum capability)
{
    gpu_model::SetEnable(capability, true);
}

void glDisable(GLenum capability)
{
    gpu_model::SetEnable(capability, false);
}

void glEnableClientState(GLenum array)
{
    gpu_model::ArrayPointer* pointer = gpu_model::ClientArray(array);
    if (pointer != nullptr)
        pointer->enabled = true;
}

void glDisableClientState(GLenum array)
{
    gpu_model::ArrayPointer* pointer = gpu_model::ClientArray(array);
    if (pointer != nullptr)
        pointer->enabled = false;
}

void glActiveTextureARB(GLenum texture)
{
    gl.activeUnit = std::clamp(static_cast<int>(texture - GL_TEXTURE0_ARB), 0, gpu_model::TEXTURE_UNITS - 1);
}

void glClientActiveTextureARB(GLenum texture)
{
    gl.clientUnit = std::clamp(static_cast<int>(texture - GL_TEXTURE0_ARB), 0, gpu_model::TEXTURE_UNITS - 1);
}

void glGenBuffersARB(GLsizei count, GLuint* names)
{
    for (GLsizei i = 0; i < count; i++)
        names[i] = gl.nextName++;
}

void glBindBufferARB(GLenum target, GLuint buffer)
{
    if (target == GL_ARRAY_BUFFER_ARB)
        gl.arrayBuffer = buffer;
}

void glBufferDataARB(GLenum target, GLsizeiptrARB size, const void* data, GLenum usage)
{
    (void)usage;
    if (target != GL_ARRAY_BUFFER_ARB)
        return;
    std::vector<uint8_t>& buffer = gl.buffers[gl.arrayBuffer];
    buffer.resize(static_cast<size_t>(size));
    if (data != nullptr)
        memcpy(buffer.data(), data, static_cast<size_t>(size));
}

void glVertexPointer(GLint size, GLenum type, GLsizei stride, const void* pointer)
{
    gpu_model::SetPointer(gl.vertex, size, type, stride, pointer);
}

void glNormalPointer(GLenum type, GLsizei stride, const void* pointer)
{
    gpu_model::SetPointer(gl.normal, 3, type, stride, pointer);
}

void glColorPointer(GLint size, GLenum type, GLsizei stride, const void* pointer)
{
    gpu_model::SetPointer(gl.color, size, type, stride, pointer);
}

void glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const void* pointer)
{
    gpu_model::SetPointer(gl.texcoord[gl.clientUnit], size, type, stride, pointer);
}

void glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const void* indices)
{
    (void)start;
    (void)end;
    if (type == GL_UNSIGNED_SHORT)
        gpu_model::Draw(mode, count, static_cast<const uint16_t*>(indices), 0);
}

void glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    gpu_model::Draw(mode, count, nullptr, first);
}

void glGenProgramsARB(GLsizei count, GLuint* names)
{
    for (GLsizei i = 0; i < count; i++)
        names[i] = gl.nextName++;
}

void glBindProgramARB(GLenum target, GLuint program)
{
    (void)target;
    gl.program = program;
}

void glProgramStringARB(GLenum target, GLenum format, GLsizei length, const void* text)
{
    (void)target;
    (void)format;
    std::string source(static_cast<const char*>(text), static_cast<size_t>(length));
    std::string error;
    gpu_model::VertexProgram program;
    if (!program.Parse(source.c_str(), error)) {
        fprintf(stderr, "gpu_model: a vertex program the model cannot run: %s\n", error.c_str());
        exit(1);
    }
    gl.programs[gl.program] = program;
    gl.programOrder.push_back(gl.program);
}

void glProgramEnvParameter4fARB(GLenum target, GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    (void)target;
    if (index < static_cast<GLuint>(gpu_model::ENVIRONMENT_PARAMETERS))
        gl.environment[index] = {x, y, z, w};
}

void glGetIntegerv(GLenum name, GLint* values)
{
    values[0] = name == GL_PROGRAM_ERROR_POSITION_ARB ? -1 : 0;
}

const GLubyte* glGetString(GLenum name)
{
    static const char* EXTENSIONS = "GL_ARB_vertex_program GL_NV_register_combiners GL_NV_texture_shader "
                                    "GL_ARB_occlusion_query GL_EXT_framebuffer_object";
    return reinterpret_cast<const GLubyte*>(name == GL_EXTENSIONS ? EXTENSIONS : "");
}

void glCombinerParameteriNV(GLenum name, GLint value)
{
    if (name == GL_NUM_GENERAL_COMBINERS_NV)
        gl.generalCombiners = value;
}

void glTexEnvi(GLenum target, GLenum name, GLint value)
{
    if (target == GL_TEXTURE_SHADER_NV && name == GL_SHADER_OPERATION_NV)
        gl.shaderOperation[gl.activeUnit] = static_cast<GLenum>(value);
}

void glBlendFunc(GLenum source, GLenum destination)
{
    (void)source;
    (void)destination;
}

void glDepthMask(GLboolean flag)
{
    gl.depthWrite = flag != GL_FALSE;
}

void glDepthFunc(GLenum function)
{
    gl.depthFunction = function;
}

void glFrontFace(GLenum mode)
{
    gl.frontFace = mode;
}

void glCullFace(GLenum mode)
{
    (void)mode;
}

void glViewport(GLint x, GLint y, GLsizei width, GLsizei height)
{
    gl.viewport[0] = x;
    gl.viewport[1] = y;
    gl.viewport[2] = width;
    gl.viewport[3] = height;
}

void glDepthRange(GLclampd zNear, GLclampd zFar)
{
    gl.depthRange[0] = static_cast<float>(zNear);
    gl.depthRange[1] = static_cast<float>(zFar);
}

void glClear(GLbitfield mask)
{
    gpu_model::Target& target = gpu_model::CurrentTarget();
    if ((mask & GL_DEPTH_BUFFER_BIT) && gl.depthWrite)
        std::fill(target.depth.begin(), target.depth.end(), 1.0f);
    if (gpu_model::modelling) {
        double pixels = static_cast<double>(target.width) * target.height;
        int bytes = ((mask & GL_COLOR_BUFFER_BIT) ? target.colorBytes : 0) +
                    ((mask & GL_DEPTH_BUFFER_BIT) ? target.depthBytes : 0);
        gpu_model::frame.clearBytes += pixels * bytes;
    }
}

void glClearColor(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha)
{
    (void)red;
    (void)green;
    (void)blue;
    (void)alpha;
}

void glGenTextures(GLsizei count, GLuint* names)
{
    for (GLsizei i = 0; i < count; i++)
        names[i] = gl.nextName++;
}

void glBindTexture(GLenum target, GLuint texture)
{
    (void)target;
    gl.boundTexture = texture;
}

void glDeleteTextures(GLsizei count, const GLuint* names)
{
    (void)count;
    (void)names;
}

void glTexParameteri(GLenum target, GLenum name, GLint value)
{
    (void)target;
    (void)name;
    (void)value;
}

void glTexImage2D(GLenum target, GLint level, GLint internalFormat, GLsizei width, GLsizei height, GLint border,
                  GLenum format, GLenum type, const void* pixels)
{
    (void)target;
    (void)internalFormat;
    (void)border;
    (void)format;
    (void)type;
    (void)pixels;
    if (level == 0)
        gl.textureSizes[gl.boundTexture] = {width, height};
}

void glAlphaFunc(GLenum function, GLclampf reference)
{
    (void)function;
    (void)reference;
}

void glFogi(GLenum name, GLint value)
{
    (void)name;
    (void)value;
}

void glFogf(GLenum name, GLfloat value)
{
    (void)name;
    (void)value;
}

void glFogfv(GLenum name, const GLfloat* values)
{
    (void)name;
    (void)values;
}

void glFinish()
{
}

void glCombinerInputNV(GLenum stage, GLenum portion, GLenum variable, GLenum input, GLenum mapping, GLenum usage)
{
    (void)stage;
    (void)portion;
    (void)variable;
    (void)input;
    (void)mapping;
    (void)usage;
}

void glCombinerOutputNV(GLenum stage, GLenum portion, GLenum ab, GLenum cd, GLenum sum, GLenum scale, GLenum bias,
                        GLboolean abDot, GLboolean cdDot, GLboolean mux)
{
    (void)stage;
    (void)portion;
    (void)ab;
    (void)cd;
    (void)sum;
    (void)scale;
    (void)bias;
    (void)abDot;
    (void)cdDot;
    (void)mux;
}

void glFinalCombinerInputNV(GLenum variable, GLenum input, GLenum mapping, GLenum usage)
{
    (void)variable;
    (void)input;
    (void)mapping;
    (void)usage;
}

void glCombinerParameterfvNV(GLenum name, const GLfloat* values)
{
    (void)name;
    (void)values;
}

void glCombinerStageParameterfvNV(GLenum stage, GLenum name, const GLfloat* values)
{
    (void)stage;
    (void)name;
    (void)values;
}

void glGenFramebuffersEXT(GLsizei count, GLuint* names)
{
    for (GLsizei i = 0; i < count; i++)
        names[i] = gl.nextName++;
}

void glBindFramebufferEXT(GLenum target, GLuint framebuffer)
{
    (void)target;
    gl.framebuffer = framebuffer;
}

void glFramebufferTexture2DEXT(GLenum target, GLenum attachment, GLenum textureTarget, GLuint texture, GLint level)
{
    (void)target;
    (void)attachment;
    (void)textureTarget;
    (void)level;
    // A texture target renders A8R8G8B8 with a 32-bit depth buffer, at its own size, the depth model at full size.
    std::pair<int, int> size = gl.textureSizes[texture];
    gpu_model::Target t;
    t.width = size.first;
    t.height = size.second;
    t.scale = 1.0f;
    t.colorBytes = 4;
    t.depthBytes = 4;
    gl.targets[gl.framebuffer] = t;
}

void glGenRenderbuffersEXT(GLsizei count, GLuint* names)
{
    for (GLsizei i = 0; i < count; i++)
        names[i] = gl.nextName++;
}

void glBindRenderbufferEXT(GLenum target, GLuint renderbuffer)
{
    (void)target;
    (void)renderbuffer;
}

void glRenderbufferStorageEXT(GLenum target, GLenum format, GLsizei width, GLsizei height)
{
    (void)target;
    (void)format;
    (void)width;
    (void)height;
}

void glFramebufferRenderbufferEXT(GLenum target, GLenum attachment, GLenum renderbufferTarget, GLuint renderbuffer)
{
    (void)target;
    (void)attachment;
    (void)renderbufferTarget;
    (void)renderbuffer;
}

GLenum glCheckFramebufferStatusEXT(GLenum target)
{
    (void)target;
    return GL_FRAMEBUFFER_COMPLETE_EXT;
}

void glDeleteFramebuffersEXT(GLsizei count, const GLuint* names)
{
    for (GLsizei i = 0; i < count; i++)
        gl.targets.erase(names[i]);
}

void glDeleteRenderbuffersEXT(GLsizei count, const GLuint* names)
{
    (void)count;
    (void)names;
}

void glGenQueriesARB(GLsizei count, GLuint* names)
{
    for (GLsizei i = 0; i < count; i++)
        names[i] = gl.nextName++;
}

void glBeginQueryARB(GLenum target, GLuint name)
{
    (void)target;
    gl.query = name;
    gl.queryPixels = 0;
}

void glEndQueryARB(GLenum target)
{
    (void)target;
}

void glGetQueryObjectuivARB(GLuint name, GLenum parameter, GLuint* value)
{
    (void)name;
    (void)parameter;
    *value = static_cast<GLuint>(gl.queryPixels);
}

} // extern "C"

// --- SDL

namespace {

struct SDL_WindowState {
    int width = gpu_model::WINDOW_WIDTH;
    int height = gpu_model::WINDOW_HEIGHT;
};

SDL_WindowState theWindow;

} // namespace

struct SDL_Window : SDL_WindowState {};

bool SDL_InitSubSystem(SDL_InitFlags flags)
{
    (void)flags;
    return true;
}

const char* SDL_GetError()
{
    return "";
}

bool SDL_GL_SetAttribute(SDL_GLAttr attribute, int value)
{
    (void)attribute;
    (void)value;
    return true;
}

bool SDL_SetHint(const char* name, const char* value)
{
    (void)name;
    (void)value;
    return true;
}

SDL_Window* SDL_CreateWindow(const char* title, int width, int height, SDL_WindowFlags flags)
{
    (void)title;
    (void)flags;
    static SDL_Window window;
    window.width = width;
    window.height = height;
    gpu_model::Target target;
    target.width = width;
    target.height = height;
    gl.targets[0] = target;
    return &window;
}

void SDL_DestroyWindow(SDL_Window* window)
{
    (void)window;
}

SDL_GLContext SDL_GL_CreateContext(SDL_Window* window)
{
    (void)window;
    static int context;
    return reinterpret_cast<SDL_GLContext>(&context);
}

bool SDL_GL_SetSwapInterval(int interval)
{
    (void)interval;
    return true;
}

bool SDL_GetWindowSizeInPixels(SDL_Window* window, int* width, int* height)
{
    *width = window->width;
    *height = window->height;
    return true;
}

SDL_DisplayID SDL_GetPrimaryDisplay()
{
    return 1;
}

SDL_PropertiesID SDL_GetDisplayProperties(SDL_DisplayID display)
{
    (void)display;
    return 1;
}

bool SDL_GetBooleanProperty(SDL_PropertiesID properties, const char* name, bool fallback)
{
    (void)properties;
    (void)name;
    return fallback;
}

// The end of a frame: its work becomes LastFrame.
bool SDL_GL_SwapWindow(SDL_Window* window)
{
    (void)window;
    if (gpu_model::modelling)
        gpu_model::lastFrame = gpu_model::frame;
    gpu_model::frame = gpu_model::FrameWork();
    gpu_model::framesEnded++;
    return true;
}

uint64_t SDL_GetTicksNS()
{
    using Clock = std::chrono::steady_clock;
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
}

// --- XODK

namespace xodk::graphics::gpu {

PushBufferStatistics GetPushBufferStatistics()
{
    return PushBufferStatistics();
}

MemoryStatistics GetMemoryStatistics()
{
    return MemoryStatistics();
}

size_t GetFramebufferBytes()
{
    return 0;
}

bool SetPushBufferSize(size_t bytes)
{
    (void)bytes;
    return true;
}

} // namespace xodk::graphics::gpu

namespace xodk::runtime::memory {

size_t GetAvailableMemoryBytes()
{
    return 0;
}

} // namespace xodk::runtime::memory
