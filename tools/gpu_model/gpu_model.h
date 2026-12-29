// The host's model of the NV2A (tools/gpu_model, docs/design.md §9): a GL that draws nothing but runs every vertex
// program on its vertices, clips, culls and rasterizes the triangles into a coarse depth buffer, and adds up by
// render::Stage what the GPU would do: vertices transformed, vertex instructions, pixels drawn and their cost.
#pragma once

#include "render/render.h"

#include <stdint.h>

namespace gpu_model {

// What one stage sent the GPU in a frame, and the model's estimate of the time it takes.
struct StageWork {
    int draws = 0;
    int triangles = 0;        // sent
    int trianglesDrawn = 0;   // left after clipping and culling (with a pixel or more)
    int trianglesOutside = 0; // wholly outside the view
    int trianglesBack = 0;    // facing away (culled)
    int trianglesTiny = 0;    // in view and facing but covering no pixel centre
    int byDepth[6] = {};      // triangles sent by the view depth of their first corner (DEPTH_BANDS)
    int indices = 0;
    int vertices = 0;         // vertex program runs (first-in, first-out cache of CACHE_ENTRIES)
    double instructions = 0;  // vertices x program length
    double pixels = 0;        // rasterized
    double pixelsPassed = 0;  // passing the depth test (the rest are rejected before shading)
    double pixelClocks = 0;   // pipeline clocks for the pixels passed (all four pipelines' share)
    double bytes = 0;         // memory traffic of the pixels: colour, depth, blending and texels
    double vertexMs = 0;      // the vertex units' time
    double pixelMs = 0;       // the pixel pipelines' time (clocks or memory, whichever is longer, per draw)
    double gpuMs = 0;         // per draw the longer of the two, summed
    int longestProgram = 0;   // instructions of the longest program the stage used
};

struct FrameWork {
    StageWork stages[render::STAGE_COUNT];
    double clearBytes = 0;
};

// The post-transform cache the model assumes, and the NV2A's rates: two vertex units at one instruction a clock,
// four pixel pipelines, 233 MHz; memory at 6.4 GB/s, of which about 70 % is usable.
constexpr int CACHE_ENTRIES = 16;
constexpr double CLOCKS_PER_MS = 233333.0;
constexpr double VERTEX_UNITS = 2.0;
constexpr double PIXEL_PIPELINES = 4.0;
constexpr double BYTES_PER_MS = 6.4e6 * 0.7;

// The view depth bands of StageWork.byDepth (metres; the last is beyond the last limit).
constexpr float DEPTH_BANDS[5] = {150.0f, 300.0f, 600.0f, 1200.0f, 2400.0f};

// Turns the model on for the frames that follow (off: draws are only counted by the renderer, nothing is run).
void SetModelling(bool on);
// The work of the last frame that was modelled (the swap ends a frame).
const FrameWork& LastFrame();
// A hash of the window's depth buffer as the last modelled frame left it: equal for two ways to draw the same picture.
uint64_t LastDepthHash();
// Frames ended so far.
int FramesEnded();
// Each vertex program's name and length, as the renderer loaded them: "lit 80, unlit 63, ...".
const char* ProgramLengths();

} // namespace gpu_model
