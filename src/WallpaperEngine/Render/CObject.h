#pragma once

#include <memory>
#include <string>

#include <glm/glm.hpp>

#include "WallpaperEngine/Render/Helpers/ContextAware.h"

#include "WallpaperEngine/Render/Wallpapers/CScene.h"

namespace WallpaperEngine::Render::Wallpapers {
class CScene;
}

namespace WallpaperEngine::Render {
class CFBO;

class CObject : public Helpers::ContextAware, public TypeCaster {
public:
    CObject (Wallpapers::CScene& scene, const Object& object);
    virtual ~CObject () override = default;

    virtual void setup ();
    virtual void render ();

    /**
     * Draws into a compose layer's buffer instead of the scene. toTarget maps screen clip space to that buffer,
     * writeAlpha blends the alpha channel with MAX (the buffer starts cleared) instead of leaving it alone
     */
    void renderInto (const std::shared_ptr<const CFBO>& fbo, const glm::mat4& toTarget, bool writeAlpha);

    [[nodiscard]] Wallpapers::CScene& getScene () const;
    [[nodiscard]] const AssetLocator& getAssetLocator () const;
    [[nodiscard]] int getId () const;
    [[nodiscard]] const Object& getObject () const;

    struct ResolvedTransform {
	glm::vec3 origin;
	glm::vec3 scale;
	float angle;
    };

    /**
     * Resolves the object's transform (origin/scale/angle) by walking the parent chain.
     */
    [[nodiscard]] ResolvedTransform resolveTransform (const Object& object) const;

    /**
     * Perspective scenes: object space to WE world (y up), the whole parent chain in 3D
     */
    [[nodiscard]] glm::mat4 worldMatrix (const Object& object) const;
    /**
     * Perspective scenes: worldMatrix for what is built y down around its own origin (text, quads, particles),
     * into the fork's y-down world
     */
    [[nodiscard]] glm::mat4 worldMatrixYDown (const Object& object) const;

    /**
     * Computes the object's own transform (origin/scale/angle) without walking the
     * parent chain. Used as the per-node step of resolveTransform.
     */
    [[nodiscard]] static ResolvedTransform localTransform (const Object& object);

protected:
    /** what renderInto () was given, null outside of it */
    std::shared_ptr<const CFBO> m_redirectFBO = nullptr;
    glm::mat4 m_redirectToTarget = glm::mat4 (1.0f);
    bool m_redirectAlpha = false;

    /** colour mask and blend equation for a draw into a compose layer's buffer */
    static void beginRedirectedDraw (bool writeAlpha);
    static void endRedirectedDraw ();

private:
    Wallpapers::CScene& m_scene;
    const Object& m_object;
};
} // namespace WallpaperEngine::Render