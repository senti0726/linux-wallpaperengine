#include "CLight.h"

#include <cstdlib>

#include <glm/gtc/matrix_transform.hpp>

#include "WallpaperEngine/Data/Model/DynamicValue.h"
#include "WallpaperEngine/Data/Model/UserSetting.h"
#include "WallpaperEngine/Render/Wallpapers/CScene.h"

using namespace WallpaperEngine::Render;
using namespace WallpaperEngine::Render::Objects;

namespace {
float envFloat (const char* name, float fallback) {
    const char* v = std::getenv (name);
    return v != nullptr && *v != '\0' ? std::strtof (v, nullptr) : fallback;
}
} // namespace

CLight::Kind CLight::kindOf (const std::string& light) {
    if (light == "spot" || light == "lspot") {
	return Spot;
    }
    if (light == "tube" || light == "ltube") {
	return Tube;
    }
    if (light == "directional" || light == "ldirectional") {
	return Directional;
    }
    return Point;
}

CLight::CLight (Wallpapers::CScene& scene, const Light& light) :
    CObject (scene, light), ScriptableObject (scene, light), m_light (light), m_kind (kindOf (light.light)) {
    // origin, angles and visible are the base's (ScriptableObject); these are the light's own script/timeline targets
    this->registerProperty ("color", *light.color->value);
    this->registerProperty ("intensity", *light.intensity->value);
    this->registerProperty ("radius", *light.radius->value);
    this->registerProperty ("exponent", *light.exponent->value);
    this->registerProperty ("innercone", *light.innercone->value);
    this->registerProperty ("outercone", *light.outercone->value);
    this->registerProperty ("controlpoint", *light.controlpoint->value);
}

bool CLight::isVisible () const {
    // a hidden parent hides its children, as for images
    const Object* current = &this->m_light;
    for (int depth = 0; current != nullptr && depth < 32; depth++) {
	if (!current->groupVisible->value->getBool ()) {
	    return false;
	}
	if (!current->parent.has_value ()) {
	    break;
	}
	const auto* parent = this->getScene ().getObject (current->parent.value ());
	current = parent != nullptr ? &parent->getObject () : nullptr;
    }
    return true;
}

glm::vec3 CLight::getWorldOrigin () const {
    if (this->getScene ().getScene ().camera.projection.isPerspective) {
	return glm::vec3 (this->worldMatrix (this->m_light)[3]);
    }
    // parent chain the way images take it (2D: origin, scale, z rotation); z (height above the image plane)
    // stays the light's own
    const glm::vec3 own = this->m_light.origin->value->getVec3 ();
    if (!this->m_light.parent.has_value ()) {
	return own;
    }
    const auto resolved = this->resolveTransform (this->m_light);
    return { resolved.origin.x, resolved.origin.y, own.z };
}

glm::vec3 CLight::getWorldDirection () const {
    // UNFITTED (spot/directional): WE angles are radians (x, y, z); the light points along its local +x until a
    // real-WE still says otherwise. Experiment knob: WPE_LIGHT_FWD = 0/1/2 picks +x/+y/-z as the forward axis
    glm::vec3 angles = this->m_light.groupAngles->value->getVec3 ();
    const Object* current = &this->m_light;
    for (int depth = 0; current->parent.has_value () && depth < 32; depth++) {
	const auto* parent = this->getScene ().getObject (current->parent.value ());
	if (parent == nullptr) {
	    break;
	}
	current = &parent->getObject ();
	angles += current->groupAngles->value->getVec3 ();
    }
    glm::mat4 rot (1.0f);
    if (this->getScene ().getScene ().camera.projection.isPerspective) {
	rot = this->worldMatrix (this->m_light);
    } else {
	rot = glm::rotate (rot, angles.z, glm::vec3 (0, 0, 1));
	rot = glm::rotate (rot, angles.y, glm::vec3 (0, 1, 0));
	rot = glm::rotate (rot, angles.x, glm::vec3 (1, 0, 0));
    }
    static const int fwd = static_cast<int> (envFloat ("WPE_LIGHT_FWD", 0));
    const glm::vec4 forward = fwd == 1 ? glm::vec4 (0, 1, 0, 0) : fwd == 2 ? glm::vec4 (0, 0, -1, 0) : glm::vec4 (1, 0, 0, 0);
    return glm::normalize (glm::vec3 (rot * forward));
}

glm::vec3 CLight::getWorldTubeEnd () const {
    const glm::vec3 point = this->m_light.controlpoint->value->getVec3 ();
    if (this->getScene ().getScene ().camera.projection.isPerspective) {
	// all of the own matrix, scale and angles included: 3708206626's street lamps, still 6.8 -> 0.3 against WE
	return glm::vec3 (this->worldMatrix (this->m_light) * glm::vec4 (point, 1.0f));
    }
    const auto resolved = this->resolveTransform (this->m_light);
    const glm::vec2 flat = glm::vec2 (point) * glm::vec2 (resolved.scale);
    const float c = glm::cos (resolved.angle), s = glm::sin (resolved.angle);
    return this->getWorldOrigin ()
	+ glm::vec3 (c * flat.x - s * flat.y, s * flat.x + c * flat.y, point.z * resolved.scale.z);
}

glm::vec3 CLight::getRadiance () const {
    // colour x intensity, no extra scale: fitted for point lights on 3444010160 against a Windows WE still
    // (lit-area error 13.6 at x1, 16.7 at x1.5, 26.4 at x0.5; dotfiles docs/wallpaper/DECISIONS.md 2026-11-22)
    return this->m_light.color->value->getVec3 () * this->m_light.intensity->value->getFloat ();
}

float CLight::getRadius () const { return this->m_light.radius->value->getFloat (); }
float CLight::getExponent () const { return this->m_light.exponent->value->getFloat (); }
float CLight::getInnerCone () const { return this->m_light.innercone->value->getFloat (); }
float CLight::getOuterCone () const { return this->m_light.outercone->value->getFloat (); }
