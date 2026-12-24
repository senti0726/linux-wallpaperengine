#pragma once

#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include "WallpaperEngine/Render/CObject.h"
#include "WallpaperEngine/Scripting/ScriptableObject.h"

namespace WallpaperEngine::Render::Objects {
using namespace WallpaperEngine::Data::Model;

/**
 * A scene light. Draws nothing: each frame CScene packs every light into the g_LPoint_* / g_LSpot_* /
 * g_LTube_* / g_LDirectional_* uniform arrays the lit materials read (WE's generated PerformLighting_V1,
 * or the LIGHTS_* loops of the older generic*3 shaders)
 */
class CLight final : virtual public CObject, public Scripting::ScriptableObject {
public:
    enum Kind { Point, Spot, Tube, Directional };

    CLight (Wallpapers::CScene& scene, const Light& light);

    [[nodiscard]] Kind getKind () const { return this->m_kind; }
    [[nodiscard]] const Light& getLight () const { return this->m_light; }
    [[nodiscard]] bool isVisible () const;
    /** world position (parent chain applied) */
    [[nodiscard]] glm::vec3 getWorldOrigin () const;
    /** unit direction the light points along, world space (spot / directional) */
    [[nodiscard]] glm::vec3 getWorldDirection () const;
    /** the far end of a tube light, world space */
    [[nodiscard]] glm::vec3 getWorldTubeEnd () const;
    /** colour * intensity */
    [[nodiscard]] glm::vec3 getRadiance () const;
    [[nodiscard]] float getRadius () const;
    [[nodiscard]] float getExponent () const;
    [[nodiscard]] float getInnerCone () const;
    [[nodiscard]] float getOuterCone () const;

    static Kind kindOf (const std::string& light);

private:
    const Light& m_light;
    Kind m_kind;
};
} // namespace WallpaperEngine::Render::Objects
