// The bloom pass (bloom.h) in XODK's OpenGL. The window's own back buffer is the first pass's texture, so the scene
// needs no target of its own. The textures are rectangle textures (their coordinates are texels), so the targets can be
// exact fractions of the window.
#include "render/bloom.h"

#include <GL/gl.h>
#include <xodk/graphics/gl.hpp>

#include <math.h>
#include <string.h>

#include <algorithm>

// XODK hands the back buffer to a texture from 0.1.16 on. With an older one the template is all the lookup finds (a
// plain function wins over it), so the game builds and runs without the bloom.
namespace older_xodk {

template <typename Unused = void>
bool UseBackBufferAsTexture()
{
    return false;
}

} // namespace older_xodk

namespace back_buffer {

using namespace older_xodk;
using namespace xodk::graphics::gl;

static bool Share()
{
    return UseBackBufferAsTexture();
}

} // namespace back_buffer

namespace render {

namespace {

// What is kept of the scene: its colour x (its brightness - THRESHOLD) x 4 (picked by brightness, not by channel, so a
// golden sky's glow stays golden).
constexpr float THRESHOLD = 0.74f;
// How much of the blurred light is added.
constexpr float STRENGTH = 0.40f;
// The picture's brightness in the very corners; it is whole up to VIGNETTE_START of the way from the centre to them.
constexpr float VIGNETTE_CORNER = 0.80f;
constexpr float VIGNETTE_START = 0.55f;
constexpr int VIGNETTE_CELLS = 8;

// A quad's corners as they are, its texture coordinates moved by each unit's tap.
constexpr const char* BLOOM_PROGRAM = R"(!!ARBvp1.0
PARAM tapsA = program.local[0];
PARAM tapsB = program.local[1];
PARAM k = { 0.0, 1.0, 0.5, 2.0 };
MOV result.position, vertex.position;
MOV result.color, vertex.color;
ADD result.texcoord[0].xy, vertex.texcoord, tapsA;
MOV result.texcoord[0].zw, k.xxxy;
ADD result.texcoord[1].xy, vertex.texcoord, tapsA.zwzw;
MOV result.texcoord[1].zw, k.xxxy;
ADD result.texcoord[2].xy, vertex.texcoord, tapsB;
MOV result.texcoord[2].zw, k.xxxy;
ADD result.texcoord[3].xy, vertex.texcoord, tapsB.zwzw;
MOV result.texcoord[3].zw, k.xxxy;
END
)";

struct Target {
    GLuint texture = 0;
    GLuint framebuffer = 0;
    int width = 0;
    int height = 0;
};

bool ready = false;
int windowWidth = 0;
int windowHeight = 0;
GLuint program = 0;
GLuint windowTexture = 0;
Target targets[2]; // an eighth of the window each

void SetSampling()
{
    glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

bool MakeTarget(Target& target, int width, int height)
{
    target.width = width;
    target.height = height;
    glGenTextures(1, &target.texture);
    glBindTexture(GL_TEXTURE_RECTANGLE_ARB, target.texture);
    SetSampling();
    glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, GL_RGBA8, width, height, 0, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffersEXT(1, &target.framebuffer);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, target.framebuffer);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_RECTANGLE_ARB,
                              target.texture, 0);
    bool complete = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT;
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    return complete;
}

