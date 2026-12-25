// game_vs_draw.h -- a section's [CustomShader] that sets only `ps`, drawn on the game's vertex shader.
//
// DX11 keeps the context's vertex shader around such a [CustomShader], so the mod's pixel shader reads what the
// game's vertex shader writes. On DX12 the game's vertex shader is DXIL and D3D12 links the stages by semantic name,
// so the pixel shader is compiled again from its HLSL file with dxcompiler, its inputs renamed to the outputs the
// game's vertex shader writes (UE writes TEXCOORD10 as "TEXCOORD10_centroid"). The section's root
// signature also takes the game vertex shader's registers, which the draw inherits from the game's bindings.
#pragma once
#include "../migoto/dx12_bridge.h"
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

class GameVsDraws {
public:
    // What is drawn in the list pixel shader's place: debug-build checks set by the debug pipe (`gamevsps`).
    enum class Probe { Real, Magenta, VertexColor, GamePixel };

    // The pixel shader of `path` built for the game's vertex shader `game_vs` (the game's own pixel shader is
    // `game_ps`); null when it cannot be built (logged once per file, vertex shader output signature and probe).
    // `content` identifies what the file compiled to for the mods as loaded: another one is an edited file, built
    // again. Slow the first time: the worker's (ModPsoWorker).
    std::shared_ptr<const std::vector<uint8_t>> Pixel(const wchar_t* path, uint64_t content, const void* game_vs,
        size_t game_vs_size, const void* game_ps, size_t game_ps_size);
    void SetProbe(Probe p) { probe_.store((int)p, std::memory_order_relaxed); }
    Probe GetProbe() const { return (Probe)probe_.load(std::memory_order_relaxed); }
    // The registers the vertex shader of the game pipeline `pso` reads; false when one cannot be taken over, or while
    // the worker has not read them yet.
    bool VertexRegisters(uint64_t pso, std::vector<MigotoPort::GameRegister>& out);

private:
    struct VertexRegs {
        bool ok = false;
        std::vector<MigotoPort::GameRegister> regs;
    };
    struct PixelBuild {
        std::wstring path;
        uint64_t content = 0;
        std::shared_ptr<const std::vector<uint8_t>> code; // null = failed
    };
    void ReadVertex(uint64_t vs, const struct PsoClone& clone);

    std::atomic<int> probe_{ 0 };
    std::mutex pixels_mutex_; // held through a build
    std::unordered_map<uint64_t, PixelBuild> pixels_; // by file, content and game inputs
    std::mutex vertex_mutex_;
    std::unordered_map<uint64_t, VertexRegs> vertex_; // by vertex shader hash
};
extern GameVsDraws g_game_vs_draws;
