# Changelog

What changed in the RpgMV3DS runtime, newest first. Every change gets a line here when it is
committed. Test builds and their results are in [TEST_RESULTS.md](TEST_RESULTS.md).

## Unreleased (quickjs branch)

- M1: the runtime boots on the 3DS (Azahar) with QuickJS-ng 0.18.0, writes `sdmc:/rpgcia/rpgmv3ds/log.txt`
  with the `BUILD:` line, raises app memory to 124 MB, and logs a CPU speed check.
- A boot script (`source/js/boot.js`) measures engine speed, compiles the game's scripts and parses its
  database, logging time and memory for each.
- `runtime/tools/run_azahar.ps1` runs the runtime or a CIA in Azahar with the window hidden and the sound
  muted, and restores Azahar's settings afterwards.
- Boot code copied from VxAce3DS: log, heap (grows on demand, memory raise), save path and manifest.
