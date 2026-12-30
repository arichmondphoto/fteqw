# Fog

Fog comes from the map. The original maps have none, so install **QHD Entities** to add it. There are three kinds, and you can combine the last two.

| Fog | Needs | How to turn it on |
|---|---|---|
| **Standard** | Any renderer | On whenever the map has fog |
| **Volumetric**: patchy, drifting, thicker near the floor | Vulkan, Metal | `r_fog_volumetric 1` |
| **Lit**: torches, lamps, lava, rockets and explosions light the fog, blocked by walls | Vulkan, Metal | `r_fog_lit 1` |

They're in **Video Options > Lighting Options** as **Fog Mode** and **Lit Fog**, and are greyed out in OpenGL. The QHD preset turns both on. The other presets leave them off.

## Adjusting volumetric fog

| Setting | Default | What it does |
|---|---|---|
| `r_fog_volumetric_midpoint` | 32 | How high above the floor the fog reaches before it thins. Lower sinks it. |
| `r_fog_volumetric_height` | 40 | How gradually it thins. Smaller gives a sharper top edge. |
| `r_fog_volumetric_floor` | 2 | How much thicker it can get at the floor |
| `r_fog_volumetric_noise` | 1 | How patchy it is, 0 to 1 |
| `r_fog_volumetric_size` | 256 | The size of the patches |
| `r_fog_volumetric_wind` | 12 | How fast they drift |

A player is 56 units tall.

## Adjusting lit fog

| Setting | Default | What it does |
|---|---|---|
| `r_fog_lit_strength` | 2 | How bright the map's lights are in the fog |
| `r_fog_lit_flame` | 1 (QHD: 3) | How bright torches and flames are, compared to other lights |
| `r_fog_lit_fill` | 0.5 (QHD: 1) | How bright lights with nothing visible at them are, compared to other lights |
| `r_fog_lit_dlight_strength` | 8 | How bright rockets, explosions and muzzle flashes are |
| `r_fog_lit_scatter` | 0.8 (QHD: 0.5) | Higher glows more when you look towards a light |
| `r_fog_lava_strength` | 1 (QHD: 4) | How much lava lights the fog above it |
| `r_fog_lit_dlights` | 4 | How many moving lights count. Fewer is faster. |

## Changing a map's fog

Type `fog` to see the current map's fog. To try something else, give a thickness and a colour (red, green and blue, from 0 to 1):

```
fog 0.03 0.3 0.3 0.4
```

It lasts until the map changes. To keep it, set the `fog` key in the map's entity file (`maps/<map>.ent`). A light there can also have a `_fogscale` key to make it brighter or dimmer in lit fog.
