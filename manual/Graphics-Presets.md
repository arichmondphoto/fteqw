# Graphics presets

**Options > Graphics Presets** sets many graphics settings at once. Changing preset replaces your own changes to the settings it covers.

| Preset | What it's for |
|---|---|
| **qhd** | The full high-definition look. For use with the [QHD packs](QHD-and-Updates) only. |
| **simple** | No textures. The plainest and fastest. |
| **fast** | Steady frame rates for deathmatch, without full-screen effects. |
| **spasm** | Looks like common NetQuake engines. |
| **vanilla** | Looks like the original 1996 game. |
| **normal** | A tidied-up but faithful look. |
| **nice** | Better lighting and effects, still playable. |
| **realtime** | Everything on. Slow. |

## The QHD preset

It switches to Vulkan and turns on:
- high-definition textures, normal maps and skins
- Modern FPS particles
- [bloom, directional occlusion and per-pixel lighting](Lighting)
- [volumetric and lit fog](Fog)
- see-through water, a field of view of 110, no gun bobbing and a lowered gun

If a needed pack is missing, the game lists it and offers to take you to Updates. If Vulkan isn't available, the preset uses OpenGL, with standard fog.

The Mac version differs slightly: it draws the 3D view at 75% size and uses [present skipping](Renderers#present-skipping).

## Going back

**Options > Reset to defaults** returns everything, including your controls, to how the game first started.
