#include "FBOProvider.h"
#include <algorithm>
#include <glm/common.hpp>
#include <gmpxx.h>

using namespace WallpaperEngine::Render;
using namespace WallpaperEngine::Data::Model;

FBOProvider::FBOProvider (const FBOProvider* parent) : m_parent (parent) { }

namespace {
// names from WE's table (FUN_1401e53a0). Those without an entry here (dxt, rgb565, 16-bit integer) stay 8-bit
TextureFormat formatOf (const std::string& name, const bool hdr) {
    if (name == "rgba_backbuffer" || name == "rgb_backbuffer") {
	return hdr ? TextureFormat_RGBA16161616f : TextureFormat_ARGB8888;
    }
    if (name == "rgba16161616f" || name == "rgb161616f") {
	return TextureFormat_RGBA16161616f;
    }
    if (name == "rg1616f") {
	return TextureFormat_RG1616f;
    }
    if (name == "r16f") {
	return TextureFormat_R16f;
    }
    if (name == "rg88") {
	return TextureFormat_RG88;
    }
    return name == "r8" ? TextureFormat_R8 : TextureFormat_ARGB8888;
}
} // namespace

glm::uvec2 FBOProvider::sizeFor (const FBO& base, glm::vec2 size) {
    const auto given = [] (const int value) { return value > 0 && value <= 0x1000; };
    if (given (base.width)) {
	size.x = static_cast<float> (base.width);
    }
    if (given (base.height)) {
	size.y = static_cast<float> (base.height);
    }
    if (given (base.fit)) {
	const float longSide = std::max (size.x, size.y);
	size = glm::floor (size * (std::min (longSide, static_cast<float> (base.fit)) / longSide));
    }
    return glm::uvec2 (size / base.scale);
}

std::shared_ptr<CFBO>
FBOProvider::create (const FBO& base, const uint32_t flags, const glm::vec2 size, const bool hdr) {
    const glm::uvec2 real = sizeFor (base, size);
    return this->m_fbos[base.name] = std::make_shared<CFBO> (
	       base.name, formatOf (base.format, hdr), flags, base.scale, real.x, real.y, real.x, real.y
	   );
}

std::shared_ptr<CFBO> FBOProvider::create (
    const std::string& name, TextureFormat format, uint32_t flags, float scale, glm::vec2 realSize,
    glm::vec2 textureSize, const uint32_t mipLevels
) {
    return this->m_fbos[name] = std::make_shared<CFBO> (
	       name, format, flags, scale, realSize.x, realSize.y, textureSize.x, textureSize.y, mipLevels
	   );
}

std::shared_ptr<CFBO> FBOProvider::alias (const std::string& newName, const std::string& original) {
    return this->m_fbos[newName] = this->m_fbos[original];
}

std::shared_ptr<CFBO> FBOProvider::find (const std::string& name) const {
    if (const auto it = this->m_fbos.find (name); it != this->m_fbos.end ()) {
	return it->second;
    }

    if (this->m_parent == nullptr) {
	return nullptr;
    }

    return this->m_parent->find (name);
}