// A stage that adds: output = a x weightA + b x weightB, each weight a register and how it is read.
void SetSum(GLenum stage, GLenum a, GLenum weightA, GLenum mapA, GLenum b, GLenum weightB, GLenum mapB, GLenum output,
            GLenum scale)
{
    glCombinerInputNV(stage, GL_RGB, GL_VARIABLE_A_NV, a, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glCombinerInputNV(stage, GL_RGB, GL_VARIABLE_B_NV, weightA, mapA, GL_RGB);
    glCombinerInputNV(stage, GL_RGB, GL_VARIABLE_C_NV, b, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glCombinerInputNV(stage, GL_RGB, GL_VARIABLE_D_NV, weightB, mapB, GL_RGB);
    glCombinerOutputNV(stage, GL_RGB, GL_DISCARD_NV, GL_DISCARD_NV, output, scale, GL_NONE, GL_FALSE, GL_FALSE,
                       GL_FALSE);
    glCombinerOutputNV(stage, GL_ALPHA, GL_DISCARD_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE, GL_NONE, GL_FALSE,
                       GL_FALSE, GL_FALSE);
}

void SetFinal(GLenum alpha)
{
    for (GLenum variable : {GL_VARIABLE_A_NV, GL_VARIABLE_B_NV, GL_VARIABLE_C_NV})
        glFinalCombinerInputNV(variable, GL_ZERO, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_D_NV, GL_SPARE0_NV, GL_UNSIGNED_IDENTITY_NV, GL_RGB);
    glFinalCombinerInputNV(GL_VARIABLE_G_NV, alpha, GL_UNSIGNED_IDENTITY_NV, GL_ALPHA);
}

// The mean of the four units; with a threshold, only what is brighter than that.
void SetMeanStages(bool threshold)
{
    constexpr GLenum ONE = GL_UNSIGNED_INVERT_NV; // of GL_ZERO
    SetSum(GL_COMBINER0_NV, GL_TEXTURE0_ARB, GL_ZERO, ONE, GL_TEXTURE1_ARB, GL_ZERO, ONE, GL_SPARE0_NV,
           GL_SCALE_BY_ONE_HALF_NV);
    SetSum(GL_COMBINER1_NV, GL_TEXTURE2_ARB, GL_ZERO, ONE, GL_TEXTURE3_ARB, GL_ZERO, ONE, GL_SPARE1_NV,
           GL_SCALE_BY_ONE_HALF_NV);
    SetSum(GL_COMBINER2_NV, GL_SPARE0_NV, GL_ZERO, ONE, GL_SPARE1_NV, GL_ZERO, ONE, GL_SPARE0_NV,
           GL_SCALE_BY_ONE_HALF_NV);
    if (threshold) {
        // Constant 0: the brightness's weights; constant 1: the threshold (GL_ZERO expanded is -1).
        const GLfloat weights[4] = {0.30f, 0.59f, 0.11f, 1.0f};
        const GLfloat level[4] = {THRESHOLD, THRESHOLD, THRESHOLD, 1.0f};
        glCombinerParameterfvNV(GL_CONSTANT_COLOR0_NV, weights);
        glCombinerParameterfvNV(GL_CONSTANT_COLOR1_NV, level);
        SetSum(GL_COMBINER3_NV, GL_SPARE0_NV, GL_CONSTANT_COLOR0_NV, GL_UNSIGNED_IDENTITY_NV, GL_ZERO, GL_ZERO,
               GL_UNSIGNED_IDENTITY_NV, GL_SPARE1_NV, GL_NONE);
        glCombinerOutputNV(GL_COMBINER3_NV, GL_RGB, GL_SPARE1_NV, GL_DISCARD_NV, GL_DISCARD_NV, GL_NONE, GL_NONE,
                           GL_TRUE, GL_FALSE, GL_FALSE);
        SetSum(GL_COMBINER4_NV, GL_SPARE1_NV, GL_ZERO, ONE, GL_CONSTANT_COLOR1_NV, GL_ZERO, GL_EXPAND_NORMAL_NV,
               GL_SPARE1_NV, GL_SCALE_BY_FOUR_NV);
        SetSum(GL_COMBINER5_NV, GL_SPARE0_NV, GL_SPARE1_NV, GL_UNSIGNED_IDENTITY_NV, GL_ZERO, GL_ZERO,
               GL_UNSIGNED_IDENTITY_NV, GL_SPARE0_NV, GL_NONE);
    }
    glCombinerParameteriNV(GL_NUM_GENERAL_COMBINERS_NV, threshold ? 6 : 3);
}

// The four units read `texture`, `reach` texels to each side of the pixel's place in it, diagonally.
void SetTaps(GLuint texture, float reach)
{
    for (int unit = 0; unit < 4; unit++) {
        glActiveTextureARB(GL_TEXTURE0_ARB + unit);
        glBindTexture(GL_TEXTURE_RECTANGLE_ARB, texture);
    }
    glProgramLocalParameter4fARB(GL_VERTEX_PROGRAM_ARB, 0, -reach, -reach, reach, -reach);
    glProgramLocalParameter4fARB(GL_VERTEX_PROGRAM_ARB, 1, -reach, reach, reach, reach);
}

// A quad over `target` showing the texture from (0, bottom) to (width, top).
void DrawInto(const Target& target, float width, float bottom, float top)
{
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, target.framebuffer);
    glViewport(0, 0, target.width, target.height);
    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, bottom);
    glVertex2f(-1.0f, -1.0f);
    glTexCoord2f(width, bottom);
    glVertex2f(1.0f, -1.0f);
    glTexCoord2f(width, top);
    glVertex2f(1.0f, 1.0f);
    glTexCoord2f(0.0f, top);
    glVertex2f(-1.0f, 1.0f);
    glEnd();
}

void Blur(const Target& from, const Target& to, float reach)
{
    SetTaps(from.texture, reach);
    DrawInto(to, static_cast<float>(from.width), 0.0f, static_cast<float>(from.height));
}

