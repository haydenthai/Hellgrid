// HELLGRID with detectors: the phase 1 game plus the hooks filled in.
// Build: make phase4        Run: build/doom_ac
#define WITH_ANTICHEAT
#include "../phase1-game/main.cpp"
#include "anticheat.h"

static AntiCheat AC;  // kept outside GameState so the game layout is unchanged

static void hookStart() {
    AC.log = std::fopen("anticheat_log.csv", "a");
    if (AC.log) std::fprintf(AC.log, "# new session: time,event,degrees\n");
}

static void hookReset() { AC.reset(); }

static void hookBeforeAim(const GameState& g) { AC.checkAim(g.time, g.player.dir); }

static void hookAfterAim(float computedDir) { AC.trustAim(computedDir); }

// Records how far off centre the aim is from the closest visible enemy.
static void hookShot(const GameState& g) {
    const Player& p = g.player;
    float closest = 1e9f;
    for (const auto& e : g.entities) {
        if (!e.alive || !isEnemy(e.type) || !lineOfSight(p.x, p.y, e.x, e.y)) continue;
        float off = std::remainder(std::atan2(e.y - p.y, e.x - p.x) - p.dir, 2 * PI);
        closest = std::min(closest, std::fabs(off) * 180 / PI);
    }
    if (closest < 20.0f) AC.recordShot(g.time, closest);
}

static void hookDraw(Screen& s) {
    char line[96];
    std::snprintf(line, sizeof line, " AC aim-writes: %d%s ", AC.tampers, AC.tamperFlag() ? " [FLAG]" : "");
    s.text(1, 0, line, 231, AC.tamperFlag() ? 160 : 22);
    std::snprintf(line, sizeof line, " AC precise shots: %d/%d%s ", AC.preciseShots, AC.aimedShots,
                  AC.behaviourFlag() ? " [SUSPICIOUS]" : "");
    s.text(1, 1, line, 231, AC.behaviourFlag() ? 160 : 22);
}
