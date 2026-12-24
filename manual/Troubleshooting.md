# Troubleshooting

| Problem | Try |
|---|---|
| macOS says the app is damaged or can't be opened | Allow it first. See [Installing](Installing). |
| The game can't find its data | Check `pak0.pak` and `pak1.pak` are in `id1`, in lower case. |
| It won't start, or the screen stays black | Start it with `+set vid_renderer gl`. See [Renderers](Renderers). |
| No fog | Install QHD Entities. Lit and volumetric fog need Vulkan. |
| Fog options are greyed out | Switch to Vulkan. |
| Can't see through water | Install Vispatches and set `r_wateralpha 0.65`. |
| A setting won't stick | Use `seta`, such as `seta cl_gunz -3`. |
| Everything's too dark or bright | Adjust **Gamma** in Video Options. |
| Slow | See [Performance](Performance). |
| Settings are in a mess | **Options > Reset to defaults** |

**To start fresh,** quit and rename `id1/fte.cfg` (and `fte/fte.cfg`, if you have one). The game makes a new one.

**To report a problem,** type `condump log.txt` straight after it happens. Send that file from the `fte` folder, a screenshot (F12), and what the `version` command says.
