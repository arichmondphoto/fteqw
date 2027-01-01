# Renderers

The game can draw with **Vulkan** or **OpenGL**, and on Macs also with **Metal**. They're made to look the same, except that OpenGL has no lit or volumetric fog, and no HDR.

| | Metal | Vulkan | OpenGL |
|---|---|---|---|
| Runs on | macOS | macOS, Linux, Windows | macOS, Linux, Windows |
| Default on | macOS | Linux, Windows | |
| Bloom, ambient occlusion, normal maps | Yes | Yes | Yes |
| Standard fog | Yes | Yes | Yes |
| Lit and volumetric fog | Yes | Yes | No |
| Present skipping | Yes | Yes | No |
| HDR10 | Yes | Yes | No |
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

## HDR

On a screen that can show HDR, lights, fire and glows can be brighter than ordinary white. It needs Metal or Vulkan, and is off until you turn it on.

**To turn it on:** choose one in **Options > Video Options > HDR**, then **Apply Settings**.

| Choice | `vid_hdr` | |
|---|---|---|
| Off | 0 | The normal picture |
| HDR10 (Performance) | 1 | Draws with 11-bit color. Best for laptops and built-in graphics. |
| HDR10 (Quality) | 2 | Draws with 16-bit color. Smoothest, but slower. |

**Set a frame limit with HDR,** such as `cl_maxfps 120`. In a test on a Radeon 780M, one of the heaviest maps averaged 120 fps with Performance and 116 with Quality at that limit. With no limit, Quality ran at about half the speed of HDR off.

**HDR Brightness** (`vid_hdr_brightness`) changes how bright the whole picture is. At 1, white in the game matches white on your desktop. Raise it if the game looks dim.

**If HDR isn't in the menu,** or it says the screen isn't in HDR:

- **Mac:** the screen has to support HDR. Recent MacBooks and many HDR monitors do.
- **Linux:** turn HDR on in your desktop's display settings. It needs Wayland and a desktop that supports HDR, such as KDE Plasma 6, and a recent graphics driver.
- **Windows:** turn on **Settings > System > Display > Use HDR**. HDR hasn't been tried on a Windows HDR screen yet, so please [report](https://github.com/arichmondphoto/fteqw/issues) how it goes.
- If you're sure the screen is in HDR, type `vid_hdr_force 1`, then `vid_restart`.

**If shadows look paler or darker than with HDR off,** try `vid_hdr_curve`: 1 makes them lighter, 2 makes them deeper, and 0 goes back to matching your desktop.

**If bright areas look flat or washed out,** your screen may be reporting the wrong maximum brightness. Set it yourself with `vid_hdr_peak`, such as `vid_hdr_peak 700` for a screen that reaches 700 nits. 0 goes back to what the screen says.

Screenshots and videos recorded by the game are in normal color, so they look right everywhere.

### HDR Color

Makes ordinary textures use more of what an HDR screen can show. It works with the original textures, the QHD packs and mods, and is off until you turn it on. Find it under **Options > Video Options > HDR**, once HDR is on.

| Setting | Menu name | What it does | Default |
|---|---|---|---|
| `vid_hdr_color` | HDR Color | 0 is off, 1 is only on maps with HD textures, 2 is all textures | 0 |
| `vid_hdr_color_strength` | HDR Color Strength | Deepens strong colors, such as lava, blood and gold | 1 |
| `vid_hdr_color_glow` | HDR Glow Strength | Makes lava, flames and lamps brighter, with a halo | 0.75 |

