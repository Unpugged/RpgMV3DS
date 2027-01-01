# Changelog

What changed in the RpgMV3DS runtime, newest first. Every change gets a line here when it is
committed. Test builds and their results are in [TEST_RESULTS.md](TEST_RESULTS.md).

## Unreleased

- Test builds can record where the time goes (the Record button; `perf_quickjs.h` reads the JavaScript call stack, and
  `perf_names.c` takes names like `Game_Map.update` from the scripts). Run in Azahar with Fear & Hunger, not on hardware yet.
- Start-up, closing, the log and the build and emulator scripts come from PugRpgRuntime. After pulling this, delete
  `runtime/build` once: its old dependency files point at the moved sources.
- New from that: the log says which step of closing it is at, warns about the 64 MB memory mode, and `HEAPCHECK=1` works.
- Built from PugRpgRuntime: the bottom screen, loading screen, screenshots, save folder and memory allocators are no longer
  copies here. The compiled code is identical to before. Line 1 of the log also names the shared code's commit.

## Stable mv-v3 (2026-12-31)

Fear & Hunger loads a packed PC save in Azahar. This version has not been run on hardware yet; `stable-mv-v2` has.

- PC saves work like in VxAce3DS: a save the 3DS doesn't have is taken from the SD card (`save/file1.rpgsave` in the
  game's save folder) or from the CIA, and shows up in the save list. The 3DS's own save always wins.
- The shared bottom-screen files from VxAce3DS, where they gained a map zoom slider. It isn't shown here (`HOST_ZOOM` 0).
- An ASCII pug on the top screen while a game loads, instead of a plain colour (`bootpug.c`, the same file in both
  runtimes). It stays until the game draws its first picture.
- **Stable checkpoint `stable-mv-v2`** (the runtime of `rpgmv3ds_fearhunger_memory_1`): the first one that works on a
  New 3DS XL. Fear & Hunger gets past the intro to walking on Map074. Slow (3.5-7.5 fps), and no sound yet.
- **Fear & Hunger's "Loading Error" after the intro (hardware)**: no big block was ever mapped below `0x0E000000` on
  the 3DS, while the emulator does it freely; most likely the 3DS refuses a range that crosses that address. Pictures
  then went to the ordinary heap, left 23-28 MB of unusable gaps there and the next picture didn't fit. Such a range
  is now mapped in two calls. An emulator made to refuse those ranges fails like the 3DS did; with the fix a new game
  gets to walking on Map074. The log counts maps that are still refused.
- **The same bottom screen as VxAce3DS**: Controls (remap keyboard keys or an Xbox controller to the 3DS's
  buttons, kept per game), Screen (Fit, Wider, Stretch), Screenshot (a BMP of the top screen in
  `sd:/rpgcia/screenshots`) and the loading bar. The code is shared file for file; `host.c`/`host.h` hold this
  engine's own parts. The default buttons are now VxAce3DS's: A = Z + Enter, B = X + Esc, X = A, Y = Shift (dash),
  L/R = Page Up/Down, ZL = S, ZR = D, START = Esc (menu), SELECT = Ctrl.
- Set to an Xbox controller, the game sees one through `navigator.getGamepads()`.
- A thread reads the buttons 100 times a second, so a quick tap counts even when a frame takes half a second.
- Gone: START + SELECT to quit (use the HOME Menu) and L + R + SELECT for a screenshot (use the button).
- Each build logs to its own folder, `sd:/rpgcia/logs/<build label>/` (`log.txt` and `watchdog.txt`), so several
  games can be tested in a row and copied off together. The three launches before the last one are kept
  as `log-1.txt` (newest) to `log-3.txt`. Before, every game wrote `sd:/rpgcia/rpgmv3ds/log.txt`.
- **Catch-up limit**: the page clock (`performance.now()`) lets a frame advance only as far as the game
  can catch up within about 125 ms of work (from what its logic updates and drawing cost lately; at
  least one update, at most 15), and skips the rest. MV (and TDDP_FluidTimestep) run one logic update
  per 1/60 s that passed, so a slow 3DS used to draw rarely: now the game runs slower than real time
  and is drawn more often, like RPG Maker's older engines. Timers keep real time. The fps log line
  shows updates per frame and game time against real time. `RT.catchUp.target = 0` turns it off.
  Fear & Hunger's Map074: 0.2 -> 2.2 fps (at about 4% of real-time speed); the intro map ~6 fps.
- QuickJS (quickjs-local.patch): a property cache (shape ids, prototype epoch; see PATCHES.md) and an
  inlined interrupt check. Map074: 434 -> 343 ms per logic update in Azahar.
