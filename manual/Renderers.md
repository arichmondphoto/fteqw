# Renderers

The game can draw with **Vulkan** or **OpenGL**, and on Macs also with **Metal**. They're made to look the same, except that OpenGL has no lit or volumetric fog.

| | Metal | Vulkan | OpenGL |
|---|---|---|---|
| Runs on | macOS | macOS, Linux, Windows | macOS, Linux, Windows |
| Default on | macOS | Linux, Windows | |
| Bloom, ambient occlusion, normal maps | Yes | Yes | Yes |
| Standard fog | Yes | Yes | Yes |
| Lit and volumetric fog | Yes | Yes | No |
| Present skipping | Yes | Yes | No |
| Mods with their own Vulkan shaders | No | Yes | No |

**To switch:** choose one in **Options > Video Options > Renderer**, then **Apply Settings**. Or in the console:

```
vid_renderer gl
vid_restart
```

Use `vk` for Vulkan, or `metal` for Metal.

**If the game won't start in one of them,** choose the other when you launch it:

```
./fte-forked64 +set vid_renderer gl
```

On Windows, add `+set vid_renderer gl` to the end of the shortcut's target.

## Metal

On a Mac, Vulkan runs through a translator called MoltenVK. The Metal renderer does without it and talks to the Mac's graphics directly. It was 5 to 11% faster in a test on an M5, and is the default.

If you've played before, the game keeps the renderer in your saved settings. To change it, choose **Metal** in the menu as above. If something looks wrong in Metal, try Vulkan.

## Tearing and VSync

Tearing is when the top and bottom of the screen show two different frames, split by a visible line. The **VSync** choice in the Video menu (`vid_vsync`) controls it:

| Choice | `vid_vsync` | Tears | Frame rate |
|---|---|---|---|
| Off | 0 | Yes | Unlimited |
| Fast | 3 | No | Unlimited |
| Strict | 1 | No | Limited to your screen's refresh rate |
| Lax | -1 | Only when the game can't keep up | Limited to your screen's refresh rate |
| Alternate Frames | 2 | No | Half your screen's refresh rate |

With Fast, the game keeps running at full speed, and the screen shows the newest frame each time it refreshes. It has slightly more delay than Off, but less than Strict. It needs Vulkan or Metal. In OpenGL, Fast is the same as Strict.

If the console says Fast isn't supported after you change it, type `vid_restart`.

## Present skipping

`vk_presentskip` is for Macs. macOS normally makes the game wait for the screen, which limits the frame rate. With present skipping on, the game never waits, and the screen always shows the newest finished frame. That gives higher frame rates and less delay.

- It's on by default on Macs, and off elsewhere. Linux and Windows don't need it: turning VSync off is enough.
- It needs Vulkan or Metal, with VSync set to Off or Fast. Fast turns it on by itself when it needs it.
- To change it, type `vk_presentskip 0` or `1`, then `vid_restart`.
- It makes the computer work as hard as it can. For a cooler, quieter laptop, set a limit such as `cl_maxfps 120`.
