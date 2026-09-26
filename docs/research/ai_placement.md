# Where the computer builds, and how it closes in its own production (static RE, Warcraft II: Remastered 1.0.2.2818)

The author (2026-09-25): "The AI sometimes blocks off their own production, can you add an update to fix that".
Built as `[general] fix_ai_placement` (`src/aiplace.cpp`, hook in `src/hook.cpp`), on by default. VA = RVA + 0x400000.

## 1. The computer's site search

`FUN_004dbc30(Unit* worker, int16 out[2], uint32 type)` (cdecl, nonzero = found) jumps through `0x8C5BA0[type]`:

| Types | Searcher | What it does |
|---|---|---|
| farm, pig farm 0x3A / 0x3B | `FUN_004db6d0` | rings around the nearest own hall (`FUN_004dbc50`), step 2 (`farms.md`) |
| barracks, church, altar, scout towers, stables, inventor, aviary, lumber mills, mage tower, temple, blacksmiths, guard / cannon towers (0x3C..0x47, 0x4C, 0x4D, 0x50..0x53, 0x60..0x63) | `FUN_004db690` | the same ring search `FUN_004dbce0(worker, out, hall tile, type, 6)`: step 6 |
| foundry, refinery 0x4E / 0x4F / 0x54 / 0x55 | `FUN_004db710` | only with a shipyard (`0x91B60C[owner]`), ring search step 1 |
| shipyards 0x48 / 0x49 | `FUN_004db760` | picks an oil patch (`FUN_004da2b0`), then the ring search around it (`0x4DB7EC`) |
| halls, keeps, castles 0x4A / 0x4B / 0x58..0x5B | `FUN_004db500` | the owner's nearest gold mine with gold left in its region, then a ring search around it (`FUN_004db1c0`, `FUN_004db970` at `0x4DB64D`) |

Callers of `FUN_004dbc30`: `0x4DA400` (the build list `FUN_004da300`) and `0x4DAE3A`, `0x4DAE51`, `0x4DAF99` (the
worker manager `FUN_004dad80`); both run for computer players only (`aijobs.cpp`, `ai_stall.md`).

`FUN_004dbce0` stores the worker (`0x92381C`), type (`0x92380E`), footprint size (`0x923810`), the worker's region
(`0x923818`) and the square mask (`0x923814`: `0x0DDE`, `0x0D11` for coast buildings), then walks rings of growing
size around the centre with `FUN_004db970(out, x, y, ring)`; 2 = found, 1 = give up. `FUN_004db970` walks one
ring; each tile must be in the worker's region, on the map with its footprint, have none of the mask bits on any
footprint square (plus a 1-tile margin when `0x923808` is set), and pass **`FUN_004b4a50(worker, x, y, type)` at
`0x4DBAB5`**: `test ax, ax` / `jne 0x4DBB53` = rejected, go on to the next tile of the ring, then the next ring.
Shipyards then also need a shore tile of the right kind. The first tile that passes is taken.

`FUN_004b4a50` is also called by the player's placement test `FUN_004dc210` (`0x4DC267`, `0x4DC2A6`), which the
build action runs again when the worker arrives. The call at `0x4DBAB5` is used only by the ring walker.

## 2. How a trained unit gets out

The finish handler `FUN_004acb00` calls `CreateUnitNear` `FUN_004edfa0`, which searches the rings up to 12 tiles
around the building (`FUN_004e2e40(.., 0xC, ..)`) with the predicate `0x4EE080`: a free tile of the unit's movement
layer. The predicate only checks the region when `0x9348BE` is set, and `CreateUnitNear` clears it (`0x4EDFD9`). So
a new unit appears on the nearest free tile, **whether or not that tile connects to the rest of the map**: a barracks
closed in by other buildings and rock still "produces", but its units stand in a pocket they cannot leave, or on the
far side of a wall of buildings. Only when no free tile exists within 12 tiles does the finish handler refund the
price and show "exit blocked" (to the local player only). Either way the building is idle again: the stall is not
visible as "in progress". That is the "blocked off production" the author sees; no per-building sealed flag exists.

