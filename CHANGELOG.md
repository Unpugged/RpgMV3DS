# Changelog

What changed in the RpgMV3DS runtime, newest first. Every change gets a line here when it is
committed. Test builds and their results are in [TEST_RESULTS.md](TEST_RESULTS.md).

## Unreleased (quickjs branch)

- build.sh no longer marks a clean build "-dirty" because of a CRLF script (msys git doesn't read
  Windows' line-ending setting).
- Radial gradients without rotation draw row by row: only the span inside the circle is computed, by
  walking a table of squared distances instead of a square root per pixel. Checked against the plain
  per-pixel path on 26 million pixels: identical.
- Solid fills store eight pixels per pass and 'lighter' fills add four. Fear & Hunger's light mask:
  36 ms -> 24 ms per update in Azahar.
- `RT.canvasTimes()` (time per kind of drawing, shown on slow frames) and `RT.traceCanvas(n)` (logs
  the next n fillRect calls) for finding slow drawing.
- Faster drawing: 'lighter' compositing in one ARM instruction per pixel, a fast 'multiply' for opaque
  pixels, gradients sampled from a premultiplied table in float. Fear & Hunger's light mask
  (TerraxLighting) went from 5.8 s to 1.1 s a frame in Azahar; the title comes up at 74 s instead of 183 s.
- Canvases get their pixel memory when first drawn on and give it back when cleared whole.
- A garbage collection at each scene change frees the last scene's canvases (QuickJS doesn't see their
  pixel memory, so it wouldn't collect them in time). Free memory at the title: 2.8 MB -> 14 MB.
- Lazy data keeps its file open between values (Fear & Hunger's key config scan: 16.6 s -> 10.3 s).
- The log names each scene as it starts, and frames over 1 s and file loads over 200 ms, with a split.
- **Fear & Hunger reaches its title screen and main menu** (New Game / Continue) in Azahar, after the
  pre-title splash map. No sound yet.
- GPU (linear) memory cut from 32 MB to 6 MB while drawing is on the CPU: 26 MB more for the game.
- A watchdog logs the JS stack (and, in `watchdog.txt`, the native canvas operation) when one frame
  runs longer than 5 seconds.
- Screenshots: every 300 frames when testing from the SD card; L + R + SELECT saves one in a CIA.
- The browser layer (`source/js/browser.js`): window, document and elements, canvas and image elements,
  XMLHttpRequest from the game folder, Blob and blob: URLs, timers, animation frames, localStorage saved
  to the SD card, CSS @font-face fonts, the 3DS buttons as keyboard keys, and the page's scripts run in
  order. Fear & Hunger's engine, pixi.js (on its canvas renderer) and all 48 plugins load and start.
- A native canvas (`source/canvas.c`): 2D drawing with transforms, compositing modes, gradients,
  patterns, simple paths and TrueType text (stb_truetype); PNG/JPEG decoding (stb_image); the game
  canvas is scaled onto the top screen; screenshots to the SD card for testing.
- Lazy database loading (`source/lazyjson.c`): large data files keep their big values (troop pages,
  common event lists) on the card until first use. Fear & Hunger's 18 MB of troops and common events
  no longer run out of memory at boot.
- QuickJS now has `RegExp.$1`-`$9` and the other legacy match properties that plugins read
  (`third_party/quickjs-local.patch`, applied by build.sh).
- `require()` stand-ins for Steam (greenworks), fs, path, nw.gui and os; MV stays in browser mode.
- A script that throws while running is reported and the game goes on, as in a browser.
- MV's image cache is capped at 2.5 million pixels (10 MB) instead of 10 million.
- Memory is logged every 3 seconds, with a breakdown when it runs low.
- Testing without a CIA: a game copied to `sdmc:/rpgcia/rpgmv3ds/dev/www/` runs when nothing is packaged.
- M1: the runtime boots on the 3DS (Azahar) with QuickJS-ng 0.18.0, writes `sdmc:/rpgcia/rpgmv3ds/log.txt`
  with the `BUILD:` line, raises app memory to 124 MB, and logs a CPU speed check.
- A boot script (`source/js/boot.js`) measures engine speed, compiles the game's scripts and parses its
  database, logging time and memory for each.
- `runtime/tools/run_azahar.ps1` runs the runtime or a CIA in Azahar with the window hidden and the sound
  muted, and restores Azahar's settings afterwards.
- Boot code copied from VxAce3DS: log, heap (grows on demand, memory raise), save path and manifest.
