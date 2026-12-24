# Renderers

The game can draw with **Vulkan** or **OpenGL**. They're made to look the same, except that lit and volumetric fog need Vulkan.

| | Vulkan (default) | OpenGL |
|---|---|---|
| macOS, Linux, Windows | Yes | Yes |
| Bloom, ambient occlusion, normal maps | Yes | Yes |
| Standard fog | Yes | Yes |
| Lit and volumetric fog | Yes | No |
| Present skipping | Yes | No |

**To switch:** choose one in **Options > Video Options > Renderer**, then **Apply Settings**. Or in the console:

```
vid_renderer gl
vid_restart
```

Use `vk` for Vulkan.

**If the game won't start in one of them,** choose the other when you launch it:

```
./fte-forked64 +set vid_renderer gl
```

On Windows, add `+set vid_renderer gl` to the end of the shortcut's target.

## Present skipping

`vk_presentskip` is for Macs. macOS normally makes the game wait for the screen, which limits the frame rate. With present skipping on, the game never waits, and the screen always shows the newest finished frame. That gives higher frame rates and less delay.

- It's on by default on Macs, and off elsewhere. Linux and Windows don't need it: turning VSync off is enough.
- It needs Vulkan, with VSync off (`vid_vsync 0`).
- To change it, type `vk_presentskip 0` or `1`, then `vid_restart`.
- It makes the computer work as hard as it can. For a cooler, quieter laptop, set a limit such as `cl_maxfps 120`.
