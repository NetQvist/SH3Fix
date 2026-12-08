# SH3Fix — Silent Hunter 3 display fix for modern Windows

SH3Fix is a **`d3d9.dll` for Silent Hunter 3 (v1.4b)** that makes the game run as a borderless window on Windows 10/11 and fixes what that needs. The shipped `sh3fix.ini` turns on only these fixes; sharper rendering, ultrawide, background behaviour and faster loading are in the code but off (see [Optional features](#optional-features-off-by-default)). It **replaces SH3 Enhancer's `d3d9.dll`**: it also does the two SH3 Enhancer jobs that widescreen mods such as GWX – Knight's Cross and OneAlex Extended rely on (the 1920x1080 game resolution and the 16:9 fit of the loading screens). It doesn't modify any game file; you drop it next to `sh3.exe`.

Developed and tested with **GWX – Knight's Cross 2.5** and **OneAlex Extended (OAE)**, both with h.sie's exe patch, on a 3440x1440 @ 144 Hz monitor.

## What it fixes
- **No more resolution switching.** The game no longer changes your desktop resolution. It runs as a borderless window at your desktop resolution and refresh rate, so other monitors don't flicker or get rearranged.
- **Alt-Tab** is instant, with no device reset or black screens.
- **Replaces SH3 Enhancer:** runs the game at 1920x1080 for the GWX-KC/OAE interface layout and fits the 4:3 loading screens to 16:9 so they line up with the progress bar. All settings are in `sh3fix.ini`; SH3 Enhancer's `d3d9.ini` is not used.
- **Keyboard and other programs keep working while the game loads.** SH3 Enhancer installed a system-wide keyboard hook that froze keyboard input and made other programs show "Not Responding" while the game was loading. Without SH3 Enhancer that is gone; SH3Fix also moves any other low-level input hooks off the game's busy main thread.
- **The picture keeps its shape:** the 16:9 image is centred, with black bars on wider screens, and the mouse stays aligned.
- **Dialog boxes** (Quit game, Are you sure?, Abandon mission) are centred again, using the box's own position in the mod's menu layout.
- **The event camera** picture fills its frame again (the mods sized it for SH3 Enhancer's internal 1024x768).
- **Yes/No boxes** put the cursor on their default button again instead of 312 pixels above it (the game assumed a 768-pixel-high screen there).
- **DPI-aware**, so Windows doesn't blur the game with its own scaling.
- **Any monitor** (`[Display] Monitor`): run the game on a monitor other than the primary one. The game's camera mouselook assumed the primary monitor (the view spun on any other); that is fixed too.

## Optional features (off by default)
These are in the code but switched off in the shipped `sh3fix.ini`. They are newer or experimental; turn them on one at a time and report problems with `sh3fix.log`.
- **Skip startup videos** (`[Startup] SkipIntro=1`) skips the logo and intro videos.
- **Keep running in the background** (`[System] AlwaysActive`, `BackgroundAudio`, `NoPowerThrottling`): when you switch to another window the game keeps full speed and its sound keeps playing, and Windows 11 doesn't throttle it. Keys and mouse in other windows don't reach the game.
- **Faster loading (experimental)** (`[Loading]`): fewer loading-screen redraws, a fast multi-threaded texture compressor in place of the game's slow one (or, with DXVK, no CPU texture compression at all), and an index for the game's object-reference lookups. Measured in GWX-KC with all three on: game start → menu 20.5 s → 7 s, menu → mission 16.9 s → 4.8 s, Museum 52 s → 16.5 s; in OneAlex Extended a heavy mission loads in ~20 s instead of ~90 s. `NoTextureCompression` keeps those textures in full 32-bit colour, which needs much more memory; use it together with `D3D9Ex` or DXVK (next items). Without DXVK use `FastTextureCompression`, which keeps the game's compressed texture memory: a heavy OneAlex Extended mission loads in ~17 s instead of ~40 s (see [Settings](#loading--faster-loading-all-experimental)).
- **Run on DXVK (experimental)** (`[System] D3D9Dll`): SH3Fix can pass the game's drawing to another Direct3D 9 runtime, such as [DXVK](https://github.com/doitsujin/dxvk)'s 32-bit `d3d9.dll` (Direct3D 9 on Vulkan), instead of Windows' own. Silent Hunter 3 is a 32-bit program limited to 4 GB of memory, and with Windows' Direct3D 9 a copy of every texture and model sits inside that space. DXVK keeps most of those copies out: in a heavy OneAlex Extended mission the game used ~700 MB less, leaving about 1.5 GB free even with `NoTextureCompression` and 4× supersampling. Tested with DXVK 3.2 in GWX-KC and OneAlex Extended. DXVK can only draw a centred picture with black bars quickly when SH3Fix puts the bars into the image itself, which needs a supersampled image; so with DXVK and black bars, `Supersample=1` is raised to 2 automatically (logged in `sh3fix.log`).
- **Direct3D 9Ex (experimental)** (`[System] D3D9Ex`): with Windows' own Direct3D 9, SH3Fix can create the game's device as a Direct3D 9Ex device and keep the game's textures and models in graphics-card memory only, instead of also keeping a copy inside the game's 4 GB. In a heavy OneAlex Extended mission (ultrawide, 4× supersampling) the game used 2625 MB instead of ~3260 MB, about as little as with DXVK, without a second runtime. With it, `NoTextureCompression` costs only graphics-card memory (the same mission: 2608 MB with full 32-bit textures). Tested in GWX-KC and OneAlex Extended on an NVIDIA card.
- **Flip-model presentation (experimental)** (`[System] FlipModel`, `MaxFrameLatency`, both need `D3D9Ex=1`): shows the picture through a flip-model swap chain, so Windows can put the game's frames on screen directly instead of composing the window (like exclusive fullscreen, without the mode switch): lower input lag, synced to the monitor's refresh rate. `MaxFrameLatency=1` stops the CPU from queueing several frames ahead. Tested in OneAlex Extended (menus, loading screens, a mission at the game's 120 fps cap, Alt-Tab).
- **Higher-resolution rendering and supersampling** (`OutputWidth/OutputHeight`, `Supersample`): keep the game's 1920×1080 layout while rendering a sharper image. Supersampling renders at 2× or 4× the output size per axis before downsampling.
- **Anisotropic filtering** (`[Display] AnisotropicFiltering`) sharpens textures seen at shallow angles. Set it to 16 to request up to 16×.
- **Ultrawide (Hor+, experimental)** (`[Widescreen] Enabled`): the 3D view fills the whole screen with a wider field of view, and the interface stays a centred 16:9 block. On top of that:
  - full-screen overlays (the dimming behind dialogs, the underwater tint, the night filter) cover the whole width;
  - panels that slide out from the left edge (the station toolbar, OAE's gauge panel) hide past the real screen edge instead of sitting in the side area;
  - the compartment pictures the crew/damage screen keeps off to the left no longer show;
  - the 3D image keeps its proportions (only the horizontal view widens, so the sun is round);
  - effects that redraw the whole view (GWX's water-surface effect in free camera) cover the full width;
  - the side areas no longer flash black when a dialog opens and closes.
- **Sun glare and halo corrections.** The glare probe follows the sun when rendering above the game's layout resolution. In ultrawide, the halo and its marker follow the widened camera projection.

## Installation
1. In the Silent Hunter 3 folder (next to `sh3.exe`), rename SH3 Enhancer's **`d3d9.dll`** to `d3d9.dll.enhancer` (or delete it). Its `d3d9.ini` is not read by SH3Fix; delete it, or keep it only if you may go back to SH3 Enhancer.
2. Build `d3d9.dll` using the [instructions below](#building-from-source). Copy it and the repository's `sh3fix.ini` into the game folder.
3. Leave the game's `FullScreen=Yes` in `main.cfg` as it is. SH3Fix turns "fullscreen" into borderless fullscreen.
4. Start the game as usual.

To uninstall, delete SH3Fix's `d3d9.dll` and put SH3 Enhancer's back. Without either of them, GWX-KC's and OAE's interface does not fit the screen.

SH3Fix takes the `d3d9.dll` slot, so it can't be combined with SH3 Enhancer. Another Direct3D 9 runtime such as DXVK goes in a subfolder instead and is named with `[System] D3D9Dll`:
1. From a DXVK release, copy `x32/d3d9.dll` into a new folder `dxvk` in the game folder (not over SH3Fix's `d3d9.dll`).
2. Set `D3D9Dll=dxvk\d3d9.dll` in `sh3fix.ini`. `sh3fix.log` then shows `d3d9 runtime: …\dxvk\d3d9.dll`.

Optional, sharper textures: DXVK reads a `dxvk.conf` from the game folder (next to `sh3.exe`). A file with this line forces 16× anisotropic filtering, which makes the sea, decks and coastlines viewed at shallow angles sharper (tested in OneAlex Extended):
```
d3d9.samplerAnisotropy = 16
```
DXVK's log (`sh3_d3d9.log`, next to `sh3.exe`) then shows `Found config file: dxvk.conf` and the setting under `Effective configuration`. Delete the file to go back to DXVK's defaults.

Other `d3d9.dll` proxies (e.g. ReShade's d3d9 build) are untested.

## Settings (`sh3fix.ini`)
All settings are in `sh3fix.ini` next to `sh3.exe`, grouped in the sections below. For on/off keys, 1 = on and 0 = off. The defaults are the values in the shipped file. SH3Fix writes **`sh3fix.log`** next to `sh3.exe`: its settings, which fixes were applied, memory use after each load (`memory after load: … address space used … free …`) and, if the game crashes, where. Include it with any bug report.

### `[Display]` — window, mouse and dialogs
| Key | Default | Meaning |
|---|---|---|
| `Enabled` | 1 | 0 disables all fixes (the game then runs as with a plain Windows `d3d9.dll`) |
| `BlockModeChanges` | 1 | Stops the game and video player from changing the desktop resolution |
| `Borderless` | 1 | Borderless window covering the game's monitor |
| `Monitor` | 0 | Monitor the game runs on: 0 = the primary one; 1, 2, 3 … = `DISPLAY1`, `DISPLAY2`, … (usually the numbers Windows' display settings show), or a full device name. `sh3fix.log` lists every monitor at start-up. Output scaling (`-1`) and ultrawide use that monitor's size. An unknown name falls back to the primary monitor |
| `Pillarbox` | 1 | Centred image with black bars; 0 = stretch to the screen |
| `GameWidth` / `GameHeight` | 0 | Size the game positions dialogs with. 0 = the game resolution (`DisplayWidth`/`DisplayHeight`); −1 = off |
| `FixEventCamera` | 1 | Fit the event camera's 3D picture into its frame |
| `FixDialogCursor` | 1 | Put the cursor on a Yes/No box's default button using the real screen height (the game assumes 768) |
| `NoDialogCursorWarp` | 0 | 1 = Yes/No boxes leave the cursor where it is; 0 = the game moves it onto the default button |
| `ClipCursor` | 1 | Keep the mouse inside the game while it is in the foreground |
| `DpiAware` | 1 | Declare the game DPI-aware |

### `[Display]` — rendering resolution, texture filtering and sun glare
| Key | Default | Meaning |
|---|---|---|
| `OutputWidth` / `OutputHeight` | 0 | Render size at the game's aspect ratio, or `-1` for the largest size that fits the monitor. 0 = the game's size. Ultrawide uses the full monitor instead |
| `Supersample` | 1 | 1 = off. 2 or 4 render at that multiple per axis, then downsample. Costs GPU time and memory. With DXVK (`[System] D3D9Dll`) and black bars, 1 becomes 2 |
| `AnisotropicFiltering` | 0 | 0 or 1 = off. 2–16 upgrades linear texture minification up to the device's supported level. Point sampling and the game's magnification and mipmap filters are preserved. |
| `FixSunGlareProbe` | 1 | Remap the sun-glare probe when the real backbuffer is larger than the game's layout resolution |
| `SunGlareCountScale` | 1 | Normalise the remapped probe's sample count so higher render resolutions keep the game's glare strength |
| `SunHaloStrength` | 1 | Brightness of the glow around the sun: 1 = the game's own, 2 = twice as bright, 0 = none (up to 10). The halo takes its colour from the weather and the sun's height, so it is faint in overcast and with a low sun; 2–3 gives a clearer glow there |

### `[Widescreen]` — ultrawide (experimental)
| Key | Default | Meaning |
|---|---|---|
| `Enabled` | 0 | **Experimental.** Full-width 3D with a wider field of view, centred 16:9 interface. The keys below only apply when this is on |
| `CorrectAspect` | 1 | Keep the 3D image's proportions (true Hor+). 0 = stretched sideways |
| `WidenSceneEffects` | 1 | Widen effects that redraw the 3D view through a texture (GWX's water-surface effect) |
| `ClipInterface` | 0 | Cut interface drawing at the 16:9 edges (hides stray sprites, but also the clock and stopwatch) |
| `WidenOverlays` | 1 | Stretch full-screen dimming/tint/filter layers across the whole width (full-screen pictures are left alone) |
| `SlideOutsToEdge` | 1 | Move panels that slide out from the left edge to the real screen edge |
| `HideDamageSprites` | 1 | Hide the crew/damage screen's compartment pictures drawn outside the 16:9 area |
| `FixSunHalo` | 1 | Align the sun halo and its marker with the sun |

### `[System]` — input and background behaviour
| Key | Default | Meaning |
|---|---|---|
| `RelayLowLevelHooks` | 1 | Run low-level keyboard/mouse hooks on a helper thread, so loading doesn't freeze the keyboard or other programs |
| `AlwaysActive` | 0 | Optional: keep the game running at full speed while another window is in front (keyboard/mouse reading still pauses) |
| `BackgroundAudio` | 0 | Optional: keep the sound playing while another window is in front |
| `NoPowerThrottling` | 0 | Optional: stop Windows 11 from throttling the game (EcoQoS) while it is in the background |
| `D3D9Ex` | 0 | **Experimental**, Windows' own `d3d9.dll` only (ignored with `D3D9Dll`). 1 = run the game on a Direct3D 9Ex device: textures and models live in graphics-card memory only, filled through a temporary copy while loading, so they no longer take the game's 4 GB. 2 = lockable textures instead (uses *more* memory; for comparison only). 0 = the game's own device |
| `FlipModel` | 0 | **Experimental**, needs `D3D9Ex=1`. 1 = present through a flip-model swap chain (`D3DSWAPEFFECT_FLIPEX`): lower input lag, synced to the monitor's refresh rate. 0 = the game's own presentation |
| `MaxFrameLatency` | 0 | **Experimental**, needs `D3D9Ex=1`. How many frames the CPU may queue ahead of the graphics card, 1–16 (1 = lowest input lag). 0 = Direct3D's default (3) |
| `D3D9Dll` | (empty) | **Experimental.** The Direct3D 9 runtime to use, e.g. `dxvk\d3d9.dll` for DXVK in a subfolder (relative to the game folder, or a full path). Empty, or a file that doesn't exist = Windows' own `d3d9.dll`. With DXVK and black bars, `Supersample=1` is raised to 2 automatically, so DXVK can stay on its fast drawing path |

### `[Startup]` — startup videos

| Key | Default | Meaning |
|---|---|---|
| `SkipIntro` | 0 | 1 skips the logo and intro videos at startup. |

### `[Loading]` — faster loading (all experimental)
All three options are **experimental** and off in the shipped file. Turn them on one at a time; if the game misbehaves, turn the last one off again and report it with `sh3fix.log`.

| Key | Default | Meaning |
|---|---|---|
| `LoadScreenMaxFps` | 0 | **Experimental.** Most loading-screen frames per second, e.g. 10 (the game redraws it 50–100 times a second and waits for the graphics card each time). 0 = the game's behaviour |
| `FastTextureCompression` | 0 | **Experimental.** 1 = compress textures to DXT with SH3Fix's own fast encoder (on several CPU threads) instead of the game's slow one, and build their smaller mip levels from the original pixels. Same memory as the game's own compression, so it works with Windows' Direct3D 9 too. 0 = the game's encoder |
| `NoTextureCompression` | 0 | **Experimental.** 1 = don't compress textures to DXT on the CPU at every load; they get full 32-bit colour instead (no compression blocks). Saves most of the load time, but those textures need 4–8× the memory. Meant for use with `[System] D3D9Ex=1` or DXVK (`[System] D3D9Dll`), which keep it out of the game's 4 GB; with Windows' Direct3D 9 large mods (OneAlex Extended) may run short of memory in heavy missions, watch the `memory after load` lines in `sh3fix.log`. Takes the place of `FastTextureCompression` when on |
| `FastLateBinding` | 0 | **Experimental.** 1 = answer the game's object-reference lookups during loading from an index instead of searching every object list again. 2 = check mode for bug reports (uses the game's answers, logs any difference) |

### `[Resolution]` and `[LoadScreens]` — game resolution (replaces SH3 Enhancer's `d3d9.ini`)
| Key | Default | Meaning |
|---|---|---|
| `[Resolution] DisplayWidth` / `DisplayHeight` | 1920 / 1080 | Game resolution. GWX-KC and OAE need 1920x1080 |
| `[LoadScreens] Enabled` | 1 | Fit the loading screens to 16:9 |
| `[LoadScreens] tx` / `ty` / `sx` / `sy` / `maxscale` | 0.044 / 0.0205 / 0.04 / 0.02 / true | Position and scale of the loading screens, same meaning as in SH3 Enhancer's `[LOADSCREENS]`; the defaults are GWX-KC's and OAE's values |

### `[Debug]` — troubleshooting
| Key | Default | Meaning |
|---|---|---|
| `Log` | 0 | 1 = also write diagnostic lines to `sh3fix.log` (each distinct camera setup, viewport and full-screen overlay, widescreen side-area clears), useful for bug reports. 0 = a short log |
| `TestExFallback` | 0 | With `[System] D3D9Ex` enabled, set this to 1 to give Kernel a plain Direct3D object and exercise the 9Ex device fallback. The result appears in `sh3fix.log`. |

## Known issues
- With `Monitor` set to a monitor on a different graphics card than the primary one, Windows copies every frame between the cards (slower; untested).
- The game is a 32-bit program limited to 4 GB of memory. Large mods use most of it in heavy missions (OneAlex Extended: ~3.3 GB with Windows' Direct3D 9). `NoTextureCompression` and `Supersample` add to that; with `[System] D3D9Ex=1` or DXVK (`[System] D3D9Dll`) they don't, and about 1.5 GB stay free. Memory grows by about 30–130 MB with every reload of a heavy mission (graphics driver/runtime memory, not the game); restart the game after many loads if `sh3fix.log` shows little free.
- Tested only with the setups above. Other mods that change `sh3.exe`, `Kernel.dll` or the menu layout may need adjustments. SH3Fix checks the code it patches and skips any patch whose bytes don't match; those lines appear in `sh3fix.log`.

## How it works (short)
- The game's `Kernel.dll` loads `d3d9.dll` from the game folder. SH3Fix's `d3d9.dll` exports `Direct3DCreate9` and forwards it to the Windows `d3d9.dll` in `System32`, or to the runtime named by `[System] D3D9Dll` (e.g. DXVK); its hooks then sit on that runtime.
- It uses MinHook to redirect Windows and Direct3D 9 functions: it forces windowed mode at the native refresh rate and centres the picture when it is presented.
- It sets the game's 1920x1080 backbuffer and adjusts the loading screens' projection matrix (its own implementation of what SH3 Enhancer does; no SH3 Enhancer code is used).
- It remaps the mouse coordinate functions for calls from `sh3.exe`, and corrects the game's hardcoded 1024x768 assumptions for dialogs.
- The optional faster loading skips most loading-screen presents, makes Kernel's texture loader use 32-bit uncompressed formats instead of compressing to DXT, and answers the late-binding object lookups from an ID index (only "not found" comes from the index; every hit is confirmed by the game's own lookup).
- With `D3D9Ex`, the device is created through `Direct3DCreate9Ex`; textures the game asks for in the managed pool become default-pool textures, filled from a system-memory copy that is freed after loading, so no copy stays in the game's address space.
- When Kernel receives a plain Direct3D object, SH3Fix tries to create the game's device from a new 9Ex object. If that fails, SH3Fix uses Kernel's plain object.
- With `FlipModel`, each frame is copied from the game's own backbuffer into an additional flip-model swap chain of the window's size, which is then presented. The game's own swap chain stays as it was (the game relies on its backbuffer keeping its contents).
- Output scaling maps the game's viewports onto a larger backbuffer. Supersampling downsamples that backbuffer before presenting the frame.
- In widescreen, `Kernel.dll`'s camera setup (`sCamera::SetParameters`) gets a wider horizontal field of view while the interface keeps its 1920×1080 layout.
- Details are in the source, `src/Sh3Fix/`.

## Building from source
See `src/build.ps1`. It needs a portable [llvm-mingw](https://github.com/mstorsjo/llvm-mingw/releases) (i686 target) and the [MinHook 1.3.4](https://github.com/TsudaKageyu/minhook/releases/tag/v1.3.4) source:
```
powershell -NoProfile -ExecutionPolicy Bypass -File src\build.ps1 -LlvmMingw <llvm-mingw folder> -MinHook <minhook folder>
```
The build produces `src\out\d3d9.dll`.

## Running the tests

From the SH3Fix checkout, run the unit tests and Windows Direct3D smoke tests with the same toolchain as the build.

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File src\tests\run_tests.ps1 -LlvmMingw <llvm-mingw folder> -MinHook <minhook folder>
```

Test output goes to `src\out\tests` by default. In the SH3 research workspace, the runner can find the tools in `opt\` when you omit the toolchain arguments.

## Files
| File | |
|---|---|
| `sh3fix.ini` | Settings with defaults (copy it next to `sh3.exe`) |
| `MinHook-LICENSE.txt` | Licence of MinHook (BSD 2-clause), which is compiled into SH3Fix |
| `src/` | Source code (`Sh3Fix/`: feature modules `*.c` with `sh3fix.h`, `proxy.c`, `d3d9.def`, `sh3fix.ini`) and build script |
| `src/tests/` | Unit tests, Direct3D smoke tests, and a manual DXT comparison tool |
