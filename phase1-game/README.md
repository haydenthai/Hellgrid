# Phase 1: The game

```sh
make phase1
build/doom
make test-game
```

W/S move, A/D strafe, arrows turn, Space fire, E door, 1/2 weapon, M map, Q quit.

`main.cpp` contains a few **hooks** (`hookShot`, `hookDraw` and so on). In this
build they do nothing. Phase 4 fills them in.

Next: [Phase 2](../phase2-reversing/).
