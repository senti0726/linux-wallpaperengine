#pragma once

#include <memory>
#include <string>
#include <vector>

#include <GL/glew.h>
#include <glm/vec3.hpp>

#include "WallpaperEngine/Data/Model/Material.h"
#include "WallpaperEngine/Render/CObject.h"
#include "WallpaperEngine/Render/Objects/ModelSkeleton.h"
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
 * Every mesh of the file is a CModelPart: WE's own material shader (lights, emissive mask) through CPass, with the
 * object's full 3D transform. In an orthographic scene a model with "perspective" is seen by the same camera as
 * perspective particles ("perspectiveoverridefov"), any other by the flat one; that scene's buffer has no depth
 * attachment, so depthtest does nothing there and models cover each other in scene order. Skinned meshes are posed by the object's
 * animation layers (ModelSkeleton). No morphing.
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
    /** depth only, for the shadow map: the opaque meshes, with the caller's program bound (position at 0, uv at 1,
     *  bone indices at 2, weights at 3) */
    void renderShadow (
	const glm::mat4& lightViewProjection, GLint uMatrix, GLint uAlphaTest, GLint uSkinned, GLint uBones
    ) const;

    /** the same names as CImage's: thisLayer.getAnimationLayer () drives puppets and models alike */
    [[nodiscard]] const MeshObject& getMesh () const { return m_mesh; }
    [[nodiscard]] size_t getPuppetLayerCount () const { return m_mesh.animationLayers.size (); }
    /** an attachment point (MDAT) of the model at the current scene time, in the model's own space */
    [[nodiscard]] std::optional<glm::mat4> attachmentPoint (const std::string& name) const;
    [[nodiscard]] uint32_t getPuppetLayerFrameCount (size_t index) const;
    [[nodiscard]] float getPuppetLayerFrame (size_t index) const;
    [[nodiscard]] bool isPuppetLayerPlaying (size_t index) const;
    void setPuppetLayerFrame (size_t index, float frame);
    void playPuppetLayer (size_t index);
    void pausePuppetLayer (size_t index);
    void stopPuppetLayer (size_t index);

private:
    /** the animation id of a layer the object has */
    [[nodiscard]] uint32_t layerAnimation (size_t index) const;
    void loadMeshes ();
    void updateSkeleton () const;

    const MeshObject& m_mesh;
    /** before m_parts: their passes point at its bones */
    std::unique_ptr<ModelSkeleton> m_skeleton;
    std::vector<std::unique_ptr<CModelPart>> m_parts;
};
} // namespace WallpaperEngine::Render::Objects
