// XODK's frame statistics as the renderer names them, for the host GPU model: never made (the model has its own report).
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace xodk::graphics::gl {

struct FrameStatistics;

struct FrameStatisticsSettings {
    float reportSeconds = 5.0f;
    bool printToDebugOutput = true;
};

struct FrameReport {};

inline FrameStatistics* CreateFrameStatistics(const FrameStatisticsSettings&)
{
    return nullptr;
}

inline void BeginFrame(FrameStatistics*)
{
}

inline bool EndFrame(FrameStatistics*)
{
    return false;
}

inline void BeginPass(FrameStatistics*, const char*)
{
}

inline void EndPass(FrameStatistics*)
{
}

inline FrameReport GetLastFrameReport(const FrameStatistics*)
{
    return {};
}

inline size_t FormatFrameReport(const FrameReport&, const char*, char* text, size_t size)
{
    if (size > 0)
        text[0] = '\0';
    return 0;
}

} // namespace xodk::graphics::gl
