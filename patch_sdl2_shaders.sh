#!/bin/bash

# Script to patch SDL2 shaders for WebGL compatibility
# This script should be run after CMake configuration but before building

# The SDL2 port version depends on the emsdk release, so glob it instead of pinning.
SDL2_SHADER_FILE=$(ls ./emsdk/upstream/emscripten/cache/ports/sdl2/SDL-release-*/src/render/opengles2/SDL_shaders_gles2.c 2>/dev/null | head -n 1)

if [ ! -f "$SDL2_SHADER_FILE" ]; then
    echo "SDL2 shader file not found under emsdk/upstream/emscripten/cache/ports/sdl2/."
    echo "Run the first 'make' so the SDL2 port is fetched, then re-run this script."
    exit 0
fi

echo "Using SDL2 shader source: $SDL2_SHADER_FILE"

echo "Patching SDL2 shaders for WebGL compatibility..."

# Backup original file
cp "$SDL2_SHADER_FILE" "${SDL2_SHADER_FILE}.backup"

# Patch 1: Disable the problematic extension
sed -i '' 's/#extension GL_OES_EGL_image_external : require/\/\/ #extension GL_OES_EGL_image_external : require  \/\/ Disabled for WebGL compatibility/g' "$SDL2_SHADER_FILE"

# Patch 2: Replace samplerExternalOES with sampler2D
sed -i '' 's/samplerExternalOES/sampler2D/g' "$SDL2_SHADER_FILE"

echo "SDL2 shaders patched successfully!"
echo "Backup saved as ${SDL2_SHADER_FILE}.backup"
echo ""
echo "Now run: rm -rf ./emsdk/upstream/emscripten/cache/build/sdl2 && make"
