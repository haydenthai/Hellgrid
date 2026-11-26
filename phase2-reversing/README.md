# Phase 2: Reversing HELLGRID: from binary to ESP and aimbot

Run `make phase2` first; the files below are then in `build/` (`cd build`).

Addresses are from the build with UUID `50ECC0E2-7B6F-34F3-81F3-95039497B3D2`
(check with `otool -l doom | grep uuid`). A rebuild can change the UUID even when the
machine code is the same. If yours differs, check the addresses before relying on them.

**Spoilers:** `phase1-game/main.cpp` and `phase3-cheat/hax.cpp` are the answer key. For practice, try each
step before opening them.

## Terms

| Term | Meaning |
|---|---|
| Image base | Where the executable is loaded. ASLR changes it every launch. |
| Static offset | Distance from the image base to a global. Fixed for one build. |
| Field offset | Distance from the start of a struct to a member. |
| Pointer chain | Address that holds a pointer you must follow, e.g. vector data. |

Runtime address = image base + static offset + field offset.

## 1. Static recon (game not running)

```sh
file doom                 # architecture
otool -L doom             # libraries
otool -l doom             # segments and sections
nm -m doom | c++filt      # symbols
strings - doom | less     # text, useful as anchors
codesign -dv doom         # signing and hardening
otool -tvV doom > doom.asm   # disassembly
```

`nm` shows a global `G` in `__DATA,__bss` at `0x100014000`. `0x100000000` is the
preferred base, so the static offset is `0x14000`.

**About "dumping":** you dump a binary from memory when the file on disk is packed
or encrypted, or when code or data only exist at runtime. This binary is neither,
so you can analyze the file directly. The values still have to be read from the
running process, because `__bss` is empty on disk.

### Do it again without symbols

```sh
strip -o doom_stripped doom
nm -m doom_stripped
```

Now the names are gone. Find `G` from behavior: arm64 builds global addresses with
`adrp` followed by `add`, `ldr` or `str`. Look for functions that call known
imports (`_remainderf`, `_tanf`, `___sincosf_stret`) and see which page they keep
loading from. Run it as `./doom_stripped` and pass its PID to the tool.

## 2. Field offsets from the disassembly

arm64 notes: `s` registers hold 32-bit floats, `w` 32-bit ints, `x` 64-bit values
and pointers. `ldr`/`str` load and store. `ldp`/`stp` do two adjacent values.

Start at the function at `0x1000022d4` (`update`, with input handling inlined).

| Address | Instructions | Conclusion |
|---|---|---|
| `2304`-`230c` | `ldr w8,[G+0x70]; cmp w8,#1` | early exit unless mode == 1: `mode` at `0x70` |
| `2318`-`2378` | load `[G+8]`, add input × `0x4019999a` (2.4), `remainderf` with 2π, store | `dir` at `0x08` |
| `239c`-`23a0` | `stp s2,s3,[G+0x0c]` after sin/cos × tan | camera plane at `0x0c`, `0x10` |
| `2410`, `24dc`, `25a0` | `ldp s13,s8,[G]`, later stored after a wall check | `x` at `0x00`, `y` at `0x04` |
| `243c` | `ldp x21,x22,[G+0x28]` | begin and end pointers: a `std::vector` |
| `245c` | `add x21,x21,#0x40` | each element is `0x40` bytes |
| `246c`-`248c` | byte `+0x24` must be 1, int `+4` ≤ 2, floats at `+8` | `alive`, `type`, `x`, `y` |
| `25e8` | `str w8,[G+0x20]` from the weapon-select input | `weapon` at `0x20` |
| `2600`-`2648` | vector at `G+0x40`, step `0x14`, int pair converted to float + 0.5 | doors |

Then read `lineOfSight` at `0x100008874`:

