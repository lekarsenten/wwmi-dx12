#pragma once
#include <d3d12.h>
#include <cstdint>

void GpuProgressTick(ID3D12Device* dev, ID3D12CommandQueue* const* queues, unsigned n);
// The last value signalled on every fenced queue; work submitted after it is covered by the next one.
uint64_t GpuSignalled();
bool GpuFencesQueue(const ID3D12CommandQueue* queue);
uint64_t GpuStamp();
bool GpuPassed(uint64_t stamp);
