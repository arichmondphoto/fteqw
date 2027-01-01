# FTE-Forked

A modern way to play the original Quake on macOS, Linux and Windows. FTE-Forked is a fork of the [FTEQW](https://fteqw.org) engine with a reworked Vulkan renderer, a native Metal one for Macs, light-filled fog, new lighting and a proper Mac app.

![The original game compared with FTE-Forked and the QHD packs](documentation/images/qhd-fog-before-after.gif)

*The original game's look, and the same spot with the [QHD packs](https://github.com/arichmondphoto/qhd) and fog.*

**[Download](https://github.com/arichmondphoto/fteqw/releases/latest)** · **[Manual](https://github.com/arichmondphoto/fteqw/wiki)** · **[QHD packs](https://github.com/arichmondphoto/qhd)** · **[Full list of changes](FORK-CHANGES.md)**

## What's new in this fork

**Vulkan renderer**
- The default on Linux and Windows
- Lighting and color that match OpenGL, including light direction on walls, flickering lights and sRGB
- Present skipping, which gets past the frame rate limit macOS puts on games (321 fps against 202 in a test on a MacBook Air)
- Cheaper moving lights and fewer trips to the graphics driver
- Mods can draw to textures, as they can in OpenGL
- Fixes for crashes, renderer switching and incorrect rendering

**Metal renderer** (Mac)
- Built for this fork and the default on Macs, 5 to 11% faster than Vulkan in a test on an M5
- Draws everything the Vulkan renderer does, without MoltenVK in between

**Fog** (Vulkan and Metal)
- Lit fog: torches, lamps, lava, rockets and explosions light the fog, and walls block the light
- Volumetric fog: patchy, drifting and thicker near the floor

**Lighting** (every renderer)
- A new bloom system that replaces FTEQW's old one. Glows keep their own color and fade smoothly, for much less work.
- Ambient occlusion, including a directional mode (SSDO) that only blocks light from the covered side
- Smoother shading on Quake's original models
- SMAA anti-aliasing, which smooths edges and keeps textures sharp

**HDR10** (Vulkan and Metal)
- On an HDR screen, fire, lamps and glows can be brighter than white, with detail that's otherwise lost
- A faster 11-bit mode and a smoother 16-bit one. It's off until you [turn it on](https://github.com/arichmondphoto/fteqw/wiki/Renderers#hdr).
- [HDR Color](https://github.com/arichmondphoto/fteqw/wiki/Renderers#hdr-color): deeper colors and brighter lava, flames and lamps from any textures, original or QHD

**Water, slime and lava** (every renderer)
- Reflective water that you can see through, which no longer draws the whole scene again
- Thick, slow slime
- Lava with a drifting crust and glowing seams

![The new lava, water and slime with the QHD preset](documentation/images/new-lava-water-slime.gif)

**Performance**
- FSR 1 upscaling, for running at a lower resolution while staying sharp
- Faster OpenGL drawing
- [Fast VSync](https://github.com/arichmondphoto/fteqw/wiki/Renderers#tearing-and-vsync): no tearing, without limiting the frame rate, and an option to keep movement even at lower ones (Vulkan and Metal)
- A built-in profiler that shows where each frame's time goes

**Platforms**
- A self-contained Mac app for Apple Silicon
- Native Wayland on Linux, in both renderers

**Easier to set up**
- QHD high-definition packs for Quake and three of its mission packs, installed from the game's own Updates menu
- Mods with textures of their own keep all of their originals until they have an HD pack, instead of showing a mix
- A QHD graphics preset that sets everything up in one step
- A [manual](https://github.com/arichmondphoto/fteqw/wiki), with every setting and command explained

It still works with both QuakeWorld and NetQuake servers, and with FTEQW's mods.

## Install

You need `pak0.pak` and `pak1.pak` from your own copy of Quake (Steam, GOG or CD).

1. Download the zip for your system from [Releases](https://github.com/arichmondphoto/fteqw/releases/latest) and unzip it.
2. Copy the two pak files into the game's `id1` folder.
3. Start the game.

**On a Mac,** allow the app before you add the pak files, or macOS will say it's damaged. The [install guide](https://github.com/arichmondphoto/fteqw/wiki/Installing) has the steps for each system.

For the look in the picture, open **Options > Updates and Packages** and install the QHD packs, then choose **Options > Graphics Presets > QHD (for QHD Packs)**.

## Problems and suggestions

Please [open an issue here](https://github.com/arichmondphoto/fteqw/issues), not with the FTEQW team, who aren't responsible for this fork. It helps to include:
- your system and graphics card
- what the `version` command says
- the file you get by typing `condump log.txt` right after the problem
- a screenshot (F12), if it's something you can see

The [troubleshooting page](https://github.com/arichmondphoto/fteqw/wiki/Troubleshooting) covers the common ones.

## Building it yourself

See [Building](documentation/Building.md).

## Based on FTEQW

Most of this engine is the work of Spike, Eukara and FTEQW's other contributors, over more than 20 years. It supports far more than this page covers, including other games, modding tools and large servers. For the original project, see [fteqw.org](https://fteqw.org) and [its repository](https://github.com/fte-team/fteqw). Full [credits](documentation/Credits.md).

**This fork's changes are made with AI assistance.** FTEQW doesn't accept AI-assisted contributions, so these changes stay here. Please don't submit them to the FTEQW project.

## License

Copyright (c) 2004-2025 FTE's team and its contributors
Quake source (c) 1999 id Software

FTE-Forked is a modified version of FTEQW, released under the same license as the original Quake source: the GNU General Public License, version 2. See [LICENSE](LICENSE).

Quake is a trademark of id Software. This is a fan project, and isn't affiliated with or endorsed by id Software or Bethesda.
