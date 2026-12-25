#pragma once
// The game's compute bindings again, after work of ours replaced them on its list. D3D12 keeps them apart from the
// graphics ones: what goes back is what the bind hooks recorded (CmdBlock::cmp_root). The game's heaps are set first.
#include "command_list_registry.h"

// A dispatch of ours bound its own root signature: the game's, and every root argument it had set on it.
void RestoreGameComputeRoot(CmdBlock& b, ID3D12GraphicsCommandList* cl);
// Our heaps were set and nothing more: the tables, which go with their heap.
void RestoreGameComputeTables(const CmdBlock& b, ID3D12GraphicsCommandList* cl);

#ifdef WWMI_DEBUG
// CMPKEPT: the game's compute work (`how` names the call) used bindings it had set before ours replaced them.
void NoteGameCompute(reshade::api::command_list* cmd_list, const char* how);
#endif
