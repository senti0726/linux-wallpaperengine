#pragma once

#include <memory>
#include <string>
#include <vector>

#include <GL/glew.h>
#include <glm/vec3.hpp>

#include "WallpaperEngine/Data/Model/Material.h"
#include "WallpaperEngine/Render/CObject.h"
#include "WallpaperEngine/Render/TextureProvider.h"
#include "WallpaperEngine/Scripting/ScriptableObject.h"

namespace WallpaperEngine::Render::Wallpapers {
class CScene;
}

namespace WallpaperEngine::Render::Objects {
using namespace WallpaperEngine::Data::Model;

/**
 * A standalone 3D model object ("model": "models/x/x.mdl" in scene.json).
 *
 * Draws the .mdl's first mesh straight into the scene buffer with the object's full 3D transform
 * (angles x/y/z, not only z like layers) under the scene's orthographic camera. The material is the
 * one the .mdl header names. Only WE's unlit generic4 path is reproduced (LIGHTING 0, REFLECTION 0):
 * albedo (texture 0, util/white when none) times "color", alpha times "alpha", times "brightness",
 * with the pass's blending and culling. Lit or reflective materials are drawn unlit and logged.
 * No skinning, morphing or several meshes per file. The scene buffer has no depth attachment, so
 * depthtest does nothing here: cullmode normal leaves one layer of a closed mesh, which is what a
 * thin ring needs (3354366708's orbit rings, the only ortho scene in the workshop folder with these).
 *
 * In a perspective scene every mesh of the file is a CModelPart instead: WE's own material shader (lights,
 * emissive mask) through CPass, with depth test and write as the material says.
 */
class CModelPart;

class CModel final : public Scripting::ScriptableObject {
public:
    CModel (Wallpapers::CScene& scene, const MeshObject& mesh);
    ~CModel () override;

    void setup () override;
    void render () override;
    /** false when a mesh's material is opaque ("normal" or "alphatocoverage"), WE's rule for the sorted pass */
    [[nodiscard]] bool isTransparent () const;
    /** depth only, for the shadow map: the opaque meshes, with the caller's program bound (position at 0, uv at 1) */
    void renderShadow (const glm::mat4& lightViewProjection, GLint uMatrix, GLint uAlphaTest) const;

private:
    bool loadMesh ();
    void setupPerspective ();
    void buildShader ();

    const MeshObject& m_mesh;
    MaterialUniquePtr m_material;
    const MaterialPass* m_pass = nullptr;
    std::shared_ptr<const TextureProvider> m_texture;

    std::vector<std::unique_ptr<CModelPart>> m_parts;
    bool m_valid = false;
    GLuint m_program = 0;
    GLuint m_vao = 0;
    GLuint m_vbo = 0;
    GLuint m_ebo = 0;
    GLsizei m_indexCount = 0;
    GLint m_uMVP = -1;
    GLint m_uTint = -1;
    GLint m_uTexture = -1;
    GLint m_uHasTexture = -1;
};
} // namespace WallpaperEngine::Render::Objects
