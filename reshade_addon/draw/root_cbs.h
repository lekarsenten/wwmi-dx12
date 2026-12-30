// root_cbs.h -- OURS. A draw that reads one of the game's constant buffers in a changed copy (docs/notes/core/char_lights.md).
#pragma once
#include <cstdint>
#include <d3d12.h>
#include <reshade.hpp>

// The buffer at address `of` is to be read at `by`; nothing when `by` is 0.
struct CbSwap {
    uint64_t of = 0;
    uint64_t by = 0;
    explicit operator bool() const { return by != 0; }
};

// How many bytes of the buffer bound at `va` a stage ('v' or 'p') of the bound pipeline declares; 0: it reads none.
uint32_t DeclaredCbBytes(reshade::api::command_list* cmd_list, char stage, uint64_t va);

// Binds the copy wherever the game has the buffer as a graphics root argument, and the buffer again at its end.
class RootCbSwap {
public:
    RootCbSwap(reshade::api::command_list* cmd_list, ID3D12GraphicsCommandList* cl, const CbSwap& swap);
    ~RootCbSwap();
    RootCbSwap(const RootCbSwap&) = delete;
    RootCbSwap& operator=(const RootCbSwap&) = delete;

private:
    void Bind(uint64_t va) const;

    reshade::api::command_list* cmd_list_;
    ID3D12GraphicsCommandList* cl_;
    CbSwap swap_;
};
