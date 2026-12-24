#!/bin/sh
#remakes engine/metal/mtl_shaders.h. run it after changing any of the vulkan shaders (once their .fvb files have been remade).
#needs git, cmake, and a c++ compiler. fetches SPIRV-Cross (apache 2.0), which is only used here and isn't part of the game.
#usage: tools/metal-shaders/build.sh [folder to also write the shaders to, as separate files]
set -e
cd "$(dirname "$0")"
T="${TMPDIR:-/tmp}/fte-metal-shaders"
REV=41c2648c7d1d45b9c97922af2f6ad75e26802c29
mkdir -p "$T"
if [ ! -d "$T/SPIRV-Cross" ]; then
	git clone -q https://github.com/KhronosGroup/SPIRV-Cross.git "$T/SPIRV-Cross"
	git -C "$T/SPIRV-Cross" checkout -q $REV
fi
if [ ! -f "$T/b/libspirv-cross-msl.a" ]; then
	cmake -S "$T/SPIRV-Cross" -B "$T/b" -DCMAKE_BUILD_TYPE=Release -DSPIRV_CROSS_ENABLE_TESTS=OFF -DSPIRV_CROSS_CLI=OFF >/dev/null
	cmake --build "$T/b" >/dev/null
fi
"${CXX:-c++}" -std=c++11 -O1 -o "$T/convert" -I"$T/SPIRV-Cross" convert.cpp "$T/b/libspirv-cross-msl.a" "$T/b/libspirv-cross-glsl.a" "$T/b/libspirv-cross-core.a"
[ -z "$1" ] || { mkdir -p "$1"; set -- -d "$1"; }
"$T/convert" ../../engine/metal/mtl_shaders.h "$@" ../../engine/shaders/vulkanblobs/*.fvb half/*.metal
