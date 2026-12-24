#include "CObject.h"

#include <cmath>

#include <glm/gtc/matrix_transform.hpp>

#include <utility>

#include "WallpaperEngine/Data/Model/Object.h"
#include "WallpaperEngine/Application/ApplicationContext.h"
#include "WallpaperEngine/Application/WallpaperApplication.h"
#include "WallpaperEngine/Data/Model/UserSetting.h"
#include "WallpaperEngine/Data/Model/Wallpaper.h"
#include "WallpaperEngine/Logging/Log.h"
#include "WallpaperEngine/Render/CFBO.h"
#include "WallpaperEngine/Render/Objects/CImage.h"
#include "WallpaperEngine/Render/Objects/CModel.h"

using namespace WallpaperEngine;
using namespace WallpaperEngine::Render;
using namespace WallpaperEngine::Render::Wallpapers;

namespace {
// angles are already in radians in scene.json — see CParticle.cpp
glm::vec3 nodeAngles (const Object& object) {
    if (object.is<Image> ()) {
	return object.as<Image> ()->angles->value->getVec3 ();
    }
    return object.groupAngles->value->getVec3 ();
}

// things that turn in 3D themselves (CModel/CParticle rotate by their own x and y)
bool isFlat (const Object& object) {
    return !object.is<MeshObject> () && !object.is<Particle> () && !object.is<Light> () && !object.is<SceneCamera> ()
	&& !object.is<Sound> ();
}

// WE world (y up, z toward the camera): turn x first, then y, then z, as CModel does
glm::mat3 linearOf (const glm::vec3& angles, const glm::vec3& scale) {
    glm::mat4 m = glm::rotate (glm::mat4 (1.0f), angles.z, glm::vec3 (0.0f, 0.0f, 1.0f));
    m = glm::rotate (m, angles.y, glm::vec3 (0.0f, 1.0f, 0.0f));
    m = glm::rotate (m, angles.x, glm::vec3 (1.0f, 0.0f, 0.0f));
    return glm::mat3 (m) * glm::mat3 (glm::scale (glm::mat4 (1.0f), scale));
}
} // namespace

CObject::CObject (Wallpapers::CScene& scene, const Object& object) :
    Helpers::ContextAware (scene), m_scene (scene), m_object (object) { }

CObject::ResolvedTransform CObject::localTransform (const Object& object) {
    glm::vec3 origin = object.origin->value->getVec3 ();
    glm::vec3 scale = glm::vec3 (1.0f);
    float angle = 0.0f;

    if (object.is<Image> ()) {
	const auto* image = object.as<Image> ();
	scale = image->scale->value->getVec3 ();
	angle = image->angles->value->getVec3 ().z;
    } else if (object.is<Text> ()) {
	// the same "scale" as TextData::scale, but this is the copy a script drives: ScriptableObject
	// registers "scale" to it first, and CText's own registration of TextData::scale is then a no-op.
	// 3326873240's clock, date and weekday scale with the music this way
	scale = object.groupScale->value->getVec3 ();
	angle = object.groupAngles->value->getVec3 ().z;
    } else {
	scale = object.groupScale->value->getVec3 ();
	angle = object.groupAngles->value->getVec3 ().z;
    }

    return { origin, scale, angle };
}

