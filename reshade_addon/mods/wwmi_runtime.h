#pragma once
#include <d3d12.h>
#include <wrl.h>
#include <initializer_list>
#include <string>
#include <vector>
#include <cstdint>

// Shared small helpers.
std::vector<uint8_t> WwmiReadFile(const wchar_t* path);
struct FilePart {
    const void* data;
    size_t size;
};
// The parts, one after another, as the whole file: written beside it, then moved over it. False = the file is as before.
bool WwmiReplaceFile(const std::wstring& path, std::initializer_list<FilePart> parts);
Microsoft::WRL::ComPtr<ID3D12Resource> WwmiMakeBuffer(
    ID3D12Device* dev, UINT64 bytes, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state);
