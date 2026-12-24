# Shaders for the Metal renderer

`vid_renderer metal` shares its shaders with the Vulkan renderer. `build.sh` converts them all to Metal's shading language and writes `engine/metal/mtl_shaders.h`.

Run it again after changing any Vulkan shader, once its `.fvb` file (or `vk/vk_volfog_spv.h`) has been remade:

    tools/metal-shaders/build.sh

The game finds each one by a hash of the Vulkan version. If this step is forgotten, the console says there's no Metal version of the shader. Mods that bring their own Vulkan shaders need the Vulkan renderer for the same reason.

`half` has hand-made versions of a few, which do some of their maths in 16 bits because Apple's GPUs are faster at that. They replace the converted ones, and `build.sh` complains if the Vulkan shader has changed since they were made.

It works on Linux and macOS, and needs git, cmake and a C++ compiler. It fetches [SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) (Apache 2.0), which is only used here and isn't part of the game. Give it a folder name to also get each shader as its own file, for reading.
