FTE-Forked for Linux (x86_64)
=============================

A fork of the FTE Quake engine. One program, fte-forked64, with both renderers: Vulkan and OpenGL.
On a Wayland desktop it runs natively on Wayland; on X11 it uses X11.

What's in this zip
------------------
  fte-forked64          the game
  id1                   the folder for your Quake files
  install-shortcut.sh   adds the game to your application menu
  fte-forked.png        the menu icon

Installing
----------
1. Unzip everything into a folder of its own, for example ~/Games/Quake.
   fte-forked64 must sit next to the id1 folder.
2. Copy pak0.pak and pak1.pak from your Quake install's id1 folder (Steam, GOG or CD) into
   the id1 folder here. The file names must be lower case: pak0.pak and pak1.pak.
3. Add it to your application menu:
     sh install-shortcut.sh
   Or just start it from the folder:
     ./fte-forked64
   (If it won't start, your unzip tool may have dropped the executable bit: chmod +x fte-forked64)

Renderers
---------
It starts in Vulkan. To switch, use the video options menu, or start it with:
  ./fte-forked64 +set vid_renderer vk     (Vulkan)
  ./fte-forked64 +set vid_renderer gl     (OpenGL)

Screen resolution
-----------------
The game starts at 1920x1080. For 4K or anything else, change it in Options > Video Options.

Settings and updating
---------------------
Your settings are saved in id1/fte.cfg, and your saved games and screenshots in the fte folder
(or all in ~/.local/share/fte if the game's folder isn't writable).
To update, unzip a newer release over this folder. Your settings and saves are kept.

High-definition packs
---------------------
The game's Updates menu offers the QHD texture, model, particle and entity packs, and downloads
them for you. They're also at https://github.com/arichmondphoto/qhd/releases

Graphics presets
----------------
Options > Graphics Presets has ready-made looks. The QHD preset is for use with the QHD packages only,
so install those from the Updates menu first.

HDR screens
-----------
On a screen with HDR turned on, choose it in Options > Video Options > HDR. It needs Vulkan, and is off until you do.

Source and changes: https://github.com/arichmondphoto/fteqw (see FORK-CHANGES.md)