CObject::ResolvedTransform CObject::resolveTransform (const Object& object) const {
    constexpr int kMaxParentDepth = 32;

    // Walk up the parent chain leaf-first, bounded by kMaxParentDepth to guard
    // against cycles. chain[0] is the requested object; the last entry is the root.
    const Object* chain[kMaxParentDepth + 1];
    int count = 0;
    const Object* current = &object;
    chain[count++] = current;

    while (current->parent.has_value ()) {
	if (count > kMaxParentDepth) {
	    sLog.error ("Parent transform chain is too deep; possible cycle at object id=", current->id);
	    break;
	}
	const auto* parentObject = this->getScene ().getObject (current->parent.value ());
	if (parentObject == nullptr) {
	    break;
	}
	current = &parentObject->getObject ();
	chain[count++] = current;
    }

    // Accumulate top-down: the root's local transform is already its resolved
    // transform, then fold each child onto its already-resolved parent.
    ResolvedTransform resolved = localTransform (*chain[count - 1]);

    // WE with camera parallax on places every layer at centre + (origin - centre) * (1 + depth * amount),
    // independent of the mouse. Measured on 3233141951 against an OBS recording of WE (parallax on):
    // bow (depth 1.4), mask group (1.4), body (1.6), hair/head (1.3) and the sword (2.8, 3.2) all land
    // within a few px of it, at unchanged size. Children inherit it through their root.
    // WE's draw loop only translates when the scene's cameraparallax bit is set (+0xe0 & 0x100), and
    // scenes tie it to a user property (3448877775's hrbigb3): off means raw origins, flag or not.
    if (this->getContext ().getApp ().getContext ().settings.mouse.parallaxRest
	&& this->getScene ().getScene ().camera.parallax.enabled->value->getBool ()
	&& chain[count - 1]->baseParallaxDepth != nullptr && !chain[count - 1]->is<SceneCamera> ()) {
	const float amount = this->getScene ().getScene ().camera.parallax.amount->value->getFloat ();
	const glm::vec2 depth = chain[count - 1]->baseParallaxDepth->value->getVec2 ();
	// WE's rest point moves with the camera object (scene +0x340 = canvas centre + camera position)
	const glm::vec2 centre = glm::vec2 (this->getScene ().getWidth () / 2.0f, this->getScene ().getHeight () / 2.0f)
	    + this->getScene ().getCamera ().getViewPosition ();
	resolved.origin.x = centre.x + (resolved.origin.x - centre.x) * (1.0f + depth.x * amount);
	resolved.origin.y = centre.y + (resolved.origin.y - centre.y) * (1.0f + depth.y * amount);
    }
    // X and Y angles tip a flat layer out of the screen plane; through the orthographic 2D camera that
    // shortens it, and at 90 degrees it is edge-on and gone (3078285611's media box: its scripts turn it
    // to 90 on X while nothing plays, and WE shows nothing there). The 2D walk below can't hold a tilt, so
    // when one is in the chain the whole chain is composed as 3D matrices and the layer takes the 2D
    // scale and turn the camera sees (shear dropped). A tilt is undone by a child turning back:
    // 3219908811's 554 has x -20 under 386's +20 and is flat again; per-node cos squashed it twice.
    // Models and particles turn in 3D themselves and keep the 2D walk.
    // WPE_TILT3D=0 keeps the 2D walk (for A/B)
    static const bool kTilt3D = [] { const char* e = getenv ("WPE_TILT3D"); return !(e && *e == '0'); }();
    bool tilted = false;
    if (kTilt3D && isFlat (object)) {
	for (int i = 0; i < count; ++i) {
	    const glm::vec3 a = nodeAngles (*chain[i]);
	    tilted = tilted || a.x != 0.0f || a.y != 0.0f;
	}
    }
    const bool useMatrix = tilted || count > 1;
    glm::mat3 linear (1.0f);
    float angleSum = resolved.angle;
    if (useMatrix) {
	const glm::vec3 rootAngles = tilted
	    ? glm::vec3 (glm::vec2 (nodeAngles (*chain[count - 1])), resolved.angle)
	    : glm::vec3 (0.0f, 0.0f, resolved.angle);
	linear = linearOf (rootAngles, resolved.scale);
    }
    for (int i = count - 2; i >= 0; --i) {
	ResolvedTransform local = localTransform (*chain[i]);
	// "attachment": the parent puppet's MDAT point acts as one more parent between the puppet and
	// the object, scale and turn included (WE FUN_140176de0 with FUN_140263490: parent * bone * point *
	// child, the bind pose is not taken out). 3351179520's head grows with its bone. 3363252053's head
	// (object 4350, origin +1297, +221 on bone 4) lands on the neck this way, as in WE; without the
	// point it hung ~900 px to the right of her
	if (chain[i]->attachment.has_value ()) {
	    const auto* parent = dynamic_cast<const Objects::CImage*> (this->getScene ().getObject (chain[i]->parent.value ()));
	    if (const auto point = parent != nullptr ? parent->puppetAttachment (*chain[i]->attachment) : std::nullopt) {
		resolved.origin += linear * glm::vec3 ((*point)[3]);
		linear = linear * glm::mat3 (*point);
		angleSum += std::atan2 ((*point)[0][1], (*point)[0][0]);
	    }
	}
	// Compose parent chains as matrices (matching WE FUN_140176de0): multiplying scales and adding
	// angles separately fails when a parent has non-uniform scale and a descendant is rotated
	// (3653641024's matte bar 2771 landed on screen at x=100..144 instead of off the right edge).
	const glm::vec3 localAngles = tilted
	    ? glm::vec3 (glm::vec2 (nodeAngles (*chain[i])), local.angle)
	    : glm::vec3 (0.0f, 0.0f, local.angle);
	resolved.origin += linear * local.origin;
	linear = linear * linearOf (localAngles, local.scale);
	angleSum += local.angle;
    }

    if (useMatrix) {
	const glm::vec2 col0 (linear[0]);
	const glm::vec2 col1 (linear[1]);
	const float sx = glm::length (col0);
	if (sx > 0.0f) {
	    resolved.angle = std::atan2 (col0.y, col0.x);
	    resolved.scale.x = sx;
	    resolved.scale.y = (col0.x * col1.y - col0.y * col1.x) / sx;
	    // (angle + pi, -sx, -sy) is the same 2D linear map; pick the branch closer to the naive
	    // angle sum so unrotated negative-scale flips (3629379075's mirrored widget) keep angle = 0.
	    if (!tilted && std::cos (resolved.angle - angleSum) < 0.0f) {
		resolved.angle = std::atan2 (-col0.y, -col0.x);
		resolved.scale.x = -resolved.scale.x;
		resolved.scale.y = -resolved.scale.y;
	    }
	} else if (const float sy = glm::length (col1); sy > 0.0f) {
	    resolved.angle = std::atan2 (-col1.x, col1.y);
	    resolved.scale.x = 0.0f;
	    resolved.scale.y = sy;
	    if (!tilted && std::cos (resolved.angle - angleSum) < 0.0f) {
		resolved.angle = std::atan2 (col1.x, -col1.y);
		resolved.scale.y = -resolved.scale.y;
	    }
	} else {
	    resolved.angle = angleSum;
	    resolved.scale.x = 0.0f;
	    resolved.scale.y = 0.0f;
	}
	resolved.scale.z = tilted ? glm::length (linear[2]) : linear[2].z;
    }

    return resolved;
}

