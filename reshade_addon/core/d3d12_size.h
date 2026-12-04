#pragma once
// The bytes a D3D12 resource takes in its heap; 0 when the device has no answer.
#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>

inline uint64_t D3D12AllocationBytes(ID3D12Device* dev, const D3D12_RESOURCE_DESC& desc)
{
    const D3D12_RESOURCE_ALLOCATION_INFO info = dev->GetResourceAllocationInfo(0, 1, &desc);
    return info.SizeInBytes != UINT64_MAX ? info.SizeInBytes : 0;
}

inline uint64_t D3D12AllocationBytes(ID3D12Resource* res)
{
    Microsoft::WRL::ComPtr<ID3D12Device> dev;
    if (FAILED(res->GetDevice(IID_PPV_ARGS(&dev))) || dev == nullptr) return 0;
    return D3D12AllocationBytes(dev.Get(), res->GetDesc());
}
