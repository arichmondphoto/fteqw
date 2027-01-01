# Lighting

These work in every renderer. The QHD preset sets them all.

## Bloom

Makes bright things such as flames, lamps and lava glow. **Video Options > Rendering Options.**

| Setting | What it does | QHD |
|---|---|---|
| `r_bloom` | How strong the glow is. 0 is off. | 1 |
| `r_bloom_size` | How far it spreads. | 15 |

On an HDR screen, [HDR Glow](Renderers#hdr-color) is a separate control. Turning bloom off leaves it on.

## Ambient occlusion

Darkens corners, creases and the ground around objects. **Video Options > Lighting Options > Ambient Occlusion.**

| `r_ssao` | Menu name | Look |
|---|---|---|
| 0 | Off | |
| 1 | Full strength | The same darkening everywhere |
| 2 | Shaded areas only | Fades out on brightly lit surfaces |
| 3 | Directional (SSDO) | Only blocks light from the covered side. The most natural. |

- For modes 1 and 2, adjust `r_ssao_strength` and `r_ssao_radius`.
- For mode 3, adjust `r_ssdo_strength` and `r_ssdo_radius`. `r_ssdo_plain_strength` and `r_ssdo_plain_radius` control the soft contact shadows added on top.
- `r_ssao_scale` is its resolution. 0.5 is a good balance.

## Normal maps and light direction

`r_deluxemapping` lets walls show bumps and shine from the direction the light comes from. It needs normal maps, such as QHD's.

| Value | What it does |
|---|---|
| 0 | Off |
| 1 | Use light direction files (`.lux`) that come with a map |
| 2 | Make them when a map has none. QHD uses this. |

`gl_specular` is how shiny surfaces are. 0 is off.

## Colored light

`r_loadlit` uses colored lighting files (`.lit`) when a map has them.

## Reflective water

`r_waterstyle 3` gives water gentle ripples and reflections, and you can still see through it. Each reflection draws much of the scene again, so only the three most noticeable heights of water that you can see get one. The rest keep their ripples, and show a little more of the original texture. `r_waterstyle 1` is plain water, which is [faster](Performance#the-qhd-preset-on-integrated-graphics).

`r_waterstyle 7` looks much the same and is what the QHD preset uses. It does far less work on big maps, as it doesn't draw the whole scene again. It reflects what's already on your screen, and fills in the rest from a picture it takes of each area. Only players (you included), monsters, items and doors are drawn again, so they reflect even when they're not on your screen. Smoke, sparks and explosions only reflect while they're on your screen. With `vid_multisample` antialiasing it uses only the pictures. `r_telestyle 7` does the same for teleporters.

Other liquids have their own settings, `r_slimestyle`, `r_lavastyle` and `r_telestyle` (teleporters). In the QHD preset, slime and lava use the styles below, and teleporters match the water (`r_telestyle 1` makes them look as they always did).

`r_slimestyle 6` makes slime thick and wet, with low, slow swells. You can only see a little way into it. If `r_slimestyle` is empty, slime looks like the water.

`r_lavastyle 6` makes lava's crust drift slowly, while its glowing seams heat up and cool down.

To see through water, the original maps need the Vispatches pack. Some mods' maps choose how see-through their liquids are, and keep the style you picked. Where a map wants a liquid fully solid, it's drawn the plain way.

## Flashes and moving lights

`r_shadow_realtime_dlight 1` lights walls properly from rockets and muzzle flashes, and `r_shadow_realtime_dlight_shadows 1` gives those lights shadows.

## Power-up tints

The screen takes on a light tint while you have Quad Damage, the Pentagram, the Biosuit or the Ring of Shadows. Each has its own strength: `v_quadcshift`, `v_pentcshift`, `v_suitcshift` and `v_ringcshift`. They're 0.25 by default. 1 is Quake's original strength, and 0 turns the tint off.

## Brightness

Use **Gamma**, **Contrast** and **Brightness** in **Video Options**. In the console they're `gamma`, `contrast` and `brightness`.

## Auto exposure

`r_hdr_irisadaptation 1` makes the whole picture brighter in dark places and darker in bright ones, like your eyes adjusting. It came with FTEQW, is off by default, and can only be turned on from the console.

- It works on any screen, and isn't the same as [HDR](Renderers#hdr), which lets bright things be brighter than white. Leave it off when you use HDR, as it changes how bright everything is.
- It goes by the light where you are, not by what you're looking at. Monsters, items and your weapon don't change along with the walls.
