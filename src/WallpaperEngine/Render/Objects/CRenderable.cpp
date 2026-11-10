#include <cmath>
#include "CRenderable.h"

#include "WallpaperEngine/Data/Model/Material.h"
#include "WallpaperEngine/Data/Model/Object.h"
#include "WallpaperEngine/Data/Parsers/MaterialParser.h"

extern float g_Time;

using namespace WallpaperEngine;
using namespace WallpaperEngine::Render::Objects;
using namespace WallpaperEngine::Render::Objects::Effects;
using namespace WallpaperEngine::Data::Parsers;
using namespace WallpaperEngine::Data::Builders;

CRenderable::CRenderable (Wallpapers::CScene& scene, const Object& object, const Material& material) :
    CObject (scene, object), Render::FBOProvider (&scene), m_material (material) { }

void CRenderable::detectTexture () {
    if (TextureMap* textures = &(*this->m_material.passes.begin ())->textures; !textures->empty ()) {
	std::string textureName = textures->begin ()->second;

	if (textureName.find ("_rt_") == 0 || textureName.find ("_alias_") == 0) {
	    this->m_texture = this->getScene ().findFBO (textureName);
	} else {
	    this->m_texture = this->getContext ().resolveTexture (textureName);
	}
    }
}

void CRenderable::setup () {
    CObject::setup ();

    // calculate full animation time (if any)
    this->m_animationTime = 0.0f;

    for (const auto& cur : this->getTexture ()->getFrames ()) {
	this->m_animationTime += cur->frametime;
    }
}

std::shared_ptr<const TextureProvider> CRenderable::getTexture () const { return this->m_texture; }

double CRenderable::getAnimationTime () const { return this->m_animationTime; }

double CRenderable::getTextureAnimationClock () const {
    if (!this->m_textureAnimationPlaying) {
	return this->m_textureAnimationHeld;
    }

    return static_cast<double> (g_Time) - this->m_textureAnimationOffset;
}

uint32_t CRenderable::getTextureAnimationFrameCount () const {
    return this->m_texture == nullptr ? 0 : static_cast<uint32_t> (this->m_texture->getFrames ().size ());
}

uint32_t CRenderable::getTextureAnimationFrame () const {
    if (this->m_texture == nullptr || this->m_animationTime <= 0.0) {
	return 0;
    }

    // the same walk CPass does to pick the frame it draws
    double time = fmod (this->getTextureAnimationClock (), this->m_animationTime);
    uint32_t index = 0;

    for (const auto& frame : this->m_texture->getFrames ()) {
	time -= frame->frametime;

	if (time <= 0.0) {
	    return index;
	}

	index++;
    }

    return index > 0 ? index - 1 : 0;
}

void CRenderable::playTextureAnimation () {
    if (this->m_textureAnimationPlaying) {
	return;
    }

    this->m_textureAnimationOffset = static_cast<double> (g_Time) - this->m_textureAnimationHeld;
    this->m_textureAnimationPlaying = true;
}

void CRenderable::stopTextureAnimation () {
    this->m_textureAnimationPlaying = false;
    this->m_textureAnimationHeld = 0.0;
}

void CRenderable::pauseTextureAnimation () {
    if (!this->m_textureAnimationPlaying) {
	return;
    }

    this->m_textureAnimationHeld = this->getTextureAnimationClock ();
    this->m_textureAnimationPlaying = false;
}

void CRenderable::setTextureAnimationFrame (uint32_t frame) {
    if (this->m_texture == nullptr) {
	return;
    }

    // the clock value half way into that frame, so rounding cannot land on its neighbour
    double start = 0.0;
    uint32_t index = 0;

    for (const auto& cur : this->m_texture->getFrames ()) {
	if (index++ == frame) {
	    start += cur->frametime / 2.0;
	    break;
	}

	start += cur->frametime;
    }

    if (this->m_textureAnimationPlaying) {
	this->m_textureAnimationOffset = static_cast<double> (g_Time) - start;
    } else {
	this->m_textureAnimationHeld = start;
    }
}
