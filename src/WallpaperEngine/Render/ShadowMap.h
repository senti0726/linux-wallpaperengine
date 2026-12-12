#pragma once

namespace WallpaperEngine::Render {
/** side of one cascade of the directional shadow map, in texels */
constexpr int SHADOW_MAP_SIZE = 2048;
/** texture unit it stays bound to; the passes use 0 to 7 */
constexpr int SHADOW_MAP_UNIT = 15;
} // namespace WallpaperEngine::Render
