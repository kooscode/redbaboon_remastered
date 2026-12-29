// XODK's screen transitions as the renderer names them, for the host GPU model: no title ran before, so none is made.
#pragma once

#include <stdint.h>

namespace xodk::graphics::video {

struct PreviousTitleFrame {
    const uint8_t* pixels;
    uint32_t pitch;
    int width;
    int height;
    int bitsPerPixel;
};

inline bool TakePreviousTitleFrame(PreviousTitleFrame*)
{
    return false;
}

inline void ReleasePreviousTitleFrame()
{
}

} // namespace xodk::graphics::video

namespace xodk::graphics::gl {

enum class TransitionEffect : uint32_t { IRIS };
struct Transition;

inline Transition* CreateTransition()
{
    return nullptr;
}

inline void DestroyTransition(Transition*)
{
}

inline void BeginNewScreen(Transition*)
{
}

inline void EndScreen(Transition*)
{
}

inline bool SetPreviousTitleScreen(Transition*, const video::PreviousTitleFrame&)
{
    return false;
}

inline void DrawTransition(Transition*, TransitionEffect, float)
{
}

} // namespace xodk::graphics::gl
