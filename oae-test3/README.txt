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

See CHECKLIST.txt for what to test.