Both strengths go from 0 to 2. HDR Glow and [Bloom](Lighting#bloom) are separate, so you can use either one alone. With both on, their halos add up.

Glow uses some graphics time, and makes HDR10 (Performance) draw with 16-bit color. If the game is slow, set HDR Glow Strength to 0.

## Tearing and VSync

Tearing is when the top and bottom of the screen show two different frames, split by a visible line. The **VSync** choice in the Video menu (`vid_vsync`) controls it:

| Choice | `vid_vsync` | Tears | Frame rate |
|---|---|---|---|
| Off | 0 | Yes | Unlimited |
| Fast | 3 | No | Unlimited |
| Fast with Frame Matching | 4 | No | A whole number of frames for each refresh, up to `cl_maxfps` |
| Strict | 1 | No | Limited to your screen's refresh rate |
| Lax | -1 | Only when the game can't keep up | Limited to your screen's refresh rate |
| Alternate Frames | 2 | No | Half your screen's refresh rate |

On Macs, Fast with Frame Matching is the default, with `cl_maxfps` at 120, in the QHD preset too. On Linux and Windows the default is Off, with no limit.

### How Fast works

A 60 Hz screen shows a new picture 60 times a second.

- **Off** sends each frame to the screen straight away, even while the screen is partway through showing the last one. That's what causes the tear.
- **Strict** makes the game wait for the screen, so nothing tears, but the game can't run faster than the screen and your controls feel less direct.
- **Fast** lets the game run at full speed without waiting. Each time the screen is ready for a new picture, it gets one of the newest finished frames, whole. The game chooses the one that keeps movement even, and the rest are never shown.

You still see 60 pictures a second on a 60 Hz screen, but each one is more recent than it would be with Strict.

### Should you use Fast?

**Yes, if** you see tearing, and your computer runs the game well above your screen's refresh rate. Four times the rate or more is best, with `cl_maxfps` left at 0. A 60 Hz screen, such as an Apple Studio Display, with a fast computer is the ideal case.

**Probably not, if:**
- **You don't notice tearing.** Off has the least delay, which matters most in competitive play.
- **Your frame rate is only two or three times your screen's refresh rate, or you've set a low limit with `cl_maxfps`.** There are too few frames to choose from, so movement can look uneven. Use Fast with Frame Matching.
- **Your frame rate is close to your screen's refresh rate, or below it.** Some refreshes then have no new frame to show. Try Lax, or Off.
- **You want a cool, quiet laptop or longer battery life.** The computer works as hard as it does with Off. Use Fast with Frame Matching and a limit, or Strict.
- **Your screen has a variable refresh rate** (FreeSync or G-Sync) and it's working. That already prevents tearing below the screen's top rate, so a `cl_maxfps` limit just under that rate is usually smoother.
- **You use OpenGL.** Fast needs Vulkan or Metal. In OpenGL it's the same as Strict.

### Fast with Frame Matching

This is Fast, but the game draws the same number of frames for every screen refresh, timed by the screen instead of its own clock. Movement stays even at much lower frame rates, so the computer can run cooler. It shows most on screens with little blur, such as OLED TVs.

Set `cl_maxfps` to the most frames you want. On a 60 Hz screen:

| `cl_maxfps` | You get |
|---|---|
| 60 | 60 fps |
| 120 | 120 fps |
| 180 | 180 fps |
| 0 | The most your computer can keep even. If it can manage five frames per refresh or more, it runs without a limit. |

- A limit in between is rounded down. For example, 144 gives 120 on a 60 Hz screen.
- If a map is too heavy for that rate, it drops to the next even one, and tries again later.
- It keeps a finished frame in hand, so your controls feel slightly less direct than with Fast (about a hundredth of a second at 120 fps).
- It needs Vulkan or Metal, and a graphics driver that can do it. The console says so if yours can't.

If the console says Fast isn't supported after you change it, type `vid_restart`.

## Present skipping

`vk_presentskip` is for Macs. macOS normally makes the game wait for the screen, which limits the frame rate. With present skipping on, the game never waits, and the screen always shows the newest finished frame. That gives higher frame rates and less delay.

- It's on by default on Macs, and off elsewhere. Linux and Windows don't need it: turning VSync off is enough.
- It needs Vulkan or Metal, with VSync set to Off or either of the Fast choices. Those turn it on by themselves when they need it.
- To change it, type `vk_presentskip 0` or `1`, then `vid_restart`.
- With VSync off and no `cl_maxfps` limit, it makes the computer work as hard as it can. For a cooler, quieter laptop, use [Fast with Frame Matching](#fast-with-frame-matching) and a `cl_maxfps` limit, or Strict.
