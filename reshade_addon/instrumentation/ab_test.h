#pragma once
// Automatic A/B of one on/off option while the game runs. Every 30 s: four blocks of 15 frames with the option on,
// off, off, on (the mirrored order cancels a scene that drifts), then the option goes back to what it was. Per block
// the frame time and the metered work (core/ab_meter.h); per cycle a line with both sides and the running difference
// with its standard error, in the overlay and in the log (ABTEST).
#include "../core/ab_meter.h"

namespace AbTest {

void Register(AbMeter::Test meter, const char* label, bool* option); // present thread, before or between cycles
void OnFrame(bool paused); // present thread, once a frame; paused: a measurement that would distort both sides runs
void DrawControls(const char* id); // overlay: the switch, the option to test, the last result

} // namespace AbTest
