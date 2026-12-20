FTE-Forked for Windows (64-bit)
===============================

A fork of the FTE Quake engine. One program, fte-forked64.exe, with both renderers: Vulkan and OpenGL.

What's in this zip
------------------
  fte-forked64.exe   the game
  id1\fte.cfg   default settings

Installing
----------
1. Unzip everything into a folder of its own, for example C:\Games\Quake.
   fte-forked64.exe must sit next to the id1 folder.
2. Copy pak0.pak and pak1.pak from your Quake install's id1 folder (Steam, GOG or CD) into
   the id1 folder here. Copy the files rather than the whole id1 folder, so you keep the
   fte.cfg that comes with the game.
3. Run fte-forked64.exe. To make a shortcut, right-click fte-forked64.exe and choose
   "Send to > Desktop (create shortcut)".

Windows may warn that the program is from an unknown publisher, because it isn't signed.
Choose "More info", then "Run anyway".

Renderers
---------
It starts in Vulkan. To switch, use the video options menu, or add one of these to the shortcut's target:
  +vid_renderer vk     (Vulkan)
  +vid_renderer gl     (OpenGL)

Settings and updating
---------------------
Your settings are saved in id1\fte.cfg (or under your Saved Games folder if the game folder
isn't writable, for example inside Program Files). Unzipping a newer release over this folder replaces
fte.cfg with the default one, so leave that file out when you update if you want to keep your settings.

High-definition packs
---------------------
The game's Updates menu offers the QHD texture, model, particle and entity packs, and downloads
them for you. They're also at https://github.com/arichmondphoto/qhd/releases

Source and changes: https://github.com/arichmondphoto/fteqw (see FORK-CHANGES.md)
