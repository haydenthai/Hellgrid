// Runs both detectors against simulated play, inside one process (no sudo).
// Build and run: make test-detection
#define main game_main
#include "doom_ac.cpp"
#undef main
#define HAX_NO_MAIN
#include "../phase3-cheat/hax.cpp"

int main() {
    int failures = 0;
    auto check = [&](bool ok, const char* name) {
        std::printf("%s  %s\n", ok ? "PASS" : "FAIL", name);
        if (!ok) failures++;
    };
    const float dt = 1.0f / 30;
    hax::Process self;
    self.task = mach_task_self();

    auto start = [] {
        resetGame();
        G.mode = Mode::Playing;
        G.entities = {makeEntity(EType::Brute, 6.5f, 4.5f)};
    };

    start();
    for (int i = 0; i < 300; i++) {
        PlayerInput in;
        in.turn = (i / 20) % 3 - 1.0f;  // left, still, right
        G.player.hp = 100;
        update(in, dt);
    }
    check(AC.tampers == 0, "normal keyboard turning raises no aim-write flag");

    for (auto mode : {hax::AimMode::Snap, hax::AimMode::Smooth}) {
        start();
        update(PlayerInput(), dt);
        hax::Snapshot s;
        bool read = hax::takeSnapshot(self, (uint64_t)&G, s);
        int target = read ? hax::pickTarget(s, 0.8f) : -1;
        if (target >= 0)
            self.write<float>((uint64_t)&G + hax::off::PlayerDir, hax::aimAt(s, s.ents[target], mode, dt));
        update(PlayerInput(), dt);
        check(target >= 0 && AC.tampers == 1,
              mode == hax::AimMode::Snap ? "snap write is detected" : "smooth write is detected");
    }

    // Perfect aim without any outside write, like a very accurate input bot.
    start();
    for (int i = 0; i < 10; i++) {
        float want = std::atan2(G.entities[0].y - G.player.y, G.entities[0].x - G.player.x);
        G.player.dir = want;
        AC.trustAim(want);
        G.entities[0].hp = 150;
        G.fireCd = 0;
        PlayerInput in;
        in.fire = true;
        update(in, 0.001f);
    }
    check(AC.tampers == 0 && AC.behaviourFlag(), "repeated near-perfect shots are marked suspicious");

    start();
    for (int i = 0; i < 10; i++) {
        float want = std::atan2(G.entities[0].y - G.player.y, G.entities[0].x - G.player.x) + (i % 2 ? 0.06f : -0.04f);
        G.player.dir = want;
        AC.trustAim(want);
        G.entities[0].hp = 150;
        G.fireCd = 0;
        PlayerInput in;
        in.fire = true;
        update(in, 0.001f);
    }
    check(AC.aimedShots == 10 && !AC.behaviourFlag(), "imperfect shots are not marked suspicious");

    std::printf("%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
