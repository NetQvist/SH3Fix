SH3Fix for OneAlex Extended (OAE)
=================================

What this is
------------
SH3Fix, NetQvist's display fix for Silent Hunter 3, set up for OneAlex Extended on Windows.

It runs the game as a borderless window at your desktop resolution, with no resolution switching and no black flicker
at start. It takes over SH3 Enhancer's job (the 1920x1080 game size and the 16:9 loading screens), fixes the dialog
boxes and the event camera, and stops the keyboard and other programs freezing while the game loads.

This build also has two experimental features switched on:
- Direct3D 9Ex: keeps a copy of the game's textures and models out of the game's 4 GB of memory, to make
  out-of-memory crashes in heavy missions less likely.
- Faster loading: fewer loading-screen redraws, a faster texture compressor, and faster object lookups while loading.

Screenshots
-----------
While the game is in front, Print Screen (alone or with Alt, Ctrl, Shift or the Windows key) saves one PNG per press
in the "Screenshots" folder in the game folder, named SH3_<date>_<time>.png, at the real render size. A short,
quiet tick tells you the picture was captured. Windows does nothing else with the key (no Snipping Tool, no copy to
the clipboard), and the game's own Ctrl+F11 does nothing. [Screenshot] Sound=0 in sh3fix.ini turns the tick off;
[Screenshot] Enabled=0 gives Print Screen back to Windows and Ctrl+F11 back to the game. If your keyboard has no
Print Screen key but a camera key (which sends Win+Shift+S), set [Screenshot] WinShiftS=1 to have that key save a
PNG too, instead of opening the Snipping Tool.

To do this, SH3Fix watches the Print Screen key (and Win+Shift+S with WinShiftS=1) while the game is running (a
keyboard hook). Some antivirus tools warn about programs that do that. It acts only on those keys, and only while the
game is in front.

On Linux (Wine/Proton): if your desktop (GNOME, KDE and others) uses Print Screen for its own screenshot tool, the
game never sees the key and you get the desktop's screenshot, not SH3Fix's. To get SH3Fix's, unbind Print Screen in
your desktop's keyboard shortcut settings while you play.

Optional settings
-----------------
Both are off in this build's sh3fix.ini; turn them on to try them (see "Optional C" in CHECKLIST.txt):
- [Display] AnisotropicFiltering=16: sharper textures where you look along a surface at a shallow angle (the sea
  towards the horizon, the deck, a quay). 16 asks for up to 16x; your graphics card's own maximum applies. 0 is off.
- [Startup] SkipIntro=1: skips the logo and intro videos at start-up. 0 plays them.

[Display] OutputWidth/OutputHeight=-1 draws the game at the largest 16:9 size that fits your monitor (2560x1440 on a
1440p monitor) instead of drawing it at 1920x1080 and scaling it up. Set both to 0 to draw at 1920x1080.

DXVK: [System] D3D9Dll=dxvk\d3d9.dll uses DXVK's 32-bit d3d9.dll from a "dxvk" folder in the game folder instead of
Windows' Direct3D 9. Never put it directly in the game folder as d3d9.dll. D3D9Ex is switched off with DXVK.

Install
-------
1. Close the game.
2. Move SH3 Enhancer's d3d9.dll and d3d9.ini out of the game folder and keep them for rollback.
   If upgrading from a plugin build, move any existing sh3fix.act out of the game folder too.
3. Copy d3d9.dll and sh3fix.ini into the game folder, next to sh3.exe. With JSGME: put the two files in a folder in
   the MODS folder and enable it.
4. Start the game as usual. sh3fix.log next to sh3.exe starts with "d3d9.dll build: profile oae".

Uninstall
---------
Remove SH3Fix's d3d9.dll and sh3fix.ini from the game folder (or disable the mod in JSGME). Restore SH3 Enhancer's d3d9.dll
and d3d9.ini back.

The log
-------
SH3Fix writes sh3fix.log next to sh3.exe. It is rewritten every time the game starts, so copy it somewhere before you
start the game again if you want to send it. Please send it with every report: it says what SH3Fix did, how much
memory was left after each load, where a crash happened, and, if the game closes on its own, which program part
ended it. It lists Direct3DCreate9 calls that reach SH3Fix's proxy.

Reflection Fix (winmm.dll) must forward the game's Direct3DCreate9 call through SH3Fix's d3d9.dll.
The older OAE test branch reported Proton results. The current proxy with Reflection Fix is still
unverified in a Windows mission.

For native ReShade, leave SH3Fix's d3d9.dll beside sh3.exe and set [System] ReShadeDll=reshade\d3d9.dll
to the ReShade DirectX 9 DLL in its own folder. With DXVK, use D3D9Dll=dxvk\d3d9.dll and install
ReShade for Vulkan against sh3.exe. The Vulkan setup was verified in OAE with DXVK 3.2.1, ReShade 6.8.0.2157,
ultrawide and Supersample=4. Native ReShade passed the Windows smoke tests.

If something goes wrong
-----------------------
Change one thing at a time in sh3fix.ini (open it with Notepad), start the game again, and tell us which change helped:
1. [System] D3D9Ex=0
2. [Loading] FastLateBinding=0, then FastTextureCompression=0, then LoadScreenMaxFps=0
3. Remove SH3Fix's d3d9.dll and restore SH3 Enhancer's d3d9.dll and d3d9.ini.

See CHECKLIST.txt for what to test.
