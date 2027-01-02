# Graphics presets

**Options > Graphics Presets** sets many graphics settings at once. Changing preset replaces your own changes to the settings it covers.

| Preset | What it's for |
|---|---|
| **QHD (for QHD Packs)** | The full high-definition look. For use with the [QHD packs](QHD-and-Updates) only. |
| **simple** | No textures. The plainest and fastest. |
| **fast** | Steady frame rates for deathmatch, without full-screen effects. |
| **spasm** | Looks like common NetQuake engines. |
| **vanilla** | Looks like the original 1996 game. |
| **normal** | A tidied-up but faithful look. |

Two older presets, `nice` and `realtime`, aren't in the menu any more, but still work from the console, as in `fps_preset nice`. To choose any preset from the console, use its name, except for **simple**, which is `fps_preset 286`. For QHD, it's `fps_preset qhd`.

## The QHD preset

It switches to Vulkan, or Metal on a Mac, and turns on:
- high-definition textures, normal maps and skins
- Modern FPS particles
- [bloom, directional occlusion and per-pixel lighting](Lighting)
- [volumetric and lit fog](Fog)
- [reflective water, thick slime and flowing lava](Lighting#reflective-water)
- a field of view of 110, no gun bobbing and a lowered gun
- Always Run, and set levels for mouse speed, sound, gamma and contrast

It's a complete setup, so it looks and plays the same whatever settings you had before. It leaves your name, colors, keys and sound device alone. If you change something afterwards, such as mouse speed, your change is kept until you choose the preset again.

Many mods keep their own settings, so if the look is missing in a mod, choose the preset again while you're playing it. See [Mods](Config-Files#mods).

If a needed pack is missing, the game lists it and offers to take you to Updates. If neither is available, the preset uses OpenGL, with standard fog.

The Mac version differs slightly: it runs at your desktop's size, draws the 3D view at 75%, uses [present skipping](Renderers#present-skipping), and aims for an even 120 fps without tearing ([Fast with Frame Matching](Renderers#fast-with-frame-matching)). On Linux and Windows, the preset leaves your resolution alone.

## Going back

**Options > Reset to defaults** returns everything, including your controls, to how the game first started.
