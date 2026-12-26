#!/usr/bin/env bash
# Source in the validation step only. The bundled MoltenVK driver on its own
# cannot enumerate the Khronos validation layer.
set -euo pipefail
brew install vulkan-loader vulkan-validationlayers
SDL_VULKAN_LIBRARY="$(brew --prefix vulkan-loader)/lib/libvulkan.1.dylib"
layer_prefix="$(brew --prefix vulkan-validationlayers)"
VK_LAYER_PATH="$PWD/.tmp/openq4-vulkan-layers"
VK_DRIVER_FILES="$PWD/.tmp/openq4-moltenvk.json"
export SDL_VULKAN_LIBRARY VK_LAYER_PATH VK_DRIVER_FILES
test -f "$SDL_VULKAN_LIBRARY"
test -f .install/libMoltenVK.dylib
mkdir -p "$VK_LAYER_PATH"
# A bare dylib name in the Homebrew manifest can enumerate successfully
# but fail to load from the app's working directory. Pin the matching bottle.
manifest="$layer_prefix/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json"
library="$(jq -er '.layer.library_path' "$manifest")"
library="$layer_prefix/lib/${library##*/}"
test -f "$library"
jq --arg library "$library" '.layer.library_path=$library' "$manifest" > "$VK_LAYER_PATH/${manifest##*/}"
export VK_LOADER_DEBUG=error,warn
# Match MoltenVK 1.4.1's ICD manifest, using our verified staged copy.
jq -n --arg driver "$PWD/.install/libMoltenVK.dylib" \
  '{file_format_version:"1.0.0", ICD:{library_path:$driver,api_version:"1.4.0",is_portability_driver:true}}' > "$VK_DRIVER_FILES"
