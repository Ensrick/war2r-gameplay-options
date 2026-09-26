#pragma once
#include <cstdint>

#include "world.h"

// [general] fix_ai_placement: the computer's build-site search FUN_004dbc30 walks rings of candidate tiles and takes
// the first one its per-tile test FUN_004b4a50 accepts (call at 0x4DBAB5). hook.cpp routes that one call through
// Filter: a computer player's candidate is refused when the building would leave one of its production buildings or
// a gold mine with no free tile reachable from outside, or stand in the lane between a hall and its nearest gold mine.
// The ring walk then goes on to the next candidate by itself. Evidence: docs/research/ai_placement.md
namespace aiplace {

// orig = what FUN_004b4a50 answered (0 = the site may be used). Returns what the ring walker sees.
uint16_t Filter(uint16_t orig, game::Unit* worker, int x, int y, int type);

unsigned RefusedCount();  // candidates refused since load (tests, log)

}  // namespace aiplace
