#include "CObject.h"

#include <cmath>

#include <utility>

#include "WallpaperEngine/Data/Model/Object.h"
#include "WallpaperEngine/Application/ApplicationContext.h"
#include "WallpaperEngine/Application/WallpaperApplication.h"
#include "WallpaperEngine/Data/Model/UserSetting.h"
#include "WallpaperEngine/Data/Model/Wallpaper.h"
#include "WallpaperEngine/Logging/Log.h"
#include "WallpaperEngine/Render/Objects/CImage.h"

using namespace WallpaperEngine;
using namespace WallpaperEngine::Render;
using namespace WallpaperEngine::Render::Wallpapers;

namespace {
// angles are already in radians in scene.json — see CParticle.cpp
glm::vec2 rotateVec2 (const glm::vec2& value, const float angle) {
    const float cosAngle = std::cos (angle);
    const float sinAngle = std::sin (angle);
    return { value.x * cosAngle - value.y * sinAngle, value.x * sinAngle + value.y * cosAngle };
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

    // X and Y angles tip the flat layer out of the screen plane. Seen through the orthographic 2D camera that
    // shortens it to cos (angle) on the other axis (negative: its mirrored back), and at 90 degrees it is
    // edge-on and gone. Dropped, 3078285611's media box (scripts turn it to 90 on X while nothing plays) sat
    // in the corner where WE shows nothing. Exact for one tipped axis; with both it ignores the shear.
    // Flat things only: models and particles turn in 3D themselves (CModel/CParticle rotate by x and y)
    // OPT-IN (WPE_XY_FOLD=1) until verified: it hides 3078285611's box as WE does, but 3219908811's vinyl
    // group (x 20 degrees) scored slightly closer to WE without it (DECISIONS 2026-12-09 "console writable")
    static const bool kFoldOn = [] { const char* e = getenv ("WPE_XY_FOLD"); return e && *e == '1'; }();
    if (kFoldOn && !object.is<MeshObject> () && !object.is<Particle> () && !object.is<Light> () && !object.is<SceneCamera> ()
	&& !object.is<Sound> ()) {
	const glm::vec3 angles = object.is<Image> () ? object.as<Image> ()->angles->value->getVec3 ()
						     : object.groupAngles->value->getVec3 ();
	scale.x *= std::cos (angles.y);
	scale.y *= std::cos (angles.x);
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
    for (int i = count - 2; i >= 0; --i) {
	ResolvedTransform local = localTransform (*chain[i]);
	// "attachment": the parent puppet's MDAT point acts as one more parent between the puppet and
	// the object: its origin is an offset from that point, turned with the bone. 3363252053's head
	// (object 4350, origin +1297, +221 on bone 4) lands on the neck this way, as in WE; without the
	// point it hung ~900 px to the right of her
	if (chain[i]->attachment.has_value ()) {
	    const auto* parent = dynamic_cast<const Objects::CImage*> (this->getScene ().getObject (chain[i]->parent.value ()));
	    if (const auto point = parent != nullptr ? parent->puppetAttachment (*chain[i]->attachment) : std::nullopt) {
		const glm::vec2 offset = rotateVec2 ({ local.origin.x, local.origin.y }, point->second);
		local.origin.x = point->first.x + offset.x;
		local.origin.y = point->first.y + offset.y;
		local.angle += point->second;
	    }
	}
	const glm::vec2 offset
	    = rotateVec2 ({ local.origin.x * resolved.scale.x, local.origin.y * resolved.scale.y }, resolved.angle);
	local.origin.x = resolved.origin.x + offset.x;
	local.origin.y = resolved.origin.y + offset.y;
	local.origin.z = resolved.origin.z + local.origin.z * resolved.scale.z;
	resolved = { local.origin, local.scale * resolved.scale, local.angle + resolved.angle };
    }

    return resolved;
}

void CObject::setup () { }
void CObject::render () { }

Wallpapers::CScene& CObject::getScene () const { return this->m_scene; }

const AssetLocator& CObject::getAssetLocator () const { return this->getScene ().getAssetLocator (); }

int CObject::getId () const { return this->m_object.id; }

const Object& CObject::getObject () const { return this->m_object; }