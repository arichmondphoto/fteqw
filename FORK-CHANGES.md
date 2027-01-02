# Changes in this fork

This fork ([arichmondphoto/fteqw](https://github.com/arichmondphoto/fteqw)) adds performance work, native Wayland support and a better macOS build on top of upstream [FTEQW](https://github.com/fte-team/fteqw). This file lists what's on `master`, grouped by area. Changes that are only on `experimental` aren't listed until they get there. Each section names the commits so you can read the details with `git show <commit>`.

These changes are made with AI assistance. Upstream forbids AI-assisted contributions (see the README), so they stay in this fork and won't be submitted upstream.

## Summary

The short version; each item is described in its section below.

**Lighting**
1. **SSAO** (`r_ssao 1`/`2`): soft occlusion in corners, creases and under objects, in OpenGL, Vulkan and Metal.
2. **Directional occlusion, SSDO** (`r_ssao 3`), with separate plain and directional controls and menu sliders.
3. **Gloss maps load at any `gl_specular` above 0**, including the default `0.3`.
4. **New bloom**, the same in OpenGL, Vulkan and Metal, and much cheaper in OpenGL.
5. **Walls are lit the same in OpenGL, Vulkan and Metal**, using the maps' light directions.
6. **Smooth shading on original models** (`mod_smoothnormals`).
7. **SMAA anti-aliasing** (`r_fxaa 2`): smooth edges without blurred textures.

**Water, slime and lava**

8. **Reflective water that you can see through** (`r_waterstyle 7`, or the slower `3`), thick slime (`r_slimestyle 6`) and flowing lava (`r_lavastyle 6`).

**Fog**

9. **Lit fog** (`r_fog_lit 1`, Vulkan and Metal, off by default): torches, lamps, lava, rockets and explosions light the fog, blocked by walls.
10. **Volumetric fog** (`r_fog_volumetric 1`, Vulkan and Metal, off by default): patchy, drifting fog that lies near the floor.
11. **Transparent water and teleporters are fogged properly** in OpenGL, Vulkan and Metal.

**Particles and effects**

12. **`nearfade`**: smoke and fire fade near the camera instead of slicing across the view.
13. **The first particle set listed keeps its model trails and effects.**
14. **"Modern FPS" in Video Options > Particle Options.**
15. **`cl_muzzleoffset`**: your own projectiles are drawn leaving the gun barrel (visual only, works online).
16. **QuakeWorld shotgun blasts look like id1's**: a spread of pellet hits and blood instead of one lump (visual only).
17. **Effect models and sprites move at the right speed** at any frame rate.

**Gameplay compatibility**

18. **Triggers run in map order, like the original engine** (fixes DM8's tubes), and Quake's `.ent` files aren't used on a mod's own maps.

**Stability**

19. **Crash fixes**: quitting right after starting, large maps with colored lighting, many lights changing at once, and changing map, switching mods or restarting video.

**Vulkan rendering**

20. **Lighting and color match OpenGL**: sRGB swapchain, light styles.
21. **Script render targets**: CSQC/menuQC render-to-texture, multiple color targets and depth.
22. **Fewer GPU allocations**: memory pools on by default, recycled upload fences.
23. **Cheaper dynamic lights**: only the changed part of a lightmap is uploaded, and flickering lights no longer cause hitches on big maps.
24. **Correctness fixes**: layouts, depth samplers, depth uploads, format cache.
25. **Crash fixes**: switching from OpenGL to Vulkan, and `$currentrender` on MoltenVK.
26. **Present skipping** (`vk_presentskip`): runs uncapped past the Mac compositor's limit. **Fast vsync** (`vid_vsync 3`) stops tearing without limiting the frame rate, and **frame matching** (`vid_vsync 4`) keeps it smooth at lower ones. **Precompiled shaders** (`r_precompile`) avoid hitches the first time something comes into view.

**OpenGL rendering**

27. **Streamed dynamic geometry**: persistently mapped buffers (`gl_streambuffer`).
28. **Lightmap updates upload only the changed rectangle.**
29. **Moving brush models are no longer see-through** until you get close.

**Display and resolution**

30. **Fullscreen at a lower resolution on Wayland and macOS**, stretched by the system.
31. **HiDPI on Wayland**: renders at full resolution on a scaled desktop.
32. **The console reports the real rendering size.**
33. **FSR 1 upscaling** (`r_upscale 1`, off by default) for render scales below 1.
34. **HDR10** (**Options > Video Options > HDR**, off by default) in Metal and Vulkan, drawn with 11-bit (Performance) or 16-bit (Quality) color. **HDR Color** (off by default) deepens strong colors and makes glowing things brighter, with any textures.

**Linux (Wayland and EGL)**

35. **Native Wayland for both renderers**, with no freezes and no 60 fps cap.
36. **No fake title bar in fullscreen OpenGL**, and the mouse pointer shows in menus.
37. **EGL fixes**: renderer switching, sRGB-less drivers, and a 24-bit depth buffer (no vanishing doors and lifts).

**macOS**

38. **The `FTE-Forked.app` bundle**, with settings and saves inside the app.
39. **Releases**: one manual workflow builds macOS, Linux 64 and Windows 64 and saves them as a draft release, "FTE-Forked MMDDYYYY", to publish by hand.
40. **You add only the pak files** to the app's `id1` folder. The default settings are built into the game.
41. **A native Metal renderer** (`vid_renderer metal`), the default on Macs. Vulkan (via MoltenVK) and OpenGL are switchable in game; the only Mac build.
42. **HTTPS works** through Apple's TLS.
43. **Menu text boxes accept typing**, and the cursor lines up on Retina displays.

**Updates menu**

44. **Quake's Updates menu offers the QHD packs** from this fork's `arichmondphoto/qhd` releases, instead of upstream's list. Mods without an HD pack show all of their original textures, not a mix.

**Builds**

45. **The Zen 4 build** (`linux64-znver4`), plus tuned local builds.
46. **CI clean-up**: macOS runners, and only the builds this fork uses (the OpenGL-only Mac, win32, web, CMake Release and Flatpak builds are gone).
47. **Frame profiler** (`r_profile`) and **development tools** (a separate dev app; never in releases).

**Settings and manual**

48. **QHD graphics preset**, for use with the QHD packs only.
49. **Default settings are built in**, for each platform, instead of shipped as an `fte.cfg`.
50. **A [manual](https://github.com/arichmondphoto/fteqw/wiki)**, with an index of every setting, and a description for every setting and command.
51. **Lighter screen tints for power-ups**, a quarter of Quake's strength, and your own choice is saved.
52. **A shorter preset menu**, without Nice and Realtime, and no Auto Exposure in Rendering Options. They still work from the console.

## Builds and downloads

The GitHub Actions builds (`make-*` jobs) produce:

| Download | For | Notes |
|---|---|---|
| `linux64` | any 64-bit x86 Linux PC | this fork's build for any PC, without the Zen 4 tuning |
| `win64` | any 64-bit Windows PC | OpenGL and Vulkan in one program |
| `linux64-znver4` | Ryzen 7000/8000 and newer (Zen 4/Zen 5), e.g. the 7840HS with Radeon 780M | OpenGL and Vulkan in one binary, built with `-march=znver4` and LTO. **Needs AVX-512**: on older Ryzen and most Intel CPUs it crashes with "Illegal instruction", so use `linux64` there. Includes `fteqw64-znver4-debug` (symbols) for crash backtraces. |
| `macOS-arm64` | Apple Silicon Macs, macOS 12+ | `FTE-Forked.app` with Metal (the default), Vulkan (via a bundled MoltenVK) and OpenGL, switchable in game. This is the only normal macOS build; the OpenGL-only one was dropped. |
| `linux64-znver4-dev`, `macos-arm64-moltenvk-dev` | testing | The development builds, from `experimental` only. See "Development app" below. |

**Releases** *(2526668, 219a77a, e386dad, a89e6a5)*:
- `.github/workflows/release.yml` runs only when started by hand (Actions > release > Run workflow). It takes a version, `MMDDYYYY`, defaulting to today in US Central time, and saves a draft GitHub Release titled "FTE-Forked MMDDYYYY", which nobody else sees until it's published from the Releases page. The draft's notes list the commits since the previous release, to be replaced with written ones. Running it again for the same version updates the draft's zips and keeps its notes. It stops if that version is already published.
- Three zips, each with a `README.txt` explaining how to install:
  - **macOS:** `FTE-Forked.app` (Apple Silicon, with Metal, Vulkan through MoltenVK, and OpenGL).
  - **Linux 64:** `fte-forked64` (OpenGL and Vulkan), an `id1` folder for the pak files, and `install-shortcut.sh`, which adds an FTE-Forked entry and icon to the desktop's application menu for wherever the folder was unzipped.
  - **Windows 64:** `fte-forked64.exe` and an `id1` folder for the pak files.
- Release builds show **FTE-Forked MMDDYYYY** as their version, in the console and its corner, instead of the git-based text of everyday builds (`FTE_RELEASE_VERSION`, passed through `CFLAGS`).
- The game is named FTE-Forked: `FTE-Forked.app`, with its own bundle id `io.github.arichmondphoto.fte-forked` (macOS-only; it doesn't affect networking), `fte-forked64` and `fte-forked64.exe`. The engine's name as servers see it is unchanged.
- One icon for all three, made from `dist/org.fteqw.fteqw.svg`: a 256 px PNG for the Linux menu, `FTE-Forked.icns` for the Mac app, and `fte_forked.ico` built into the Windows program.

**Tuned local builds:** `make gl-rel FTE_CPU=znver4 LTO=1` (or `x86-64-v3`, `native`) replaces the default `-Os` with `-O2 -march=<cpu>`. Without `FTE_CPU` the build is unchanged. *(40adf4b, 323ef35, 55f2812)*

**Default settings:** no `fte.cfg` is shipped, so unzipping a newer build never replaces your own settings. See [Settings, presets and manual](#settings-presets-and-manual). *(2d2271b)*

**Mac builds:** GitHub is often short of Macs, so each push builds only the Mac app it needs (the dev app on `experimental`, the normal one on `master`), and both are built on Codemagic as well. Codemagic can also make a release's Mac zip, by starting its "FTE-Forked (macOS)" build by hand with the version. *(3d52a61)*

**Development app:** pushes to `experimental` build `FTE-Forked Dev.app`, on GitHub and on Codemagic. It has its own name, bundle id and icon, so it never mixes with the normal app. It's compiled with `FTE_DEVCONSOLE`, a developer console that only listens on the same computer, and comes with `tools/fte-mcp`, an MCP server for driving the game while testing. Linux has one too, `linux64-znver4-dev` (Zen 4 only), with a `dev-setup.sh` that links your game files into it. None of this is in normal or release builds. *(f9f7067, 2fce509, 3dc9434, b8ce022)*

**CI fixes:** the macOS job runs on `macos-latest` runners, and the OpenGL-only macOS build is gone, since the one app switches between all three renderers. *(b9e103a, 2211f85)*

**CI clean-up:** CI builds only what this fork uses: `linux64`, `linux64-znver4`, `win64` and the Mac app, plus upstream's CMake Debug build, which treats warnings as errors and so catches sloppy code early. Dropped: `win32` and `web` (not in releases), CMake Release (the same Linux build as `linux64`, by another build system), and both Flatpak jobs, which built upstream's `fte-team/fteqw` rather than this fork. Upstream's Flatpak recipe is still in `dist/linux/`. zlib comes from its GitHub releases, as zlib.net sometimes answers build machines with a web page, and there are fewer build warnings. *(7c1854c, 9307e8d, 2ca2315)*

**Linux builds run on more systems.** They're built on Ubuntu 24.04 and need glibc 2.38, so they run on Ubuntu 24.04, Debian 13 and newer. Ubuntu 22.04 and Debian 12 are too old. The December 19 and 28 releases needed glibc 2.43, because GitHub's `ubuntu-latest` had moved to 26.04. *(d8d6a0f)*

**`version` names this fork.** It shows FTE-Forked, this repository and the release or commit, credits FTEQW, and lists Metal on Macs. The name that mods and servers see is unchanged. *(c6bff2e)*

## macOS

- **App bundle.** `dist/macos/make_app.sh` builds a signed, self-contained `FTE-Forked.app`. It needs macOS 12 or later, and bundles the official SDL2, not Homebrew's SDL3 shim. *(816ee1c, 3682d15)*
  - **Installing:** follow these steps in this order.
    1. Move `FTE-Forked.app` to `/Applications`.
    2. Allow the app before changing anything inside it. It isn't notarised, so macOS quarantines it when it's downloaded. Clear that in Terminal with `xattr -dr com.apple.quarantine /Applications/FTE-Forked.app`, or open the app once and approve it in **System Settings > Privacy & Security > Open Anyway**.
    3. Copy `pak0.pak` and `pak1.pak` from your Quake install's `id1` folder into `FTE-Forked.app/Contents/Resources/id1` (right-click the app, then choose **Show Package Contents**). Copy the files, not the whole `id1` folder: replacing the app's `id1` folder deletes the files that come with it.

    Do step 2 before step 3. macOS checks a quarantined app's contents on its first launch, and an app with added files fails that check and is reported as damaged. Once it's allowed, files inside it can be added or changed freely.
  - **What comes in the app's `id1` folder:** *(9581ea0, 6770c85, f85f2e8)*
    - `copy_pak0_and_pak1_here.txt`, saying what to add. The default settings are built into the game.
  - **Where settings and saves go:** settings in the app's `id1` folder, saved games and screenshots in the `fte` folder next to it, or `~/Library/Application Support/fte` if the app's folder isn't writable. If that folder already exists, it's used even when the app's folder is writable. *(da846b1, 856d677)*
  - **When you replace the app** with a newer build, allow the new copy first (step 2), then copy the contents of the old app's `id1` and `fte` folders across. Copy those out before replacing the old app.
- **Vulkan through MoltenVK**, in the `macOS-arm64` build. It was the default before the Metal renderer. `vid_renderer vk` or `vid_renderer gl` then `vid_restart` switches to it or OpenGL. *(1d08a74, 93d8ae4, 9eeb8fe)*
  - The bundled `libMoltenVK.dylib` is loaded from inside the app.
  - The Vulkan portability extensions MoltenVK needs are now enabled. Device extensions that have no cvar of their own were never being turned on.
- **Native Metal renderer**, the default on Macs. It talks to macOS directly, without MoltenVK. If it can't start, the game tries Vulkan, then OpenGL. A renderer that's already saved in your settings is kept: to change it, choose **Metal** in Options > Video Options > Renderer, or type `vid_renderer metal` then `vid_restart`. *(3ecd0b7, f792434, 6d4defb, fa700c1)*
  - It has everything the Vulkan renderer has, including lit and volumetric fog, ambient occlusion, bloom and present skipping, because it shares that renderer's code. `engine/metal/mtl_vulkan.m` supplies the Vulkan functions that the game uses, written for Metal.
  - On a MacBook with an M5, with the QHD preset's effects and VSync off, it ran DM3 at about 388 fps against Vulkan's 349 in a hallway, and about 368 against 351 over the water, in one or two short runs each.
  - The shaders are converted ahead of time by `tools/metal-shaders/build.sh`, which has to be run again after changing a Vulkan shader. Mods that bring their own Vulkan shaders need the Vulkan renderer.
  - Small passes are sent to the GPU together.
- **HTTPS works.** A TLS provider built on Apple's Security framework (`AppleTLS`) fixes "no tls provider available". That error broke the updates/packages manager and HTTPS downloads. It checks certificates against the system trust store and uses TLS 1.2, the newest that Apple's Secure Transport supports. It's only for connecting out, not for hosting a secure server. *(be20d95)*
- **Typing in menu text boxes works** with SDL builds, for example the player name and the frame limiter fields. *(7df4e22)*
- **The menu mouse cursor lines up on Retina displays.** SDL reports the mouse position in points, and it's now converted to pixels. *(98f986c)*
- **Fullscreen at a lower resolution, with Metal and Vulkan.** The game always uses ordinary desktop-style fullscreen, never a display mode switch, which was slow and flickered. A lower resolution is rendered at that size and stretched by macOS. "Desktop" means native. MoltenVK reports a smaller swapchain as "suboptimal" on every frame; that's now expected and no longer triggers endless rebuilds. On a 15" MacBook Air, with present skipping and the display on "More Space": native 3420×2146 ran at about 740 fps, and 2880×1800 at about 1,080. For pixel-for-pixel output on the Air, set the display to **Default** and use 2880×1800. OpenGL still uses SDL's mode switching. *(5799c1a, 5e49a82, ba35108, 129e5cf)*

## Linux: Wayland and EGL

- **Native Wayland for both renderers.** `vid_renderer gl` now picks the native Wayland OpenGL renderer. *(df2eae4)*
- **Vulkan windows appear:** the game waits for the compositor's first configure before presenting. *(3b09d35)*
- **No more freezes or greyed-out windows:** compositor events are read every frame, so input, resizes and pings are handled. *(0240b1b)*
- **OpenGL isn't capped at 60 fps with vsync off.** The frame callback is only used when vsync is on. *(8765742)*
- **HiDPI:** on a scaled desktop (e.g. 4K at 200%) the game renders at full resolution and isn't blown up by the scale factor. *(39a57db)*
- **Fullscreen OpenGL has no fake title bar.** *(998a80e)*
- **The mouse pointer shows in menus.** When the mouse isn't captured and the game has no cursor image of its own, FTE shows the desktop's normal arrow. It uses the cursor-shape protocol, so KDE or GNOME draws it at the right scale. If that isn't available, it falls back to the arrow from the cursor theme (`XCURSOR_THEME`/`XCURSOR_SIZE`). The pointer is still hidden while it's captured for gameplay. *(0eebaff)*
- **Fullscreen at a lower resolution than the screen's.** A fullscreen window on Wayland always covers the whole screen, so with HiDPI support the game always drew at full resolution (e.g. 3840×2160 on a 4K screen at 200%). Pick a lower resolution (e.g. 1920×1080 or 2560×1440) and the game now renders at that size and KDE stretches it to fill the screen, via the viewporter protocol. Any size works, and the mouse is mapped to match. In Vulkan, "Desktop" (or `vid_width`/`vid_height` 0) still means native. On a 780M this matters a lot: `timedemo demo1` went from about 340 fps at 4K to about 1,200 at 1080p, because the cost of 4K output on an integrated GPU is mostly memory bandwidth. *(725be47, ba35108)*
- **EGL:** *(5a866a8, f8b60c2)*
  - Picks an 8-bit color config, so switching between renderers no longer fails with "Video mode switch failed".
  - Survives drivers that reject an sRGB window surface.
  - Asks for a 24-bit depth buffer by default, which fixes distant doors and lifts vanishing.

## Rendering: Vulkan

- **Lighting and color match OpenGL.** *(e1c7d88, af2aae9, 3deb038, 38d6b97)*
  - The swapchain prefers the sRGB color space. HDR has its own setting, see [HDR10](#hdr10-vid_hdr).
  - OpenGL on EGL and Vulkan agree on sRGB-aware rendering.
  - Light styles (flickering and switchable lights) are scaled per batch, as on OpenGL. This finishes a long-standing FIXME.
- **Script render targets work** (`VF_RT_DESTCOLOUR`), so CSQC/menuQC render-to-texture draws into the texture instead of onto the screen. Multiple color targets (`VF_RT_DESTCOLOUR1` and up) and depth targets (`VF_RT_DEPTH`) are supported too. *(ed4542a, 6b947bd)*
- **Fewer driver allocations:** freed GPU memory goes back to the pool for reuse, so memory pools (`vk_usememorypools`) are on by default. Upload fences are recycled instead of created per upload. *(d18c47b, 242ad2b)*
- **Dynamic lights cost less:** only the changed part of a lightmap is uploaded, inside the frame, instead of the whole lightmap with its own submit. *(5cdfa7a)*
- **Correctness fixes from review:** *(03c3247, 1760761)*
  - Render targets and depth buffers are in the right layouts when sampled.
  - Depth samplers no longer use comparison sampling.
  - Depth uploads are fixed.
  - The format cache is fixed.
- **Crash fixes:** *(f6be332, 93c5be4)*
  - Switching from `gl` to `vk` no longer crashes (a stale post-processing shader).
  - `$currentrender` is copied from the active render target, not the swapchain image. This crashed under MoltenVK.

### Present skipping (`vk_presentskip`)

Uncaps the frame rate when the screen is the bottleneck. It's on by default on Macs, and optional elsewhere. On macOS, Vulkan otherwise tops out at the compositor's pace, around 147 fps on a 5K display. *(2668a3b, 3fa87cd; supersedes b9fcad1, 9041e50, ae8d4a3, 0d50274)*

- **How it works:** with `vk_presentskip 1` and vsync off (or either Fast choice), the game renders every frame offscreen and never waits on the screen. A separate presenter thread, on its own GPU queue, copies the newest finished frame to the screen whenever the system will take one. You get an uncapped game loop with full-rate display and no added lag.
- **Settings:** on by default on Macs, off elsewhere, and saved in your config. Needs `vid_restart` to take effect. The two Fast vsync choices below turn it on by themselves when they need it.
- **Requirements:** Vulkan 1.2 and a spare GPU queue. It can use a queue from another family, which is what MoltenVK provides. Without one it turns itself off and prints a warning. The Fast vsync choices can do without: see below.
- **Checking it:** the console says which queue it's presenting from. With `developer 1` it prints frames rendered and presented each second.
- **Results:** when it was added (December 3), timedemo `demo1` on a MacBook Air ran at 321 fps in Vulkan with it on, versus 202 off. Later versions are a lot faster, see [macOS](#macos).
- **On Linux** it isn't needed, since vsync off already runs uncapped. With vsync off, it switches itself off if the driver has no spare queue.

### HDR10 (`vid_hdr`)

"HDR" in the Video menu, off by default, in Metal and Vulkan. Bright things such as fire, lamps and glows can be brighter than ordinary white, and keep detail that's cut off without it. The game draws everything into one linear floating-point picture, then converts it once to HDR10 (10-bit, BT.2020, PQ). With it off, nothing extra is drawn. *(0d603a4, 3d438fa, 14968d4)*

- **HDR10 (Performance)** (`vid_hdr 1`) draws with 11-bit floats, the same size as an ordinary picture. **HDR10 (Quality)** (`vid_hdr 2`) uses 16-bit floats, which take twice the memory and bandwidth. If the graphics card can't blend 11-bit floats, Performance uses 16-bit.
- **The menu only offers it where it can work:** the driver and desktop must support HDR10. If they do but HDR is off for that screen, it says so. Moving the window to another screen, or switching HDR on or off in the system settings, is noticed while playing. `vid_hdr_force 1` ignores what the screen says.
- **Brightness:** ordinary white is as bright as the rest of the desktop, and `vid_hdr_brightness` ("HDR Brightness") scales it. The level comes from macOS, from Windows' "SDR content brightness", or from Wayland's color manager. Anything brighter than the screen can show fades smoothly to its limit instead of clipping, and keeps its color. `vid_hdr_peak` overrides that limit, in nits.
- **Shadows match HDR off.** Wayland desktops such as KDE show ordinary programs with a plain 2.2 gamma, so HDR does the same there, and uses the sRGB curve elsewhere. `vid_hdr_curve` picks one yourself. *(3d438fa)*
- **Nothing takes light away.** An ordinary picture can't go below black, but a floating-point one can, so spotlights such as those in *Dimension of the Machine* left black patches outside their beams. *(14968d4)*
- **Needs:** a Mac screen that can show HDR; on Linux, native Wayland with a color manager (such as KDE Plasma 6) and a recent graphics driver; on Windows, HDR on in Settings > Display.
- **Tested** on a MacBook Air M5 (Metal) and on an HDR TV from a Radeon 780M (Vulkan, KDE Plasma on Wayland). On Windows it builds, but hasn't been tried on an HDR screen yet.
- **Cost:** on the 780M, drawing `ad_tears` at 1920x1080 with fog, ambient occlusion and bloom on, VSync on Fast with Frame Matching and `cl_maxfps 120`:

  | HDR | Average | Graphics time per frame |
  |---|---|---|
  | Off | 120 fps | 4.14 ms |
  | Performance | 120 fps | 4.53 ms |
  | Quality | 116 fps | 5.34 ms |

  Each is one run of 40 seconds, and no screen refresh was missed. Without a frame limit, HDR cost far more than that: see [Known issues](#known-issues).
- **`vid_srgb 2` was the old way to ask for HDR.** In Metal and Vulkan it now switches once to HDR10 (Quality) if the screen can show it, and otherwise acts like `vid_srgb 1`. OpenGL and Direct3D are unchanged and don't have HDR10. The console's old `hdr` preset (`fps_preset hdr`) now turns on HDR10 (Quality) and nothing else. *(1c9e88d)*
- **Fixed along the way:** Windows never offered HDR in Vulkan, because the extension for it wasn't enabled. On Wayland desktops without HDR, `vid_srgb 2` lost the linear light blending. Video recording (`capture`) did nothing in Vulkan and Metal outside Windows. Recordings and screenshots are ordinary SDR.

### HDR Color (`vid_hdr_color`)

"HDR Color" in the Video menu, under HDR, off by default. It gives ordinary textures the deeper colors and brighter lights of an HDR screen, so no new texture packs are needed. It works with Quake's original textures, the QHD packs and mods, and changes as you move the sliders. *(5bd3961, b2ab2c5)*

- **HD Textures** (`vid_hdr_color 1`) uses it only on maps that are showing HD textures, so maps with their original ones look as they always have. **All Textures** (`vid_hdr_color 2`) uses it everywhere.
- **HDR Color Strength** (`vid_hdr_color_strength`, 0 to 2, normally 1) deepens strong colors, such as lava, blood and gold, beyond what ordinary textures can hold. At 1, the strongest reach the edge of what most HDR screens can show (P3). Browns, grays and skin don't change, and neither does how bright anything is. The curve was fitted to the textures of Quake and Arcane Dimensions, and checked on those of the mission packs, Dimension of the Machine and Dimension of the Past. It works on the finished picture, so colored light and fog deepen too.
- **HDR Glow Strength** (`vid_hdr_color_glow`, 0 to 2, normally 0.75) makes lava, flames and lamps brighter, and gives them a halo.
- **Glow and Bloom are separate.** Each has its own slider, neither changes the other, and either can be off. With both on, their halos add up. *(6e6b287, 1f11f9b, 2e17da3, 208e6af)*
- **Cost:** with glow above 0, its halo takes about as much work as bloom does, even with bloom off. With both on they share that work. It also needs 16-bit color, so HDR10 (Performance) draws the 3D view that way while glow is on. This is from how it's built: the cost hasn't been measured.
- **Tested** on a MacBook Air M5 (Metal) and on an HDR TV from a Radeon 780M (Vulkan). On Windows it only builds so far.

### Preparing shaders while loading (`r_precompile`)

"Precompile Shaders" in the Video menu, on by default. Vulkan and Metal only. Each shader has to be built for the graphics chip before it's first used, which could cause a short hitch the first time something came into view. Now that happens while a map loads. The game comes with a list of the ones it's known to use, and saves any others that turn up in `shaders.lst` beside the game's data, for next time. `r_profile_report` counts any that still got built while playing. *(a97d981, 715af22)*

### Fast vsync (`vid_vsync 3`)

"Fast" in the Video menu's VSync choice: no tearing, without limiting the frame rate. The other choices work as before, and Off is still the default on Linux and Windows. Macs default to `vid_vsync 4` with `cl_maxfps 120`. Vulkan and Metal only; OpenGL and Direct3D treat it as normal vsync. *(90293f1, f8071b6, 56c117b, ddd9b8f)*

- **How it works:** the present skipping thread waits for the screen to refresh, then picks from the finished frames. It goes by the time each frame was drawn for, and picks the one that keeps movement even, instead of whichever is newest.
- **Metal and MoltenVK:** always works this way.
- **Linux and Windows (Vulkan):** works this way if the driver has `VK_KHR_present_wait` or `VK_KHR_present_wait2`. It uses a spare queue if there is one, or else shares the game's. If a busy GPU makes it miss refreshes, it keeps another frame waiting for the screen (up to three). Otherwise it uses the driver's own mode (mailbox), which always shows the newest frame.
- **`r_profile_report`** has a "fast vsync" line: refreshes, how many were missed, and how many were more than 4 ms from even. With mailbox it says that the driver's choosing the frames.
- **Fast with Frame Matching (`vid_vsync 4`):** the game also draws a whole number of frames for each refresh, up to `cl_maxfps`, and each frame is drawn for an exact fraction of a refresh. It drops to a lower number if the computer really can't keep up, but rides out short bursts, and tries again a second later (then less often, if that doesn't work). It keeps a frame in hand if they're sometimes late. With no limit and five frames per refresh or more, it's the same as Fast. The server's own frame rate limits still apply. *(9dc1e9d, 693e1bb, 715af22)*
  Everything in the frame happens at that exact time too, including the built-in server, so cutscene cameras and anything else it moves stay smooth in single player. In a simulation at 120 fps, it added about 10 ms of delay compared with plain Fast.
- **Results** with 715af22, flying through Arcane Dimensions' `ad_tears` with the QHD preset's effects at up to 120 fps. Both computers had 60 Hz screens, and each row is one run of about 40 seconds. Uneven means more than 4 ms off.

  | Computer | Choice | Refreshes missed | Uneven |
  |---|---|---|---|
  | MacBook Air M5, Metal | Frame Matching | 0 of 2,424 | 3 |
  | MacBook Air M5, Metal | Fast | 0 of 2,431 | 0 |
  | Radeon 780M, Linux, Vulkan | Frame Matching | 0 of 2,405 | 24 |
  | Radeon 780M, Linux, Vulkan | Fast | 17 of 2,322 | 34 |

  The 17 came in one short burst while the graphics card was busy. Why isn't known.

- Screenshots no longer read the picture in the wrong layout while the thread is in use.

## Rendering: OpenGL

- **Dynamic geometry is streamed through persistently mapped ring buffers** with GL 4.4 / `ARB_buffer_storage`. That covers models, particles and 2D. It's controlled by `gl_streambuffer`, which is on by default. *(b5b419a)*
- **Dynamic lightmap updates upload only the changed rectangle**, not whole rows. *(672a4bf, 709e6aa)*
- **The first lightmap upload is complete**, which fixes moving brush models (doors, buttons, lifts) being see-through until you got close. *(998a80e)*

## Rendering: lighting (OpenGL, Vulkan and Metal)

- **Screen-space ambient occlusion, `r_ssao`.** Darkens creases, corners and the ground around objects, from a depth-only prepass of the opaque scene. Needs GLSL; works in OpenGL, Vulkan and Metal. Set it under **Options > Video Options > Lighting Options > Ambient Occlusion**, with sliders for each setting below. *(f28023c, 2b7182b, b2b2f3b)*
  - `r_ssao 1`: full strength on all static and model lighting.
  - `r_ssao 2`: applied inside the lighting shaders, fading out on brightly lit surfaces, so only shaded areas darken.
  - `r_ssao 3`: directional (SSDO). Occlusion only darkens light arriving from the blocked side. Walls use the map's light directions (`.lux` files, or generated with `r_deluxemapping 2`), models their lighting direction, and surfaces without light directions (such as ammo and health boxes) get plain occlusion. A plain, non-directional part is always added on top for contact shadows.
  - See-through things, such as waterfalls, keep their color in front of open sky with `r_ssao 3`. *(7c6af75)*
  - Settings: `r_ssao_radius`, `r_ssao_strength` (modes 1 and 2), `r_ssdo_radius`, `r_ssdo_strength`, `r_ssdo_plain_radius`, `r_ssdo_plain_strength` (mode 3), and `r_ssao_scale`, the occlusion buffers' resolution (0.5 is a good balance).
  - **Where it doesn't apply:** fences and other cutouts don't cast it, views in mirrors and portals don't have it, and neither do map or mod shaders that use their own programs.
  - Its shaders do less work for the same picture. *(a82ddf7)*
  - **OpenGL fixes:**
    - SSAO no longer turns the map's lighting black. The occlusion shaders' `cull disable` was inside their pass, where it's ignored, so OpenGL culled the full-screen quad and the occlusion was never drawn. *(ee58128)*
    - Its textures survive map changes, instead of being unloaded and never recreated. *(988beb7)*
    - The second blur pass gets its own settings, so it blurs vertically instead of repeating the horizontal pass. *(ee58128)*
    - The depth pass includes the view model and other models that cast no shadows, as Vulkan's does, so the world's occlusion no longer shows through the gun and those models darken their surroundings. OpenGL and Vulkan now look nearly the same at the same strength. *(09d18fe)*
- **Gloss maps load whenever `gl_specular` is above 0.** The check rounded the value down, so at the default `0.3` `_gloss` textures were never loaded; they only appeared after setting `gl_specular 1`, and stayed until the next map. *(0cfeb2f)*
- **SSAO fades out far away**, where its radius is only a pixel or so across, and its buffers never drop below 360 lines, so a low render scale doesn't make it coarse. *(cc56af4, c0ffc0a)*
- **New bloom, the same in OpenGL, Vulkan and Metal.** Glows keep the color of whatever is glowing, ease in around the brightness limit and fade out smoothly over several sizes. It works at a quarter of the resolution and below, so it costs much less than the old one in OpenGL. It also works with `vid_srgb`, as on Macs. The Bloom and Bloom Size sliders are `r_bloom` and `r_bloom_size`, which is now saved; `r_bloom_downsize` and `r_bloom_initialscale` are gone. *(38345ac, 105955a, 87044dc)*
- **Walls are lit the same in OpenGL, Vulkan and Metal.** *(45c6bc8)*
  - Vulkan never loaded the maps' light directions (`.lux`), so normal maps on walls didn't respond to the map's lights and `r_ssao 3` wasn't directional there. It now does, with `r_deluxemapping` as in OpenGL.
  - OpenGL drew walls twice as bright as it should whenever light directions were loaded.
- **SMAA, `r_fxaa 2`**, in OpenGL, Vulkan and Metal. Smooths edges and keeps textures sharp, for more GPU time than FXAA (`r_fxaa 1`). It's in **Rendering Options > Anti-Aliasing**. Based on [SMAA](https://github.com/iryoku/smaa) (MIT). *(bf39fe0, 42a7642)*
- **Smooth shading on original-format models, `mod_smoothnormals`** (on by default). The surface directions stored in `.mdl` files are very rough, so they're worked out again from the model's shape, staying close to the originals. In the menu it's **Smooth Model Shading**; it takes effect after a `vid_reload`. *(d70e5b9)*
- **See-through cutout textures work.** Brushes with holes in their texture (names starting with `{`) that a map also makes partly transparent now fade properly. Before, they turned solid, or vanished below about two-thirds solid. *(d6bf59a)*
- **Replacement map textures no longer glow in the wrong places.** The engine added the original texture's glowing pixels on top of any replacement that had no glow map of its own, which put jagged streaks on the waterfalls in Arcane Dimensions' *Tears of the False God*. A replacement now glows only where its own `_luma` or `_glow` map says so, as in QuakeSpasm. Original textures glow as before. *(de6b3cb)*

## Rendering: water, slime and lava

The QHD preset uses all of these, and gives teleporters the water's style (`r_telestyle 7`).

- **Reflective water, `r_waterstyle 3`.** You can now see through it, with reflections at low angles. It was a solid mirror in Vulkan. Its reflections work with fog and ambient occlusion, and don't show what's behind walls. Several pools can be in view at once. *(fbb3ee3, 46e54e0, 07f795d, 4ac2b61, 8ef492f)*
  - **Much faster on big maps.** What you see through the water is one copy of the screen instead of another view of the map, except on maps built for solid water, such as the original ones without a vispatches file. Only water in sight gets a reflection: at most three heights at a time, shared by all the pools at that height, and limited to the part of the screen they cover. *(2f78027, 82fb4e5, 929db74)*
  - A waterfall that's level with a pool joins it cleanly. *(30a165a)*
- **Cheaper reflective water, `r_waterstyle 7`,** in OpenGL, Vulkan and Metal. It looks much like style 3, but doesn't draw the whole scene again for each reflection. It follows each reflection across the screen, and what isn't on the screen comes from pictures of the surroundings, each made of six small views. It keeps up to 12 and crossfades between them. On bigger maps new pictures replace the oldest, so an area can be taken again when you come back to it. Players, monsters, items and doors are drawn separately and mixed in, so they reflect off the screen too, and walls still hide them. Particles only reflect while they're on the screen. With multisampling in Vulkan and Metal, it uses only the pictures. The QHD preset uses it for water and teleporters. *(54697ab, 17d2cd3, efcb680)*
- **Where see-through liquids aren't allowed,** such as on some servers, styles 3 and 7 become plain water.
- **Maps that set their own water transparency keep your water style.** Every Scourge of Armagon and Dimension of the Past map does that, and most of Dimension of the Machine's, and it used to switch them to plain water, without reflections. The same goes for slime, lava and teleporters. Where a map asks for a fully solid liquid, it's still drawn the plain way, so that you can't see what's hidden behind it. *(af40579)*
- **Reflective water, slime and teleporters no longer turn off a shortcut that big maps rely on** (`r_temporalscenecache`), which sorts the map's visible surfaces in the background. *(fbb9276)*
- **The sky no longer has holes in Vulkan on big maps with a skybox** when that shortcut is on. *(fbb9276)*
- **Flickering lights no longer cause hitches on big maps.** With that shortcut on, each flicker (10 times a second on most maps) sorted the whole visible map again, and uploaded one big rectangle of lighting. Now lights that aren't on anything nearby are ignored, only the surfaces that changed are relit, and in Vulkan and Metal only the patches that changed are uploaded. All of a flicker's patches go in one batch, as the GPU has to stop and wait around each one, and ad_tears needed hundreds. A new flicker also waits until the last one's been uploaded, so that updates can't pile up. Big updates are spread over about a twentieth of a second (Vulkan and Metal), instead of making one slow frame. The sorted lists also reach the graphics card without a separate copy, if its memory allows. *(21e6b4f, 1dca48f, 73d2a2f)*
- **Moving around big maps no longer makes the game wait for that sorting.** It used to stop for it after moving 40 units, or while the lights were being updated. Now it only waits after a teleport, or if the sorting has fallen more than 256 units behind. *(4430157, b23dc06)*
- **Thick slime, `r_slimestyle 6`.** Low, slow swells in the original texture's colors. You can only see a little way into it. Where see-through liquids aren't allowed, it looks the same but solid. What you see through it comes from a copy of the screen, instead of drawing part of the scene again, except with multisampling in Vulkan and Metal, or on maps built for solid slime. *(cb948c0, 203a5d3, 83c4df4, dd72577, 116b50d)*
- **Flowing lava, `r_lavastyle 6`.** Its crust drifts, while the seams heat up and cool down. *(bbf2403, 8ef492f, 740e135)*
- **`$refractiondepth` works in shaders.** The engine never drew the depth image that it names. *(cb948c0)*

## Rendering: fog

Lit and volumetric fog need Vulkan or Metal, are off by default, and use the map's own fog color and density. OpenGL keeps standard fog.

- **Lit fog, `r_fog_lit 1`.** The map's lights shine into the fog and are blocked by walls, doors and lifts. Works with standard or volumetric fog. *(4570486, 2ea0683, 73d18de, 57d4400, cc56af4, 74185a9, d02c9c2)*
  - Up to 64 map lights and 4 moving ones (`r_fog_lit_dlights`: muzzle flashes, rockets, explosions) light the fog at once.
  - Torches, lamps and plain invisible lights have separate brightnesses: `r_fog_lit_flame`, `r_fog_lit_fixture` and `r_fog_lit_fill`. A `_fogscale` key on a light in the map's entities overrides them. Plain lights glow evenly, so they don't look like orbs hanging in the air. *(866f92f, 2292111)*
  - Lava lights the fog above it (`r_fog_lava_strength`, `_color`, `_height`). Slime can too (`r_fog_slime_strength`, `_color`, off by default). *(1b75ac8)*
  - Maps made for the 2021 rerelease, such as *Dimension of the Machine*, light the fog with their ordinary lights too, not only the few that are marked as casting shadows. *(61440ce)*
  - Spotlights, very small lights and lights set to cast no shadows don't light the fog, on any map.
  - It looks the same at any frame rate. *(2307c82)*
  - Overall settings: `r_fog_lit_strength`, `r_fog_lit_dlight_strength`, `r_fog_lit_scatter` (more glow when looking towards a light), `r_fog_lit_clamp` and `r_fog_lit_smoothing`.
- **Volumetric fog, `r_fog_volumetric 1`.** Fog varies in thickness, drifts, and lies near the floor of each room. *(1723e56, 28f1e07, e4f40fa, e5ab279, 270e53c, c42d2c1)*
  - Settings: `r_fog_volumetric_midpoint`, `_height` and `_floor` shape it with height above the floor; `_noise`, `_size` and `_wind` control the patches.
  - A lift that rises out of the fog carries you above it. *(5ddff9d)*
  - There's no fog in water, slime or lava, with lit or volumetric fog on. *(43e9e32)*
  - Parts of the map are no longer skipped for being lost in the fog while either kind is on, as patchy fog can let them show. *(8f87778)*
- **Transparent water and teleporters are fogged properly**, in OpenGL, Vulkan and Metal. OpenGL faded them out instead, and Vulkan applied their transparency twice. *(faedd65)*
- **Defaults:** lit strength 2, moving lights' strength 8, scatter 0.8 and floor thickness 2. The QHD preset turns both kinds of fog on, with less scatter (0.5), brighter torches (3), plain lights (1) and lava (4), and slime that lights the fog (0.75). It also makes lava's light yellow (`r_fog_lava_color "1 1 0"`), slime's yellow-green (`r_fog_slime_color "1 3 0"`), and the view under slime green (`v_cshift_slime`). *(c4cd92f, c5f0f04, 7d8e50d, 8e17878, 82fb4e5, 30a165a)*

## Rendering: upscaling and profiling

- **FSR 1 upscaling, `r_upscale 1`** (off by default), in OpenGL, Vulkan and Metal. When `r_renderscale` is below 1, the view is scaled up with AMD FSR 1 instead of a plain stretch, and the HUD is still drawn at full resolution. `r_upscale_sharpness` (0-1) sets the sharpening, and 0 skips it. All three are in Rendering Options. It costs about the same whatever the scale, so it can be slower than the plain stretch: on a MacBook Air M5 at 0.75 scale, a frame in DM2 took 5.0 ms with it and 2.6 ms without. It stays off for fisheye views in OpenGL. *(c0ffc0a)*
- **Combining post-processing effects in Vulkan** (FXAA with bloom, for example) no longer drops the picture to 320×200 in between. *(c0ffc0a)*
- **Frame profiler, `r_profile`.** Times each part of the frame on the CPU and GPU, in every renderer. `r_profile_report` prints averages and worst cases, lists the last few slow frames, and times the server and sound too. *(fc56992, 73d2a2f)*

## Particles and effects

- **`nearfade` particle option.** `nearfade <units>` fades a normal particle out as it comes within that distance of the camera, so large smoke puffs don't slice through the view when you walk through a trail. Documented in `specs/particles.txt`. *(f281f5e)*
- **With several particle sets listed in `r_particledesc`, the first one keeps its model trails and effects.** The first set already won for effect names, but `r_trail`/`r_effect` attachments were taken over by whichever set loaded last, so `high`'s nail tracer, vore and laser trails and shambler effect replaced the first set's. An attachment is now only replaced by a set listed earlier, or by one that isn't in the list (`map_` configs, the console). *(7745a33)*
- **"Modern FPS" in Options > Video Options > Particle Options > Particle Set.** It selects `qhd_modernfps high`, a separate particle pack (`qhd_particles.pk3`, not part of this repo); `high` only fills in effects it doesn't define. *(3f7bb4c, b14f15f, f281f5e, 11a8ad8)*
- **Projectiles leave the gun barrel, `cl_muzzleoffset`.** Quake's game code fires nails, rockets and grenades from near the eye, so they appear in front of the view weapon instead of coming out of it. Now your own projectiles are drawn starting at the view weapon's barrel tip (following `cl_gunx`/`cl_guny`/`cl_gunz` and view bob) and eased onto their real path over `cl_muzzleoffset` seconds (default `0.12`, `0` disables). Rocket and grenade trails follow the drawn position, and QuakeWorld nails (`svc_nails`) are followed between packets. It's purely visual: nothing is sent to the server and where the projectile really is doesn't change, so it works with any server and game code. *(b548ab6)*
  - The barrel ends are measured from the id1 view models in their firing frames, and the point turns with `cl_gunanglex`/`y`/`z` and allows for `r_viewmodel_fov`, so projectiles stay on the barrel whatever the gun settings. *(a6c178f)*
- **QuakeWorld shotgun blasts are drawn like id1's.** QuakeWorld servers send a whole blast as one puff with a pellet count, and its flesh hits as one blood burst. The client now redraws them as id1's spread, from the shooter toward the reported hit: 6 pellets for the shotgun, 14 for the super shotgun, with a blood puff where each pellet enters a body and no wall spark behind a pellet a player or monster would have stopped. It's visual only: hits and damage are unchanged and nothing is sent to the server. If the shooter can't be identified, the old single puff is drawn. *(f1b0318, a40d56f)*
- **Models and sprites spawned by particle effects move at the right speed.** Their velocity was applied per frame instead of per second, so they moved too far at high frame rates and landed in the wrong place. *(8d0e1ca)*

## Updates menu

- **Quake's Updates menu lists the QHD packs.** For Quake, its mission packs and the Quake-based modes, the menu reads `qhd-packages.txt` from the newest release of [arichmondphoto/qhd](https://github.com/arichmondphoto/qhd/releases) instead of upstream's `updates.triptohell.info`. So it offers the QHD textures, normal maps, model skins, Modern FPS particles and entities, plus the community packs released alongside them, and no longer offers upstream's engine builds, plugins or mods. The list is a release file, so a new release brings a new list without an engine change. Quake 2, Hexen II and Quake 3 keep upstream's list. *(7cb1a5e)*
  - The prompt when the menu first finds the source reads "Enable QHD packs from github.com/arichmondphoto/qhd".
  - If FTE's own source was enabled before, it's dropped, and only the QHD list is queried.
  - **Auto Update is off by default**, so the game doesn't check for new packs at startup unless you turn it on in the menu. Opening the menu loads the list, after asking the first time. *(9918403)*
  - The console no longer prints a line for every web redirect, which filled it with long GitHub download addresses at startup. They're shown with `developer 1`; failed downloads still report their errors. *(c291c08)*
  - A package that's only part of another isn't listed by itself. A mission pack's status bar graphics are downloaded and removed along with its textures, though they go in a different folder. *(dce00c3)*
- **A mod shows either all HD textures or all of its originals, not a mix.** A mod whose maps have any textures of their own uses only original wall, water and sky textures and model skins until an HD pack for it is installed, because Quake's HD textures would cover just some of its maps, sometimes with the wrong picture. This includes the mission packs and other add-ons that the game can start by themselves. *(6b5a964, 36f2424)*
  - An HD pack for a mod is a package whose file name ends in the mod's folder name, such as `qhd_rogue.pk3` for `rogue`. Pictures in the mod's own `textures` folder are always used, but don't turn Quake's HD textures on. *(60e20b4)*
  - The HD status bar stays, unless the mod has its own status bar pictures (its own `gfx.wad`). HD menus, particles, sounds and fog aren't affected, and neither are the high-resolution files that the mod itself comes with.
  - Mods whose maps only use Quake's own textures get Quake's HD ones, and so do mods without any maps, such as many deathmatch mods. Textures are compared by their picture, not just their name. *(36f2424)*
  - Switching between Quake and such a mod reloads the video, as the loaded textures are the wrong kind. The console says when a mod uses its originals. *(6b5a964)*

## Gameplay compatibility

- **Triggers run in map order, as in the original engine.** FTE ran the triggers a player touches in reverse order. Overlapping `trigger_push`es set velocity outright, so the last one wins, and maps such as DM8 (Acrophobia) rely on the original order: players got pinned at the end of its tubes. *(009a8d8)*
- **Quake's `.ent` files aren't used on a mod's own maps.** The mission packs each have a `start` map, and QHD Entities' file for Quake's one was used on them too, which put the player outside the map. Quake's maps still use the files when a mod is loaded. *(83947c6)*

## General

- **The console reports the real rendering size.** After a video mode change, a "Rendering at W*H pixels" line shows the size actually being drawn. The "Setting mode" line only shows what was requested, which on HiDPI and Retina desktops is in points (e.g. 1710×1107 for a 3420×2214 window). *(4cdeaf5)*

- **No crash when quitting moments after starting.** The loader threads' shutdown could free their locks before a newly started thread first used one. *(3ce968e)*
- **No crash on large maps with `.lit` files** when light directions are on (`r_deluxemapping`). *Dimension of the Machine* did it every time. Two smaller memory errors are fixed too. *(a33f9e3)*
- **No crash when a lot of lights change at once** in Vulkan or Metal. *(de5d07d)*
- **No Vulkan crash when changing map or restarting video.** Textures were freed while the graphics card was still using them. *(c06cb59)*
- **No crash after restarting video or switching mods.** Small models, such as ammo boxes, could finish loading before their lighting was set up. *(2ec6753)*
- **Two more memory fixes.** Vulkan could write past the end of a buffer when it drew several meshes at once, and typing `setrenderer` while playing could crash Metal. *(c4686c4, 18ea53c)*
- **Choosing a mod while playing** no longer says "Unable to connect to internalserver". *(524df87)*

## Settings, presets and manual

- **QHD preset**, in Options > Graphics Presets or `fps_preset qhd`. Listed as "QHD (for QHD Packs)". The full high-definition look, for use with the [QHD packs](https://github.com/arichmondphoto/qhd) only: Vulkan (Metal on Macs), normal maps, Modern FPS particles, bloom, SSDO, lit and volumetric fog, and the new water, slime and lava. It lists any missing packs and offers to open the Updates menu, and falls back to OpenGL with standard fog where there's no Vulkan. *(2d2271b, c4cd92f, c5f0f04, 7d8e50d, 42a7642, 8ef492f)*
  - On Macs it also uses a 0.75 render scale, present skipping, and frame matching at up to 120 fps. Linux and Windows use full scale.
  - On a Radeon 780M at 1080p, lit and volumetric fog took 40-50% of the graphics time. SMAA cost 0.86 ms a frame, FXAA 0.28 and thick slime 0.32. If it's slow on integrated graphics, try `r_waterstyle 1`, `r_slimestyle 1` and `r_telestyle 1`. The manual's [Performance page](https://github.com/arichmondphoto/fteqw/wiki/Performance) has more.
  - It sets nearly everything that affects how the game looks and plays, including movement, mouse speed, sound levels and gamma, so settings left over from another preset or another engine's `config.cfg` don't change it. Names, colors, keys and sound devices are left alone. It also turns the FPS counter on. *(63fa253)*
  - The other presets turn ambient occlusion and lit and volumetric fog off.
- **Nice and Realtime aren't in the preset menu any more.** They still work from the console, with `fps_preset nice` and `fps_preset realtime`. *(d4ca891)*
- **Auto exposure isn't in Rendering Options any more.** It came with FTEQW and was listed as "HDR", but it only makes the whole picture brighter or darker as you move between dark and bright places. It's off by default, and `r_hdr_irisadaptation 1` still turns it on. *(d4ca891)*
- **Lighter power-up tints.** The screen tints for Quad Damage, the Pentagram of Protection, the Biosuit and the Ring of Shadows are a quarter of Quake's original strength, and your own choice is now saved. Set `v_quadcshift`, `v_pentcshift`, `v_suitcshift` and `v_ringcshift` to 1 for the original strength. *(42325c3)*
- **Default settings are built in**, as a `startup` preset that runs before your saved settings. "Reset to defaults" returns to it. *(2d2271b)*
  - Everywhere: Vulkan (Metal on Macs), fullscreen, a field of view of 110, Faithful particles, auto-saved settings and fast network rates.
  - Macs start at the desktop's size, with present skipping, a 0.75 render scale, and frame matching at up to 120 fps. Linux and Windows start at 1920x1080 with automatic HUD scaling.
- **Settings are spelled "color".** The ones that had "colour" in their names, such as `r_sun_colour`, are now `r_sun_color` and so on. The old names still work. *(30a165a, 4eb456d)*
- **`sv_progs` is blank by default**, so the game picks `progs.dat` or a mod's `qwprogs.dat` itself. The Mac app no longer includes a `qwprogs.dat`. *(f5e0d75)*
- **Every setting and command now has a description**, shown in the console and by `apropos`. More than 450 settings and 376 commands had none. *(1828344, 48f7f74)*
- **The manual** is at https://github.com/arichmondphoto/fteqw/wiki. The guides are in the `manual` folder, and `.github/workflows/wiki.yml` publishes them from `master`, so the wiki doesn't describe anything that's only on `experimental`. `tools/manual/make_index.py` makes the settings and commands pages from the code. *(1828344, 3035c77)*

## Known issues

- **HDR without a frame limit is much slower than it should be.** On a Radeon 780M, `ad_tears` ran at about 78 fps with HDR10 (Quality), against 152 to 164 with HDR off, and the extra graphics time explains only part of that. The cause isn't known yet. Setting `cl_maxfps`, such as to 120, avoids most of it.
- **Multisampling (MSAA) in Vulkan and Metal turns off the shadows from real-time lights.**
- **MoltenVK can crash on quit.** Work still queued at exit can refer to a texture that has already been freed. It's harmless and rarer with the present-skipping rework.
