# SH3Fix — Silent Hunter 3 display fix for modern Windows

SH3Fix is a **`d3d9.dll` proxy for Silent Hunter 3 (v1.4b)** that makes the game run as a borderless window on Windows 10/11. The stock profile preserves the original 1024×768 game layout and loading-screen projection. The GWX – Knight's Cross and OneAlex Extended profiles replace SH3 Enhancer and provide their 1920×1080 layout and loading-screen refit.

Each [profile](#builds-per-game-profiles) has its own `sh3fix.ini`. OAE also enables D3D9Ex, output scaling and three faster-loading options.

Developed and tested with **GWX – Knight's Cross 2.5** and **OneAlex Extended (OAE)**, both with h.sie's exe patch, on a 3440×1440 monitor at 144 Hz. The stock profile has a Direct3D smoke test for its 1024×768 backbuffer and original loading-screen projection. An in-game test with the stock Steam executable is pending.

## What it fixes
- **No more resolution switching.** The game no longer changes your desktop resolution. It runs as a borderless window at your desktop resolution and refresh rate, so other monitors don't flicker or get rearranged.
- **Alt-Tab** keeps the desktop display mode unchanged.
- **Replaces SH3 Enhancer:** runs the game at 1920x1080 for the GWX-KC/OAE interface layout and fits the 4:3 loading screens to 16:9 so they line up with the progress bar. All settings are in `sh3fix.ini`; SH3 Enhancer's `d3d9.ini` is not used.
- **Keyboard and other programs keep working while the game loads.** SH3 Enhancer installed a system-wide keyboard hook that froze keyboard input and made other programs show "Not Responding" while the game was loading. Without SH3 Enhancer that is gone; SH3Fix also moves any other low-level input hooks off the game's busy main thread.
- **The picture keeps its shape.** SH3Fix centres the game image, adds black bars where needed and keeps mouse input aligned.
- **Dialog boxes** (Quit game, Are you sure?, Abandon mission) are centred again, using the box's own position in the mod's menu layout.
- **The event camera** picture fills its frame again (the mods sized it for SH3 Enhancer's internal 1024x768).
- **Yes/No boxes** put the cursor on their default button again instead of 312 pixels above it (the game assumed a 768-pixel-high screen there).
- **DPI-aware**, so Windows doesn't blur the game with its own scaling.
- **Any monitor** (`[Display] Monitor`): run the game on a monitor other than the primary one. The game's camera mouselook assumed the primary monitor (the view spun on any other); that is fixed too.

## Optional features (off by default)
The reference `sh3fix.ini` leaves these options off. OAE enables `D3D9Ex`, output scaling, `LoadScreenMaxFps`, `FastTextureCompression` and `FastLateBinding`.
- **Skip startup videos** (`[Startup] SkipIntro=1`) skips the logo and intro videos.
- **Keep running in the background** (`[System] AlwaysActive`, `BackgroundAudio`, `NoPowerThrottling`): when you switch to another window the game keeps full speed and its sound keeps playing, and Windows 11 doesn't throttle it. Keys and mouse in other windows don't reach the game.
- **Faster loading (experimental)** (`[Loading]`): fewer loading-screen redraws, a fast multi-threaded texture compressor in place of the game's slow one, and an index for the game's object-reference lookups. Measured in GWX-KC with all three on: game start → menu 20.5 s → 7 s, menu → mission 16.9 s → 4.8 s, Museum 52 s → 16.5 s; in OneAlex Extended a heavy mission loads in ~20 s instead of ~90 s. `NoTextureCompression` keeps those textures in full 32-bit colour, which needs much more memory; use it together with `D3D9Ex` (next item). Otherwise use `FastTextureCompression`, which keeps the game's compressed texture memory: a heavy OneAlex Extended mission loads in ~17 s instead of ~40 s (see [Settings](#loading--faster-loading-all-experimental)).
- **Direct3D 9Ex (experimental)** (`[System] D3D9Ex`) lets SH3Fix move managed resources to the default pool and release temporary upload copies when it can. In a heavy OneAlex Extended mission with ultrawide and 4× supersampling, measured address-space use was 2625 MB with 9Ex and about 3260 MB with plain D3D9. The 9Ex run with uncompressed textures used 2608 MB. Tested in GWX-KC and OneAlex Extended on an NVIDIA card.
- **Flip-model presentation (experimental)** (`[System] FlipModel`, `MaxFrameLatency`, both need `D3D9Ex=1`): shows the picture through a flip-model swap chain, so Windows can put the game's frames on screen directly instead of composing the window (like exclusive fullscreen, without the mode switch): lower input lag, synced to the monitor's refresh rate. `MaxFrameLatency=1` stops the CPU from queueing several frames ahead. Tested in OneAlex Extended (menus, loading screens, a mission at the game's 120 fps cap, Alt-Tab).
- **Higher-resolution rendering and supersampling** (`OutputWidth/OutputHeight`, `Supersample`) keep the game's layout while rendering a sharper image. Supersampling renders at 2× or 4× the output size per axis before downsampling.
- **Anisotropic filtering** (`[Display] AnisotropicFiltering`) sharpens textures seen at shallow angles. Set it to 16 to request up to 16×.
- **Smoother interface when scaled** (`[Display] UiFilter`) applies bilinear filtering to fonts, menu bitmaps and menu controls when the interface is drawn above its layout resolution. Large enlargements of the original bitmap fonts can look slightly soft.
- **Run on DXVK (experimental)** (`[System] D3D9Dll`): the game can draw with another Direct3D 9 runtime, such as [DXVK](https://github.com/doitsujin/dxvk)'s 32-bit `d3d9.dll` (Direct3D 9 on Vulkan), kept in a subfolder. DXVK keeps most of the game's texture and model copies out of its 4 GB: in a heavy OneAlex Extended mission the game used ~700 MB less. With DXVK and black bars, `Supersample=1` is raised to 2 automatically (DXVK draws the bars quickly only when they are part of the image). `D3D9Ex` is switched off with DXVK.
- **Ultrawide (Hor+, experimental)** (`[Widescreen] Enabled`) widens the 3D view and centres the 16:9 interface in OAE and GWX.
  - full-screen overlays (the dimming behind dialogs, the underwater tint, the night filter) cover the whole width;
  - panels that slide out from the left edge (the station toolbar, OAE's gauge panel) hide past the real screen edge instead of sitting in the side area;
  - the compartment pictures the crew/damage screen keeps off to the left no longer show;
  - the 3D image keeps its proportions (only the horizontal view widens, so the sun is round);
  - effects that redraw the whole view (GWX's water-surface effect in free camera) cover the full width;
  - the side areas no longer flash black when a dialog opens and closes.
- **Particle effects at their proper size.** Above the game's layout resolution (output scaling, supersampling, ultrawide) smoke, wake foam, spray and splashes keep their intended size instead of shrinking with the render scale (`[Display] ScaleParticles`, on by default).
- **Sun glare and halo corrections.** The glare probe follows the sun when rendering above the game's layout resolution. In ultrawide, the halo and its marker follow the widened camera projection.

## Installation
1. Close the game. Move SH3 Enhancer's `d3d9.dll` and `d3d9.ini` out of the game folder and keep them for rollback. If upgrading from the plugin build, move any existing `sh3fix.act` out of the game folder too.
2. Build SH3Fix using the [instructions below](#building-from-source). Copy `d3d9.dll` and `sh3fix.ini` from `src/out/stock`, `src/out/oae` or `src/out/gwx` next to `sh3.exe`. With JSGME, put the two files in a mod folder and enable it.
3. Leave the game's `FullScreen=Yes` in `main.cfg` as it is. SH3Fix turns "fullscreen" into borderless fullscreen.
4. Start the game as usual. `sh3fix.log` next to `sh3.exe` starts with `d3d9.dll build: profile <game>`.

To uninstall, remove SH3Fix's `d3d9.dll` and `sh3fix.ini`. If you backed up SH3 Enhancer, restore its `d3d9.dll` and `d3d9.ini`.

Another Direct3D 9 runtime such as DXVK goes in a subfolder, never directly in the game folder as `d3d9.dll`, and is named with `[System] D3D9Dll`:
1. From a DXVK release, copy `x32/d3d9.dll` into a new folder `dxvk` in the game folder.
2. Set `D3D9Dll=dxvk\d3d9.dll` in `sh3fix.ini`. `sh3fix.log` then shows `d3d9 runtime: …\dxvk\d3d9.dll`, and the game's `Direct3DCreate9` line ends in `-> D3D9Dll object`.

The proxy forwards the game's `Kernel.dll` call to the configured runtime and other Direct3D calls through the proxy to Windows' runtime. To force 16× anisotropic filtering with DXVK, put `d3d9.samplerAnisotropy = 16` in `dxvk.conf` beside `sh3.exe`.

### ReShade

Keep SH3Fix's `d3d9.dll` beside `sh3.exe` for either renderer.

**Windows Direct3D 9 or 9Ex.** Create a `reshade` subfolder and put a temporary copy of `sh3.exe` there. Select the copy in the ReShade installer and choose **DirectX 9**. Leave ReShade's DLL, INI and shader files together in the subfolder. Remove the temporary executable and launch the original `sh3.exe`. In `sh3fix.ini` use:

```ini
[System]
D3D9Dll=
ReShadeDll=reshade\d3d9.dll
D3D9Ex=1
```

Use `D3D9Ex=0` for plain Direct3D 9. SH3Fix calls ReShade's `Direct3DCreate9Ex` when 9Ex is enabled and hooks the object ReShade returns. If the 9Ex factory is unavailable, SH3Fix tries ReShade's plain Direct3D 9 factory. A failed ReShade load or factory call falls back to Windows Direct3D. `sh3fix.log` reports the factory and runtime used.

Use `[Display] Supersample=1` with native ReShade. SH3Fix's supersampling can present a cropped backbuffer, which can cause ReShade to skip its effects and overlay. [ReShade D3D9 presentation source](https://github.com/crosire/reshade/blob/main/source/d3d9/d3d9_swapchain.cpp)

**DXVK and ReShade.** Keep `D3D9Dll=dxvk\d3d9.dll` and leave `ReShadeDll` empty. Select the original `sh3.exe` in the ReShade installer and choose **Vulkan** so ReShade attaches after DXVK. The installer uses a Vulkan layer in this mode. If both DLL keys are set, `D3D9Dll` takes precedence. SH3Fix's native 9Ex conversion and resource staging are disabled with DXVK. [ReShade installer source](https://github.com/crosire/reshade/blob/main/setup/MainWindow.xaml.cs)

Verified in OAE on Windows with DXVK 3.2.1 and ReShade 6.8.0.2157. With ultrawide and `Supersample=4`, SH3Fix rendered at 13,760×5,760 and ReShade received the downsampled 3440×1440 Vulkan frame.

The optional UI Mask effect needs a custom `UIMask.png` in ReShade's texture search path. White preserves the original pixels and black leaves the effect visible. Use a screenshot at the presented resolution as the template. Put `UIMask_Top` above the effects it should mask and `UIMask_Bottom` below them.

## Settings (`sh3fix.ini`)
All settings are in `sh3fix.ini` next to `sh3.exe`, grouped in the sections below. For on/off keys, 1 = on and 0 = off. The defaults are the values in the reference file `src\Sh3Fix\sh3fix.ini`; each game's build changes some of them ([profiles](#builds-per-game-profiles)). SH3Fix writes **`sh3fix.log`** next to `sh3.exe`: its settings, which fixes were applied, memory use after each load (`memory after load: … address space used … free …`) and, if the game crashes, where. Include it with any bug report.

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
| `Supersample` | 1 | 1 = off. 2 or 4 render at that multiple per axis, then downsample. Costs GPU time and memory |
| `AnisotropicFiltering` | 0 | 0 or 1 = off. 2–16 upgrades linear texture minification up to the device's supported level. Point sampling and the game's magnification and mipmap filters are preserved. |
| `UiFilter` | 0 | Bilinear filtering for fonts, menu bitmaps and menu controls. 0 = game defaults, 1 = smooth when the backbuffer exceeds the game's layout resolution, 2 = always smooth. `sh3fix.log` shows a `UiFilter:` line for each kind of texture it changed |
| `FixSunGlareProbe` | 1 | Remap the sun-glare probe when the real backbuffer is larger than the game's layout resolution |
| `SunGlareCountScale` | 1 | Normalise the remapped probe's sample count so higher render resolutions keep the game's glare strength |
| `ScaleParticles` | 1 | Keep smoke, wake foam, spray and splashes at their intended size when rendering above the game's layout resolution. The game sizes these sprites in its own pixels, so without it they shrink by the render scale (2× supersampling: half size): smoke breaks into separate puffs and spray into white specks. `sh3fix.log` shows `ScaleParticles:` lines (the program found, the scale, the device's largest point size) |
| `ShipReflections` | 0 | 1 = hulls are mirrored in the water at normal viewing distances. In the ship files many parts only get a clear reflection when they look very large on screen. Parts whose reflection is switched off in the files (nearly all of OAE's) stay without one |
| `SunHaloStrength` | 1 | Brightness of the glow around the sun: 1 = the game's own, 2 = twice as bright, 0 = none (up to 10). The halo takes its colour from the weather and the sun's height, so it is faint in overcast and with a low sun; 2–3 gives a clearer glow there |

### `[Widescreen]` — ultrawide (experimental)
| Key | Default | Meaning |
|---|---|---|
| `Enabled` | 0 | **Experimental.** Full-width 3D with a wider field of view, centred 16:9 interface. The keys below only apply when this is on |
| `CorrectAspect` | 1 | Keep the 3D image's proportions (true Hor+). 0 = stretched sideways |
| `WidenSceneEffects` | 1 | Widen effects that redraw the 3D view through a texture (GWX's water-surface effect) and the water's reflections, which otherwise appear too far from the middle of the screen |
| `ClipInterface` | 0 | Cut interface drawing at the 16:9 edges (hides stray sprites, but also the clock and stopwatch) |
| `WidenOverlays` | 1 | Stretch full-screen dimming/tint/filter layers across the whole width (full-screen pictures are left alone) |
| `SlideOutsToEdge` | 1 | Move panels that slide out from the left edge to the real screen edge |
| `ParkedToEdge` | 1 | Move items parked just outside the 16:9 area and dragged in (stopwatch in OAE and GWX, GWX's clock and chart tabs) to the real screen edge on that side (needs `SlideOutsToEdge`) |
| `HideDamageSprites` | 1 | Hide the crew/damage screen's compartment pictures drawn outside the 16:9 area and two parked zero-size crew progress bars. The bars draw normally when repositioned or resized. |
| `FixSunHalo` | 1 | Align the sun halo and its marker with the sun |

### `[PostProcess]` — effects on the 3D view (off by default)
Drawn before the interface, so text and instruments stay untouched. Best with `Supersample` 1 or 2.

| Key | Default | Meaning |
|---|---|---|
| `Antialiasing` | 0 | 1 = smooth jagged edges. Much cheaper than `Supersample`, and works together with it |
| `Sharpen` | 0 | 0 = off, 0.3 = light, 1 = strongest |
| `AmbientOcclusion` | 0 | Contact shading: darkens corners and places where surfaces meet. 0 = off, 1 = normal, up to 2. Fades out between 200 and 600 m |
| `AmbientOcclusionRadius` | 1.5 | How far that shading reaches, in metres (0.1–20) |
| `SoftParticles` | 0 | Smoke, spray and foam fade out where they meet water and hulls instead of ending in a hard line. 0 = off, 0.5 = normal, up to 2 |

`AmbientOcclusion` and `SoftParticles` need a graphics driver with readable depth buffers (INTZ); `sh3fix.log` says if there is none.

### `[Shaders]` — custom shaders (off by default)
**Better water:** copy the build's `Shaders` folder into the game folder and set `Custom=1`. It replaces the sea surface in GWX and OAE: ripples as steep as a real sea's for the wind, sunlight glittering on the waves, no crawling in the distance, reflections drawn out towards the viewer, and more varied foam. The water's colours, wind and fog stay the game's. The numbers at the top of `Shaders\water.h` adjust it; restart the game after a change.

For shader authors: the game has about a dozen small shaders of its own (clouds, ship wake, particles, water); SH3Fix can use your files in their place.

| Key | Default | Meaning |
|---|---|---|
| `Custom` | 0 | 1 = use the replacement files in `Folder` |
| `Dump` | 0 | 1 = write each shader the game loads to `Folder\dump` as assembly text |
| `Folder` | `Shaders` | Relative to the game folder, or a full path |

1. Start the game once with `Dump=1` and load a mission. Every shader is written as `vs_<hash>.asm` (vertex) or `ps_<hash>.asm` (pixel), and listed in `sh3fix.log`.
2. Put the replacement in `Folder` itself (not in `dump`) under the same name: `.hlsl` (entry point `main`, compiled for `vs_2_0`/`ps_2_0`, or for the model in a line such as `// target: ps_2_b` near the top), `.asm`, or compiled `.cso`.
3. Set `Custom=1` and restart the game. Files are read once, when the game creates the shader.

The game keeps setting the original's constants, textures and vertex data, so read them from the same registers (`float4 tint : register(c0);`); the dump shows which ones are used. With `Custom=1` SH3Fix adds the sun for pixel shaders: `c20` is the direction to it (world space, `w` = 0 until it is known) and `c21` its light, dimmed in weather where the game's sea shines less. A file with an error is skipped and the game's shader used: `sh3fix.log` has the compiler's message. Shader model 3 needs both the vertex and the pixel shader of a draw to use it. With a replaced particle program, `SoftParticles` has no effect. The compiler is Windows' own `d3dcompiler_47.dll`.

### `[System]` — input and background behaviour
| Key | Default | Meaning |
|---|---|---|
| `RelayLowLevelHooks` | 1 | Run low-level keyboard/mouse hooks on a helper thread, so loading doesn't freeze the keyboard or other programs |
| `AlwaysActive` | 0 | Optional: keep the game running at full speed while another window is in front (keyboard/mouse reading still pauses) |
| `BackgroundAudio` | 0 | Optional: keep the sound playing while another window is in front |
| `NoPowerThrottling` | 0 | Optional: stop Windows 11 from throttling the game (EcoQoS) while it is in the background |
| `D3D9Ex` | 0 | **Experimental.** 1 = use a native 9Ex device and stage uploads to default-pool textures. 2 = use lockable dynamic textures for comparison. 0 = use plain D3D9. A backend selected by `D3D9Dll` manages its own resources |
| `FlipModel` | 0 | **Experimental**, needs `D3D9Ex=1`. 1 = present through a flip-model swap chain (`D3DSWAPEFFECT_FLIPEX`): lower input lag, synced to the monitor's refresh rate. 0 = the game's own presentation |
| `MaxFrameLatency` | 0 | **Experimental**, needs `D3D9Ex=1`. How many frames the CPU may queue ahead of the graphics card, 1–16 (1 = lowest input lag). 0 = Direct3D's default (3) |
| `D3D9Dll` | (empty) | **Experimental.** The Direct3D 9 runtime the game draws with, e.g. `dxvk\d3d9.dll` for DXVK in a subfolder (relative to the game folder, or a full path; never directly in the game folder as `d3d9.dll`). Empty, or a file that doesn't exist = Windows' own `d3d9.dll`. With DXVK and black bars, `Supersample=1` is raised to 2 automatically. `D3D9Ex` is ignored with it |
| `ReShadeDll` | (empty) | ReShade's DirectX 9 DLL for the Windows renderer, relative to the game folder or as a full path. Use this key for native ReShade and select Vulkan in the ReShade installer when using DXVK. |

### `[Startup]` — startup videos

| Key | Default | Meaning |
|---|---|---|
| `SkipIntro` | 0 | 1 skips the logo and intro videos at startup. |

### `[Loading]` — faster loading (all experimental)
The reference file leaves all four options off. The OAE profile enables the frame limit, fast compression and fast late binding.

| Key | Default | Meaning |
|---|---|---|
| `LoadScreenMaxFps` | 0 | **Experimental.** Most loading-screen frames per second, e.g. 10 (the game redraws it 50–100 times a second and waits for the graphics card each time). 0 = the game's behaviour |
| `FastTextureCompression` | 0 | **Experimental.** 1 = compress textures to DXT with SH3Fix's own fast encoder (on several CPU threads) instead of the game's slow one, and build their smaller mip levels from the original pixels. Same memory as the game's own compression, so it works with Windows' Direct3D 9 too. 0 = the game's encoder |
| `NoTextureCompression` | 0 | **Experimental.** 1 uses full 32-bit colour in place of DXT compression. Those textures take 4–8× as much memory. Native `D3D9Ex=1` or DXVK can reduce the game's address-space cost. Check `memory after load` in `sh3fix.log`. This option takes precedence over `FastTextureCompression` |
| `FastLateBinding` | 0 | **Experimental.** 1 = answer the game's object-reference lookups during loading from an index instead of searching every object list again. 2 = check mode for bug reports (uses the game's answers, logs any difference) |

### `[Resolution]` and `[LoadScreens]` — game resolution (replaces SH3 Enhancer's `d3d9.ini`)
| Key | Default | Meaning |
|---|---|---|
| `[Resolution] DisplayWidth` / `DisplayHeight` | 1920 / 1080 | Game backbuffer size. Use 1920×1080 for GWX-KC and OAE. The stock profile uses 0 / 0 to preserve the game's 1024×768 |
| `[LoadScreens] Enabled` | 1 | 1 applies the Enhancer-style loading-screen refit. The stock profile uses 0 to preserve the original loading logo and projection. `[Startup] SkipIntro` separately controls the startup videos |
| `[LoadScreens] tx` / `ty` / `sx` / `sy` / `maxscale` | 0.044 / 0.0205 / 0.04 / 0.02 / true | Position and scale of the loading screens, same meaning as in SH3 Enhancer's `[LOADSCREENS]`; the defaults are GWX-KC's and OAE's values |

### `[Screenshot]` — Print Screen screenshots
| Key | Default | Meaning |
|---|---|---|
| `Enabled` | 1 | 1 = Print Screen saves a PNG while the game is in front. SH3Fix captures from the D3D9 backbuffer before presentation and uses the downsampled image when supersampling. 0 restores the system Print Screen and the game's Ctrl+F11 BMP capture |
| `Sound` | 1 | 1 = a short tick when a screenshot is taken |
| `WinShiftS` | 0 | 1 = Win+Shift+S (what the camera key on keyboards without a Print Screen key sends) also saves a PNG, and Windows' Snipping Tool doesn't open. 0 leaves Win+Shift+S to Windows |
| `Folder` | Screenshots | Folder for the PNGs (`SH3_<date>_<time>.png`), relative to the game folder or a full path |

### `[Debug]` — troubleshooting
| Key | Default | Meaning |
|---|---|---|
| `Log` | 0 | 1 = also write diagnostic lines to `sh3fix.log` (each distinct camera setup, viewport and full-screen overlay, widescreen side-area clears), useful for bug reports. 0 = a short log |

## Known issues
- With `Monitor` set to a monitor on a different graphics card than the primary one, Windows copies every frame between the cards (slower; untested).
- The game has a 4 GB address space. Large mods use most of it in heavy missions (OneAlex Extended: ~3.3 GB with Windows' Direct3D 9). `NoTextureCompression` increases texture memory, and `Supersample` uses larger render surfaces. D3D9Ex reduces the address-space cost of managed resources. Driver and runtime memory grew by about 30–130 MB per heavy mission reload in testing.
- OAE's Reflection Fix (`winmm.dll`) must forward the game's `Direct3DCreate9` call through SH3Fix's game-folder proxy. SH3Fix looks up the underlying export directly to handle intercepted `GetProcAddress` lookups. The older OAE test branch reported Proton results. The current OAE proxy with Reflection Fix is still unverified in a Windows mission.
- Native D3D9 and D3D9Ex with ReShade 6.8.0 passed the Windows smoke harness, including device reset and shader compilation. In-game verification of native ReShade is pending.
- Tested only with the setups above. Other mods that change `sh3.exe`, `Kernel.dll` or the menu layout may need adjustments. SH3Fix checks the code it patches and skips any patch whose bytes don't match; those lines appear in `sh3fix.log`.

## How it works (short)
- `Kernel.dll` imports `Direct3DCreate9` from SH3Fix's `d3d9.dll`. The proxy loads the selected runtime on demand and hooks `CreateDevice` before returning the game's Direct3D object. The hooks on `sh3.exe` and `Kernel.dll` code are installed when the game window is created, after the game's `.act` files have loaded and patched their code.
- It uses MinHook to redirect Windows and Direct3D 9 functions: it forces windowed mode at the native refresh rate and centres the picture when it is presented.
- The OAE and GWX profiles set the game's backbuffer to 1920×1080 and adjust the loading screens' projection matrix. The stock profile preserves 1024×768 and the game's own projection.
- It remaps the mouse coordinate functions for calls from `sh3.exe`, and corrects the game's hardcoded 1024x768 assumptions for dialogs.
- The optional loading settings limit loading-screen presents, speed up DXT compression or use uncompressed textures, and use an ID index to skip lookups for missing objects. The game's own lookup confirms every hit.
- With native `D3D9Ex`, SH3Fix creates managed textures in the default pool and stages uploads through temporary system-memory copies. Textures that need later CPU access can keep a staging copy.
- The Windows path upgrades device creation from a plain Direct3D object. The ReShade path asks ReShade for its 9Ex object before the game calls `CreateDevice`. Both paths can fall back to plain D3D9.
- With `FlipModel`, each frame is copied from the game's own backbuffer into an additional flip-model swap chain of the window's size, which is then presented. The game's own swap chain stays as it was (the game relies on its backbuffer keeping its contents).
- Output scaling maps the game's viewports onto a larger backbuffer. Supersampling downsamples that backbuffer before presenting the frame.
- In the OAE and GWX widescreen mode, `Kernel.dll`'s `sCamera::SetParameters` gets a wider horizontal field of view while the interface keeps its 1920×1080 layout.
- Details are in the source, `src/Sh3Fix/`.

## Building from source
See `src/build.ps1`. It needs a portable [llvm-mingw](https://github.com/mstorsjo/llvm-mingw/releases) (i686 target) and the [MinHook 1.3.4](https://github.com/TsudaKageyu/minhook/releases/tag/v1.3.4) source:
```
& ./src/build.ps1 -LlvmMingw <llvm-mingw folder> -MinHook <minhook folder>
```
The command builds the shipped `oae`, `gwx` and `stock` profiles under `src/out/<profile>/`, each with `d3d9.dll` and `sh3fix.ini`. Use `-Profile oae,gwx` to select specific profiles. Include `dev` in the list to build the reference profile too.

### Builds per game (profiles)
Each game's settings are a profile in `profiles\<name>.ini`: a header comment (it becomes the shipped file's header) and only the keys that differ from the reference `src\Sh3Fix\sh3fix.ini`, by section. The build writes the reference file with those values into `src\out\<name>\sh3fix.ini` and fails if a profile names a key the reference file doesn't have. Every profile uses the same proxy code and names its profile in the first log line. To add a game, add `profiles\<name>.ini`. `-Profile dev` builds `src\out\dev` with the reference INI.

| Profile | Game | Differs from the reference settings |
|---|---|---|
| `oae` | OneAlex Extended | `OutputWidth`/`OutputHeight=-1`, `D3D9Ex=1`, `LoadScreenMaxFps=10`, `FastTextureCompression=1`, `FastLateBinding=1` (the values tested in OAE) |
| `gwx` | GWX | nothing (display fixes only) |
| `stock` | Stock Silent Hunter 3 | Preserves 1024×768 and the 4:3 layout. Disables the Enhancer-style loading-screen refit and mod-specific event camera adjustment. Startup videos play with the default `SkipIntro=0`. |

## Running the tests

From the SH3Fix checkout, run the unit tests and Windows Direct3D smoke tests with the same toolchain as the build.

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File src\tests\run_tests.ps1 -LlvmMingw <llvm-mingw folder> -MinHook <minhook folder>
```

Test output goes to `src/out/tests` by default. The runner builds all game profiles and `dev` with the specified toolchain.

## Files
| File | |
|---|---|
| `profiles/` | Per-game settings in `oae.ini`, `gwx.ini` and `stock.ini` |
| `MinHook-LICENSE.txt` | Licence of MinHook (BSD 2-clause), which is compiled into SH3Fix |
| `src/` | Source code (`Sh3Fix/`: feature modules, `proxy.c`, `d3d9.def`, and the reference `sh3fix.ini`) and build script |
| `src/tests/` | Unit tests, Direct3D smoke tests, and a manual DXT comparison tool |
