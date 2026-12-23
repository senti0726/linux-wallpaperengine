#pragma once

#include <glm/vec2.hpp>

#include "CFBO.h"
#include "WallpaperEngine/Data/Model/Effect.h"

namespace WallpaperEngine::Render {
using namespace WallpaperEngine::Data::Model;

class FBOProvider {
public:
    explicit FBOProvider (const FBOProvider* parent);

    /** an effect's buffer for a layer of this size, "hdr": the scene's framebuffers are half float */
    std::shared_ptr<CFBO> create (const FBO& base, uint32_t flags, glm::vec2 size, bool hdr);
    /** WE's size for it (FUN_1401ea500): width and height, then fit, then scale */
    static glm::uvec2 sizeFor (const FBO& base, glm::vec2 size);
    std::shared_ptr<CFBO> create (
	const std::string& name, TextureFormat format, uint32_t flags, float scale, glm::vec2 realSize,
	glm::vec2 textureSize, uint32_t mipLevels = 1
    );
    std::shared_ptr<CFBO> alias (const std::string& newName, const std::string& original);
    /** make another provider's buffer answer to this name here */
    void share (const std::string& name, std::shared_ptr<CFBO> fbo) { this->m_fbos[name] = std::move (fbo); }
    [[nodiscard]] std::shared_ptr<CFBO> find (const std::string& name) const;

private:
    const FBOProvider* m_parent;
    std::map<std::string, std::shared_ptr<CFBO>> m_fbos = {};
};
}
