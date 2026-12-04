#pragma once
// Behaviour toggles of the ported engine's DX12 layer, each an A/B kept for a reason.

namespace MigotoPort {

inline bool g_inherit_game_viewport = true;

inline bool g_uav_barrier = true;

inline bool g_blend_write_all_rt = false;

inline bool g_port_post_split = true;

inline bool g_buffers_in_vram = true;

inline bool g_lazy_restore = true;

inline bool g_upload_footprint_cache = true;

inline bool g_own_command_run = true;

} // namespace MigotoPort
