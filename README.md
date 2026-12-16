# RpgMV3DS

An RPG Maker MV runtime for the New 3DS. It is packaged into installable CIAs by
[RpgPug](https://github.com/Unpugged/RpgPug), alongside its VX Ace sibling
[VxAce3DS](https://github.com/Unpugged/VxAce3DS).

**Status: early work.** The runtime boots QuickJS on the 3DS; no game runs yet. See [docs/PLAN.txt](docs/PLAN.txt) for the plan and
[TEST_RESULTS.md](TEST_RESULTS.md) for hardware tests.

## How it works

An MV game is JavaScript running in a browser (NW.js): the game logic and plugins on top of
`rpg_core.js`, which draws through PIXI.js, the HTML canvas and WebAudio. RpgMV3DS runs the game's own
JavaScript unchanged on [QuickJS-ng](https://github.com/quickjs-ng/quickjs), and replaces the browser
underneath with native code for the 3DS: a PIXI subset drawn with citro3d, canvas drawing for bitmaps,
audio, input, and the few DOM pieces MV touches.

Game files are never modified. Work that can be done ahead of time (decrypting assets, packing files,
precompiling scripts) is done by RpgPug on the PC.
