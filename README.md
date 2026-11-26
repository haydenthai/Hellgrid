# HELLGRID

An ASCII shooter for the terminal, used as a single-player test target for learning
reverse engineering and anti-cheat. Built with help from Claude Code.

Developed on macOS with an Apple Silicon (ARM64) processor.

| Phase | Folder | What you do | Build |
|---|---|---|---|
| 1 | [phase1-game](phase1-game/) | build and play the target game | `make phase1` |
| 2 | [phase2-reversing](phase2-reversing/) | find offsets in the binary and confirm them with lldb | `make phase2` |
| 3 | [phase3-cheat](phase3-cheat/) | external ESP and aimbot for this game | `make phase3` |
| 4 | [phase4-detection](phase4-detection/) | detect the aimbot | `make phase4` |

```sh
make          # build every phase into build/
make test     # run all tests
make clean    # delete build/ (including any files you saved there)
```

Run all commands from this folder. There's one copy of the game, in `phase1-game/`.
Later phases build on it and don't copy it.