glm::mat4 CObject::worldMatrix (const Object& object) const {
    glm::mat4 world (1.0f);
    const Object* current = &object;
    for (int depth = 0; current != nullptr && depth <= 32; depth++) {
	const ResolvedTransform local = localTransform (*current);
	glm::mat4 node = glm::mat4 (linearOf (nodeAngles (*current), local.scale));
	node[3] = glm::vec4 (local.origin, 1.0f);
	world = node * world;
	const CObject* parent = current->parent.has_value () ? this->getScene ().getObject (*current->parent) : nullptr;
	// "attachment": a point on a bone of the parent stands between the two, as in resolveTransform.
	// 3696819731's pilot, wing trails and jet flames hang on their models this way, 3708206626's whole sky and sun
	if (current->attachment.has_value () && parent != nullptr) {
	    const auto* model = dynamic_cast<const Objects::CModel*> (parent);
	    const auto* image = dynamic_cast<const Objects::CImage*> (parent);
	    const auto point = model != nullptr ? model->attachmentPoint (*current->attachment)
		: image != nullptr		? image->puppetAttachment (*current->attachment)
						: std::nullopt;
	    if (point.has_value ()) {
		world = *point * world;
	    }
	}
	current = parent != nullptr ? &parent->getObject () : nullptr;
    }
    return world;
}

glm::mat4 CObject::worldMatrixYDown (const Object& object) const {
    const glm::mat4 flip = glm::scale (glm::mat4 (1.0f), { 1.0f, -1.0f, 1.0f });
    return flip * this->worldMatrix (object) * flip;
}

void CObject::setup () { }
void CObject::render () { }

void CObject::renderInto (
    const std::shared_ptr<const CFBO>& fbo, const glm::mat4& toTarget, const bool writeAlpha
) {
    this->m_redirectFBO = fbo;
    this->m_redirectToTarget = toTarget;
    this->m_redirectAlpha = writeAlpha;
    this->render ();
    this->m_redirectFBO = nullptr;
}

void CObject::beginRedirectedDraw (const bool writeAlpha) {
    glColorMask (true, true, true, writeAlpha);
    if (writeAlpha) {
	glBlendEquationSeparate (GL_FUNC_ADD, GL_MAX);
    }
}

void CObject::endRedirectedDraw () {
    glColorMask (true, true, true, true);
    glBlendEquation (GL_FUNC_ADD);
}

Wallpapers::CScene& CObject::getScene () const { return this->m_scene; }

const AssetLocator& CObject::getAssetLocator () const { return this->getScene ().getAssetLocator (); }

int CObject::getId () const { return this->m_object.id; }

const Object& CObject::getObject () const { return this->m_object; }