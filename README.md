# RpgMV3DS

An RPG Maker MV runtime for the New 3DS. It is packaged into installable CIAs by
[RpgPug](https://github.com/Unpugged/RpgPug), alongside its VX Ace sibling
[VxAce3DS](https://github.com/Unpugged/VxAce3DS).

**Status: experimental.** Fear & Hunger plays on a New 3DS XL, but very slowly (about 3.5 FPS on its first real map) and
without sound. See [docs/PLAN.txt](docs/PLAN.txt) for the plan and
[TEST_RESULTS.md](TEST_RESULTS.md) for hardware tests.

## How it works

An MV game is JavaScript running in a browser (NW.js): the game logic and plugins on top of
`rpg_core.js`, which draws through PIXI.js, the HTML canvas and WebAudio. RpgMV3DS runs the game's own
JavaScript unchanged on [QuickJS-ng](https://github.com/quickjs-ng/quickjs), and replaces the browser
underneath with native code for the 3DS: a PIXI subset drawn with citro3d, canvas drawing for bitmaps,
audio, input, and the few DOM pieces MV touches.

What this runtime has in common with VxAce3DS moves to [PugRpgRuntime](https://github.com/Unpugged/PugRpgRuntime) step by
step. Building needs that repo next to this one, as in RpgPug, or `make PUG_DIR=<path>`.

Game files are never modified. Work that can be done ahead of time (decrypting assets, packing files,
precompiling scripts) is done by RpgPug on the PC.
