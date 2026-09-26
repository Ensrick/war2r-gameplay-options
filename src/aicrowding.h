#pragma once
#include "world.h"

// [general] fix_ai_crowding: a computer player's idle soldier or ship that has stood for 5 s next to one of its own
// production buildings (hall, barracks, shipyard...) or in the lane between a hall and its gold mine is walked a few
// tiles away, so new units and peasants get through. Computer players only, single player only (the caller is behind
// the multiplayer gate). Evidence: docs/research/ai_placement.md section 4.
namespace aicrowding {

void OnTick(const game::World& w, unsigned elapsedMs);
void OnNewMap();
unsigned MoveCount();  // units moved since the map started (tests, log)

}  // namespace aicrowding
