# Phase 3: External ESP and aimbot

A separate program for this test game, using the offsets from phase 2.

```sh
make phase3
make test-cheat          # tests against the test program's own memory
build/doom               # terminal 1
sudo build/hax           # terminal 2
sudo build/hax <PID>     # needed for doom_stripped or doom_ac
```

`t` aimbot off/snap/smooth, `[` `]` aim angle, `q` quit.
ESP only reads. Snap and smooth write the aim angle.

Next: [Phase 4](../phase4-detection/).