| Instructions | Conclusion |
|---|---|
| `ldr x10,[G+0x58]` | `map` data pointer |
| `umaddl x0,w16,#0x18,x10` | row = data + y × `0x18` (size of `std::string`) |
| `ldrsb w1,[x0,#0x17]`, then maybe `ldr x0,[x0]` | high bit set: characters are behind a pointer |
| `ldr s2,[door+8]`, compared with 0.5 | door `open` amount |

These listings do **not** show player HP, ammo or enemy HP. Find those in step 3.

## 3. Confirm at runtime with lldb

Static analysis gives guesses. The live process confirms them. Start `./doom`, then
in a second terminal:

```
sudo lldb -p $(pgrep -x doom)
(lldb) image list doom                       # note the load address (BASE)
(lldb) memory read -fx -s4 -c32 BASE+0x14000
(lldb) memory read -ff -s4 -c3  BASE+0x14000   # x, y, dir
(lldb) continue
```

Attaching pauses the game. `continue` resumes it and Ctrl-C pauses it again.

- **HP and ammo:** match the HUD. Look for 100 (`0x64`) and 40 (`0x28`) in the
  dump. Fire a few shots, read again and see which value fell.
- **Who writes a field:** this finds the code that owns it.
  ```
  (lldb) watchpoint set expression -w write -s 4 -- BASE+0x14000+0x1c
  (lldb) continue
  ```
  When it stops, use `bt` and `disassemble --frame`.
- **Entities:** read 8 bytes at `G+0x28` to get a pointer, then dump from it.
  Elements repeat every `0x40` bytes. Shoot an enemy and see which int drops.

This is also what memory scanners do: search for a value, change it in game and
narrow the matches. A scan gives a heap or runtime address. You still need the
chain from a static offset so it works after a restart.

## 4. The external tool

```sh
make test-cheat   # check the offsets
make phase3
build/doom        # terminal 1
sudo build/hax    # terminal 2, same size as terminal 1 for matching positions
```

Press `t` in the tool's window to cycle the aimbot (off, snap, smooth) and `[` `]`
to change its FOV. Then switch back to the game window and fire as usual.

How it works:

1. `proc_listallpids` finds the process.
2. `task_for_pid` gets its Mach task port. This is the privileged step.
3. `mach_vm_region` walks memory to find the executable header, which gives the base.
4. `mach_vm_read_overwrite` reads `G` and follows the vector and string pointers.
5. **ESP:** subtract the player position, rotate by `-dir`, divide by depth. The
   boxes go in a separate window because the tool doesn't draw inside the game.
6. **Aimbot:** pick the visible enemy nearest the crosshair, compute `atan2(dy, dx)`
   and write it to `dir` with `mach_vm_write`.

Reads aren't synchronized with the game, so a snapshot can occasionally be torn.

## 5. Do you need Ghidra?

No, not for this target. `nm`, `otool` and `lldb` are enough. Ghidra is useful for
larger stripped binaries: it gives decompiled pseudo-C, cross-references (every
place that uses `G`) and a struct editor. To try it, import `doom_stripped`, let
auto-analysis run, jump to `0x100014000` and follow its references. Compare the
pseudo-C with the listing, since the decompiler can get types wrong.

## 6. Detection experiments

| Signal | Idea | Weakness |
|---|---|---|
| Aim delta | At the start of `applyInput`, compare `dir` with its value at the end of the last frame. Keyboard turning never changes it in between. | A cheat that sends input instead of writing memory passes. |
| Turn rate | Smooth mode turns at 4.0 rad/s against a legitimate 2.4. The delta check above sees both modes. | Only catches this write-based design. |
| Aim error | Log the angle to the nearest enemy at each shot. Compare the distributions with and without the aimbot. | Needs data and a false-positive estimate. |
| Value integrity | Keep a second, encoded copy of `dir` and compare. | In-process, so it can be found and patched. |
| Server authority | Simulate in another process, accept only inputs, send only visible enemies. | Limits ESP but doesn't stop aim help based on visible enemies. |

Add logging first, record normal and cheating sessions, then choose thresholds.
