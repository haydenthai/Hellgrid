# Phase 4: Detection

| File | Purpose |
|---|---|
| `doom_ac.cpp` | the phase 1 game with its hooks filled in |
| `anticheat.h` | the two detectors: aim integrity and aim behaviour |
| `ac_test.cpp` | tests with simulated play and aim writes |

```sh
make phase4
make test-detection
build/doom_ac            # terminal 1
pgrep -x doom_ac         # terminal 2
sudo build/hax <PID>
```

Warnings show at the top left. `anticheat_log.csv` is written to the folder you run
the game from. The detectors only warn and log.

The tests are simulated. Live detection and false-alarm rates are still unmeasured.
