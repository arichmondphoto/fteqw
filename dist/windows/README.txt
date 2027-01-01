FTE-Forked for Windows (64-bit)
===============================

A fork of the FTE Quake engine. One program, fte-forked64.exe, with both renderers: Vulkan and OpenGL.

What's in this zip
------------------
  fte-forked64.exe   the game
  id1                the folder for your Quake files

Installing
----------
1. Unzip everything into a folder of its own, for example C:\Games\Quake.
   fte-forked64.exe must sit next to the id1 folder.
2. Copy pak0.pak and pak1.pak from your Quake install's id1 folder (Steam, GOG or CD) into
   the id1 folder here.
3. Run fte-forked64.exe. To make a shortcut, right-click fte-forked64.exe and choose
   "Send to > Desktop (create shortcut)".

Windows may warn that the program is from an unknown publisher, because it isn't signed.
Choose "More info", then "Run anyway".

Renderers
---------
It starts in Vulkan. To switch, use the video options menu, or add one of these to the shortcut's target:
  +set vid_renderer vk     (Vulkan)
  +set vid_renderer gl     (OpenGL)

Screen resolution
-----------------
The game starts at 1920x1080. For 4K or anything else, change it in Options > Video Options.

Settings and updating
---------------------
Your settings are saved in id1\fte.cfg, and your saved games and screenshots in the fte folder
(or all under your Saved Games folder if the game folder
isn't writable, for example inside Program Files). To update, unzip a newer release over this folder.
Your settings and saves are kept.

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
