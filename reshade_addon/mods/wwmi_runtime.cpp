// ===========================================================================
//  wwmi_runtime.cpp -- the file/buffer helpers the addon's loaders share (WwmiReadFile,
//  WwmiReplaceFile, WwmiMakeBuffer). See wwmi_runtime.h.
// ===========================================================================
#include "wwmi_runtime.h"
#include "../core/d3d12_buffer.h"
#include <d3d12.h>
#include <wrl.h>
#include <vector>
#include <cstdio>

using Microsoft::WRL::ComPtr;

std::vector<uint8_t> WwmiReadFile(const wchar_t* path)
{
    std::vector<uint8_t> b;
    FILE* f = nullptr;
    _wfopen_s(&f, path, L"rb");
    if (!f) return b;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n > 0) {
        b.resize(n);
        fread(b.data(), 1, n, f);
    }
    fclose(f);
    return b;
}

bool WwmiReplaceFile(const std::wstring& path, std::initializer_list<FilePart> parts)
{
    const std::wstring tmp = path + L".tmp";
    const HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    for (const FilePart& p : parts) {
        DWORD wrote = 0;
        ok = ok && (!p.size || (WriteFile(f, p.data, (DWORD)p.size, &wrote, nullptr) && wrote == p.size));
    }
    CloseHandle(f);
    if (ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    DeleteFileW(tmp.c_str());
    return false;
}

ComPtr<ID3D12Resource> WwmiMakeBuffer(
    ID3D12Device* dev, UINT64 bytes, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state)
{
    ComPtr<ID3D12Resource> r;
    CreateD3D12Buffer(dev, heap, bytes, state, &r, flags);
    return r;
}
