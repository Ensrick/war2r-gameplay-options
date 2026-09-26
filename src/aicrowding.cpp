#include "aicrowding.h"

#include <cstdlib>
#include <cstring>

#include "config.h"
#include "log.h"
#include "units.h"

using namespace game;

namespace aicrowding {

namespace {

constexpr unsigned kPassEveryMs = 500;
constexpr uint32_t kIdleMs = 5000;         // standing in the way this long before it is moved
constexpr uint32_t kRestMs = 30000;        // a unit that was moved is left alone this long
constexpr int kKeepAway = 3;               // tiles between the new spot and every production building of the owner
constexpr int kSearch = 10;                // tiles searched for that spot
constexpr int kMineRange = 12;             // a hall's nearest gold mine this close has a lane (src/aiplace.cpp)
constexpr uint16_t kLandBlocked = 0x09CE;  // the land movement mask (table 0x8C1AC8), units included: a free tile
constexpr unsigned kMaxSlots = 2048;
constexpr int kMaxProducers = 128, kMaxLanes = 16;
constexpr unsigned kMaxLogLines = 200;

struct Rect {
    int x0, y0, x1, y1;
};
struct Size {
    uint16_t w, h;
};

struct State {
    uint32_t serial;
    uint32_t idleMs;   // idle in the way this long
    uint32_t restMs;   // left alone this long after a move
};
State g_state[kMaxSlots];
unsigned g_sincePassMs = 0;
unsigned g_moves = 0;

Rect RectOf(Unit* u) {
    const Size s = At<Size>(kRvaUnitSizeByType)[TypeOf(u)];
    const int x = Field<int16_t>(u, kOffX), y = Field<int16_t>(u, kOffY);
    return {x, y, x + (s.w ? s.w : 1) - 1, y + (s.h ? s.h : 1) - 1};
}

int Gap(const Rect& a, int x, int y) {
    int gx = 0, gy = 0;
    if (x < a.x0) gx = a.x0 - x;
    else if (x > a.x1) gx = x - a.x1;
    if (y < a.y0) gy = a.y0 - y;
    else if (y > a.y1) gy = y - a.y1;
    return gx > gy ? gx : gy;
}

// Units trained at this building type (trained-at table 0x838248), plus every hall.
bool IsProducer(const World& w, uint8_t type) {
    if (w.typeFlags[type] & kTfTownHall) return true;
    const uint8_t* trainedAt = At<uint8_t>(kRvaTrainedAt);
    for (int u = 0; u < units::kFirstBuilding; ++u)
        if (trainedAt[u] == type) return true;
    return false;
}

// The lane between a hall and its nearest gold mine: the box spanning both footprints, narrowed to the hull's band by
// testing the tile's distance to the segment between the two centres (1.5 tiles either side).
struct Lane {
    double ax, ay, bx, by;
};
bool InLane(const Lane& l, int x, int y) {
    const double px = x + 0.5, py = y + 0.5, dx = l.bx - l.ax, dy = l.by - l.ay;
    const double len2 = dx * dx + dy * dy;
    double t = len2 > 0 ? ((px - l.ax) * dx + (py - l.ay) * dy) / len2 : 0;
    if (t < 0 || t > 1) return false;
    const double cx = l.ax + t * dx - px, cy = l.ay + t * dy - py;
    return cx * cx + cy * cy <= 1.5 * 1.5;
}

Rect g_producers[kMaxProducers];
bool g_producerIsShipyard[kMaxProducers];
int g_producerCount = 0;
Lane g_lanes[kMaxLanes];
Rect g_laneHalls[kMaxLanes];
int g_laneCount = 0;

void Collect(const World& w, uint8_t owner) {
    g_producerCount = g_laneCount = 0;
    for (unsigned i = 0; i < w.unitCount && g_producerCount < kMaxProducers; ++i) {
        Unit* b = UnitAt(w, i);
        if (OwnerOf(b) != owner || (Field<uint16_t>(b, kOffStateFlags) & 0x07)) continue;
        if (!(w.typeFlags[TypeOf(b)] & kTfBuilding) || !IsProducer(w, TypeOf(b))) continue;
        g_producerIsShipyard[g_producerCount] = TypeOf(b) == 0x48 || TypeOf(b) == 0x49;
        g_producers[g_producerCount++] = RectOf(b);
        if (!(w.typeFlags[TypeOf(b)] & kTfTownHall) || g_laneCount >= kMaxLanes) continue;
        const Rect h = RectOf(b);
        Unit* mine = nullptr;
        int best = kMineRange + 1;
        for (unsigned j = 0; j < w.unitCount; ++j) {
            Unit* m = UnitAt(w, j);
            if (TypeOf(m) != kTypeGoldMine || (Field<uint16_t>(m, kOffStateFlags) & 0x07)) continue;
            const Rect mr = RectOf(m);
            int gx = mr.x0 - h.x1, gy = mr.y0 - h.y1;  // footprint to footprint, 1 = touching
            if (h.x0 - mr.x1 > gx) gx = h.x0 - mr.x1;
            if (h.y0 - mr.y1 > gy) gy = h.y0 - mr.y1;
            const int g = gx > gy ? gx : gy;
            if (g < best) {
                best = g;
                mine = m;
            }
        }
        if (!mine) continue;
        const Rect mr = RectOf(mine);
        g_laneHalls[g_laneCount] = h;
        g_lanes[g_laneCount++] = {(h.x0 + h.x1 + 1) / 2.0, (h.y0 + h.y1 + 1) / 2.0, (mr.x0 + mr.x1 + 1) / 2.0,
                                  (mr.y0 + mr.y1 + 1) / 2.0};
    }
}

// In the way: next to one of the owner's production buildings (a ship: next to a shipyard), or in a hall's lane.
bool InTheWay(int x, int y, bool ship) {
    for (int i = 0; i < g_producerCount; ++i)
        if ((!ship || g_producerIsShipyard[i]) && Gap(g_producers[i], x, y) == 1) return true;
    if (ship) return false;
    for (int i = 0; i < g_laneCount; ++i)
        if (Gap(g_laneHalls[i], x, y) > 0 && InLane(g_lanes[i], x, y)) return true;
    return false;
}

bool Free(const World& w, const uint16_t* sq, int x, int y, bool ship) {
    if (x < 0 || y < 0 || x >= w.mapSize || y >= w.mapSize) return false;
    const uint16_t f = sq[y * w.mapSize + x];
    if (ship) return (f & kSqWater) && !(f & (kSqGroundUnit | kSqBuilding));
    return !(f & kLandBlocked);
}

// The nearest free tile of the unit's layer at least kKeepAway from every production building of the owner and off
// every lane. The region check keeps a soldier on its own island (region map 0x91AD7C).
bool NewSpot(const World& w, const uint16_t* sq, const uint16_t* region, Unit* u, bool ship, int16_t* ox, int16_t* oy) {
    const int ux = Field<int16_t>(u, kOffX), uy = Field<int16_t>(u, kOffY);
    const uint16_t r = region ? region[uy * w.mapSize + ux] : 0;
    for (int d = 1; d <= kSearch; ++d)
        for (int y = uy - d; y <= uy + d; ++y)
            for (int x = ux - d; x <= ux + d; ++x) {
                if ((abs(x - ux) > abs(y - uy) ? abs(x - ux) : abs(y - uy)) != d || !Free(w, sq, x, y, ship)) continue;
                if (region && region[y * w.mapSize + x] != r) continue;
                bool ok = true;
                for (int i = 0; i < g_producerCount && ok; ++i) ok = Gap(g_producers[i], x, y) >= kKeepAway;
                for (int i = 0; i < g_laneCount && ok && !ship; ++i) ok = !InLane(g_lanes[i], x, y);
                if (!ok) continue;
                *ox = static_cast<int16_t>(x);
                *oy = static_cast<int16_t>(y);
                return true;
            }
    return false;
}

void Pass(const World& w, unsigned passMs) {
    const uint16_t* sq = *At<uint16_t*>(kRvaSquareFlags);
    const uint16_t* region = *At<uint16_t*>(kRvaRegionMap);
    if (!sq) return;
    int collectedFor = -1;
    for (unsigned i = 0; i < w.unitCount && i < kMaxSlots; ++i) {
        Unit* u = UnitAt(w, i);
        State& s = g_state[i];
        const uint32_t serial = Field<uint32_t>(u, kOffSerial);
        if (s.serial != serial) s = {serial, 0, 0};
        const uint8_t owner = OwnerOf(u);
        const uint32_t tf = w.typeFlags[TypeOf(u)];
        // Computer players' soldiers and ships only: no buildings, flyers (they block nothing), workers (the AI's job
        // manager owns them) or anything busy: attacking, harvesting, patrolling, guarding, on its way.
        if (owner >= kMaxPlayers || At<uint8_t>(kRvaController)[owner] != 1 || !IsActive(u) ||
            (tf & (kTfBuilding | kTfFlyer | kTfWorker)) || !(tf & kTfAttacker) ||
            Field<uint8_t>(u, kOffNextOrder) != kOrderNone ||
            (Field<uint8_t>(u, kOffOrder) != kOrderStop && Field<uint8_t>(u, kOffOrder) != kOrderStand)) {
            s.idleMs = 0;
            continue;
        }
        if (s.restMs > passMs) {
            s.restMs -= passMs;
            s.idleMs = 0;
            continue;
        }
        s.restMs = 0;
        const bool ship = (tf & kTfSea) != 0;
        if (collectedFor != owner) {
            Collect(w, owner);
            collectedFor = owner;
        }
        const int x = Field<int16_t>(u, kOffX), y = Field<int16_t>(u, kOffY);
        if (!InTheWay(x, y, ship)) {
            s.idleMs = 0;
            continue;
        }
        s.idleMs += passMs;
        if (s.idleMs < kIdleMs) continue;
        int16_t nx = 0, ny = 0;
        if (!NewSpot(w, sq, region, u, ship, &nx, &ny)) continue;
        IssueOrder(u, nx, ny, nullptr, kRvaMoveHandler);
        s.idleMs = 0;
        s.restMs = kRestMs;
        if (OrderOf(u) != kOrderMove) continue;
        ++g_moves;
        if (config::g.logAi && g_moves <= kMaxLogLines)
            logx::Write("ai crowding: player %u unit type %u at %d,%d stood in front of its own buildings, moved to %d,%d",
                        owner, TypeOf(u), x, y, nx, ny);
    }
}

}  // namespace

void OnTick(const World& w, unsigned elapsedMs) {
    if (!config::g.fixAiCrowding) {
        g_sincePassMs = 0;
        return;
    }
    g_sincePassMs += elapsedMs;
    if (g_sincePassMs < kPassEveryMs) return;
    const unsigned passMs = g_sincePassMs;
    g_sincePassMs = 0;
    Pass(w, passMs);
}

void OnNewMap() {
    memset(g_state, 0, sizeof(g_state));
    g_sincePassMs = 0;
    g_moves = 0;
}

unsigned MoveCount() { return g_moves; }

}  // namespace aicrowding
