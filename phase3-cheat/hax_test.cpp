// Checks the reverse-engineered offsets against the real game structures by
// pointing the reader at this process's own memory. No sudo needed.
// Build and run: make test-cheat
#define main game_main
#include "../phase1-game/main.cpp"
#undef main
#define HAX_NO_MAIN
#include "hax.cpp"
#include <cstddef>

int main() {
    int failures = 0;
    auto check = [&](bool ok, const char* name) {
        std::printf("%s  %s\n", ok ? "PASS" : "FAIL", name);
        if (!ok) failures++;
    };
    namespace o = hax::off;
    resetGame();
    G.mode = Mode::Playing;
    uint64_t g = (uint64_t)&G;
    auto at = [&](const void* member) { return (uint64_t)member - g; };

    check(at(&G.player.x) == o::PlayerX && at(&G.player.dir) == o::PlayerDir && at(&G.player.hp) == o::PlayerHp &&
              at(&G.player.ammo) == o::PlayerAmmo, "player offsets");
    check(at(&G.entities) == o::Entities && at(&G.doors) == o::Doors && at(&G.map) == o::Map && at(&G.mode) == o::Mode,
          "container and mode offsets");
    check(sizeof(Entity) == o::EntStride && offsetof(Entity, type) == o::EntType && offsetof(Entity, x) == o::EntX &&
              offsetof(Entity, hp) == o::EntHp && offsetof(Entity, alive) == o::EntAlive, "entity layout");
    check(sizeof(Door) == o::DoorStride && offsetof(Door, open) == o::DoorOpen, "door layout");

    hax::Process self;
    self.task = mach_task_self();
    hax::Snapshot s;
    check(hax::takeSnapshot(self, g, s), "snapshot reads");
    check(s.x == G.player.x && s.hp == G.player.hp && s.ammo == G.player.ammo, "player values match");
    check(s.ents.size() == G.entities.size() && s.doors.size() == G.doors.size() && s.map == G.map,
          "entities, doors and map match");

    G.entities = {makeEntity(EType::Brute, 6.5f, 4.5f)};
    G.player.dir = -0.1f;
    hax::takeSnapshot(self, g, s);
    int target = hax::pickTarget(s, 0.6f);
    check(target == 0, "aimbot picks a visible enemy");
    if (target == 0) self.write<float>(g + o::PlayerDir, hax::aimAt(s, s.ents[0], hax::AimMode::Snap, 0.01f));
    float want = std::atan2(4.5f - G.player.y, 6.5f - G.player.x);
    check(std::fabs(G.player.dir - want) < 0.001f, "snap writes the correct aim angle");

    G.entities = {makeEntity(EType::Grunt, 13.5f, 3.5f)};
    G.player.dir = 0;
    hax::takeSnapshot(self, g, s);
    check(hax::pickTarget(s, 0.6f) == -1, "aimbot ignores an enemy behind a closed door");

    std::printf("%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
