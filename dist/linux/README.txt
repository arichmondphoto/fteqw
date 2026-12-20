FTE-Forked for Linux (x86_64)
=============================

A fork of the FTE Quake engine. One program, fte-forked64, with both renderers: Vulkan and OpenGL.
On a Wayland desktop it runs natively on Wayland; on X11 it uses X11.

What's in this zip
------------------
  fte-forked64          the game
  id1/fte.cfg           default settings
  install-shortcut.sh   adds the game to your application menu
  fte-forked.png        the menu icon

Installing
----------
1. Unzip everything into a folder of its own, for example ~/Games/Quake.
   fte-forked64 must sit next to the id1 folder.
2. Copy pak0.pak and pak1.pak from your Quake install's id1 folder (Steam, GOG or CD) into
   the id1 folder here. The file names must be lower case: pak0.pak and pak1.pak.
   Copy the files rather than the whole id1 folder, so you keep the fte.cfg that comes with the game.
3. Add it to your application menu:
     sh install-shortcut.sh
   Or just start it from the folder:
     ./fte-forked64
   (If it won't start, your unzip tool may have dropped the executable bit: chmod +x fte-forked64)

Renderers
---------
It starts in Vulkan. To switch, use the video options menu, or start it with:
  ./fte-forked64 +vid_renderer vk     (Vulkan)
  ./fte-forked64 +vid_renderer gl     (OpenGL)

Settings and updating
---------------------
Your settings are saved in id1/fte.cfg (or in ~/.local/share/fte if the folder isn't writable).
Unzipping a newer release over this folder replaces fte.cfg with the default one, so leave that
file out when you update if you want to keep your settings.

High-definition packs
---------------------
The game's Updates menu offers the QHD texture, model, particle and entity packs, and downloads
them for you. They're also at https://github.com/arichmondphoto/qhd/releases

Source and changes: https://github.com/arichmondphoto/fteqw (see FORK-CHANGES.md)
