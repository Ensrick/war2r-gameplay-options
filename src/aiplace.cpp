#include "aiplace.h"

#include <cstdio>
#include <cstring>

#include "config.h"
#include "log.h"
#include "units.h"

using namespace game;

namespace aiplace {

namespace {

constexpr int kWindow = 20;               // tiles around the candidate the reachability flood covers
constexpr int kSide = 2 * kWindow + 5;    // + the largest footprint (4) + 1
constexpr int kMineRange = 12;            // a hall's nearest gold mine this close has a lane to keep open
constexpr int kLaneClearance = 2;         // tiles kept between a building and that lane (src/farms.cpp's band rule)
constexpr uint16_t kLandBlocked = 0x08CE; // what stops a land unit (the movement mask 0x09CE of table 0x8C1AC8)
                                          // minus 0x100: a unit standing there walks away
constexpr int kMaxChecked = 128;

unsigned g_refused = 0;
constexpr unsigned kMaxLogLines = 200;  // the search runs often: the first refusals are enough to see what it does

struct Rect {
    int x0, y0, x1, y1;
};

struct Size {
    uint16_t w, h;
};

Rect RectOf(Unit* u) {
    const Size s = At<Size>(kRvaUnitSizeByType)[TypeOf(u)];
    const int x = Field<int16_t>(u, kOffX), y = Field<int16_t>(u, kOffY);
    return {x, y, x + (s.w ? s.w : 1) - 1, y + (s.h ? s.h : 1) - 1};
}

int Gap(const Rect& a, const Rect& b) {
    int gx = b.x0 - a.x1, gy = b.y0 - a.y1;
    if (a.x0 - b.x1 > gx) gx = a.x0 - b.x1;
    if (a.y0 - b.y1 > gy) gy = a.y0 - b.y1;
    if (gx < 0) gx = 0;
    if (gy < 0) gy = 0;
    return gx > gy ? gx : gy;
}

bool Inside(const Rect& r, int x, int y) { return x >= r.x0 && x <= r.x1 && y >= r.y0 && y <= r.y1; }

// Units trained at this building type: the trained-at table (0x838248, unit type -> building type), plus every hall.
bool IsProducer(const World& w, uint8_t type) {
    if (w.typeFlags[type] & kTfTownHall) return true;
    const uint8_t* trainedAt = At<uint8_t>(kRvaTrainedAt);
    for (int u = 0; u < units::kFirstBuilding; ++u)
        if (trainedAt[u] == type) return true;
    return false;
}

bool IsShipyard(uint8_t type) { return type == 0x48 || type == 0x49; }

// Convex hull of two footprints in tile-edge coordinates, and a tile-centre-in-hull test (as src/farms.cpp).
struct Hull {
    double x[8], y[8];
    int n;
};
double Cross(double ox, double oy, double ax, double ay, double bx, double by) {
    return (ax - ox) * (by - oy) - (ay - oy) * (bx - ox);
}
Hull HullOf(const Rect& a, const Rect& b) {
    double px[8] = {double(a.x0), double(a.x1 + 1), double(a.x0), double(a.x1 + 1),
                    double(b.x0), double(b.x1 + 1), double(b.x0), double(b.x1 + 1)};
    double py[8] = {double(a.y0), double(a.y0), double(a.y1 + 1), double(a.y1 + 1),
                    double(b.y0), double(b.y0), double(b.y1 + 1), double(b.y1 + 1)};
    int idx[8] = {0, 1, 2, 3, 4, 5, 6, 7};
    for (int i = 1; i < 8; ++i)
        for (int j = i; j > 0 && (px[idx[j]] < px[idx[j - 1]] || (px[idx[j]] == px[idx[j - 1]] && py[idx[j]] < py[idx[j - 1]]));
             --j) {
            const int t = idx[j];
            idx[j] = idx[j - 1];
            idx[j - 1] = t;
        }
    int h[17], k = 0;
    for (int i = 0; i < 8; ++i) {
        while (k >= 2 && Cross(px[h[k - 2]], py[h[k - 2]], px[h[k - 1]], py[h[k - 1]], px[idx[i]], py[idx[i]]) <= 0) --k;
        h[k++] = idx[i];
    }
    for (int i = 6, lower = k + 1; i >= 0; --i) {
        while (k >= lower && Cross(px[h[k - 2]], py[h[k - 2]], px[h[k - 1]], py[h[k - 1]], px[idx[i]], py[idx[i]]) <= 0) --k;
        h[k++] = idx[i];
    }
    Hull hull{};
    hull.n = k - 1;
    for (int i = 0; i < hull.n; ++i) {
        hull.x[i] = px[h[i]];
        hull.y[i] = py[h[i]];
    }
    return hull;
}
bool TileInHull(const Hull& hull, int tx, int ty) {
    const double cx = tx + 0.5, cy = ty + 0.5;
    for (int i = 0; i < hull.n; ++i) {
        const int j = (i + 1) % hull.n;
        if (Cross(hull.x[i], hull.y[i], hull.x[j], hull.y[j], cx, cy) < 0) return false;
    }
    return true;
}

// Land tiles reachable from the edge of a window around the site ("the rest of the map"), with the new building
// standing on `site` (or not, when site is null).
uint8_t g_reach[kSide * kSide];
int g_ox, g_oy;  // window origin

bool Walkable(const World& w, const uint16_t* sq, const Rect* site, int x, int y) {
    if (x < 0 || y < 0 || x >= w.mapSize || y >= w.mapSize) return false;
    if (site && Inside(*site, x, y)) return false;
    return !(sq[y * w.mapSize + x] & kLandBlocked);
}

void Flood(const World& w, const uint16_t* sq, const Rect& around, const Rect* site) {
    g_ox = around.x0 - kWindow;
    g_oy = around.y0 - kWindow;
    memset(g_reach, 0, sizeof(g_reach));
    static int16_t queue[kSide * kSide][2];
    int head = 0, tail = 0;
    auto push = [&](int x, int y) {
        const int lx = x - g_ox, ly = y - g_oy;
        if (lx < 0 || ly < 0 || lx >= kSide || ly >= kSide || g_reach[ly * kSide + lx]) return;
        if (!Walkable(w, sq, site, x, y)) return;
        g_reach[ly * kSide + lx] = 1;
        queue[tail][0] = static_cast<int16_t>(x);
        queue[tail][1] = static_cast<int16_t>(y);
        ++tail;
    };
    for (int k = 0; k < kSide; ++k) {  // the window's edge is "outside"
        push(g_ox + k, g_oy);
        push(g_ox + k, g_oy + kSide - 1);
        push(g_ox, g_oy + k);
        push(g_ox + kSide - 1, g_oy + k);
    }
    while (head < tail) {
        const int x = queue[head][0], y = queue[head][1];
        ++head;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
                if (dx || dy) push(x + dx, y + dy);
    }
}

bool Reached(int x, int y) {
    const int lx = x - g_ox, ly = y - g_oy;
    return lx >= 0 && ly >= 0 && lx < kSide && ly < kSide && g_reach[ly * kSide + lx];
}

// Has the footprint a neighbour tile a new unit (or a peasant) can use: for a shipyard any free water tile, for
// anything else a land tile connected to the outside in the last flood.
bool HasExit(const World& w, const uint16_t* sq, const Rect& b, const Rect* site, bool water) {
    for (int y = b.y0 - 1; y <= b.y1 + 1; ++y)
        for (int x = b.x0 - 1; x <= b.x1 + 1; ++x) {
            if (Inside(b, x, y) || x < 0 || y < 0 || x >= w.mapSize || y >= w.mapSize) continue;
            if (water) {
                const uint16_t f = sq[y * w.mapSize + x];
                if ((f & kSqWater) && !(f & kSqBuilding) && !(site && Inside(*site, x, y))) return true;
            } else if (Reached(x, y)) {
                return true;
            }
        }
    return false;
}

char g_why[96];

// True when a building of `type` with its top-left on x, y must not be built there by this computer player.
bool Refuse(const World& w, Unit* worker, int x, int y, int type) {
    const uint16_t* sq = *At<uint16_t*>(kRvaSquareFlags);
    if (!sq) return false;
    const Size s = At<Size>(kRvaUnitSizeByType)[type];
    const Rect site = {x, y, x + (s.w ? s.w : 1) - 1, y + (s.h ? s.h : 1) - 1};
    const uint8_t owner = OwnerOf(worker);

    // 1. The lane between each of the owner's halls and its nearest gold mine (within 12 tiles): nothing within
    //    2 tiles of the hull of both footprints, the hall's own tiles excepted (src/farms.cpp's band rule).
    Unit* checked[kMaxChecked];
    int checkedCount = 0;
    for (unsigned i = 0; i < w.unitCount; ++i) {
        Unit* h = UnitAt(w, i);
        if (OwnerOf(h) != owner || (Field<uint16_t>(h, kOffStateFlags) & 0x07) || !(w.typeFlags[TypeOf(h)] & kTfTownHall)) continue;
        const Rect hr = RectOf(h);
        if (Gap(hr, site) > kMineRange + kLaneClearance + 4) continue;
        Unit* mine = nullptr;
        int best = kMineRange + 1;
        for (unsigned j = 0; j < w.unitCount; ++j) {
            Unit* m = UnitAt(w, j);
            if (TypeOf(m) != kTypeGoldMine || (Field<uint16_t>(m, kOffStateFlags) & 0x07)) continue;
            const int g = Gap(RectOf(m), hr);
            if (g < best) {
                best = g;
                mine = m;
            }
        }
        if (!mine) continue;
        const Hull lane = HullOf(hr, RectOf(mine));
        for (int ty = site.y0 - kLaneClearance; ty <= site.y1 + kLaneClearance; ++ty)
            for (int tx = site.x0 - kLaneClearance; tx <= site.x1 + kLaneClearance; ++tx)
                if (!Inside(hr, tx, ty) && TileInHull(lane, tx, ty)) {
                    sprintf_s(g_why, "in the lane between its hall at %d,%d and the gold mine", hr.x0, hr.y0);
                    return true;
                }
    }

    // 2. Every production building of the owner, and every gold mine, near the site keeps a way out.
    for (unsigned i = 0; i < w.unitCount && checkedCount < kMaxChecked; ++i) {
        Unit* b = UnitAt(w, i);
        if (Field<uint16_t>(b, kOffStateFlags) & 0x07) continue;
        const bool mine = TypeOf(b) == kTypeGoldMine;
        if (!mine && (OwnerOf(b) != owner || !(w.typeFlags[TypeOf(b)] & kTfBuilding) || !IsProducer(w, TypeOf(b)))) continue;
        if (Gap(RectOf(b), site) > 2) continue;  // only a neighbour can be sealed off by this building
        checked[checkedCount++] = b;
    }
    if (!checkedCount) return false;
    Flood(w, sq, site, &site);
    for (int i = 0; i < checkedCount; ++i) {
        Unit* b = checked[i];
        const Rect br = RectOf(b);
        const bool water = IsShipyard(TypeOf(b));
        if (HasExit(w, sq, br, &site, water)) continue;
        // No way out with the building: was there one without it? A building that was already sealed is not this
        // site's doing, and refusing every site around it would stop the computer building at all.
        if (!water) {
            Flood(w, sq, site, nullptr);
            const bool before = HasExit(w, sq, br, nullptr, false);
            Flood(w, sq, site, &site);
            if (!before) continue;
        } else if (!HasExit(w, sq, br, nullptr, true)) {
            continue;
        }
        const units::Building* name = units::FindBuildingById(TypeOf(b));
        sprintf_s(g_why, "it would close in its %s at %d,%d", name ? name->name : "building", br.x0, br.y0);
        return true;
    }
    return false;
}

}  // namespace

uint16_t Filter(uint16_t orig, Unit* worker, int x, int y, int type) {
    if (orig != 0 || !config::g.fixAiPlacement || !worker) return orig;
    if (*At<uint32_t>(kRvaNetGame) != 0) return orig;  // a network game runs the AI on every machine: never touch it
    const uint8_t owner = OwnerOf(worker);
    if (owner >= kMaxPlayers || At<uint8_t>(kRvaController)[owner] != 1) return orig;  // computer players only
    World w;
    if (!BuildWorld(w) || type < 0 || type >= 110) return orig;
    if (!Refuse(w, worker, static_cast<int16_t>(x), static_cast<int16_t>(y), type)) return orig;
    ++g_refused;
    if (config::g.logAi && g_refused <= kMaxLogLines) {
        const units::Building* name = units::FindBuildingById(static_cast<uint8_t>(type));
        logx::Write("ai placement: player %u %s at %d,%d refused: %s", owner, name ? name->name : "building",
                    static_cast<int16_t>(x), static_cast<int16_t>(y), g_why);
    }
    return 1;  // "not here": the ring walk goes on to the next candidate
}

unsigned RefusedCount() { return g_refused; }

}  // namespace aiplace