// The share of the picture kept at a place on the screen (-1 to 1 each way).
float Vignette(float x, float y)
{
    float out = sqrtf((x * x + y * y) * 0.5f);
    float t = std::max((out - VIGNETTE_START) / (1.0f - VIGNETTE_START), 0.0f);
    return 1.0f - (1.0f - VIGNETTE_CORNER) * t * t;
}

// The window x the vignette + the light x STRENGTH, as much of both as `amount` says, in one blended pass.
void AddOverWindow(const Target& light, float amount)
{
    glActiveTextureARB(GL_TEXTURE0_ARB);
    glBindTexture(GL_TEXTURE_RECTANGLE_ARB, light.texture);
    glProgramLocalParameter4fARB(GL_VERTEX_PROGRAM_ARB, 0, 0.0f, 0.0f, 0.0f, 0.0f);
    const GLfloat strength[4] = {STRENGTH * amount, STRENGTH * amount, STRENGTH * amount, 1.0f};
    glCombinerParameterfvNV(GL_CONSTANT_COLOR0_NV, strength);
    SetSum(GL_COMBINER0_NV, GL_TEXTURE0_ARB, GL_CONSTANT_COLOR0_NV, GL_UNSIGNED_IDENTITY_NV, GL_ZERO, GL_ZERO,
           GL_UNSIGNED_IDENTITY_NV, GL_SPARE0_NV, GL_NONE);
    SetFinal(GL_PRIMARY_COLOR_NV);
    glCombinerParameteriNV(GL_NUM_GENERAL_COMBINERS_NV, 1);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    glViewport(0, 0, windowWidth, windowHeight);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_SRC_ALPHA);
    glBegin(GL_QUADS);
    for (int row = 0; row < VIGNETTE_CELLS; row++) {
        for (int column = 0; column < VIGNETTE_CELLS; column++) {
            constexpr int CORNERS[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
            for (const auto& corner : CORNERS) {
                float u = static_cast<float>(column + corner[0]) / VIGNETTE_CELLS;
                float v = static_cast<float>(row + corner[1]) / VIGNETTE_CELLS;
                float x = u * 2.0f - 1.0f;
                float y = v * 2.0f - 1.0f;
                glColor4f(1.0f, 1.0f, 1.0f, 1.0f - (1.0f - Vignette(x, y)) * amount);
                glTexCoord2f(u * static_cast<float>(light.width), v * static_cast<float>(light.height));
                glVertex2f(x, y);
            }
        }
    }
    glEnd();
}

} // namespace

bool CreateBloom(int width, int height)
{
    windowWidth = width;
    windowHeight = height;
    glGenProgramsARB(1, &program);
    glBindProgramARB(GL_VERTEX_PROGRAM_ARB, program);
    glProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, static_cast<GLsizei>(strlen(BLOOM_PROGRAM)),
                       BLOOM_PROGRAM);
    GLint errorAt = -1;
    glGetIntegerv(GL_PROGRAM_ERROR_POSITION_ARB, &errorAt);
    glActiveTextureARB(GL_TEXTURE0_ARB);
    glGenTextures(1, &windowTexture);
    glBindTexture(GL_TEXTURE_RECTANGLE_ARB, windowTexture);
    SetSampling();
    ready = errorAt < 0 && back_buffer::Share() &&
            MakeTarget(targets[0], width / 8, height / 8) && MakeTarget(targets[1], width / 8, height / 8);
    return ready;
}

void DrawBloom(float amount)
{
    if (!ready)
        return;
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_BLEND);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_CULL_FACE);
    glBindProgramARB(GL_VERTEX_PROGRAM_ARB, program);
    for (int unit = 0; unit < 4; unit++) {
        glActiveTextureARB(GL_TEXTURE0_ARB + unit);
        if (unit == 0)
            glDisable(GL_TEXTURE_2D);
        glEnable(GL_TEXTURE_RECTANGLE_ARB);
    }
    SetFinal(GL_PRIMARY_COLOR_NV);
    // The bright parts: each pixel the mean of four 2 x 2 squares spread over the 8 x 8 of the window's it stands for
    // (all 64 would cost four times the reads, which are most of the pass). The window's first row is its top.
    SetMeanStages(true);
    SetTaps(windowTexture, 2.0f);
    DrawInto(targets[0], static_cast<float>(windowWidth), static_cast<float>(windowHeight), 0.0f);
    SetMeanStages(false);
    Blur(targets[0], targets[1], 1.5f);
    Blur(targets[1], targets[0], 2.5f);
    for (int unit = 1; unit < 4; unit++) {
        glActiveTextureARB(GL_TEXTURE0_ARB + unit);
        glDisable(GL_TEXTURE_RECTANGLE_ARB);
    }
    AddOverWindow(targets[0], amount);
    glDisable(GL_TEXTURE_RECTANGLE_ARB);
    glEnable(GL_TEXTURE_2D);
}

} // namespace render
