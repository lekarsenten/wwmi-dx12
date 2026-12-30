// char_lights.h -- OURS. A48, A49, light sources on characters: the game's own lamps light them too (docs/notes/core/char_lights.md).
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>
#include <reshade.hpp>
#include "../addon/settings.h"
#include "../core/cb_ring.h"

struct LampVariant;
struct RootCbvBind;

class CharLights {
public:
    // A draw of the game's that lights the scenery with lamps, drawn here with its variant that does not leave out
    // characters: true. Every other draw is left to the game.
    bool Draw(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count, uint32_t first_index,
        int32_t vertex_offset, uint32_t first_instance)
    {
        return g_settings.char_lights &&
            DrawWith(cmd_list, index_count, instance_count, first_index, vertex_offset, first_instance);
    }
#ifdef WWMI_DEBUG
    std::string Command(const std::vector<std::string>& args); // K7 `lamps`
#endif

private:
    struct Copy {
        uint64_t key = 0; // CopyKey
        uint64_t ours = 0;
        uint32_t frame = 0;
    };
    bool DrawWith(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
        uint32_t first_index, int32_t vertex_offset, uint32_t first_instance);
    uint64_t ViewWith(const RootCbvBind& view, const LampVariant& lamp);

    std::mutex mutex_;
    std::vector<Copy> copies_; // of the view constants, this frame's
    CbRing ring_;
    std::atomic<uint32_t> small_draws_{ 0 };
    std::atomic<uint32_t> one_lamp_draws_{ 0 };
    std::atomic<uint32_t> last_frame_{ 0 };
};
inline CharLights g_char_lights;
