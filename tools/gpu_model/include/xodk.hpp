// The few XODK calls the renderer makes, for the host GPU model (tools/gpu_model): statistics that read as zero.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace xodk::graphics::gpu {

struct PushBufferStatistics {
    uint64_t words = 0;
    uint64_t waitCycles = 0;
};

struct MemoryStatistics {
    size_t usedBytes = 0;
    size_t reservedBytes = 0;
};

PushBufferStatistics GetPushBufferStatistics();
MemoryStatistics GetMemoryStatistics();
size_t GetFramebufferBytes();
bool SetPushBufferSize(size_t bytes);

} // namespace xodk::graphics::gpu

namespace xodk::runtime::memory {

size_t GetAvailableMemoryBytes();

} // namespace xodk::runtime::memory