- `tools/run_azahar.ps1` refuses to start while an earlier RpgMV3DS run is still up: two runs wrote one
  log, and a leftover run never saw its `-Until` line once the next run deleted the log.
- **Stable checkpoint `stable-mv-v1`** (emulator only): Fear & Hunger loads a save, gets through the
  last intro events and **the player walks** on the first real map (Map074, in the fortress), at
  about 0.2 fps in Azahar. (The "first map" in the entries below is the intro's cutscene map, Map073.)
- The malloc heap no longer runs out of room when a big block sits right above it: sbrk carries on in
  the biggest free stretch above (newlib's malloc takes its heap in pieces), so the free gaps among
  big blocks serve small ones too. Big blocks take the smallest free stretch that holds them, so fewer
  gaps open up. Map074 used to stop with "UnknownError null" (QuickJS out of memory with 4-9 MB free).
- QuickJS (quickjs-local.patch): regexps that start with a character skip ahead to it, and fail at
  once when the string doesn't have it (`re.exec` 15 -> 6 us on short strings); short integer
  strings like `'0x1f'` convert to numbers without the full-precision parser (1.8 us). Fear & Hunger's
  switch reads: 136 -> 65 us. Checked: 2289 regexp cases against the same patterns without the skip.
- Faster regexps (quickjs-local.patch): match/replace/split take a plain RegExp's flags from the
  compiled regexp instead of running the flags getter, and call the built-in exec directly.
  `str.match(re)` 36.5 -> 18.9 us in Azahar; Fear & Hunger's switch reads (Olivia_MetaControls) 136 -> 101 us.
- Pattern fills that are only moved (pixi's tiling sprites) copy rows instead of sampling each pixel
  (checked identical on 127 million pixels): Fear & Hunger's first map, fillRect 120 -> 10 ms a frame.
- Scaled drawImage without rotation works out source rows and columns once, and keeps the scaled
  pixels of a draw that repeats unchanged (fog, parallax): first map 1.3 -> 2.4 fps in Azahar.
- Slow drawImage/fillRect calls (over 30 ms) are logged, 60 per scene; autoplay can `eval` a script.
- **Fear & Hunger starts a new game** in Azahar: character choice, name entry, the intro (its movie is
  skipped), the game-mode choice, and the first map outside the fortress.
- Movies: `<video>` loads and ends at once ("movie ...: skipped" in the log) instead of never loading,
  so MV's Play Movie command no longer waits forever on a black screen.
- Big blocks get their own pages (`pagealloc.c`, copied from VxAce3DS; malloc/free/realloc/calloc are
  wrapped by the linker). The first map no longer runs out of memory with 27 MB free in gaps.
- Pictures (`<img>`) drop their pixels when memory runs short and are decoded again when drawn, as
  browsers do: ones not drawn for 60 frames go first. Each keeps its file path or its bytes for this.
  Any failed allocation (canvas, picture, file, or QuickJS's own) drops pictures and tries again.
- Garbage collection after every 24 MB of new canvases, and when memory is short, as well as at scene
  changes (now 3 frames in, once the old scene is no longer drawn). QuickJS's own GC threshold is kept
  to what memory allows.
- Queued fills: rectangle fills are queued per canvas, and a full-canvas opaque fill drops the ones
  queued before it. Fear & Hunger's per-update light and tone fills: 46 of every 50 are never drawn.
- Faster drawing: source-over/copy/lighter/multiply inlined, fast opaque paths for difference, darken
  and lighten, 1:1 drawImage rows without per-pixel sampling, and a new present (scaling the game
  canvas to the screen): 89 ms -> 10 ms.
- QuickJS reads 16- and 32-bit values with byte loads on ARM (`cutils.h` in quickjs-local.patch):
  the compiler otherwise used unaligned word loads, which Azahar mishandles across pages.
- Testing tools: autoplay from `sdmc:/rpgcia/rpgmv3ds/autoplay.txt` (buttons per scene, screenshots,
  canvas traces, JS profiles); `RT.profile()` (a sampling JS profiler, by function and by call path);
  benchmarks switched on by files on the card (`bench-canvas`, `bench-js`, `bench-calls`);
  `tools/pc_sample.py` samples the CPU through Azahar's GDB stub.
- The memory log comes every 15 s and shows where the heap and the big blocks are.
- `run_azahar.ps1` leaves other Azahar windows and Azahar's settings alone (other agents use them),
  takes `-Until` as a pattern and `-Gdb <port>`.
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
