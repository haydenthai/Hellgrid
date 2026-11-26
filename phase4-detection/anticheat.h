// Detection experiments for HELLGRID. Used only by doom_ac.cpp.
// It logs and reports; it never changes the game or punishes the player.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>

struct AntiCheat {
    // ---- Detector 1: aim integrity --------------------------------------
    // Only applyInput() should change the aim angle. Remember what the game
    // wrote; if the value differs next time, something else changed it.
    uint32_t key = std::random_device{}();
    uint32_t shadow = 0;  // XOR-encoded, so it doesn't look like a second aim float
    bool armed = false;
    int tampers = 0;
    float lastTamperDeg = 0;

    // ---- Detector 2: aim behaviour --------------------------------------
    // How often is a shot almost perfectly centred on an enemy?
    static constexpr float PRECISE_DEG = 0.5f;
    static constexpr int MIN_SHOTS = 8;
    static constexpr float FLAG_RATIO = 0.6f;
    int aimedShots = 0, preciseShots = 0;

    std::FILE* log = nullptr;  // optional CSV: time,event,degrees

    static uint32_t bits(float f) { uint32_t u; std::memcpy(&u, &f, sizeof u); return u; }
    static float value(uint32_t u) { float f; std::memcpy(&f, &u, sizeof f); return f; }

    void reset() { armed = false; tampers = aimedShots = preciseShots = 0; lastTamperDeg = 0; }

    void write(float time, const char* event, float degrees) {
        if (log) { std::fprintf(log, "%.3f,%s,%.4f\n", time, event, degrees); std::fflush(log); }
    }

    // Call before the game uses the aim angle.
    void checkAim(float time, float current) {
        if (!armed || bits(current) == (shadow ^ key)) return;
        float delta = std::remainder(current - value(shadow ^ key), 6.2831853f);
        lastTamperDeg = std::fabs(delta) * 57.29578f;
        tampers++;
        write(time, "tamper", lastTamperDeg);
    }

    // Call with the value the game computed (not one re-read from memory).
    void trustAim(float computed) { shadow = bits(computed) ^ key; armed = true; }

    // errorDeg: angle between the aim and the closest visible enemy.
    void recordShot(float time, float errorDeg) {
        aimedShots++;
        if (errorDeg < PRECISE_DEG) preciseShots++;
        write(time, "shot", errorDeg);
    }

    float preciseRatio() const { return aimedShots ? (float)preciseShots / aimedShots : 0.0f; }
    bool tamperFlag() const { return tampers > 0; }
    bool behaviourFlag() const { return aimedShots >= MIN_SHOTS && preciseRatio() >= FLAG_RATIO; }
};
