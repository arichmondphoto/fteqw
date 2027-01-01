# Performance

Turn on **Video Options > FPS Options > Show FPS**, then try these. The biggest savings come first.

| Try | How |
|---|---|
| Draw the 3D view smaller | **Rendering Options > Render Scale**, such as 0.75. The HUD stays sharp. |
| Sharpen it again | **Upscaling > FSR 1**. Costs a little, looks clearer than a plain stretch. |
| Turn off reflective water, slime and teleporters | `r_waterstyle 1`, `r_slimestyle 1` and `r_telestyle 1`. [More below](#the-qhd-preset-on-integrated-graphics). |
| Turn off lit fog | `r_fog_lit 0`, or `r_fog_lit_dlights 0` to drop only the moving lights |
| Turn off ambient occlusion | `r_ssao 0` |
| Turn off bloom | `r_bloom 0` |
| Turn off HDR, or use HDR10 (Performance) | **Video Options > HDR**. If you keep it on, [set a frame limit](Renderers#hdr). |
| Turn off HDR Glow | `vid_hdr_color_glow 0` |
| Lower anisotropy | **Texture Options > Anisotropy**, such as 4x |
| Leave **Disable VIS** off | It draws the whole map. Use the Vispatches pack for see-through water instead. |

## The QHD preset on integrated graphics

Integrated graphics are the kind built into the processor, as in most laptops. If the QHD preset runs slowly on one, try turning off the reflective water, thick slime and teleporters. Type these in the console:

```
r_waterstyle 1
r_slimestyle 1
r_telestyle 1
```

The preset's [reflective water](Lighting#reflective-water), teleporters and slime don't draw the whole scene again, but plain ones are still faster. Everything else in the preset stays as it is. To bring them back, set `r_waterstyle` and `r_telestyle` to 7, and `r_slimestyle` to 6.

If you chose the preset in an older version, your water and teleporters still use the slower style 3. Choose the preset again, or set both to 7 yourself.

Not every integrated GPU needs this: the full preset runs OK on an M5 MacBook Air.

## Other tips

- For no frame limit, turn VSync off and leave `cl_maxfps` at 0. If the picture tears, set VSync to [Fast](Renderers#tearing-and-vsync) instead. On a Mac, also keep [present skipping](Renderers#present-skipping) on.
- A laptop slows down as it heats up. A `cl_maxfps` limit such as 120 keeps it cooler. Set VSync to [Fast with Frame Matching](Renderers#fast-with-frame-matching) as well, so that movement stays even. Macs start out this way.
- The **fast** preset turns most of the extras off at once.

## Smoother edges

Choose **Rendering Options > Anti-Aliasing**, or set `r_fxaa`.

| Value | Method | What it's like |
|---|---|---|
| `0` | Off | The default |
| `1` | FXAA | Fastest, but it blurs textures a bit |
| `2` | SMAA | Cleaner edges and sharp textures, for more GPU time |

SMAA also gives FSR 1 a cleaner picture to scale up.

## Measuring

**Short hitches the first time you see something:** make sure **Precompile Shaders** (`r_precompile 1`) is on in the Video menu. It's on by default, and needs Vulkan or Metal. The first map you load after an update takes a little longer.

**To measure it:** `timedemo demo1` plays a demo as fast as it can and prints the average. To see where the graphics time goes, set `r_profile 1`.
