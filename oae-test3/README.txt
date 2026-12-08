SH3Fix - OAE 2.0 TEST_3 tester build
====================================

What this is
------------
A test build of SH3Fix, NetQvist's display fix for Silent Hunter 3, set up for OneAlex Extended 2.0 TEST_3 on Windows.

It runs the game as a borderless window at your desktop resolution, with no resolution switching and no black flicker
at start. It takes over SH3 Enhancer's job (the 1920x1080 game size and the 16:9 loading screens), fixes the dialog
boxes and the event camera, and stops the keyboard and other programs freezing while the game loads.

This build also has two experimental features switched on, and they are what we most want tested:
- Direct3D 9Ex: keeps a copy of the game's textures and models out of the game's 4 GB of memory, to make
  out-of-memory crashes in heavy missions less likely.
- Faster loading: fewer loading-screen redraws, a faster texture compressor, and faster object lookups while loading.

Changed in v5
-------------
- Built on NetQvist's newest SH3Fix, with everything from v2, v3 and v4 kept. It brings two new options. Both are off
  in this build's sh3fix.ini; turn them on to try them (see "Optional C" in CHECKLIST.txt):
  - [Display] AnisotropicFiltering=16: sharper textures where you look along a surface at a shallow angle (the sea
    towards the horizon, the deck, a quay). 16 asks for up to 16x; your graphics card's own maximum applies. 0 is off.
  - [Startup] SkipIntro=1: skips the logo and intro videos at start-up. 0 plays them.

Changed in v4
-------------
- Keyboards without a Print Screen key: Win+Shift+S (what the camera key on such keyboards sends) now takes an
  SH3Fix screenshot like Print Screen, instead of opening the Snipping Tool over the game.
- More detail in sh3fix.log: if the game closes on its own, the log now says which program part ended it. It also
  lists every other mod that uses Direct3D. If your game closes by itself, please send sh3fix.log.
- Small fixes from a code review, and a fix for a rare start-up race when another mod uses Direct3D at the same time.

Changed in v3
-------------
- Screenshots: the key is now Print Screen instead of Ctrl+F11. While the game is in front, SH3Fix takes Print
  Screen (alone or with Alt, Ctrl, Shift or the Windows key) for itself: one press saves one PNG in the "Screenshots"
  folder, and Windows does nothing with it (no Snipping Tool, no copy to the clipboard, no Win+Print Screen file).
  When another program is in front, Print Screen works as usual.
- A short, quiet tick tells you each screenshot was taken. It plays as soon as the picture is captured; the file is
  written a moment later. [Screenshot] Sound=0 in sh3fix.ini turns the tick off.
- Ctrl+F11 now does nothing. [Screenshot] Enabled=0 in sh3fix.ini turns SH3Fix's screenshots off: Print Screen goes
  back to Windows and Ctrl+F11 back to the game's own BMP.

To do this, SH3Fix watches the Print Screen and Win+Shift+S keys while the game is running (a keyboard hook). Some
antivirus tools warn about programs that do that. It acts only on those two, and only while the game is in front.

On Linux (Wine/Proton): if your desktop (GNOME, KDE and others) uses Print Screen for its own screenshot tool, the
game never sees the key and you get the desktop's screenshot, not SH3Fix's. To get SH3Fix's, unbind Print Screen in
your desktop's keyboard shortcut settings while you play.

Changed in v2
-------------
- Screenshots: Ctrl+F11 became SH3Fix's own (in v3 it moved to Print Screen, see above). Each press saves one PNG of
  the picture as you see it, at the real render size (your monitor's size with the settings below, the full width
  with Widescreen), in a "Screenshots" folder in the game folder, named SH3_<date>_<time>.png. The game's own BMP is
  no longer saved.
- sh3fix.ini: [Display] OutputWidth/OutputHeight=-1, so the game is drawn at the largest 16:9 size that fits your
  monitor (2560x1440 on a 1440p monitor) instead of being drawn at 1920x1080 and scaled up. Set both to 0 for v1's
  behaviour.
- The zip also has a fixed FileManager.dll for OAE 2.0 TEST_3 (see "FileManager.dll" below). It is separate from
  SH3Fix.

Unlike SH3Fix's normal d3d9.dll, this build is a SH3Fix.act. The game loads it by itself, so you don't need to replace
or rename SH3 Enhancer's d3d9.dll: SH3Fix switches Enhancer off from inside the game.

Install
-------
1. Close the game.
2. If you replaced SH3 Enhancer's d3d9.dll with SH3Fix's d3d9.dll before, put Enhancer's original d3d9.dll back
   (otherwise that older SH3Fix runs and this build stays switched off). An old sh3fix.act from an earlier SH3Fix
   is simply replaced by this one.
3. Copy SH3Fix.act and sh3fix.ini from the zip's "SH3Fix OAE TEST_3 tester" folder into the game folder, next to
   sh3.exe. With JSGME: put that whole folder into the MODS folder and enable it.
4. Start the game as usual.

Leave SH3 Enhancer's d3d9.dll and d3d9.ini where they are. (Deleting them is fine too, and closes a short gap of about
a third of a second at start-up where Enhancer's keyboard hook still exists. Keep a copy if you do.)

Uninstall
---------
Delete SH3Fix.act and sh3fix.ini from the game folder (or disable the mod in JSGME). Nothing else is changed.

The log
-------
SH3Fix writes sh3fix.log next to sh3.exe. It is rewritten every time the game starts, so copy it somewhere before you
start the game again if you want to send it. Please send it with every report: it says what SH3Fix did, how much
memory was left after each load, and where a crash happened.

If something goes wrong
-----------------------
Change one thing at a time in sh3fix.ini (open it with Notepad), start the game again, and tell us which change helped:
1. [System] D3D9Ex=0
2. [Loading] FastLateBinding=0, then FastTextureCompression=0, then LoadScreenMaxFps=0
3. Remove SH3Fix.act (the game is then back to normal).

FileManager.dll (separate from SH3Fix)
--------------------------------------
The zip's "OAE TEST_3 FileManager fix" folder holds a FileManager.dll that fixes a crash in OAE 2.0 TEST_3: the game
crashes reading an ini file that has a section without a name (seen with NPT_Ge). It is OAE TEST_3's own
FileManager.dll with the same 14-byte fix GWX's FileManager.dll has. It is not part of SH3Fix, and SH3Fix doesn't need
it: please say in reports whether you had it installed, so a crash gets reported against the right part.

Only for OAE 2.0 TEST_3. Install:
1. Close the game, and make a backup of <game folder>\FileManager.dll.
2. Check it is TEST_3's: its SHA-256 (in PowerShell: Get-FileHash FileManager.dll) must be
   0d7d58fa07e9cfc5eb159b0d50243f740ac657363024356991339037932186fa. If it isn't, don't replace it.
3. Copy FileManager.dll from the zip over it (or use JSGME with that folder). The new one's SHA-256 is
   0a4e5963168fa8d407d8cadf207dac1425b9e9233ebfa2977fcf0ba1c8c1c29d.
To undo it, put your backup back.

See CHECKLIST.txt for what to test.
