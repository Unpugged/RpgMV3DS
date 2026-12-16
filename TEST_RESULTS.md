# Test results

One row per test CIA. Test game: Fear & Hunger (MV 1.6.0). Line 1 of `log.txt` on the console names the
build (`BUILD: <label> | ...`); check it before reading a log.

| Label | Runtime commit | What changed | Title music? | Load time | Crash | Notes |
|---|---|---|---|---|---|---|
| mv-m1-bench (emu) | (this commit) | QuickJS-ng 0.18.0 boots; benchmarks only, no game. | – | 0.07 s to JS | none | Azahar (counts about 334 M instructions/s, below a real New 3DS at 804 MHz). fib(24) 238 ms; 200k method calls 1019 ms; 100k two-level aliased calls 1961 ms; 100k getter reads 348 ms; 50k array push/sort/filter 1434 ms; 5k notetag regexes 204 ms; 590 KB JSON round trip 1686 ms; 2k small evals 243 ms. Method calls and aliases are the slow part to watch. |
| mv-dev-title (emu) | (this commit) | Browser layer, native canvas, lazy database, RegExp.$1, 6 MB GPU memory. Game run from the SD card copy, not a CIA. | no (audio off) | ~200 s to the title | none | Azahar. **Title screen and main menu drawn correctly** (art, window, Eczar font, blinking cursor) after the pre-title splash map. Then ~17 FPS on the title. Memory at the title: JS 33 MB, pictures 55 MB in 85 canvases, 2.8 MB left. Loading is slow: the first 300 frames take ~190 s. |
| mv-fix2-fh (emu) | 97a5cf4 (label says -dirty: a line-ending false alarm, fixed after) | Canvas memory on first draw, GC at scene changes, faster light mask. CIA from romfs. | no (audio off) | 55 s to the title | none | Azahar, CIA installed. Pre-title splash, then the title screen and main menu. 14 MB free at the title. The pre-title map runs ~1 frame/s: TerraxLighting redraws its 866x630 mask (24 ms) on each of up to 15 catch-up updates per frame (TDDP_FluidTimestep). **Ready for a hardware test.** |
