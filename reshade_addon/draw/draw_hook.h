#pragma once
// THE DRAW PATH -- every indexed draw the game issues, and the mod geometry put in its place.
#include <cstdint>
#include <string>
#include <vector>
#include <reshade.hpp>

extern thread_local uint8_t t_x23_claimed;
extern thread_local uint8_t t_x23_shadow;
extern thread_local uint8_t t_x23_cast;
extern thread_local uint8_t t_x23_hidden;
extern thread_local uint32_t t_x23_injected;
extern thread_local uint8_t t_x23_merges; // SkeletonMerger runs the draw's section entered

// True means we drew the mod in the game's place and its own draw must be suppressed.
bool on_draw_indexed_body(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
    uint32_t first_index, int32_t vertex_offset, uint32_t first_instance);
// A6: the bound pipeline draws a character's outline and has no stand-in (OutlineHide), so the game's own draw is to be
// dropped, after the mods' sections for it have run (as 3DMigoto's handling = skip).
bool HideOutlineDraw(reshade::api::command_list* cmd_list);
#ifdef WWMI_DEBUG
// The bound vertex shader's hash, or the pipeline's handle when we never saw its code.
uint64_t DrawVsOrPso(reshade::api::command_list* cmd_list);
// K7 `hidevs`: the game's own draws (indexed, not indexed, indirect) whose DrawVsOrPso is in the set are dropped;
// a mod's draws are not.
bool HideVsSetDraw(reshade::api::command_list* cmd_list);
std::string HideVsSetCommand(const std::vector<std::string>& args);
#endif

// The game's own draw with one of our variants of its shader, where a setting asks for one; true = drawn here. Asked
// wherever a draw stays the game's: when no mod took it, and when a mod's section ran on it and drew nothing.
bool DrawGameVariant(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
    uint32_t first_index, int32_t vertex_offset, uint32_t first_instance);