## 3. The fix

`hook.cpp` redirects the call at `0x4DBAB5` (byte-verified: `E8 -> 0x4B4A50`, then `83 C4 10 66 85 C0 0F 85`) to
a cdecl stand-in that calls the original and hands the answer to `aiplace::Filter`. When the original says "usable"
(0), the owner is a computer player (controller byte 1), the game is single player and `fix_ai_placement` is on, the
candidate is refused (1, so the ring walk goes on by itself) when:

1. **Lane:** any tile within 2 of its footprint lies in the convex hull of one of the owner's halls and that hall's
   nearest gold mine (within 12 tiles), the hall's own tiles excepted (`src/farms.cpp`'s band rule).
2. **Sealed:** one of the owner's production buildings (a type some unit is trained at in `0x838248`, and every
   hall) or any gold mine within 2 tiles of the footprint would be left without a neighbour tile that connects to the
   edge of a 45 x 45 window around the site, over land tiles free of the movement mask `0x08CE` (the game's land mask
   `0x09CE` of `0x8C1AC8` without 0x100: units walk away). A shipyard needs a free water neighbour instead. A
   building that had no such neighbour before is not held against the site (otherwise a pocket that already exists
   would stop the computer building anywhere near it).

Nothing else changes: the AI's own bookkeeping, payment and orders are untouched, and when the whole search finds
nothing the computer does what it always does without a site (tries again on a later step).

Selftest `AiPlacementTests`: the real search on the mapped exe puts the computer's barracks at 14,14 for a hall at
20,20. With a barracks of its own walled in by rock except on that site's side, the fix sends the search elsewhere and
the new site leaves the way out free; a barracks already walled in does not move the site; a human's search is never
touched; a gold mine beyond the site moves it out of the lane. `log_ai` writes the first 200 refusals.

## 4. Idle units in the way (`[general] fix_ai_crowding`, `src/aicrowding.cpp`)

The author: "they leave ships hanging out in front of their shipyard and units blocking their town hall". Idle
units are what the new ones have to walk around, and the unit placement of section 2 puts a new unit on the nearest
FREE tile: a ring of idle soldiers pushes it further out, or into a pocket.

Can moving them break the computer's attacks? No, from the code:
- The waits (`WAITFOR landForce / seaForce / airForce`, `ai_stall.md` section 2) read counters that `FUN_004B5220`
  keeps per complete unit, by type flags only: where the unit stands never enters them.
- A wave is sent by `FUN_004CC120` walking the player's unit list with type-only filters (`0x4CBAE0` land: `f & 0x1F`,
  bit 0x80000 attacker, none of `0x600030A`; `0x4CBB20` sea; `0x4CBB60` air) and handing out attack orders: there is
  no gather point and no "force member" mark; the units walk to the target from wherever they stand.
So an idle computer soldier can be moved a few tiles without the AI noticing. Busy units are never touched.

Rule, every 500 ms of play, computer players (controller 1) only, single player only: a soldier or ship (type flag
0x80000 attacker, no worker 0x100, no flyer 0x2, no building) on order stop or stand with nothing in the next-order
slot, standing next to one of its owner's production buildings (a ship: next to a shipyard) or within 1.5 tiles of
the line between a hall's centre and its nearest gold mine's (12 tiles), for 5 s, is sent (`game::IssueOrder`, move)
to the nearest free tile of its layer (land: none of the movement mask `0x09CE`; ship: water without a unit or a
building) in its own region, 3+ tiles from every production building of its owner and off every lane, within 10
tiles; then it is left alone for 30 s. Workers are the job manager's (`aijobs.cpp`) and are never moved.

## [unverified]

- Whether the computer's worker then tries the next building on its list or waits when no site is found at all (the
  callers were not followed past the "not found" return).
- The predicate `0x4EE080` beyond its region branch (which layer bits it tests for ships vs land units).
