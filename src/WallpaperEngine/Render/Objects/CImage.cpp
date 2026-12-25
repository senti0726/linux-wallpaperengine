#include "CImage.h"

#include "CRenderable.h"
#include "ModelSkeleton.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <optional>
#include <sstream>
#include <utility>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/rotate_vector.hpp>
#undef GLM_ENABLE_EXPERIMENTAL

#include "WallpaperEngine/Data/Model/DynamicValue.h"
#include "WallpaperEngine/Data/Model/Material.h"
#include "WallpaperEngine/Data/Model/Object.h"
#include "WallpaperEngine/Data/Model/UserSetting.h"
#include "WallpaperEngine/Data/Parsers/MaterialParser.h"
#include "WallpaperEngine/Data/Utils/BinaryReader.h"
#include "WallpaperEngine/Data/Utils/MemoryStream.h"
#include "WallpaperEngine/Logging/Log.h"
#include "WallpaperEngine/Render/CTexture.h"

using namespace WallpaperEngine;
using namespace WallpaperEngine::Render::Objects;
using namespace WallpaperEngine::Render::Objects::Effects;
using namespace WallpaperEngine::Data::Parsers;
using namespace WallpaperEngine::Data::Builders;
using namespace WallpaperEngine::Data::Utils;

namespace {
/** shown now, or a script may show it later (3151551777's "Night (Cycle)": saved false, returns shared.shownight) */
bool canShowEffect (const ImageEffect& effect) {
    return effect.visible->value->getBool () || effect.visible->value->getScriptSource ().has_value ();
}

bool isMagentaNeonTint (const glm::vec3& color) { return color.r > 0.55f && color.g < 0.25f && color.b > 0.45f; }

std::optional<glm::vec3> findMagentaCompositeTint (const Image& image, const std::vector<int>& skippedEffectIds) {
    for (const auto& effect : image.effects) {
	if (std::find (skippedEffectIds.begin (), skippedEffectIds.end (), static_cast<int> (effect->id))
	    != skippedEffectIds.end ()) {
	    continue;
	}
	if (!effect->visible->value->getBool ()) {
	    continue;
	}

	for (const auto& passOverride : effect->passOverrides) {
	    const auto compositeCombo = passOverride->combos.find ("COMPOSITE");
	    if (compositeCombo == passOverride->combos.end () || compositeCombo->second != 2) {
		continue;
	    }

	    const auto compositeColor = passOverride->constants.find ("compositecolor");
	    if (compositeColor == passOverride->constants.end () || compositeColor->second == nullptr
		|| compositeColor->second->value == nullptr) {
		continue;
	    }

	    const auto tint = compositeColor->second->value->getVec3 ();
	    if (isMagentaNeonTint (tint)) {
		return tint;
	    }
	}
    }

    return std::nullopt;
}

struct PuppetMeshBlock {
    size_t headerOffset = 0;
    uint32_t vertexBytes = 0;
    uint32_t indexBytes = 0;
};

struct PuppetVertexLayout {
    size_t stride = 0;
    std::optional<size_t> boneIndexOffset = std::nullopt;
    size_t uvOffset = 0;
};

/**
 * The mesh block starts with a vertex format mask, and the mask, not the MDLV version, sets
 * the layout: position (0x1, 12 bytes), normal (0x2, 12), tangent (0x4, 16), then bone
 * indices + weights (0x01800000, 16 + 16), then uv (0x8, 8). Checked on every puppet in the
 * workshop folder (MDLV0013/16/17/19/21/23): 0x0180000f = 80 bytes, 0x01800009 = 52, static
 * meshes 0x9 = 20 and 0xf = 48. MDLV0013 and 14 write 0 there: their mask is the file header's
 * first word (0x01800009 in most, 0x9 in 2382467635's oni_puppet.mdl).
 * 0x10000 is a 16-byte position (xyz + one unused float) in place of 0x1: 0x0181000e = 84
 * bytes (3577990983's sl_puppet.mdl, MDLV0023).
 */
std::optional<PuppetVertexLayout> puppetVertexLayout (const uint32_t mask) {
    constexpr uint32_t position = 0x1, normal = 0x2, tangent = 0x4, uv = 0x8, skin = 0x01800000;
    constexpr uint32_t position4 = 0x10000;

    const uint32_t positionBits = mask & (position | position4);
    if ((mask & ~(position | position4 | normal | tangent | uv | skin)) != 0 || (mask & uv) == 0
	|| (positionBits != position && positionBits != position4)
	|| ((mask & skin) != 0 && (mask & skin) != skin)) {
	return std::nullopt;
    }

    PuppetVertexLayout layout;
    layout.stride = (positionBits == position4 ? 16 : 12) + ((mask & normal) ? 12 : 0) + ((mask & tangent) ? 16 : 0);
    if (mask & skin) {
	layout.boneIndexOffset = layout.stride;
	layout.stride += 32;
    }
    layout.uvOffset = layout.stride;
    layout.stride += 8;
    return layout;
}

std::optional<PuppetMeshBlock> findPuppetMeshBlock (
    const BinaryReader& reader, size_t markerSize, size_t mdlsOffset, size_t meshHeaderSize,
    std::optional<PuppetVertexLayout>& layout
) {
    reader.base ().seekg (static_cast<std::streamoff> (markerSize), std::ios::beg);
    const uint32_t fileMask = reader.nextUInt32 ();

    for (size_t offset = markerSize; offset + meshHeaderSize + sizeof (uint32_t) < mdlsOffset; offset++) {
	reader.base ().seekg (static_cast<std::streamoff> (offset), std::ios::beg);
	const uint32_t blockMask = reader.nextUInt32 ();
	layout = puppetVertexLayout (blockMask == 0 ? fileMask : blockMask);
	if (!layout.has_value ()) {
	    continue;
	}
	const uint32_t candidateVertexBytes = reader.nextUInt32 ();
	const size_t verticesOffset = offset + meshHeaderSize;
	const size_t indexLengthOffset = verticesOffset + candidateVertexBytes;

	if (candidateVertexBytes == 0 || candidateVertexBytes % layout->stride != 0
	    || indexLengthOffset + sizeof (uint32_t) > mdlsOffset) {
	    continue;
	}

	reader.base ().seekg (static_cast<std::streamoff> (indexLengthOffset), std::ios::beg);
	const uint32_t candidateIndexBytes = reader.nextUInt32 ();
	const size_t indicesOffset = indexLengthOffset + sizeof (uint32_t);
	if (candidateIndexBytes == 0 || candidateIndexBytes % (sizeof (uint16_t) * 3) != 0
	    || indicesOffset + candidateIndexBytes > mdlsOffset) {
	    continue;
	}

	return PuppetMeshBlock { .headerOffset = offset,
				 .vertexBytes = candidateVertexBytes,
				 .indexBytes = candidateIndexBytes };
    }

    layout = std::nullopt;
    return std::nullopt;
}
}

CImage::CImage (Wallpapers::CScene& scene, const Image& image) :
    CObject (scene, image), CRenderable (scene, image, *image.model->material), ScriptableObject (scene, image),
    m_sceneSpacePosition (GL_NONE), m_copySpacePosition (GL_NONE), m_passSpacePosition (GL_NONE),
    m_texcoordCopy (GL_NONE), m_texcoordPass (GL_NONE), m_modelViewProjectionScreen (),
    m_modelViewProjectionPass (glm::mat4 (1.0)), m_modelViewProjectionCopy (), m_modelViewProjectionScreenInverse (),
    m_modelViewProjectionPassInverse (glm::inverse (m_modelViewProjectionPass)), m_modelViewProjectionCopyInverse (),
    m_modelMatrix (), m_viewProjectionMatrix (), m_image (image), m_pos (), m_initialized (false) {
    // register any properties in use on this object
    this->registerProperty ("origin", *image.origin->value);
    this->registerProperty ("scale", *image.scale->value);
    this->registerProperty ("angles", *image.angles->value);
    this->registerProperty ("visible", *image.visible->value);
    this->registerProperty ("alpha", *image.alpha->value);
    this->registerProperty ("color", *image.color->value);
    this->registerProperty ("brightness", *image.brightness->value);
    this->registerProperty ("parallaxDepth", *image.parallaxDepth->value);
    this->registerProperty ("size", this->m_scriptSize);
    this->m_alignment.update (image.alignment, DynamicValue::UpdateSource::Initialization);
    this->registerProperty ("alignment", this->m_alignment);

    // scripts on an effect's constantshadervalues (3263183365's day/night blend: multiply, multiply2, multiply3
    // each return a 0-1 weight from engine.timeOfDay). Never loaded before, so the constants stayed at their
    // editor values. The passes bind the uniforms to these same DynamicValues, so running the script is enough
    // (a text's effect layer leaves them to its text: thisLayer is the text)
    for (std::size_t e = 0; e < image.effects.size () && !image.textLayer; e++) {
	if (const auto& visible = *image.effects[e]->visible->value;
	    visible.getScriptSource ().has_value () || visible.getAnimation ().has_value ()) {
	    this->registerProperty ("effects[" + std::to_string (e) + "].visible", *image.effects[e]->visible->value);
	}

	const auto& overrides = image.effects[e]->passOverrides;
	for (std::size_t p = 0; p < overrides.size (); p++) {
	    for (const auto& [name, setting] : overrides[p]->constants) {
		if (setting != nullptr && (setting->value->getScriptSource ().has_value () || setting->value->getAnimation ().has_value ())) {
		    this->registerProperty (
			"effects[" + std::to_string (e) + "].passes[" + std::to_string (p) + "]." + name, *setting->value
		    );
		}
	    }
	}
    }

    // a script on an animation layer's `visible` runs once, with the layer's animation as `thisObject`
    // (ScriptEngine::queueScript): 3363252053 starts its body's additive sway at 93% so the two don't move together
    this->m_puppetLayerClocks.resize (image.animationLayers.size ());
    for (std::size_t a = 0; a < image.animationLayers.size (); a++) {
	const auto& layer = *image.animationLayers[a];
	const std::string prefix = "animationlayers[" + std::to_string (a) + "].";
	for (const auto& [name, setting] : { std::pair { "rate", &layer.rate }, std::pair { "blend", &layer.blend },
					     std::pair { "visible", &layer.visible } }) {
	    // a script on a puppet's rate or blend never ran here; only its timeline is wanted for now
	    const bool scripted = setting == &layer.visible && (*setting)->value->getScriptSource ().has_value ();
	    if (scripted || (*setting)->value->getAnimation ().has_value ()) {
		this->registerProperty (prefix + name, *(*setting)->value);
	    }
	}
    }

    this->updateColor4 ();

    // get scene width and height to calculate positions
    auto scene_width = static_cast<float> (scene.getWidth ());
    auto scene_height = static_cast<float> (scene.getHeight ());

    // the largest side the layer's own buffers may have (only far-grown shape quads get a limit)
    float bufferLimit = std::numeric_limits<float>::max ();

    const auto transform = this->resolveTransform (this->getImage ());
    glm::vec3 origin = transform.origin;
    glm::vec2 size = this->getSize ();
    glm::vec3 scale = transform.scale;

    this->detectTexture ();

    // a leftover frame list that never plays: 1527827385's 2880x1800 pictures list ten 64x64 frames of no duration,
    // and WE draws the whole picture. Particles do use such lists (a random frame each), so only layers drop them
    if (const auto* sheet = dynamic_cast<const Render::CTexture*> (this->m_texture.get ());
	sheet != nullptr && sheet->isAnimated ()
	&& std::ranges::all_of (sheet->getFrames (), [] (const auto& frame) { return frame->frametime <= 0.0f; })) {
	sheet->ignoreFrames ();
    }

    // the user's own picture in the material's first slot, cut to the shape of the texture it replaces
    if (const auto& first = *this->m_material.passes.front (); this->m_texture != nullptr && !first.textures.empty ()) {
	if (const auto it = first.usertextures.find (first.textures.begin ()->first); it != first.usertextures.end ()) {
	    if (auto user = this->getContext ().resolveUserTexture (
		    this->getScene ().getScene ().project, it->second, *this->m_texture
		);
		user != nullptr) {
		this->m_replacedTextureSize
		    = glm::vec2 (this->m_texture->getRealWidth (), this->m_texture->getRealHeight ());
		this->m_texture = std::move (user);
	    }
	}
    }

    // detect texture (if any)
    if (this->m_texture == nullptr) {
	if (this->m_image.shapeQuad) {
	    // WE sizes every "shape": "quad" H x H, H = the orthographic projection height (the object's own
	    // JSON is read only for its effects). Checked on 3366554210 against WE with the clocks aligned:
	    // same ray angles and falloff. --shape-quad-size overrides it
	    const auto& override = this->getContext ().getApp ().getContext ().settings.render.shapeQuadSize;
	    size = override.x > 0.0f ? override : glm::vec2 (scene_height, scene_height);
	    // WE's light doesn't stop at that square: the rays fill the whole perspective quad p0..p3 (texcoord
	    // space, often past 0..1), the square only fixes the mapping. 3369640131's corner glow sits at p1 =
	    // (1.67, -0.48), off the square, and lit the sky right of its pillar in WE only (5.72 -> 2.93). So
	    // the quad grows about its centre by k per axis to hold p0..p3, and the points shrink by the same k
	    // so every pixel keeps its ray coordinate
	    if (override.x <= 0.0f) {
		this->extendShapeQuad (size);
		// past 4x the buffer stops growing with the quad: the rays are stretched with it and stay smooth
		// (3437487219 grows 12.7 x 8.5 from 4320, a 54756 px wide quad)
		if (std::max (size.x, size.y) > 4.0f * scene_height) {
		    bufferLimit = 8192.0f;
		}
	    }
	} else if (this->m_image.model->solidlayer && size.x == 0.0f && size.y == 0.0f) {
	    if (this->m_image.sizeGiven) {
		// an explicit "size": "0 0" solid layer draws nothing in WE: the music player widget's
		// "Player Options" (workshop 2499516781) is one, a settings-script holder. Stretching it to the
		// scene put a flat white sheet over 3047405322. A solid layer with no "size" key keeps the
		// full-scene default (no installed scene has one, so that rule is untested against WE)
		this->m_zeroSize = true;
		size = glm::vec2 (1.0f);
	    } else {
		size.x = scene_width;
		size.y = scene_height;
	    }
	}
	// if (this->m_image->isSolid ()) // layer receives cursor events:
	// https://docs.wallpaperengine.io/en/scene/scenescript/reference/event/cursor.html same applies to effects
	// TODO: create a dummy texture of correct size, fbo constructors should be enough, but this should be properly
	// handled
	const glm::vec2 buffer = glm::min (size, glm::vec2 (bufferLimit));
	this->m_texture = std::make_shared<CFBO> (
	    "", TextureFormat_ARGB8888, TextureFlags_NoFlags, 1, buffer.x, buffer.y, buffer.x, buffer.y
	);
    }

    // If the wallpaper doesn't specify a size, fall back to the texture or model dimensions
    if ((size.x == 0.0f || size.y == 0.0f) && this->m_texture != nullptr) {
	size.x = static_cast<float> (this->m_texture->getRealWidth ());
	size.y = static_cast<float> (this->m_texture->getRealHeight ());
    } else if (
	(size.x == 0.0f || size.y == 0.0f) && this->getImage ().model->width.has_value ()
	&& this->getImage ().model->height.has_value ()
    ) {
	size.x = static_cast<float> (this->getImage ().model->width.value ());
	size.y = static_cast<float> (this->getImage ().model->height.value ());
    }

    // fullscreen layers should use the whole projection's size
    // TODO: WHAT SHOULD AUTOSIZE DO?
    if (this->getImage ().model->fullscreen) {
	size = { scene_width, scene_height };
	origin = { scene_width / 2, scene_height / 2, 0 };

	// TODO: CHANGE ALIGNMENT TOO?
    }
    // load the puppet mesh early: the canvas may need to grow to fit the animated mesh,
    // which affects the quad, the FBO sizes and the local projections below
    this->m_hasPuppetMesh = this->loadPuppetMesh (size);
    if (this->m_hasPuppetMesh) {
	size = this->m_puppetSize;

	const auto& debug = this->getScene ().getContext ().getApp ().getContext ().settings.render.debug;
	for (const auto& effect : this->m_image.effects) {
	    if (!debug.baseOnly && canShowEffect (*effect)) {
		this->m_atlasEffects = true;
	    }
	}
    }
    this->m_size = size;
    // the layer's own FBOs hold the texture (atlas) while its effects run
    const glm::vec2 layerSize = this->m_atlasEffects ? this->getSize () : size;

    glm::vec2 scaledSize = size * glm::vec2 (scale);

    // calculate the center and shift from there (a clipped puppet canvas sits off the origin)
    const glm::vec2 quadCentre = glm::vec2 (origin) + this->m_puppetOffset * glm::vec2 (scale);
    this->m_pos.x = quadCentre.x - (scaledSize.x / 2);
    this->m_pos.w = quadCentre.y + (scaledSize.y / 2);
    this->m_pos.z = quadCentre.x + (scaledSize.x / 2);
    this->m_pos.y = quadCentre.y - (scaledSize.y / 2);

    if (this->isAligned ("top")) {
	this->m_pos.y -= scaledSize.y / 2;
	this->m_pos.w -= scaledSize.y / 2;
    } else if (this->isAligned ("bottom")) {
	this->m_pos.y += scaledSize.y / 2;
	this->m_pos.w += scaledSize.y / 2;
    }

    if (this->isAligned ("left")) {
	this->m_pos.x += scaledSize.x / 2;
	this->m_pos.z += scaledSize.x / 2;
    } else if (this->isAligned ("right")) {
	this->m_pos.x -= scaledSize.x / 2;
	this->m_pos.z -= scaledSize.x / 2;
    }

    // wallpaper engine
    this->m_rotationPivot = { origin.x - scene_width / 2, scene_height / 2 - origin.y, 0.0f };
    this->m_pos.x -= scene_width / 2;
    this->m_pos.y = scene_height / 2 - this->m_pos.y;
    this->m_pos.z -= scene_width / 2;
    this->m_pos.w = scene_height / 2 - this->m_pos.w;

    // register both FBOs into the scene
    std::ostringstream nameA, nameB;

    // TODO: determine when _rt_imageLayerComposite and _rt_imageLayerAlbedo is used
    nameA << "_rt_imageLayerComposite_" << this->getImage ().id << "_a";
    nameB << "_rt_imageLayerComposite_" << this->getImage ().id << "_b";

    // an "hdr" scene's layers keep their over-1.0 values through the layer's effects, as in WE
    const TextureFormat layerFormat
	= this->getScene ().getScene ().hdr ? TextureFormat_RGBA16161616f : TextureFormat_ARGB8888;

    const glm::vec2 bufferSize = glm::min (layerSize, glm::vec2 (bufferLimit));
    const uint32_t layerFlags
	= this->m_texture->getFlags () | (this->m_image.clampUVs ? TextureFlags_ClampUVs : TextureFlags_NoFlags);
    const auto mainFBO = scene.create (
	nameA.str (), layerFormat, layerFlags, 1, { bufferSize.x, bufferSize.y },
	{ bufferSize.x, bufferSize.y }
    );
    const auto subFBO = scene.create (
	nameB.str (), layerFormat, layerFlags, 1, { bufferSize.x, bufferSize.y },
	{ bufferSize.x, bufferSize.y }
    );
    this->m_currentMainFBO = this->m_mainFBO = mainFBO;
    this->m_currentSubFBO = this->m_subFBO = subFBO;
    this->m_layerSizedFBOs = { { mainFBO, nullptr }, { subFBO, nullptr } };

    // build a list of vertices, these might need some change later (or maybe invert the camera)
    GLfloat sceneSpacePosition[] = { this->m_pos.x, this->m_pos.y, 0.0f, this->m_pos.x, this->m_pos.w, 0.0f,
				     this->m_pos.z, this->m_pos.y, 0.0f, this->m_pos.z, this->m_pos.y, 0.0f,
				     this->m_pos.x, this->m_pos.w, 0.0f, this->m_pos.z, this->m_pos.w, 0.0f };

    float width = 1.0f;
    float height = 1.0f;

    if (this->getTexture ()->isAnimated ()) {
	// animated images use different coordinates as they're essentially a texture atlas
	width = static_cast<float> (this->getTexture ()->getRealWidth ())
	    / static_cast<float> (this->getTexture ()->getTextureWidth (0));
	height = static_cast<float> (this->getTexture ()->getRealHeight ())
	    / static_cast<float> (this->getTexture ()->getTextureHeight (0));
    }
    // calculate the correct texCoord limits for the texture based on the texture screen size and real size
    else if (
	this->getTexture () != nullptr
	&& (this->getTexture ()->getTextureWidth (0) != this->getTexture ()->getRealWidth ()
	    || this->getTexture ()->getTextureHeight (0) != this->getTexture ()->getRealHeight ())
    ) {
	// Account for padding in non-power-of-two textures: clamp UVs to the real content
	width = static_cast<float> (this->getTexture ()->getRealWidth ())
	    / static_cast<float> (this->getTexture ()->getTextureWidth (0));
	height = static_cast<float> (this->getTexture ()->getRealHeight ())
	    / static_cast<float> (this->getTexture ()->getTextureHeight (0));
    }

    // TODO: RECALCULATE THESE POSITIONS FOR PASSTHROUGH SO THEY TAKE THE RIGHT PART OF THE TEXTURE
    float x = 0.0f;
    float y = 0.0f;

    if (this->getTexture ()->isAnimated ()) {
	// animations should be copied completely
	x = 0.0f;
	y = 0.0f;
	width = 1.0f;
	height = 1.0f;
    }

    GLfloat realWidth = layerSize.x;
    GLfloat realHeight = layerSize.y;
    GLfloat realX = 0.0;
    GLfloat realY = 0.0;

    if (this->getImage ().model->passthrough) {
	// Passthrough shaders fill the destination FBO from texcoords and sample the scene using positions.
	// Keep the destination quad full-screen in local FBO space, but pass scene-space positions through.
	x = 0.0f;
	y = 0.0f;
	width = 1.0f;
	height = 1.0f;
	realX = this->m_pos.x;
	realY = this->m_pos.w;
	realWidth = this->m_pos.z;
	realHeight = this->m_pos.y;

	if (this->getImage ().model->fullscreen) {
	    realX = -1.0;
	    realY = -1.0;
	    realWidth = 1.0;
	    realHeight = 1.0;
	}
    }

    GLfloat texcoordCopy[] = { x, height, x, y, width, height, width, height, x, y, width, y };

    GLfloat copySpacePosition[] = { realX,     realHeight, 0.0f, realX, realY, 0.0f, realWidth, realHeight, 0.0f,
				    realWidth, realHeight, 0.0f, realX, realY, 0.0f, realWidth, realY,      0.0f };

    GLfloat texcoordPass[] = { 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f };

    GLfloat passSpacePosition[]
	= { -1.0, 1.0, 0.0f, -1.0, -1.0, 0.0f, 1.0, 1.0, 0.0f, 1.0, 1.0, 0.0f, -1.0, -1.0, 0.0f, 1.0, -1.0, 0.0f };

    // bind vertex list to the openGL buffers
    glGenBuffers (1, &this->m_sceneSpacePosition);
    glBindBuffer (GL_ARRAY_BUFFER, this->m_sceneSpacePosition);
    glBufferData (GL_ARRAY_BUFFER, sizeof (sceneSpacePosition), sceneSpacePosition, GL_STATIC_DRAW);

    this->uploadLocalScenePosition ();

    glGenBuffers (1, &this->m_copySpacePosition);
    glBindBuffer (GL_ARRAY_BUFFER, this->m_copySpacePosition);
    glBufferData (GL_ARRAY_BUFFER, sizeof (copySpacePosition), copySpacePosition, GL_STATIC_DRAW);

    // bind pass' vertex list to the openGL buffers
    glGenBuffers (1, &this->m_passSpacePosition);
    glBindBuffer (GL_ARRAY_BUFFER, this->m_passSpacePosition);
    glBufferData (GL_ARRAY_BUFFER, sizeof (passSpacePosition), passSpacePosition, GL_STATIC_DRAW);

    glGenBuffers (1, &this->m_texcoordCopy);
    glBindBuffer (GL_ARRAY_BUFFER, this->m_texcoordCopy);
    glBufferData (GL_ARRAY_BUFFER, sizeof (texcoordCopy), texcoordCopy, GL_STATIC_DRAW);

    glGenBuffers (1, &this->m_texcoordPass);
    glBindBuffer (GL_ARRAY_BUFFER, this->m_texcoordPass);
    glBufferData (GL_ARRAY_BUFFER, sizeof (texcoordPass), texcoordPass, GL_STATIC_DRAW);

    // compute the center of the image in scene space for rotation
    this->m_sceneCenter = this->m_rotationPivot;

    this->m_modelViewProjectionScreen
	= this->getScene ().getCamera ().getProjection () * this->getScene ().getCamera ().getLookAt ();

    if (this->getImage ().model->passthrough) {
	this->m_modelViewProjectionCopy = this->m_modelViewProjectionScreen;
    } else {
	this->m_modelViewProjectionCopy = glm::ortho<float> (0.0, size.x, 0.0, size.y);
    }
    this->m_modelViewProjectionCopyInverse = glm::inverse (this->m_modelViewProjectionCopy);
    this->m_modelMatrix = glm::ortho<float> (0.0, size.x, 0.0, size.y);
    this->m_viewProjectionMatrix = glm::mat4 (1.0);

    // ensure the input texture is marked as used
    // this makes video playback start if it's not already. An overlay never draws a filtered-out image, so its
    // video (3326873240's 4K background) is never decoded
    this->m_textureInUse = !this->getScene ().isFilteredOut (image);

    if (this->m_textureInUse) {
	this->m_texture->incrementUsageCount ();
    }
}

CImage::~CImage () {
    if (this->m_textureInUse) {
	this->m_texture->decrementUsageCount ();
    }

    // delete passes first as they depend on the image's data
    for (const auto& entry : this->m_allPasses) {
	delete entry.pass;
    }

    this->m_allPasses.clear ();
    this->m_passes.clear ();

    // free any gl resources
    glDeleteBuffers (1, &this->m_sceneSpacePosition);
    if (this->m_sceneLocalPosition != GL_NONE) {
	glDeleteBuffers (1, &this->m_sceneLocalPosition);
    }
    glDeleteBuffers (1, &this->m_copySpacePosition);
    glDeleteBuffers (1, &this->m_passSpacePosition);
    glDeleteBuffers (1, &this->m_texcoordCopy);
    glDeleteBuffers (1, &this->m_texcoordPass);
    if (this->m_puppetSpacePosition != GL_NONE) {
	glDeleteBuffers (1, &this->m_puppetSpacePosition);
    }
    if (this->m_puppetTexCoord != GL_NONE) {
	glDeleteBuffers (1, &this->m_puppetTexCoord);
    }
    if (this->m_puppetIndices != GL_NONE) {
	glDeleteBuffers (1, &this->m_puppetIndices);
    }
}

bool CImage::loadPuppetMesh (const glm::vec2& size) {
    if (!this->getImage ().model->puppet.has_value ()) {
	return false;
    }

    try {
	const auto stream = this->getScene ().getScene ().project.assetLocator->read (*this->getImage ().model->puppet);
	std::vector<char> data { std::istreambuf_iterator<char> (*stream), std::istreambuf_iterator<char> () };

	constexpr size_t markerSize = 9;
	constexpr size_t meshHeaderSize = sizeof (uint32_t) * 2;
	constexpr size_t positionOffset = 0;

	const std::string puppetVersion
	    = data.size () >= markerSize ? std::string (data.data (), strlen ("MDLV0021")) : "";

	if (!puppetVersion.starts_with ("MDLV00")) {
	    sLog.error ("Unsupported puppet model header ", puppetVersion, " in ", *this->getImage ().model->puppet);
	    return false;
	}

	const size_t mdlsOffset = [&data] () -> size_t {
	    for (size_t offset = markerSize; offset + strlen ("MDLS") < data.size (); offset++) {
		if (std::memcmp (data.data () + offset, "MDLS", strlen ("MDLS")) == 0) {
		    return offset;
		}
	    }
	    return data.size ();
	}();

	auto meshBuffer = std::make_unique<char[]> (data.size ());
	std::copy (data.begin (), data.end (), meshBuffer.get ());
	const BinaryReader reader (std::make_shared<MemoryStream> (std::move (meshBuffer), data.size ()));
	std::optional<PuppetVertexLayout> layout;
	const auto meshBlock = findPuppetMeshBlock (reader, markerSize, mdlsOffset, meshHeaderSize, layout);
	if (!meshBlock.has_value ()) {
	    sLog.error ("Could not find a usable MDLV mesh block in ", *this->getImage ().model->puppet);
	    return false;
	}

	const size_t vertexStride = layout->stride;
	const size_t vertexCount = meshBlock->vertexBytes / vertexStride;
	const size_t verticesOffset = meshBlock->headerOffset + meshHeaderSize;
	const size_t indicesOffset = verticesOffset + meshBlock->vertexBytes + sizeof (uint32_t);
	const size_t indexCount = meshBlock->indexBytes / sizeof (uint16_t);
	std::vector<GLfloat>& texcoords = this->m_puppetRawTexCoords;
	std::vector<GLushort> indices;

	texcoords.clear ();

	this->m_puppetRawPositions.clear ();
	this->m_puppetRawPositions.reserve (vertexCount * 3);
	this->m_puppetVertexBones.clear ();
	this->m_puppetVertexBones.reserve (vertexCount);
	this->m_puppetVertexWeights.clear ();
	this->m_puppetVertexWeights.reserve (vertexCount);
	texcoords.reserve (vertexCount * 2);
	indices.reserve (indexCount);

	for (size_t index = 0; index < vertexCount; index++) {
	    const size_t vertexOffset = verticesOffset + index * vertexStride;
	    reader.base ().seekg (static_cast<std::streamoff> (vertexOffset + positionOffset), std::ios::beg);
	    const float x = reader.nextFloat ();
	    const float y = reader.nextFloat ();
	    const float z = reader.nextFloat ();
	    // a static mesh has no weights: it stays in its rest pose
	    glm::uvec4 bones (0);
	    glm::vec4 weights (0.0f);
	    if (layout->boneIndexOffset.has_value ()) {
		reader.base ().seekg (
		    static_cast<std::streamoff> (vertexOffset + *layout->boneIndexOffset), std::ios::beg
		);
		for (int component = 0; component < 4; component++) {
		    bones[component] = reader.nextUInt32 ();
		}
		for (int component = 0; component < 4; component++) {
		    weights[component] = reader.nextFloat ();
		}
	    }
	    reader.base ().seekg (static_cast<std::streamoff> (vertexOffset + layout->uvOffset), std::ios::beg);
	    const float u = reader.nextFloat ();
	    const float v = reader.nextFloat ();

	    this->m_puppetRawPositions.push_back (x);
	    this->m_puppetRawPositions.push_back (y);
	    this->m_puppetRawPositions.push_back (z);
	    this->m_puppetVertexBones.push_back (bones);
	    this->m_puppetVertexWeights.push_back (weights);
	    texcoords.push_back (u);
	    texcoords.push_back (v);
	}

	reader.base ().seekg (static_cast<std::streamoff> (indicesOffset), std::ios::beg);
	for (size_t index = 0; index < indexCount; index++) {
	    uint16_t value = 0;
	    reader.next (reinterpret_cast<char*> (&value), sizeof (value));
	    if (value >= vertexCount) {
		sLog.error ("Invalid puppet mesh index ", value, " in ", *this->getImage ().model->puppet);
		return false;
	    }
	    indices.push_back (value);
	}

	if (!this->loadPuppetAnimationData (data, mdlsOffset)) {
	    // no animation data means the mesh can only be rendered in its rest pose
	    if (!this->m_puppetHasRest) {
		this->m_puppetBones.clear ();
	    }
	    this->m_puppetAnimations.clear ();
	}

	// autosize: the canvas may need to grow so the animated mesh never clips
	this->m_puppetSize = this->computePuppetCanvasSize (size);
	this->updatePuppetPositionBuffer (this->m_puppetSize, this->m_puppetRawPositions);

	glGenBuffers (1, &this->m_puppetTexCoord);
	glBindBuffer (GL_ARRAY_BUFFER, this->m_puppetTexCoord);
	glBufferData (GL_ARRAY_BUFFER, texcoords.size () * sizeof (GLfloat), texcoords.data (), GL_STATIC_DRAW);

	glGenBuffers (1, &this->m_puppetIndices);
	glBindBuffer (GL_ELEMENT_ARRAY_BUFFER, this->m_puppetIndices);
	glBufferData (GL_ELEMENT_ARRAY_BUFFER, indices.size () * sizeof (GLushort), indices.data (), GL_STATIC_DRAW);

	this->m_puppetIndexCount = static_cast<GLsizei> (indices.size ());
	sLog.out (
	    "Loaded puppet mesh ", *this->getImage ().model->puppet, " version=", puppetVersion,
	    " vertices=", vertexCount, " indices=", this->m_puppetIndexCount
	);

	return true;
    } catch (const std::exception& ex) {
	sLog.error ("Could not load puppet mesh ", *this->getImage ().model->puppet, ": ", ex.what ());
	return false;
    }
}

void CImage::scalePuppetTexCoords () {
    const auto texture = this->getTexture ();
    if (!this->m_hasPuppetMesh || texture == nullptr || texture->isAnimated ()) {
	return;
    }

    const glm::vec2 scale (
	static_cast<float> (texture->getRealWidth ()) / static_cast<float> (texture->getTextureWidth (0)),
	static_cast<float> (texture->getRealHeight ()) / static_cast<float> (texture->getTextureHeight (0))
    );
    if (scale == glm::vec2 (1.0f)) {
	return;
    }

    std::vector<GLfloat> texcoords = this->m_puppetRawTexCoords;
    for (size_t index = 0; index < texcoords.size (); index++) {
	texcoords[index] *= scale[static_cast<int> (index % 2)];
    }

    glBindBuffer (GL_ARRAY_BUFFER, this->m_puppetTexCoord);
    glBufferData (GL_ARRAY_BUFFER, texcoords.size () * sizeof (GLfloat), texcoords.data (), GL_STATIC_DRAW);
    sLog.out ("puppet ", this->getImage ().id, ": texture coordinates scaled by ", scale.x, " x ", scale.y);
}

bool CImage::loadPuppetAnimationData (const std::vector<char>& data, const size_t mdlsOffset) {
    constexpr size_t markerSize = 9;

    this->m_puppetBones.clear ();
    this->m_puppetAnimations.clear ();
    this->m_puppetHasRest = false;

    if (mdlsOffset + markerSize > data.size ()) {
	return false;
    }

    const std::string skeletonVersion (data.data () + mdlsOffset, strlen ("MDLS0001"));
    // MDLS0004 moved the bone name before the numeric fields; the older versions keep
    // one byte there and a descriptor string (JSON constraints, often empty) after the matrix
    const bool nameFirst = skeletonVersion == "MDLS0004";
    if (!nameFirst && skeletonVersion != "MDLS0001" && skeletonVersion != "MDLS0002"
	&& skeletonVersion != "MDLS0003") {
	sLog.error ("Unsupported puppet skeleton header ", skeletonVersion, " in ", *this->getImage ().model->puppet);
	return false;
    }

    size_t cursor = mdlsOffset + markerSize;
    const auto ensure = [&data, &cursor] (const size_t bytes) {
	if (cursor + bytes > data.size ()) {
	    throw std::runtime_error ("puppet skeleton data out of bounds");
	}
    };
    const auto readUInt32 = [&data, &cursor, &ensure] () {
	ensure (sizeof (uint32_t));
	uint32_t value;
	std::memcpy (&value, data.data () + cursor, sizeof (value));
	cursor += sizeof (value);
	return value;
    };
    const auto readFloat = [&data, &cursor, &ensure] () {
	ensure (sizeof (float));
	float value;
	std::memcpy (&value, data.data () + cursor, sizeof (value));
	cursor += sizeof (value);
	return value;
    };
    const auto readString = [&data, &cursor, &ensure] () {
	std::string value;
	while (true) {
	    ensure (1);
	    const char character = data[cursor++];
	    if (character == 0) {
		return value;
	    }
	    value += character;
	}
    };
    const auto findSection = [&data] (const char* marker, const size_t from) {
	for (size_t offset = from; offset + strlen (marker) < data.size (); offset++) {
	    if (std::memcmp (data.data () + offset, marker, strlen (marker)) == 0) {
		return offset;
	    }
	}
	return data.size ();
    };

    try {
	readUInt32 (); // end of the skeleton section (attachments, MDAT, may follow before MDLA)
	const uint32_t boneCount = readUInt32 ();
	if (boneCount == 0 || boneCount > 256) {
	    return false;
	}

	std::vector<glm::mat4> bindWorld (boneCount);
	for (uint32_t index = 0; index < boneCount; index++) {
	    if (nameFirst) {
		readString ();
	    } else {
		ensure (1);
		cursor++;
	    }
	    readUInt32 (); // flags
	    const auto parent = static_cast<int32_t> (readUInt32 ());
	    const uint32_t matrixSize = readUInt32 ();
	    if (matrixSize != sizeof (float) * 16 || parent < -1 || parent >= static_cast<int32_t> (index)) {
		return false;
	    }

	    glm::mat4 local;
	    ensure (matrixSize);
	    std::memcpy (glm::value_ptr (local), data.data () + cursor, matrixSize);
	    cursor += matrixSize;
	    readString (); // descriptor

	    bindWorld[index] = parent >= 0 ? bindWorld[parent] * local : local;
	    this->m_puppetBones.push_back (
		{ .parent = parent,
		  .bindLocal = local,
		  .restLocal = local,
		  .inverseBindWorld = glm::inverse (bindWorld[index]) }
	    );
	}

	// from MDLS0002 on: u16 count of extra points (name, two u32, 4x4 matrix), then a byte saying that one
	// more matrix per bone follows: the pose the author left the puppet in. 3226487183's side figures are a
	// sprite sheet in their bind pose, and only the rest pose puts the parts together
	if (skeletonVersion != "MDLS0001") {
	    const size_t saved = cursor;
	    try {
		uint16_t points;
		ensure (sizeof (points));
		std::memcpy (&points, data.data () + cursor, sizeof (points));
		cursor += sizeof (points);
		for (uint16_t index = 0; index < points; index++) {
		    readString ();
		    ensure (sizeof (uint32_t) * 2 + sizeof (float) * 16);
		    cursor += sizeof (uint32_t) * 2 + sizeof (float) * 16;
		}
		ensure (1);
		if (data[cursor++] != 0) {
		    ensure (sizeof (float) * 16 * boneCount);
		    for (auto& bone : this->m_puppetBones) {
			std::memcpy (glm::value_ptr (bone.restLocal), data.data () + cursor, sizeof (float) * 16);
			cursor += sizeof (float) * 16;
		    }
		    this->m_puppetHasRest = true;
		}
	    } catch (const std::exception&) {
		sLog.error ("Puppet rest pose did not parse in ", *this->getImage ().model->puppet);
	    }
	    cursor = saved;
	}

	const size_t mdlaOffset = findSection ("MDLA", cursor);

	// MDAT0001: attachment points (u32 section end, u16 count, then per point u16 bone, name,
	// 4x4 matrix in the bone's space). A child object with "attachment": name rides that point:
	// 3363252053's head (object 4350) hangs off the body puppet's bone 4 this way. Read before
	// the animations: a puppet with no MDLA (3463520581's "asuna body bottom", MDAT then MDLE)
	// still carries points, and its bones are dropped then, so each point keeps its bind pose
	const size_t mdatOffset = findSection ("MDAT", cursor);
	if (mdatOffset < mdlaOffset) {
	    const size_t saved = cursor;
	    try {
		cursor = mdatOffset + markerSize + sizeof (uint32_t);
		const auto readUInt16 = [&] () {
		    ensure (sizeof (uint16_t));
		    uint16_t value;
		    std::memcpy (&value, data.data () + cursor, sizeof (value));
		    cursor += sizeof (value);
		    return value;
		};
		const uint16_t count = readUInt16 ();
		for (uint16_t index = 0; index < count; index++) {
		    PuppetAttachment attachment;
		    attachment.bone = readUInt16 ();
		    const auto name = readString ();
		    ensure (sizeof (float) * 16);
		    std::memcpy (glm::value_ptr (attachment.local), data.data () + cursor, sizeof (float) * 16);
		    cursor += sizeof (float) * 16;
		    if (attachment.bone < boneCount) {
			attachment.bindWorld = bindWorld[attachment.bone];
			this->m_puppetAttachments [name] = attachment;
		    }
		}
	    } catch (const std::exception&) {
		sLog.error ("Puppet attachment section (MDAT) did not parse; attached objects stay at their origin");
	    }
	    cursor = saved;
	}

	if (mdlaOffset + markerSize > data.size ()) {
	    return false;
	}

	cursor = mdlaOffset + markerSize;
	const size_t sectionEnd = std::min<size_t> (readUInt32 (), data.size ());
	const uint32_t animationCount = readUInt32 ();
	if (animationCount > 64) {
	    return false;
	}

	// a record fits if its mode string and every track parse inside the section
	const auto recordFits = [&] (const size_t offset) {
	    const size_t saved = cursor;
	    bool fits = false;
	    try {
		cursor = offset + sizeof (uint32_t) * 2;
		readString ();
		const auto mode = readString ();
		readFloat ();
		readUInt32 ();
		readUInt32 ();
		if ((mode == "loop" || mode == "mirror" || mode == "single") && readUInt32 () == boneCount) {
		    fits = true;
		    for (uint32_t track = 0; track < boneCount && fits; track++) {
			readUInt32 ();
			const uint32_t trackBytes = readUInt32 ();
			fits = trackBytes % (sizeof (float) * 9) == 0 && cursor + trackBytes <= sectionEnd;
			cursor += trackBytes;
		    }
		}
	    } catch (const std::exception&) {
		fits = false;
	    }
	    cursor = saved;
	    return fits;
	};

	for (uint32_t index = 0; index < animationCount; index++) {
	    PuppetAnimation animation;
	    animation.id = readUInt32 ();
	    readUInt32 (); // unknown
	    animation.name = readString ();
	    animation.mode = readString ();
	    animation.fps = readFloat ();
	    if (animation.fps <= 0.0f) {
		animation.fps = 30.0f;
	    }
	    animation.frameCount = readUInt32 ();
	    readUInt32 (); // unknown
	    const uint32_t trackCount = readUInt32 ();
	    if (trackCount != boneCount) {
		return false;
	    }

	    animation.tracks.reserve (trackCount);
	    for (uint32_t track = 0; track < trackCount; track++) {
		readUInt32 (); // flags
		const uint32_t trackBytes = readUInt32 ();
		constexpr uint32_t frameSize = sizeof (float) * 9;
		if (trackBytes % frameSize != 0) {
		    return false;
		}

		std::vector<PuppetAnimationFrame> frames (trackBytes / frameSize);
		for (auto& frame : frames) {
		    for (int component = 0; component < 3; component++) {
			frame.position[component] = readFloat ();
		    }
		    // XYZ Euler angles in the bind matrices' own space: they rebuild the MDLS
		    // matrices exactly as they are, no axis negation (checked on 3409595232)
		    glm::vec3 euler;
		    for (int component = 0; component < 3; component++) {
			euler[component] = readFloat ();
		    }
		    frame.rotation = glm::normalize (glm::quat (euler));
		    for (int component = 0; component < 3; component++) {
			frame.scale[component] = readFloat ();
		    }
		}

		animation.tracks.push_back (std::move (frames));
	    }

	    const bool consistent = std::all_of (
		animation.tracks.begin (), animation.tracks.end (),
		[&animation] (const auto& track) { return !track.empty () && track.size () == animation.tracks.front ().size (); }
	    );
	    if (consistent) {
		if (animation.frameCount == 0 || animation.frameCount >= animation.tracks.front ().size ()) {
		    animation.frameCount = static_cast<uint32_t> (animation.tracks.front ().size () - 1);
		}
		this->m_puppetAnimations.push_back (std::move (animation));
	    }
	    const size_t metadata = cursor;

	    // each record is followed by version-dependent metadata (35 zero bytes in
	    // MDLA0006); step to the next byte where a whole record parses
	    if (index + 1 < animationCount) {
		size_t next = cursor;
		while (next < sectionEnd && !recordFits (next)) {
		    next++;
		}
		if (next >= sectionEnd) {
		    throw std::runtime_error ("could not find the next animation record");
		}
		cursor = next;
	    }
	    if (consistent) {
		this->m_puppetAnimations.back ().events
		    = readAnimationEvents (data, metadata, index + 1 < animationCount ? cursor : sectionEnd);
	    }
	}
    } catch (const std::exception& ex) {
	sLog.error ("Could not load puppet animation ", *this->getImage ().model->puppet, ": ", ex.what ());
	return false;
    }

    sLog.out (
	"Loaded puppet skeleton ", *this->getImage ().model->puppet, " bones=", this->m_puppetBones.size (),
	" animations=", this->m_puppetAnimations.size ()
    );

    return !this->m_puppetAnimations.empty ();
}

std::vector<CImage::PuppetLayer> CImage::activePuppetLayers () const {
    std::vector<PuppetLayer> layers;

    const auto& animationLayers = this->getImage ().animationLayers;
    for (size_t index = 0; index < animationLayers.size (); index++) {
	const auto& layer = animationLayers[index];
	if (!layer->visible->value->getBool ()) {
	    continue;
	}

	const auto* animation = this->puppetLayerAnimation (index);
	if (animation == nullptr) {
	    continue;
	}

	this->followPuppetRate (index);
	layers.push_back ({
	    .animation = animation,
	    .rate = layer->rate->value->getFloat (),
	    // no upper limit: above 1 the layer overshoots its pose (3842265910 and 3746422401: 1.3)
	    .weight = std::max (layer->blend->value->getFloat (), 0.0f),
	    .additive = layer->additive->value->getBool (),
	    .clock = index < this->m_puppetLayerClocks.size () ? this->m_puppetLayerClocks[index] : PuppetLayerClock {},
	});
    }

    // no animation layers in the scene = no animation: WE leaves the puppet in its bind pose even when the
    // model carries animations (3302695207's witch; playing the first one dragged her off by its root track)
    return layers;
}

const CImage::PuppetAnimation* CImage::puppetLayerAnimation (const size_t index) const {
    const auto& animationLayers = this->getImage ().animationLayers;
    if (index >= animationLayers.size ()) {
	return nullptr;
    }

    const auto animationId = static_cast<uint32_t> (animationLayers[index]->animation->value->getInt ());
    const auto match = std::find_if (
	this->m_puppetAnimations.begin (), this->m_puppetAnimations.end (),
	[animationId] (const PuppetAnimation& cur) { return cur.id == animationId; }
    );
    return match == this->m_puppetAnimations.end () ? nullptr : &*match;
}

// the layer's frame before it wraps (loop) or clamps (single): what time * fps * rate + offset gives now
void CImage::followPuppetRate (const size_t index) const {
    const auto* animation = this->puppetLayerAnimation (index);
    if (animation == nullptr || index >= this->m_puppetLayerClocks.size ()) {
	return;
    }

    auto& clock = this->m_puppetLayerClocks[index];
    const float rate = this->getImage ().animationLayers[index]->rate->value->getFloat ();
    if (clock.playing && clock.rate.has_value () && *clock.rate != rate) {
	// the new rate counts from the frame before this one: time * fps * rate alone would jump by the whole uptime
	const double since = this->getScene ().getTime () - this->getScene ().getDeltaTime ();
	clock.offset += since * animation->fps * (static_cast<double> (*clock.rate) - rate);
    }
    clock.rate = rate;
}

double CImage::puppetLayerRawFrame (const size_t index) const {
    const auto* animation = this->puppetLayerAnimation (index);
    if (animation == nullptr || index >= this->m_puppetLayerClocks.size ()) {
	return 0.0;
    }

    this->followPuppetRate (index);
    const auto& clock = this->m_puppetLayerClocks[index];
    if (!clock.playing) {
	return clock.held;
    }

    const float rate = this->getImage ().animationLayers[index]->rate->value->getFloat ();
    return this->getScene ().getTime () * animation->fps * rate + clock.offset;
}

size_t CImage::getPuppetLayerCount () const { return this->getImage ().animationLayers.size (); }

uint32_t CImage::getPuppetLayerFrameCount (const size_t index) const {
    const auto* animation = this->puppetLayerAnimation (index);
    return animation == nullptr ? 0 : animation->frameCount;
}

float CImage::getPuppetLayerFrame (const size_t index) const {
    const double length = this->getPuppetLayerFrameCount (index);
    const double frame = this->puppetLayerRawFrame (index);
    return length > 0.0 ? static_cast<float> (std::fmod (std::fmod (frame, length) + length, length)) : 0.0f;
}

bool CImage::isPuppetLayerPlaying (const size_t index) const {
    return index < this->m_puppetLayerClocks.size () && this->m_puppetLayerClocks[index].playing;
}

void CImage::setPuppetLayerFrame (const size_t index, const float frame) {
    if (index >= this->m_puppetLayerClocks.size ()) {
	return;
    }

    auto& clock = this->m_puppetLayerClocks[index];
    if (clock.playing) {
	// from here on time * fps * rate + offset counts on from `frame`
	clock.offset += frame - this->puppetLayerRawFrame (index);
    } else {
	clock.held = frame;
    }
    // a jump passes no events
    clock.ticked = frame;
}

void CImage::playPuppetLayer (const size_t index) {
    if (index >= this->m_puppetLayerClocks.size () || this->m_puppetLayerClocks[index].playing) {
	return;
    }

    const auto held = static_cast<float> (this->m_puppetLayerClocks[index].held);
    this->m_puppetLayerClocks[index].playing = true;
    this->m_puppetLayerClocks[index].offset = 0.0;
    this->setPuppetLayerFrame (index, held);
}

void CImage::pausePuppetLayer (const size_t index) {
    if (index >= this->m_puppetLayerClocks.size () || !this->m_puppetLayerClocks[index].playing) {
	return;
    }

    this->m_puppetLayerClocks[index].held = this->puppetLayerRawFrame (index);
    this->m_puppetLayerClocks[index].playing = false;
}

void CImage::stopPuppetLayer (const size_t index) {
    this->pausePuppetLayer (index);
    if (index < this->m_puppetLayerClocks.size ()) {
	this->m_puppetLayerClocks[index].held = 0.0;
	this->m_puppetLayerClocks[index].ticked = 0.0;
    }
}

void CImage::passPuppetEvents () {
    const auto& layers = this->getImage ().animationLayers;
    for (size_t index = 0; index < this->m_puppetLayerClocks.size (); index++) {
	const auto* animation = this->puppetLayerAnimation (index);
	// not from a hidden layer, as in a 3D model
	if (animation == nullptr || animation->events.empty () || !layers[index]->visible->value->getBool ()) {
	    continue;
	}
	const double frame = this->puppetLayerRawFrame (index);
	const double before = std::exchange (this->m_puppetLayerClocks[index].ticked, frame);
	const auto mode = animation->mode == "single" ? TimelineAnimation::Single
	    : animation->mode == "mirror"	      ? TimelineAnimation::Mirror
						      : TimelineAnimation::Loop;
	// a "single" runs on past its end, so an event there is passed like any other
	for (auto& event : crossedEvents (animation->events, before, frame, animation->frameCount, mode, false)) {
	    this->getScene ().getScriptEngine ().queueAnimationEvent (this->getId (), std::move (event));
	}
    }
}

void CImage::updatePuppetAnimation () {
    if ((this->m_puppetAnimations.empty () && !this->m_puppetHasRest) || this->m_puppetBones.empty ()
	|| this->m_puppetVertexBones.empty ()) {
	return;
    }

    this->passPuppetEvents ();

    // the scene clock, which --record steps exactly, so renders stay reproducible
    this->posePuppet (this->activePuppetLayers (), this->getScene ().getTime (), this->m_puppetSkinnedPositions);
    this->updatePuppetPositionBuffer (this->m_puppetSize, this->m_puppetSkinnedPositions);
}

std::vector<glm::mat4> CImage::posePuppetBones (const std::vector<PuppetLayer>& layers, const double time) const {
    const auto poseMatrix = [] (const PuppetAnimationFrame& pose) {
	return glm::scale (glm::translate (glm::mat4 (1.0f), pose.position) * glm::mat4_cast (pose.rotation), pose.scale);
    };
    const auto mixFrames = [] (const PuppetAnimationFrame& from, const PuppetAnimationFrame& to, const float blend) {
	return PuppetAnimationFrame {
	    .position = glm::mix (from.position, to.position, blend),
	    .rotation = glm::slerp (from.rotation, to.rotation, blend),
	    .scale = glm::mix (from.scale, to.scale, blend),
	};
    };
    const auto framePosition = [] (const PuppetLayer& layer, const double time) -> float {
	const auto& animation = *layer.animation;
	const auto length = static_cast<double> (animation.frameCount);
	double frame = layer.clock.playing ? time * animation.fps * layer.rate + layer.clock.offset : layer.clock.held;

	if (length <= 0.0) {
	    return 0.0f;
	}
	if (animation.mode == "single") {
	    return static_cast<float> (std::clamp (frame, 0.0, length));
	}
	if (animation.mode == "mirror") {
	    frame = std::fmod (frame, length * 2.0);
	    if (frame < 0.0) {
		frame += length * 2.0;
	    }
	    return static_cast<float> (frame > length ? length * 2.0 - frame : frame);
	}
	frame = std::fmod (frame, length);
	return static_cast<float> (frame < 0.0 ? frame + length : frame);
    };

    const size_t boneCount = this->m_puppetBones.size ();
    std::vector<float> frames (layers.size ());
    for (size_t index = 0; index < layers.size (); index++) {
	frames[index] = framePosition (layers[index], time);
    }

    std::vector<glm::mat4> world (boneCount);
    for (size_t bone = 0; bone < boneCount; bone++) {
	// the rest pose, unless a normal layer sets it
	const int parent = this->m_puppetBones[bone].parent;
	glm::mat4 local = this->m_puppetBones[bone].restLocal;

	for (size_t index = 0; index < layers.size (); index++) {
	    const auto& layer = layers[index];
	    const auto& track = layer.animation->tracks[bone];
	    const auto frame = std::min (static_cast<size_t> (frames[index]), track.size () - 1);
	    const auto next = std::min (frame + 1, track.size () - 1);
	    const glm::mat4 sampled
		= poseMatrix (mixFrames (track[frame], track[next], frames[index] - static_cast<float> (frame)));

	    if (layer.additive) {
		// an additive track holds absolute poses too; it adds its change from the rest pose, as WE does.
		// Taken from the track's first frame (upstream PR #625), 3521337568's "动画 6", whose first frame
		// is far from bind but later frames are near it, drew Lucy ~1.3x too large and shifted left
		const glm::mat4 delta = glm::inverse (this->m_puppetBones[bone].restLocal) * sampled;
		local = local * (layer.weight == 1.0f ? delta : glm::mat4 (1.0f) + layer.weight * (delta - glm::mat4 (1.0f)));
	    } else {
		local = layer.weight == 1.0f ? sampled : local + layer.weight * (sampled - local);
	    }
	}

	world[bone] = parent >= 0 ? world[parent] * local : local;
    }

    return world;
}

std::optional<glm::mat4> CImage::puppetAttachment (const std::string& name) const {
    const auto it = this->m_puppetAttachments.find (name);
    if (it == this->m_puppetAttachments.end ()) {
	return std::nullopt;
    }

    // a puppet without animations or a rest pose has no bones left (loadPuppetMesh drops them): bind pose
    glm::mat4 world = it->second.bindWorld;
    if (it->second.bone < this->m_puppetBones.size ()) {
	world = this->posePuppetBones (this->activePuppetLayers (), this->getScene ().getTime ())[it->second.bone];
    }

    return world * it->second.local;
}

void CImage::posePuppet (const std::vector<PuppetLayer>& layers, const double time, std::vector<GLfloat>& positions) const {
    const size_t boneCount = this->m_puppetBones.size ();
    std::vector<glm::mat4> skin = this->posePuppetBones (layers, time);
    for (size_t bone = 0; bone < boneCount; bone++) {
	skin[bone] = skin[bone] * this->m_puppetBones[bone].inverseBindWorld;
    }

    const size_t vertexCount = this->m_puppetRawPositions.size () / 3;
    positions.resize (this->m_puppetRawPositions.size ());
    for (size_t index = 0; index < vertexCount; index++) {
	const glm::vec4 base (
	    this->m_puppetRawPositions[index * 3], this->m_puppetRawPositions[index * 3 + 1],
	    this->m_puppetRawPositions[index * 3 + 2], 1.0f
	);
	glm::vec3 result (0.0f);
	float totalWeight = 0.0f;
	for (int component = 0; component < 4; component++) {
	    const float weight = this->m_puppetVertexWeights[index][component];
	    const uint32_t bone = this->m_puppetVertexBones[index][component];
	    if (weight <= 0.0f || bone >= boneCount) {
		continue;
	    }

	    result += weight * glm::vec3 (skin[bone] * base);
	    totalWeight += weight;
	}

	result = totalWeight <= 0.0f ? glm::vec3 (base) : result / totalWeight;

	positions[index * 3] = result.x;
	positions[index * 3 + 1] = result.y;
	// flatten depth: z orders the parts, which the index buffer already does, and
	// rotated bones would otherwise push vertices out of the FBO's [-1, 1] clip range
	positions[index * 3 + 2] = 0.0f;
    }
}

glm::vec2 CImage::computePuppetCanvasSize (const glm::vec2& size) {
    // autosize: grow the canvas symmetrically so the animated puppet never clips at the FBO
    // edges. The layers loop at unrelated periods, so sample the blend over 30 s at 30 Hz
    this->m_puppetOffset = { 0.0f, 0.0f };
    glm::vec2 lo = -size / 2.0f;
    glm::vec2 hi = size / 2.0f;

    const auto layers = this->activePuppetLayers ();
    if ((layers.empty () && !this->m_puppetHasRest) || this->m_puppetBones.empty ()) {
	return size;
    }

    std::vector<GLfloat> positions;
    for (int sample = 0; sample < 900; sample++) {
	this->posePuppet (layers, static_cast<float> (sample) / 30.0f, positions);
	for (size_t index = 0; index + 2 < positions.size (); index += 3) {
	    lo = glm::min (lo, glm::vec2 (positions[index], positions[index + 1]));
	    hi = glm::max (hi, glm::vec2 (positions[index], positions[index + 1]));
	}
    }

    const glm::vec2 maxAbs = glm::max (glm::abs (lo), glm::abs (hi));
    const glm::vec2 symmetric = { std::ceil (maxAbs.x) * 2.0f, std::ceil (maxAbs.y) * 2.0f };

    GLint maxTexture = 0;
    glGetIntegerv (GL_MAX_TEXTURE_SIZE, &maxTexture);
    const auto limit = static_cast<float> (maxTexture > 0 ? maxTexture : 16384);
    if (symmetric.x <= limit && symmetric.y <= limit) {
	return symmetric;
    }

    // a puppet that slides far (2477602742's trains: 5327 px wide, moving ~20000 px) would need a
    // canvas past GL's limit, and the FBO can't be created. Only the part that can reach the screen
    // is ever seen, so on that axis the canvas covers the screen's footprint in mesh units (plus room
    // for parallax) and m_puppetOffset moves the quad over it
    const auto transform = this->resolveTransform (this->getImage ());
    const auto sceneSize
	= glm::vec2 (static_cast<float> (this->getScene ().getWidth ()), static_cast<float> (this->getScene ().getHeight ()));
    const float margin = this->getScene ().getScene ().camera.parallax.enabled->value->getBool ()
	? std::max (sceneSize.x, sceneSize.y)
	: 2.0f;
    glm::vec2 result = symmetric;
    for (int axis = 0; axis < 2; axis++) {
	if (symmetric[axis] <= limit) {
	    continue;
	}
	float a = -maxAbs[axis];
	float b = maxAbs[axis];
	const float scale = transform.scale[axis];
	if (transform.angle == 0.0f && scale != 0.0f) {
	    float screenA = (-margin - transform.origin[axis]) / scale;
	    float screenB = (sceneSize[axis] + margin - transform.origin[axis]) / scale;
	    if (screenA > screenB) {
		std::swap (screenA, screenB);
	    }
	    a = std::max (lo[axis], screenA);
	    b = std::min (hi[axis], screenB);
	    if (a >= b) {
		// never on screen on this axis: any small canvas will do
		a = 0.0f;
		b = 1.0f;
	    }
	}
	if (b - a > limit) {
	    // still too big (rotated layer, or a huge margin): keep the middle of the range
	    const float centre = (a + b) / 2.0f;
	    a = centre - limit / 2.0f;
	    b = centre + limit / 2.0f;
	}
	result[axis] = std::ceil (b - a);
	this->m_puppetOffset[axis] = (a + b) / 2.0f;
    }
    sLog.out (
	"Puppet ", *this->getImage ().model->puppet, ": canvas ", symmetric.x, "x", symmetric.y, " is past GL's ", limit,
	", clipped to the on-screen part ", result.x, "x", result.y, " centred at ", this->m_puppetOffset.x, ",",
	this->m_puppetOffset.y
    );
    return result;
}

void CImage::updatePuppetPositionBuffer (const glm::vec2& size, const std::vector<GLfloat>& rawPositions) {
    if (rawPositions.empty ()) {
	return;
    }

    std::vector<GLfloat> positions;
    positions.reserve (rawPositions.size ());
    for (size_t index = 0; index + 2 < rawPositions.size (); index += 3) {
	positions.push_back (size.x / 2.0f + rawPositions[index] - this->m_puppetOffset.x);
	positions.push_back (size.y / 2.0f - (rawPositions[index + 1] - this->m_puppetOffset.y));
	positions.push_back (rawPositions[index + 2]);
    }

    if (this->m_puppetSpacePosition == GL_NONE) {
	glGenBuffers (1, &this->m_puppetSpacePosition);
    }
    glBindBuffer (GL_ARRAY_BUFFER, this->m_puppetSpacePosition);
    glBufferData (GL_ARRAY_BUFFER, positions.size () * sizeof (GLfloat), positions.data (), GL_DYNAMIC_DRAW);
}

void CImage::setupPuppetGeometryCallback (Effects::CPass* pass) const {
    pass->setGeometryCallback (
	[this, pass] () {
	    const GLint position = glGetAttribLocation (pass->getProgramID (), "a_Position");
	    const GLint texCoord = glGetAttribLocation (pass->getProgramID (), "a_TexCoord");

	    if (position >= 0) {
		glEnableVertexAttribArray (position);
		glBindBuffer (GL_ARRAY_BUFFER, this->m_puppetSpacePosition);
		glVertexAttribPointer (position, 3, GL_FLOAT, GL_FALSE, 0, nullptr);
	    }

	    if (texCoord >= 0) {
		glEnableVertexAttribArray (texCoord);
		glBindBuffer (GL_ARRAY_BUFFER, this->m_puppetTexCoord);
		glVertexAttribPointer (texCoord, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
	    }
	},
	[this] () {
	    GLint currentFramebuffer = 0;
	    glGetIntegerv (GL_DRAW_FRAMEBUFFER_BINDING, &currentFramebuffer);
	    // clear only the layer's own buffers: a compose parent's buffer (renderInto) already holds the
	    // siblings drawn before this one. 3448290956's eyelid and ahoge puppets erased the face and hair
	    const bool sharedTarget = currentFramebuffer == static_cast<GLint> (this->getScene ().getFBO ()->getFramebuffer ())
		|| (this->m_redirectFBO != nullptr
		    && currentFramebuffer == static_cast<GLint> (this->m_redirectFBO->getFramebuffer ()));
	    if (!sharedTarget) {
		GLfloat previousClearColor[4] = {};
		glGetFloatv (GL_COLOR_CLEAR_VALUE, previousClearColor);
		glClearColor (0.0f, 0.0f, 0.0f, 0.0f);
		glClear (GL_COLOR_BUFFER_BIT);
		glClearColor (
		    previousClearColor[0], previousClearColor[1], previousClearColor[2], previousClearColor[3]
		);
	    }
	    // the MDL mesh winds counter-clockwise with y up; updatePuppetPositionBuffer flips y,
	    // so its front faces arrive clockwise. With "cullmode": "normal" GL would cull the
	    // whole mesh (3363252053, 3448877775 drew as slivers); WE keeps it and culls only the
	    // odd clockwise triangle, which GL_CW here reproduces
	    glFrontFace (GL_CW);
	    glBindBuffer (GL_ELEMENT_ARRAY_BUFFER, this->m_puppetIndices);
	    glDrawElements (GL_TRIANGLES, this->m_puppetIndexCount, GL_UNSIGNED_SHORT, nullptr);
	    glFrontFace (GL_CCW);
	},
	[pass] () {
	    const GLint position = glGetAttribLocation (pass->getProgramID (), "a_Position");
	    const GLint texCoord = glGetAttribLocation (pass->getProgramID (), "a_TexCoord");

	    if (position >= 0) {
		glDisableVertexAttribArray (position);
	    }

	    if (texCoord >= 0) {
		glDisableVertexAttribArray (texCoord);
	    }
	}
    );
}

void CImage::setup () {
    // do not double-init stuff, that's bad!
    if (this->m_initialized) {
	return;
    }

    // what scripts read as thisLayer.size: the layer's own size, before scale
    this->m_scriptSize.update (this->m_size, DynamicValue::UpdateSource::Initialization);

    // TODO: CHECK ORDER OF THINGS, 2419444134'S ID 27 DEPENDS ON 104'S COMPOSITE_A WHEN OUR LAST RENDER IS ON
    // COMPOSITE_B
    // TODO: SUPPORT PASSTHROUGH (IT'S A SHADER)
    if (this->m_image.model->passthrough) {
	// passthrough images without effects are bad, do not draw them. Unless another layer samples this one's
	// composite: then it still copies the scene into _rt_imageLayerComposite_<id>_a, offscreen (2983846453's
	// clipping mask filled the switch's frame from compose layer 89 and showed black around it)
	const bool feedsOthers = this->getScene ().isDependency (this->getId ());
	if (this->m_image.effects.empty () && !feedsOthers) {
	    return;
	}

	// Some have attempted to declare effects with visible set to false.
	bool allEffectsInvisible = true;
	for (const auto& cur : this->m_image.effects) {
	    if (canShowEffect (*cur)) {
		allEffectsInvisible = false;
		break;
	    }
	}

	if (allEffectsInvisible && !feedsOthers) {
	    return;
	}
    }

    const auto& debug = this->getScene ().getContext ().getApp ().getContext ().settings.render.debug;

    // WE sets BLENDMODE on the layer's own material (FUN_14023fc30), so a puppet's mesh blends with a copy of the
    // scene triangle by triangle, a later transparent one putting the scene back. Through a buffer the alpha was
    // squared and those cut-outs were lost (3808922316's shadows)
    const int colorBlendMode = this->m_image.colorBlendMode->value->getInt ();
    const bool meshBlends = !debug.baseOnly && this->m_hasPuppetMesh && colorBlendMode > 0 && colorBlendMode != 31
	&& this->getImage ().model->material->passes.size () == 1
	&& (*this->getImage ().model->material->passes.begin ())->shader.starts_with ("genericimage");
    std::shared_ptr<FBOProvider> meshProvider = nullptr;
    if (meshBlends) {
	this->m_materials.colorBlending.override = std::make_unique<ImageEffectPassOverride> (ImageEffectPassOverride {
	    .id = -1,
	    .combos = { { "BLENDMODE", colorBlendMode } },
	    .constants = {},
	    .textures = {},
	});
	auto& scene = this->getScene ();
	auto backdrop = scene.FBOProvider::find ("_rt_puppetBackdrop");
	if (backdrop == nullptr) {
	    const auto target = scene.getFBO ();
	    const glm::vec2 size { target->getRealWidth (), target->getRealHeight () };
	    backdrop = scene.create (
		"_rt_puppetBackdrop", target->getFormat (), TextureFlags_ClampUVs, 1.0f, size, size
	    );
	}
	meshProvider = std::make_shared<FBOProvider> (this);
	meshProvider->share ("_rt_FullFrameBuffer", backdrop);
    }

    // copy pass to the composite layer
    for (const auto& cur : this->getImage ().model->material->passes) {
	if (meshBlends && !this->m_atlasEffects) {
	    this->m_passes.push_back (new CPass (
		*this, meshProvider, *cur, *this->m_materials.colorBlending.override, std::nullopt, std::nullopt
	    ));
	    this->m_meshBackdrop = meshProvider->find ("_rt_FullFrameBuffer");
	    continue;
	}
	this->m_passes.push_back (
	    new CPass (*this, std::make_shared<FBOProvider> (this), *cur, std::nullopt, std::nullopt, std::nullopt)
	);
    }

    // passes of effects whose "visible" is a script
    std::map<const CPass*, const DynamicValue*> scriptedPasses;

    // prepare the passes list
    if (!debug.baseOnly && !this->getImage ().effects.empty ()) {
	// generate the effects used by this material
	for (const auto& cur : this->m_image.effects) {
	    if (std::find (debug.skipEffects.begin (), debug.skipEffects.end (), static_cast<int> (cur->id))
		!= debug.skipEffects.end ()) {
		continue;
	    }

	    // do not add non-visible effects, this might need some adjustements tho as some effects might not be
	    // visible but affect the output of the image...
	    if (!canShowEffect (*cur)) {
		continue;
	    }

	    const std::size_t effectStart = this->m_passes.size ();
	    const auto fboProvider = std::make_shared<FBOProvider> (this);

	    // create all the fbos for this effect
	    for (const auto& fbo : cur->effect->fbos) {
		this->m_layerSizedFBOs.emplace_back (
		    fboProvider->create (
			*fbo, this->m_mainFBO->getFlags (), this->getSize (),
			this->getScene ().getScene ().hdr
		    ),
		    fbo.get ()
		);
	    }

	    // TODO: MAKE USE OF ZIP OPERATOR IN BOOST? WAY OVERKILL JUST FOR THIS...

	    auto curEffect = cur->effect->passes.begin ();
	    auto endEffect = cur->effect->passes.end ();
	    auto curOverride = cur->passOverrides.begin ();
	    auto endOverride = cur->passOverrides.end ();

	    for (; curEffect != endEffect; ++curEffect) {
		if (!(*curEffect)->material.has_value ()) {
		    if (!(*curEffect)->command.has_value ()) {
			sLog.error ("Pass without material and command not supported");
			continue;
		    }

		    if (!(*curEffect)->source.has_value ()) {
			sLog.error ("Pass without material and source not supported");
			continue;
		    }

		    if (!(*curEffect)->target.has_value ()) {
			sLog.error ("Pass without material and target not supported");
			continue;
		    }

		    // the fluid simulation's last step: what this frame wrote is what the next one reads
		    if ((*curEffect)->command == Command_Swap) {
			const auto a = fboProvider->find ((*curEffect)->source.value ());
			const auto b = fboProvider->find ((*curEffect)->target.value ());
			if (a == nullptr || b == nullptr || this->m_passes.size () == effectStart) {
			    sLog.error ("Cannot swap ", (*curEffect)->source.value (), " and ", (*curEffect)->target.value ());
			    continue;
			}
			this->m_passes.back ()->swapAfter (a, b);
			continue;
		    }

		    auto virtualPass
			= std::make_unique<MaterialPass> (MaterialPass { .blending = BlendingMode_Normal,
									 .cullmode = CullingMode_Disable,
									 .depthtest = DepthtestMode_Disabled,
									 .depthwrite = DepthwriteMode_Disabled,
									 .shader = "commands/copy",
									 .textures = { { 0, *(*curEffect)->source } },
									 .combos = {},
									 .constants = {} });

		    const auto& config = *this->m_virtualPassess.emplace_back (std::move (virtualPass));

		    // build a pass for a copy shader
		    this->m_passes.push_back (new CPass (
			*this, fboProvider, config, std::nullopt, std::nullopt, (*curEffect)->target.value ()
		    ));
		} else {
		    for (auto& pass : (*curEffect)->material.value ()->passes) {
			const auto override = curOverride != endOverride
			    ? **curOverride
			    : std::optional<std::reference_wrapper<const ImageEffectPassOverride>> (std::nullopt);
			const auto target = (*curEffect)->target.has_value ()
			    ? *(*curEffect)->target
			    : std::optional<std::reference_wrapper<std::string>> (std::nullopt);

			this->m_passes.push_back (
			    new CPass (*this, fboProvider, *pass, override, (*curEffect)->binds, target)
			);
		    }

		    if (curOverride != endOverride) {
			++curOverride;
		    }
		}
	    }

	    if (cur->visible->value->getScriptSource ().has_value ()) {
		for (std::size_t i = effectStart; i < this->m_passes.size (); i++) {
		    scriptedPasses.emplace (this->m_passes[i], cur->visible->value.get ());
		}
	    }
	}
    }

    if (!debug.baseOnly && !this->m_image.textLayer) {
	const auto magentaCompositeTint = findMagentaCompositeTint (this->m_image, debug.skipEffects);
	if (magentaCompositeTint.has_value ()) {
	    auto tintOverride = std::make_unique<ImageEffectPassOverride> (ImageEffectPassOverride {
		.id = -1,
		.combos = {
		    { "BLENDMODE", 30 },
		},
		.constants = {},
		.textures = {},
	    });
	    tintOverride->constants.emplace ("color", UserSettingBuilder::fromValue (magentaCompositeTint.value ()));
	    tintOverride->constants.emplace ("alpha", UserSettingBuilder::fromValue (1.0f));

	    this->m_materials.compatibilityMaterials.emplace_back (
		MaterialParser::load (this->getScene ().getScene ().project, "materials/effects/tint.json")
	    );
	    this->m_materials.compatibilityOverrides.emplace_back (std::move (tintOverride));

	    this->m_passes.push_back (new CPass (
		*this, std::make_shared<FBOProvider> (this),
		**this->m_materials.compatibilityMaterials.back ()->passes.begin (),
		*this->m_materials.compatibilityOverrides.back (), std::nullopt, std::nullopt
	    ));
	}
    }

    // a puppet whose effects ran on its atlas: draw the result through the mesh
    if (this->m_atlasEffects && this->m_passes.size () > 1) {
	if (meshBlends) {
	    this->m_passes.push_back (new CPass (
		*this, meshProvider, **this->getImage ().model->material->passes.begin (),
		*this->m_materials.colorBlending.override, this->m_atlasBinds, std::nullopt
	    ));
	    this->m_meshBackdrop = meshProvider->find ("_rt_FullFrameBuffer");
	} else {
	    this->m_passes.push_back (new CPass (
		*this, std::make_shared<FBOProvider> (this), **this->getImage ().model->material->passes.begin (),
		std::nullopt, this->m_atlasBinds, std::nullopt
	    ));
	}
	// the copy pass already multiplied the atlas by the layer's colour and alpha (g_Color4); WE 2.9.23
	// resets g_Color4 to (1,1,1,1) before drawing the final pass (FUN_140245280)
	this->m_neutralColor4 = { 1.0f, 1.0f, 1.0f, 1.0f };
	this->m_passes.back ()->addUniform ("g_Color4", &this->m_neutralColor4);
    } else {
	this->m_atlasEffects = false;
	this->scalePuppetTexCoords ();
    }

    // extra render pass if there's any blending to be done. Mode 31 (additive) never uses shader BLENDMODE=31
    // in WE 2.9.23 (FUN_14023fc30 maps 0x1f -> 0; FUN_14026eaa0 / FUN_140245280 use hardware BlendingMode_Additive).
    // On a 1-pass layer this keeps mip filtering (3437487219's rim glow); on a multi-pass layer routePasses()
    // moves Additive to the last pass, avoiding genericimage3's gl_FragColor.a = screen.a overwriting earlier
    // overlapping puppet triangles with screen.rgb (3238423642's shoulder bite)
    if (!debug.baseOnly && this->m_image.colorBlendMode->value->getInt () == 31) {
	this->m_passes.front ()->setBlendingMode (BlendingMode_Additive);
    } else if (this->m_meshBackdrop != nullptr) {
	// the mesh pass blends by itself
    } else if (!debug.baseOnly && this->m_image.colorBlendMode->value->getInt () > 0) {
	this->m_materials.colorBlending.material
	    = MaterialParser::load (this->getScene ().getScene ().project, "materials/util/effectpassthrough.json");
	this->m_materials.colorBlending.override = std::make_unique<ImageEffectPassOverride> (ImageEffectPassOverride {
            .id = -1,
            .combos = {
                {"BLENDMODE", this->m_image.colorBlendMode->value->getInt()},
            },
            .constants = {},
            .textures = {},
        });

	this->m_passes.push_back (new CPass (
	    *this, std::make_shared<FBOProvider> (this), **this->m_materials.colorBlending.material->passes.begin (),
	    *this->m_materials.colorBlending.override, std::nullopt, std::nullopt
	));
	// this pass only blends the finished layer onto the scene: the object's colour was already used (a
	// solid layer's fill, an image's tint). Multiplying by it again turned 3326873240's white component
	// bars (2089: additive, colour scripted to black, bars drawn white over it) into the static colour.
	// The object's alpha too: the first pass already multiplied by g_Color4.w, so keeping it here made the
	// opacity alpha squared (3302695207's "snow5" tint, alpha 0.54, blended at 0.29; WE measured 0.54)
	this->m_neutralColor4 = { 1.0f, 1.0f, 1.0f, 1.0f };
	this->m_passes.back ()->addUniform ("g_Color4", &this->m_neutralColor4);
	this->m_colorBlendPass = this->m_passes.back ();
    }

    for (auto* pass : this->m_passes) {
	const auto scripted = scriptedPasses.find (pass);
	this->m_allPasses.push_back (
	    { pass, scripted == scriptedPasses.end () ? nullptr : scripted->second, pass->getBlendingMode () }
	);
    }

    CRenderable::setup ();

    this->routePasses ();
    this->m_initialized = true;
}

void CImage::routePasses () {
    this->m_passes.clear ();
    this->m_routedVisible = this->isShown ();

    for (auto& entry : this->m_allPasses) {
	entry.routed = entry.visible == nullptr || entry.visible->getBool ();
	entry.pass->setBlendingMode (entry.blending);
	entry.pass->setDepthSource (nullptr);

	if (entry.routed) {
	    this->m_passes.push_back (entry.pass);
	}
    }

    // if there's more than one pass the blendmode has to be moved from the beginning to the end
    if (this->m_passes.size () > 1) {
	const auto first = this->m_passes.begin ();
	const auto last = this->m_passes.rbegin ();

	(*last)->setBlendingMode ((*first)->getBlendingMode ());
	(*first)->setBlendingMode (BlendingMode_Normal);
	// and its depth test and write: the last pass is the one that draws the layer on the scene (WE does the same)
	(*last)->setDepthSource (&(*first)->getPass ());

	// a shape quad's light adds onto the scene. lightshafts with DIRECTDRAW writes rgb = colour * fx,
	// a = fx; the solid layer's translucent composite darkened the scene under the rays. Measured on
	// 3366554210 against WE over a 20 s cycle: WE's additive (src alpha, one) matches the level and
	// falloff, pure one/one is 2x too bright, premultiplied over darkens
	if (this->m_image.shapeQuad) {
	    (*last)->setBlendingMode (BlendingMode_Additive);
	}
    }

    // the ping-pong starts over
    this->m_currentMainFBO = this->m_mainFBO;
    this->m_currentSubFBO = this->m_subFBO;
    this->setupPasses ();
}

void CImage::refreshRouting () {
    bool changed = this->m_routedVisible != this->isShown ();

    for (const auto& entry : this->m_allPasses) {
	changed |= entry.visible != nullptr && entry.routed != entry.visible->getBool ();
    }

    if (changed) {
	this->routePasses ();
    }
}

void CImage::extendShapeQuad (glm::vec2& size) {
    for (const auto& effect : this->m_image.effects) {
	for (const auto& pass : effect->passOverrides) {
	    std::array<const Data::Model::UserSetting*, 4> points {};
	    for (int i = 0; i < 4; i++) {
		const auto it = pass->constants.find ("point" + std::to_string (i));
		points[i] = it == pass->constants.end () ? nullptr : it->second.get ();
	    }
	    if (std::ranges::any_of (points, [] (const auto* p) { return p == nullptr; })) {
		continue;
	    }

	    std::array<glm::vec2, 4> values;
	    glm::vec2 reach (0.5f);  // half extent around the centre (0.5, 0.5), the square itself at least
	    for (int i = 0; i < 4; i++) {
		values[i] = points[i]->value->getVec2 ();
		reach = glm::max (reach, glm::abs (values[i] - 0.5f));
	    }
	    const glm::vec2 k = reach * 2.0f;
	    if (k.x <= 1.0f && k.y <= 1.0f) {
		continue;
	    }
	    for (int i = 0; i < 4; i++) {
		points[i]->value->update (0.5f + (values[i] - 0.5f) / k, Data::Model::DynamicValue::Initialization);
	    }
	    size *= k;
	    sLog.out ("shape quad ", this->getImage ().id, ": grown ", k.x, " x ", k.y, " to hold its ray quad");
	    return;
	}
    }
}

void CImage::setupPasses () {
    this->m_lightPassMatrices.clear ();
    this->m_lightPassMatrices.reserve (this->m_passes.size ());
    // shaders with LIGHTING place their vertices with g_ViewProjectionMatrix * g_ModelMatrix, lights or not
    const bool worldMatrices = !this->getScene ().getLightArrays ().empty ()
	|| std::ranges::any_of (this->m_passes, [] (const Effects::CPass* pass) {
	       const auto& combos = pass->getPass ().combos;
	       const auto lighting = combos.find ("LIGHTING");
	       return lighting != combos.end () && lighting->second != 0;
	   });
    // do a pass on everything and setup proper inputs and values
    std::shared_ptr<const CFBO> drawTo = this->m_currentMainFBO;
    std::shared_ptr<const TextureProvider> asInput = this->getTexture ();
    GLuint texcoord = this->getTexCoordCopy ();

    auto cur = this->m_passes.begin ();
    auto end = this->m_passes.end ();
    bool first = true;
    bool inTargetEffectSequence = false;
    std::shared_ptr<const TextureProvider> effectInput = nullptr;
    this->m_finalOffscreenFBO = nullptr;

    for (; cur != end; ++cur) {
	// TODO: PROPERLY CHECK EFFECT'S VISIBILITY AND TAKE IT INTO ACCOUNT
	// TODO: THIS REQUIRES ON-THE-FLY EVALUATION OF EFFECTS VISIBILITY TO FIGURE OUT
	// TODO: WHICH ONE IS THE LAST + A FEW OTHER THINGS
	Effects::CPass* pass = *cur;
	std::shared_ptr<const CFBO> prevDrawTo = drawTo;
	bool writesToTarget = false;
	const bool isFirstPass = first;
	// the pass that draws the deformed mesh: the copy, or with atlas effects the final pass
	const bool meshPass = this->m_hasPuppetMesh
	    && (this->m_atlasEffects ? *cur == this->m_passes.back () : isFirstPass);
	GLuint spacePosition = (isFirstPass)
	    ? (meshPass ? this->m_puppetSpacePosition : this->getCopySpacePosition ())
	    : this->getPassSpacePosition ();
	const glm::mat4* projection
	    = (isFirstPass) ? &this->m_modelViewProjectionCopy : &this->m_modelViewProjectionPass;
	const glm::mat4* inverseProjection
	    = (isFirstPass) ? &this->m_modelViewProjectionCopyInverse : &this->m_modelViewProjectionPassInverse;
	first = false;

	if (meshPass) {
	    // keep an explicit blend mode such as Additive (mode 31); only promote Normal (including pass 0
	    // cleared to Normal by routePasses) so overlapping transparent mesh triangles blend properly
	    if (pass->getBlendingMode () == BlendingMode_Normal) {
		pass->setBlendingMode (BlendingMode_Translucent);
	    }
	    this->setupPuppetGeometryCallback (pass);
	}

	pass->setModelMatrix (&this->m_modelMatrix);
	pass->setViewProjectionMatrix (&this->m_viewProjectionMatrix);

	writesToTarget = this->configurePassTarget (pass, drawTo, asInput, effectInput, inTargetEffectSequence);
	// determine if it's the last element in the list as this is a screen-copy-like process
	// TODO: PROPERLY CHECK IF THIS IS ALL THAT'S NEEDED
	if (!writesToTarget && this->shouldRenderFinalPass (std::next (cur) == end)) {
	    // where the final pass would land were it not the last (renderDependencyComposite)
	    if (!meshPass) {
		this->m_finalOffscreenFBO = drawTo;
	    }
	    // TODO: PROPERLY CHECK EFFECT'S VISIBILITY AND TAKE IT INTO ACCOUNT
	    spacePosition = this->m_sceneLocalPosition;
	    drawTo = this->getScene ().getFBO ();
	    projection = &this->m_modelViewProjectionScreenLocal;
	    inverseProjection = &this->m_modelViewProjectionScreenLocalInverse;
	    // the puppet's geometry callback still feeds FBO-local positions
	    if (meshPass) {
		projection = &this->m_puppetModelViewProjectionScreen;
		inverseProjection = &this->m_puppetModelViewProjectionScreenInverse;
	    }
	}

	// g_ModelMatrix must put v_WorldPos where the light origins are, and the two matrices together the layer on the
	// screen (3652110998's unlit Milky Way was off it). Other layers keep the layer ortho, which no shader output
	// depends on, so their renders stay bit-exact
	if (worldMatrices) {
	    // a puppet drawn straight to the screen still feeds layer-local positions
	    const glm::mat4* model = (drawTo == this->getScene ().getFBO () && !meshPass) ? &this->m_lightModelScreenLocal
											  : &this->m_lightModelCopy;
	    auto& entry = this->m_lightPassMatrices.emplace_back (LightPassMatrices { projection, model, glm::mat4 (1.0f) });
	    entry.viewProjection = *projection * glm::inverse (*model);
	    pass->setModelMatrix (model);
	    pass->setViewProjectionMatrix (&entry.viewProjection);
	}

	pass->setDestination (drawTo);
	pass->setInput (asInput);
	pass->setPreviousInput (inTargetEffectSequence ? effectInput : nullptr);
	pass->setPosition (spacePosition);
	pass->setTexCoord (texcoord);
	pass->setModelViewProjectionMatrix (projection);
	pass->setModelViewProjectionMatrixInverse (inverseProjection);
	if (drawTo == this->getScene ().getFBO ()) {
	    pass->setEffectMatrices (
		projection, inverseProjection, meshPass ? &this->m_lightModelCopy : &this->m_lightModelScreenLocal
	    );
	} else {
	    const EffectMatrices& effect = isFirstPass ? this->m_effectCopy : this->m_effectPass;
	    pass->setEffectMatrices (&effect.mvp, &effect.mvpInverse, &effect.model);
	}
	pass->setLayerMatrices (
	    &this->m_effectTextureProjection, &this->m_effectTextureProjectionInverse, &this->m_layerModel
	);

	texcoord = this->getTexCoordPass ();

	if (writesToTarget) {
	    asInput = drawTo;
	    drawTo = prevDrawTo;
	} else {
	    drawTo = prevDrawTo;
	    this->pinpongFramebuffer (&drawTo, &asInput);
	    inTargetEffectSequence = false;
	    effectInput = nullptr;
	}
    }
}

bool CImage::shouldRenderFinalPass (bool isLastPass) const {
    if (!isLastPass || !this->isShown ()) {
	return false;
    }
    // a passthrough layer with no effect shown only fills its composite for the layers that depend on it
    if (this->m_image.model->passthrough
	&& std::ranges::none_of (this->m_image.effects, [] (const auto& e) { return e->visible->value->getBool (); })) {
	return false;
    }

    const auto& debug = this->getScene ().getContext ().getApp ().getContext ().settings.render.debug;
    return !(debug.noSolidFinal && this->getImage ().model->solidlayer);
}

bool CImage::configurePassTarget (
    Effects::CPass* pass, std::shared_ptr<const CFBO>& drawTo, const std::shared_ptr<const TextureProvider>& asInput,
    std::shared_ptr<const TextureProvider>& effectInput, bool& inTargetEffectSequence
) {
    if (!pass->getTarget ().has_value ()) {
	return false;
    }

    const std::string target = pass->getTarget ().value ();
    std::shared_ptr<const CFBO> resolved = pass->getFBOProvider ()->find (target);
    if (resolved == nullptr) {
	resolved = this->getScene ().findFBO (target);
    }
    if (resolved == nullptr) {
	sLog.error (
	    "Pass target FBO '", target, "' could not be resolved for object ", pass->getRenderable ().getId (),
	    " shader=", pass->getPass ().shader
	);
	return false;
    }

    if (!inTargetEffectSequence) {
	effectInput = asInput;
	inTargetEffectSequence = true;
    }
    drawTo = resolved;
    return true;
}

void CImage::pinpongFramebuffer (std::shared_ptr<const CFBO>* drawTo, std::shared_ptr<const TextureProvider>* asInput) {
    // temporarily store FBOs used
    std::shared_ptr<const CFBO> currentMainFBO = this->m_currentMainFBO;
    std::shared_ptr<const CFBO> currentSubFBO = this->m_currentSubFBO;

    if (drawTo != nullptr) {
	*drawTo = currentSubFBO;
    }
    if (asInput != nullptr) {
	*asInput = currentMainFBO;
    }

    // swap the FBOs
    this->m_currentMainFBO = currentSubFBO;
    this->m_currentSubFBO = currentMainFBO;
}

void CImage::render () {
    // do not try to render something that did not initialize successfully
    if (!this->m_initialized || this->m_zeroSize) {
	return;
    }

    if (!this->isShown ()) {
	// a hidden layer another object lists in "dependencies" still feeds that object's shaders
	if (this->getScene ().isDependency (this->getId ())) {
	    this->renderHiddenDependency ();
	}
	return;
    }

    this->refreshRouting ();

    // a passthrough layer with no effect shown draws nothing (same rule as in setup)
    if (this->m_image.model->passthrough
	&& std::ranges::none_of (this->m_image.effects, [] (const auto& e) { return e->visible->value->getBool (); })) {
	if (this->getScene ().isDependency (this->getId ())) {
	    this->renderHiddenDependency ();
	}
	return;
    }

    glColorMask (true, true, true, true);

    // colour and alpha are user properties and script targets: refresh what the passes point at
    this->updateColor4 ();

    // Always update screen transform (handles rotation + parallax dynamically)
    this->updateScreenSpacePosition ();

    if (this->m_hasPuppetMesh) {
	this->updatePuppetAnimation ();
    }

#if !NDEBUG
    std::string str = "Image ";

    if (this->getScene ().getScene ().camera.bloom.enabled->value->getBool () && this->getId () == -1) {
	str += "bloom";
    } else {
	str += this->getImage ().name + " (" + std::to_string (this->getId ()) + ", "
	    + this->getImage ().model->material->filename + ")";
    }

    glPushDebugGroup (GL_DEBUG_SOURCE_APPLICATION, 0, -1, str.c_str ());
#endif /* DEBUG */

    const bool transparent = this->getContext ().getApp ().getContext ().settings.render.transparent;
    auto cur = this->m_passes.begin ();

    for (const auto end = this->m_passes.end (); cur != end; ++cur) {
	if (std::next (cur) == end) {
	    if (this->m_meshBackdrop != nullptr) {
		const auto from = this->m_redirectFBO != nullptr ? this->m_redirectFBO : this->getScene ().getFBO ();
		glBindFramebuffer (GL_READ_FRAMEBUFFER, from->getFramebuffer ());
		glBindFramebuffer (GL_DRAW_FRAMEBUFFER, this->m_meshBackdrop->getFramebuffer ());
		glBlitFramebuffer (
		    0, 0, static_cast<GLint> (from->getRealWidth ()), static_cast<GLint> (from->getRealHeight ()), 0, 0,
		    static_cast<GLint> (this->m_meshBackdrop->getRealWidth ()),
		    static_cast<GLint> (this->m_meshBackdrop->getRealHeight ()), GL_COLOR_BUFFER_BIT, GL_LINEAR
		);
	    }
	    // a transparent overlay needs the coverage the image adds to the scene (see CPass's blending)
	    glColorMask (
		true, true, true,
		transparent && this->m_redirectFBO == nullptr && (*cur)->getDestination () == this->getScene ().getFBO ()
	    );
	}
	// "copybackground": false on a compose layer: WE clears the layer target to (0, 0, 0, 0) instead of
	// copying the scene into it (3351179520's circular text showed a squashed scene copy in a trapezoid)
	if (cur == this->m_passes.begin () && this->m_image.model->passthrough && !this->m_image.copyBackground) {
	    glBindFramebuffer (GL_FRAMEBUFFER, (*cur)->getDestination ()->getFramebuffer ());
	    glClearColor (0.0f, 0.0f, 0.0f, 0.0f);
	    glClear (GL_COLOR_BUFFER_BIT);
	    this->renderComposeChildren ((*cur)->getDestination ());
	    continue;
	}

	// drawn into a compose layer's buffer: the last pass goes there instead of the scene
	if (std::next (cur) == this->m_passes.end () && this->m_redirectFBO != nullptr
	    && (*cur)->getDestination () == this->getScene ().getFBO ()) {
	    const auto dest = (*cur)->getDestination ();
	    const glm::mat4* mvp = (*cur)->getModelViewProjectionMatrix ();
	    const glm::mat4* inv = (*cur)->getModelViewProjectionMatrixInverse ();
	    this->m_redirectMVP = this->m_redirectToTarget * *mvp;
	    this->m_redirectMVPInverse = glm::inverse (this->m_redirectMVP);
	    (*cur)->setDestination (this->m_redirectFBO);
	    (*cur)->setModelViewProjectionMatrix (&this->m_redirectMVP);
	    (*cur)->setModelViewProjectionMatrixInverse (&this->m_redirectMVPInverse);
	    beginRedirectedDraw (this->m_redirectAlpha);
	    (*cur)->render ();
	    endRedirectedDraw ();
	    (*cur)->setDestination (dest);
	    (*cur)->setModelViewProjectionMatrix (mvp);
	    (*cur)->setModelViewProjectionMatrixInverse (inv);
	    continue;
	}

	(*cur)->render ();

	if (cur == this->m_passes.begin () && this->m_image.model->passthrough) {
	    this->renderComposeChildren ((*cur)->getDestination ());
	}
    }

    // a plain text, the next frame's clear and the blit to the window write alpha too
    if (transparent) {
	glColorMask (true, true, true, true);
    }

    if (this->m_redirectFBO == nullptr && this->getScene ().isDependency (this->getId ())) {
	this->renderDependencyComposite ();
    }

#if !NDEBUG
    glPopDebugGroup ();
#endif /* DEBUG */
}

void CImage::resizeLayer (const glm::vec2& size) {
    for (const auto& [fbo, base] : this->m_layerSizedFBOs) {
	const glm::uvec2 real = base == nullptr ? glm::uvec2 (size) : FBOProvider::sizeFor (*base, size);
	fbo->resize (std::max (1u, real.x), std::max (1u, real.y));
    }
}

bool CImage::isShown () const {
    // the scene skips a layer under a hidden parent, unless another one samples it
    return this->getImage ().visible->value->getBool ()
	&& !(this->getScene ().isDependency (this->getId ()) && this->getScene ().isHiddenByParent (*this));
}

bool CImage::drawsChildren () const {
    return this->m_initialized && !this->m_zeroSize && this->m_image.model->passthrough
	&& this->getImage ().visible->value->getBool ()
	&& std::ranges::any_of (this->m_image.effects, [] (const auto& e) { return e->visible->value->getBool (); });
}

void CImage::renderComposeChildren (const std::shared_ptr<const CFBO>& fbo) {
    const auto* children = this->getScene ().getComposeChildren (this->getId ());
    if (children == nullptr) {
	return;
    }

    // screen clip space -> this layer's buffer, the mapping the copy pass uses: texcoord u 0..1 is scene x
    // m_pos.x..m_pos.z, v 0..1 is scene y m_pos.w..m_pos.y (uploadGeometryBuffers), in clip space -1..1.
    // WE: view = inverse of the layer's world matrix, ortho +-size/2 (FUN_1401ecb20); fullscreen keeps the screen,
    // here the part of the canvas that is on it
    glm::mat4 toTarget (1.0f);
    if (this->getImage ().model->fullscreen) {
	const glm::vec4 part = this->screenPart () * 2.0f - 1.0f;
	const glm::vec2 half = glm::vec2 (part.z - part.x, part.w - part.y) / 2.0f;
	toTarget = glm::scale (toTarget, { 1.0f / half.x, 1.0f / half.y, 1.0f });
	toTarget = glm::translate (toTarget, { -(part.x + part.z) / 2.0f, -(part.y + part.w) / 2.0f, 0.0f });
    } else {
	const float w = this->m_pos.z - this->m_pos.x;
	const float h = this->m_pos.y - this->m_pos.w;
	glm::mat4 local = glm::translate (glm::mat4 (1.0f), { -1.0f, -1.0f, 0.0f });
	local = glm::scale (local, { 2.0f / w, 2.0f / h, 0.0f });
	local = glm::translate (local, { -this->m_pos.x, -this->m_pos.w, 0.0f });
	toTarget = local * this->m_modelViewProjectionScreenInverse;
    }

    // copybackground false: WE draws the children with alpha MAX blending and alpha written (renderer +0xe8),
    // so they cover the cleared (0, 0, 0, 0) buffer; with the copied scene underneath alpha stays as copied
    const bool writeAlpha = !this->m_image.copyBackground;
    for (CObject* child : *children) {
	if (this->getScene ().shouldDraw (*child)) {
	    child->renderInto (fbo, toTarget, writeAlpha);
	}
    }
    glColorMask (true, true, true, true);
}

// a visible layer whose composite another layer samples by name: WE leaves the layer's whole result in
// _rt_imageLayerComposite_<id>_a, the final pass included, while our final pass only reaches the scene.
// 2745810856's xray read c2 at the copy, before its tint: the tattoo glow came out cyan, not blue.
// Draw the final pass once more into the ping-pong buffer it would use were it not last, then into _a
void CImage::renderDependencyComposite () {
    if (this->m_finalOffscreenFBO == nullptr || this->m_passes.empty ()) {
	return;
    }
    Effects::CPass* pass = this->m_passes.back ();
    if (pass->getDestination () != this->getScene ().getFBO ()) {
	return;
    }
    // WE blends with the scene only in the draw onto it (FUN_140245280), so the composite holds the layer before that
    // (3827775516's lower eyelid, multiplied with the sky behind it, left a pale patch on the cheek)
    if (pass == this->m_colorBlendPass && this->m_passes.size () > 1) {
	this->copyToComposite (this->m_passes[this->m_passes.size () - 2]->getDestination ());
	return;
    }

    const auto dest = pass->getDestination ();
    const glm::mat4* mvp = pass->getModelViewProjectionMatrix ();
    const glm::mat4* inv = pass->getModelViewProjectionMatrixInverse ();
    const BlendingMode blending = pass->getBlendingMode ();
    const bool lit = !this->m_lightPassMatrices.empty () && this->m_lightPassMatrices.size () == this->m_passes.size ();
    glm::mat4 litViewProjection (1.0f);
    // a layer without effects draws its picture in its only pass, which is the copy when offscreen (3742497499's
    // background, seen through its DREAMLIKE letters)
    const bool lone = this->m_passes.size () == 1;
    const glm::mat4& projection = lone ? this->m_modelViewProjectionCopy : this->m_modelViewProjectionPass;
    const EffectMatrices& effect = lone ? this->m_effectCopy : this->m_effectPass;

    pass->setDestination (this->m_finalOffscreenFBO);
    pass->setPosition (lone ? this->getCopySpacePosition () : this->getPassSpacePosition ());
    pass->setModelViewProjectionMatrix (&projection);
    pass->setModelViewProjectionMatrixInverse (
	lone ? &this->m_modelViewProjectionCopyInverse : &this->m_modelViewProjectionPassInverse
    );
    // the layer's buffers hold what the pass writes, as between effect passes
    pass->setBlendingMode (BlendingMode_Normal);
    if (lit) {
	litViewProjection = projection * glm::inverse (this->m_lightModelCopy);
	pass->setModelMatrix (&this->m_lightModelCopy);
	pass->setViewProjectionMatrix (&litViewProjection);
    }
    pass->setEffectMatrices (&effect.mvp, &effect.mvpInverse, &effect.model);
    glColorMask (true, true, true, true);
    pass->render ();

    pass->setDestination (dest);
    pass->setPosition (this->m_sceneLocalPosition);
    pass->setModelViewProjectionMatrix (mvp);
    pass->setModelViewProjectionMatrixInverse (inv);
    pass->setBlendingMode (blending);
    if (lit) {
	auto& entry = this->m_lightPassMatrices.back ();
	pass->setModelMatrix (entry.model);
	pass->setViewProjectionMatrix (&entry.viewProjection);
    } else {
	pass->setModelMatrix (&this->m_modelMatrix);
	pass->setViewProjectionMatrix (&this->m_viewProjectionMatrix);
    }
    pass->setEffectMatrices (mvp, inv, &this->m_lightModelScreenLocal);

    this->copyToComposite (this->m_finalOffscreenFBO);
}

void CImage::copyToComposite (const std::shared_ptr<const CFBO>& from) const {
    if (from == this->m_mainFBO || from != this->m_subFBO) {
	return;
    }
    const auto w = static_cast<GLint> (from->getRealWidth ());
    const auto h = static_cast<GLint> (from->getRealHeight ());
    glBindFramebuffer (GL_READ_FRAMEBUFFER, from->getFramebuffer ());
    glBindFramebuffer (GL_DRAW_FRAMEBUFFER, this->m_mainFBO->getFramebuffer ());
    glBlitFramebuffer (0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
}

void CImage::renderHiddenDependency () {
    this->refreshRouting ();

    // WE draws a hidden dependency offscreen: its passes run into its own composite targets and nothing
    // reaches the scene (setupPasses keeps the last pass off the scene while the layer is hidden)
    if (this->m_passes.empty () || this->m_passes.back ()->getDestination () == this->getScene ().getFBO ()) {
	return;
    }

    // alpha included, the composite is sampled as a texture
    glColorMask (true, true, true, true);
    this->updateColor4 ();
    // a hidden compose layer copies the scene from where it is now, and its origin can be scripted
    this->updateScreenSpacePosition ();

    if (this->m_hasPuppetMesh) {
	this->updatePuppetAnimation ();
    }

    std::shared_ptr<const CFBO> result = nullptr;
    for (Effects::CPass* pass : this->m_passes) {
	// the blend with the scene stays out of the composite, as in renderDependencyComposite
	if (pass == this->m_colorBlendPass && result != nullptr) {
	    break;
	}
	result = pass->getDestination ();
	// the last pass carries the layer's own blend mode, meant for the scene. Here nothing clears its target, so a
	// translucent one piled up frame after frame (3648665981's scrolling maze became a blue smear). The layer's
	// buffers hold what the pass writes, as in renderDependencyComposite; a lone puppet mesh pass keeps its blend
	if (pass != this->m_passes.back () || (this->m_passes.size () == 1 && this->m_hasPuppetMesh)) {
	    pass->render ();
	    continue;
	}
	const BlendingMode blending = pass->getBlendingMode ();
	pass->setBlendingMode (BlendingMode_Normal);
	pass->render ();
	pass->setBlendingMode (blending);
    }

    // dependents sample _rt_imageLayerComposite_<id>_a by name, and the ping-pong may have ended on _b
    this->copyToComposite (result);
}


const float& CImage::getAlpha () const { return this->m_image.alpha->value->getFloat (); }

const glm::vec3& CImage::getColor () const { return this->m_color3; }

const glm::vec4& CImage::getColor4 () const { return this->m_color4; }

// WE's g_Color4 is the object colour with the object's alpha in w: 3413921910's full-screen "black"
// layer (alpha bound to a 0 slider) came out opaque and blacked out the whole scene
// In HDR mode WE multiplies the colour by the layer's brightness, alpha not; otherwise brightness does nothing
// (measured in 2.9.23 on solid, genericimage4 and text layers; 3287715210's girl is at 0.9)
void CImage::updateColor4 () {
    const float brightness = this->getScene ().getScene ().hdr ? this->m_image.brightness->value->getFloat () : 1.0f;
    this->m_color3 = this->m_image.color->value->getVec3 () * brightness;
    this->m_color4 = glm::vec4 (this->m_color3, this->m_image.alpha->value->getFloat ());
}

const glm::vec3& CImage::getCompositeColor () const { return this->m_image.color->value->getVec3 (); }

glm::vec2 CImage::resolveGeometrySize (float sceneWidth, float sceneHeight, glm::vec3& origin) const {
    // puppet canvases are expanded to fit the animated mesh (see loadPuppetMesh)
    if (this->m_hasPuppetMesh && this->m_puppetSize.x > 0.0f && this->m_puppetSize.y > 0.0f) {
	return this->m_puppetSize;
    }

    glm::vec2 size = this->getSize ();

    if ((size.x == 0.0f || size.y == 0.0f) && this->m_texture != nullptr) {
	size.x = static_cast<float> (this->m_texture->getRealWidth ());
	size.y = static_cast<float> (this->m_texture->getRealHeight ());
    } else if (
	(size.x == 0.0f || size.y == 0.0f) && this->getImage ().model->width.has_value ()
	&& this->getImage ().model->height.has_value ()
    ) {
	size.x = static_cast<float> (this->getImage ().model->width.value ());
	size.y = static_cast<float> (this->getImage ().model->height.value ());
    }

    if (this->getImage ().model->fullscreen) {
	const glm::vec4 part = this->screenPart ();
	size = glm::vec2 (part.z - part.x, part.w - part.y) * glm::vec2 (sceneWidth, sceneHeight);
	// origins are y up, the part's v runs down
	origin = { (part.x + part.z) / 2.0f * sceneWidth, (1.0f - (part.y + part.w) / 2.0f) * sceneHeight, 0.0f };
    }

    return size;
}

glm::vec4 CImage::screenPart () const {
    constexpr glm::vec4 whole (0.0f, 0.0f, 1.0f, 1.0f);
    const WallpaperState& state = this->getScene ().getState ();
    if (!this->getImage ().model->fullscreen || this->getId () == -1 || !this->getScene ().getCamera ().isOrthogonal ()
	|| state.getViewportWidth () <= 0) {
	return whole;
    }
    const auto uvs = state.getTextureUVs ();
    const glm::vec2 scene (this->getScene ().getWidth (), this->getScene ().getHeight ());
    // whole scene pixels, so the copy of the scene stays sharp; bars (scaling "fit") are outside the scene
    const glm::vec2 start = glm::round (glm::vec2 (uvs.ustart, std::min (uvs.vstart, uvs.vend)) * scene);
    const glm::vec2 end = glm::round (glm::vec2 (uvs.uend, std::max (uvs.vstart, uvs.vend)) * scene);
    const glm::vec4 part (glm::max (start, 0.0f) / scene, glm::min (end, scene) / scene);
    return part.z > part.x && part.w > part.y ? part : whole;
}

void CImage::updateScenePosition (
    const glm::vec3& origin_in, const glm::vec2& size, const glm::vec3& scale, float sceneWidth, float sceneHeight
) {
    glm::vec3 origin = origin_in;

    // note: model cropoffset is deliberately NOT applied anywhere — it's editor metadata;
    // object origins already refer to the cropped canvas center (verified against WE)

    const glm::vec2 scaledSize = size * glm::vec2 (scale);
    const glm::vec2 quadCentre = glm::vec2 (origin) + this->m_puppetOffset * glm::vec2 (scale);
    this->m_pos.x = quadCentre.x - (scaledSize.x / 2.0f);
    this->m_pos.w = quadCentre.y + (scaledSize.y / 2.0f);
    this->m_pos.z = quadCentre.x + (scaledSize.x / 2.0f);
    this->m_pos.y = quadCentre.y - (scaledSize.y / 2.0f);

    if (this->isAligned ("top")) {
	this->m_pos.y -= scaledSize.y / 2.0f;
	this->m_pos.w -= scaledSize.y / 2.0f;
    } else if (this->isAligned ("bottom")) {
	this->m_pos.y += scaledSize.y / 2.0f;
	this->m_pos.w += scaledSize.y / 2.0f;
    }

    if (this->isAligned ("left")) {
	this->m_pos.x += scaledSize.x / 2.0f;
	this->m_pos.z += scaledSize.x / 2.0f;
    } else if (this->isAligned ("right")) {
	this->m_pos.x -= scaledSize.x / 2.0f;
	this->m_pos.z -= scaledSize.x / 2.0f;
    }

    // WE rotates an image about its origin, the point its alignment anchors: a left-aligned layer turns
    // about its left edge. 3326873240's component bars (2089: left, 90 degrees) sat 79 px too low and
    // too far right when this turned about the quad's centre. Centred images: the same point as before
    this->m_rotationPivot = { origin.x - sceneWidth / 2.0f, sceneHeight / 2.0f - origin.y, 0.0f };

    this->m_pos.x -= sceneWidth / 2.0f;
    this->m_pos.y = sceneHeight / 2.0f - this->m_pos.y;
    this->m_pos.z -= sceneWidth / 2.0f;
    this->m_pos.w = sceneHeight / 2.0f - this->m_pos.w;
}

void CImage::uploadGeometryBuffers (const glm::vec2& size) {
    GLfloat sceneSpacePosition[] = { this->m_pos.x, this->m_pos.y, 0.0f, this->m_pos.x, this->m_pos.w, 0.0f,
				     this->m_pos.z, this->m_pos.y, 0.0f, this->m_pos.z, this->m_pos.y, 0.0f,
				     this->m_pos.x, this->m_pos.w, 0.0f, this->m_pos.z, this->m_pos.w, 0.0f };

    float width = 1.0f;
    float height = 1.0f;
    if (this->getTexture () != nullptr && !this->getTexture ()->isAnimated ()
	&& (this->getTexture ()->getTextureWidth (0) != this->getTexture ()->getRealWidth ()
	    || this->getTexture ()->getTextureHeight (0) != this->getTexture ()->getRealHeight ())) {
	width = static_cast<float> (this->getTexture ()->getRealWidth ())
	    / static_cast<float> (this->getTexture ()->getTextureWidth (0));
	height = static_cast<float> (this->getTexture ()->getRealHeight ())
	    / static_cast<float> (this->getTexture ()->getTextureHeight (0));
    }

    float x = 0.0f;
    float y = 0.0f;
    const glm::vec2 copySize = this->m_atlasEffects ? this->getSize () : size;
    GLfloat realWidth = copySize.x;
    GLfloat realHeight = copySize.y;
    GLfloat realX = 0.0f;
    GLfloat realY = 0.0f;

    if (this->getImage ().model->passthrough) {
	width = 1.0f;
	height = 1.0f;
	realX = this->m_pos.x;
	realY = this->m_pos.w;
	realWidth = this->m_pos.z;
	realHeight = this->m_pos.y;

	if (this->getImage ().model->fullscreen) {
	    realX = -1.0f;
	    realY = -1.0f;
	    realWidth = 1.0f;
	    realHeight = 1.0f;
	    // its copy pass reads the scene by texcoord: only the part on screen
	    const glm::vec4 part = this->screenPart ();
	    x = part.x;
	    y = part.y;
	    width = part.z;
	    height = part.w;
	}
    }

    GLfloat texcoordCopy[] = { x, height, x, y, width, height, width, height, x, y, width, y };
    GLfloat copySpacePosition[] = { realX,     realHeight, 0.0f, realX, realY, 0.0f, realWidth, realHeight, 0.0f,
				    realWidth, realHeight, 0.0f, realX, realY, 0.0f, realWidth, realY,      0.0f };

    glBindBuffer (GL_ARRAY_BUFFER, this->m_sceneSpacePosition);
    glBufferData (GL_ARRAY_BUFFER, sizeof (sceneSpacePosition), sceneSpacePosition, GL_DYNAMIC_DRAW);
    this->uploadLocalScenePosition ();
    glBindBuffer (GL_ARRAY_BUFFER, this->m_copySpacePosition);
    glBufferData (GL_ARRAY_BUFFER, sizeof (copySpacePosition), copySpacePosition, GL_DYNAMIC_DRAW);
    glBindBuffer (GL_ARRAY_BUFFER, this->m_texcoordCopy);
    glBufferData (GL_ARRAY_BUFFER, sizeof (texcoordCopy), texcoordCopy, GL_DYNAMIC_DRAW);

    this->m_sceneCenter = this->m_rotationPivot;
    this->m_modelViewProjectionCopy = this->getImage ().model->passthrough
	? this->m_modelViewProjectionScreen
	: glm::ortho<float> (0.0, copySize.x, 0.0, copySize.y);
    this->m_modelViewProjectionCopyInverse = glm::inverse (this->m_modelViewProjectionCopy);
    this->m_modelMatrix = glm::ortho<float> (0.0, copySize.x, 0.0, copySize.y);
}

void CImage::uploadLocalScenePosition () {
    // fork scene space is centred and y down; WE's local space for the image's last pass has its origin at
    // the layer's origin and y up
    const glm::vec2 p (this->m_rotationPivot);
    const float x0 = this->m_pos.x - p.x, x1 = this->m_pos.z - p.x;
    const float y0 = p.y - this->m_pos.y, y1 = p.y - this->m_pos.w;
    GLfloat local[] = { x0, y0, 0.0f, x0, y1, 0.0f, x1, y0, 0.0f, x1, y0, 0.0f, x0, y1, 0.0f, x1, y1, 0.0f };
    if (this->m_sceneLocalPosition == GL_NONE) {
	glGenBuffers (1, &this->m_sceneLocalPosition);
    }
    glBindBuffer (GL_ARRAY_BUFFER, this->m_sceneLocalPosition);
    glBufferData (GL_ARRAY_BUFFER, sizeof (local), local, GL_DYNAMIC_DRAW);
}

CImage::ResolvedTransform CImage::updateGeometryBuffers () {
    auto sceneWidth = static_cast<float> (this->getScene ().getWidth ());
    auto sceneHeight = static_cast<float> (this->getScene ().getHeight ());
    auto transform = this->resolveTransform (this->getImage ());
    if (this->isInPerspective ()) {
	// the quad stays at its own origin, updateScreenSpacePosition places it with the 3D matrix
	transform = { { sceneWidth / 2.0f, sceneHeight / 2.0f, 0.0f }, glm::vec3 (1.0f), 0.0f };
    } else if (this->isInOverridePerspective () && this->isTilted ()) {
	// the 3D matrix in updateScreenSpacePosition brings the scale and the turn
	transform.scale = glm::vec3 (1.0f);
	transform.angle = 0.0f;
    }
    glm::vec3 origin = transform.origin;
    const glm::vec3 scale = transform.scale;
    const glm::vec2 size = this->resolveGeometrySize (sceneWidth, sceneHeight, origin);
    const glm::vec2 previousSize = this->m_size;
    this->m_size = size;
    if (this->m_hasPuppetMesh && size != previousSize) {
	this->m_puppetSize = size;
	this->updatePuppetPositionBuffer (size, this->m_puppetRawPositions);
    }
    // the output's crop isn't known while the constructor makes the buffers
    if (this->getImage ().model->fullscreen && size != previousSize) {
	this->resizeLayer (size);
    }

    this->updateScenePosition (origin, size, scale, sceneWidth, sceneHeight);
    this->uploadGeometryBuffers (size);
    return transform;
}

void CImage::updateLightPassMatrices () {
    for (auto& entry : this->m_lightPassMatrices) {
	entry.viewProjection = *entry.projection * glm::inverse (*entry.model);
    }
}

bool CImage::isInPerspective () const {
    return this->getScene ().getScene ().camera.projection.isPerspective && this->getId () != -1
	&& !this->getImage ().model->fullscreen;
}

bool CImage::isInOverridePerspective () const {
    return this->getImage ().perspective && this->getScene ().getCamera ().isOrthogonal () && this->getId () != -1
	&& !this->getImage ().model->fullscreen;
}

bool CImage::isTilted () const {
    const glm::mat4 world = this->worldMatrix (this->getImage ());
    return std::abs (world[0].z) > 1e-6f || std::abs (world[1].z) > 1e-6f;
}

void CImage::updateScreenSpacePosition () {
    const ResolvedTransform transform = this->updateGeometryBuffers ();

    // Build rotation from angles (already in radians from scene.json — see CParticle.cpp:2119)
    // Negate X and Z rotations to account for Y-flipped coordinate system (CParticle.cpp:2120)
    const float angle = transform.angle;
    glm::mat4 rotModel = glm::mat4 (1.0f);
    if (angle != 0.0f) {
	rotModel = glm::translate (rotModel, this->m_sceneCenter);
	rotModel = glm::rotate (rotModel, -angle, glm::vec3 (0.0f, 0.0f, 1.0f));
	rotModel = glm::translate (rotModel, -this->m_sceneCenter);
    }

    // the bloom pass and fullscreen layers redraw the finished picture: the view is already in it
    const bool coversScreen = this->getId () == -1 || this->getImage ().model->fullscreen;
    const Camera& camera = this->getScene ().getCamera ();
    if (this->isInPerspective ()) {
	rotModel = this->worldMatrixYDown (this->getImage ());
    }
    glm::mat4 view = (coversScreen ? camera.getCanvasProjection () : camera.getProjection ()) * camera.getLookAt ();
    if (this->isInOverridePerspective ()) {
	// the same camera as perspective particles, models and texts: 3675966045's character stands at z 222 and
	// WE draws her 1.26x as big (eye at 1080)
	if (this->isTilted ()) {
	    rotModel = glm::translate (glm::mat4 (1.0f), this->m_sceneCenter)
		* glm::mat4 (glm::mat3 (this->worldMatrixYDown (this->getImage ())))
		* glm::translate (glm::mat4 (1.0f), -this->m_sceneCenter);
	}
	rotModel = glm::translate (glm::mat4 (1.0f), { 0.0f, 0.0f, transform.origin.z }) * rotModel;
	view = camera.getOverridePerspective ().first;
    }
    glm::mat4 mvp = view * rotModel;

    // Apply parallax displacement if enabled
    // (not a text's effect layer: CText doesn't move texts with the mouse)
    if (this->getScene ().getScene ().camera.parallax.enabled && !this->getImage ().textLayer
	&& !this->getScene ().getContext ().getApp ().getContext ().settings.mouse.disableparallax) {
	const double parallaxAmount = this->getScene ().getScene ().camera.parallax.amount->value->getFloat ();
	const glm::vec2 depth = this->getImage ().parallaxDepth->value->getVec2 ();
	const glm::vec2* displacement = this->getScene ().getParallaxDisplacement ();
	const float referenceSize = static_cast<float> (this->getScene ().getWidth ());
	float x = (depth.x + parallaxAmount) * displacement->x * referenceSize;
	float y = (depth.y + parallaxAmount) * displacement->y * referenceSize;
	mvp = glm::translate (mvp, { x, y, 0.0f });
    }

    this->m_modelViewProjectionScreen = mvp;
    this->m_modelViewProjectionScreenInverse = glm::inverse (mvp);
    {
	// fork scene space is centred, y down (updateScenePosition); WE world is 0..W, 0..H, y up
	const float sceneWidth = static_cast<float> (this->getScene ().getWidth ());
	const float sceneHeight = static_cast<float> (this->getScene ().getHeight ());
	glm::mat4 worldFromFork = glm::translate (glm::mat4 (1.0f), { sceneWidth / 2.0f, sceneHeight / 2.0f, 0.0f });
	if (this->isInPerspective ()) {
	    worldFromFork = glm::mat4 (1.0f);
	}
	worldFromFork = glm::scale (worldFromFork, { 1.0f, -1.0f, 1.0f });
	this->m_lightModelScreen = worldFromFork * rotModel;
	if (this->getImage ().model->passthrough) {
	    this->m_lightModelCopy = this->m_lightModelScreen;
	} else {
	    // layer-local (0, H) is the scene quad's (x, y) corner and (0, 0) its (x, w), as for the puppet below
	    const glm::vec2 copySize = this->m_atlasEffects ? this->getSize () : this->m_size;
	    glm::mat4 localToScene = glm::translate (glm::mat4 (1.0f), { this->m_pos.x, this->m_pos.w, 0.0f });
	    localToScene = glm::scale (
		localToScene,
		{ (this->m_pos.z - this->m_pos.x) / copySize.x, (this->m_pos.y - this->m_pos.w) / copySize.y, 1.0f }
	    );
	    this->m_lightModelCopy = this->m_lightModelScreen * localToScene;
	}
    }
    {
	const glm::mat4 sceneFromLocal
	    = glm::scale (glm::translate (glm::mat4 (1.0f), this->m_rotationPivot), { 1.0f, -1.0f, 1.0f });
	this->m_modelViewProjectionScreenLocal = mvp * sceneFromLocal;
	this->m_modelViewProjectionScreenLocalInverse = glm::inverse (this->m_modelViewProjectionScreenLocal);
	this->m_lightModelScreenLocal = this->m_lightModelScreen * sceneFromLocal;
    }
    if (this->m_hasPuppetMesh) {
	// local (0, H) is the scene quad's (x, y) corner and local (0, 0) its (x, w), as the copy
	// and scene quads pair up their texcoords
	glm::mat4 localToScene = glm::translate (glm::mat4 (1.0f), { this->m_pos.x, this->m_pos.w, 0.0f });
	localToScene = glm::scale (
	    localToScene,
	    { (this->m_pos.z - this->m_pos.x) / this->m_size.x, (this->m_pos.y - this->m_pos.w) / this->m_size.y, 1.0f }
	);
	this->m_puppetModelViewProjectionScreen = mvp * localToScene;
	this->m_puppetModelViewProjectionScreenInverse = glm::inverse (this->m_puppetModelViewProjectionScreen);
    }
    if (this->getImage ().model->passthrough) {
	this->m_modelViewProjectionCopy = this->m_modelViewProjectionScreen;
	this->m_modelViewProjectionCopyInverse = this->m_modelViewProjectionScreenInverse;
    }
    this->updateLightPassMatrices ();
    this->updateEffectMatrices (transform.scale);
}

// WE (FUN_1401ebf60): g_EffectTextureProjectionMatrix is the layer's MVP times its half size, so it takes the +-1
// quad of an effect pass to the screen, and effects find the cursor on the layer with its inverse. In WE up is +1 on
// both sides; here the top of a buffer and of the scene is -1, hence the two flips
void CImage::updateEffectMatrices (const glm::vec3& scale) {
    const glm::vec2 p (this->m_rotationPivot);
    const float x0 = this->m_pos.x - p.x, x1 = this->m_pos.z - p.x;
    const float y0 = p.y - this->m_pos.y, y1 = p.y - this->m_pos.w;
    // the corners uploadLocalScenePosition gives the last pass; a buffer's (-1, -1) is the image's top left
    glm::mat4 localFromPass
	= glm::translate (glm::mat4 (1.0f), { (x0 + x1) / 2.0f, (y0 + y1) / 2.0f, 0.0f });
    localFromPass = glm::scale (localFromPass, { (x1 - x0) / 2.0f, (y0 - y1) / 2.0f, 1.0f });

    this->m_layerModel = glm::scale (this->m_lightModelScreenLocal, scale);
    const glm::mat4 screenFromPass = this->m_modelViewProjectionScreenLocal * localFromPass;
    const float det = glm::determinant (screenFromPass);
    const bool usable = std::isfinite (det) && det != 0.0f;

    const glm::mat4 flip = glm::scale (glm::mat4 (1.0f), { 1.0f, -1.0f, 1.0f });
    this->m_effectTextureProjection = usable ? flip * screenFromPass * flip : glm::mat4 (1.0f);
    this->m_effectTextureProjectionInverse = glm::inverse (this->m_effectTextureProjection);

    const auto fill = [&] (EffectMatrices& out, const glm::mat4& pass) {
	out.mvp = usable ? screenFromPass * pass : pass;
	out.mvpInverse = glm::inverse (out.mvp);
	out.model = this->m_lightModelScreenLocal * localFromPass * pass;
    };
    fill (this->m_effectPass, this->m_modelViewProjectionPass);
    if (this->getImage ().model->passthrough) {
	// the copy draws scene positions, its own matrices already say where
	this->m_effectCopy = {
	    this->m_modelViewProjectionCopy, this->m_modelViewProjectionCopyInverse, this->m_lightModelCopy
	};
    } else {
	fill (this->m_effectCopy, this->m_modelViewProjectionCopy);
    }
}

const Image& CImage::getImage () const { return this->m_image; }

glm::vec2 CImage::getSize () const {
    // a shape quad's texture is an empty stand-in that can be smaller than the quad (buffer limit, GL limit)
    if (this->m_image.shapeQuad && this->m_size.x > 0.0f) {
	return this->m_size;
    }
    // A passthrough (compose) layer's texture is the scene framebuffer it samples
    // (_rt_FullFrameBuffer), so its real size is the projection's. The layer itself is the
    // size the scene declares: 3022080536's audio bars came out 6208/3840 too wide and tall.
    if (this->getImage ().model->passthrough && this->getImage ().size.x > 0.0f && this->getImage ().size.y > 0.0f) {
	return this->getImage ().size;
    }
    if (this->m_texture == nullptr) {
	return this->getImage ().size;
    }
    // A solid layer is the size the scene declares, whatever texture its material binds: 3302695207's
    // "snow5" (solid_instance_model, material texture util/white = 32x32, size 2000x2000) came out a
    // 141x100 grey square instead of the full-screen white tint WE draws
    if (this->getImage ().model->solidlayer && this->getImage ().size.x > 0.0f && this->getImage ().size.y > 0.0f) {
	return this->getImage ().size;
    }
    // A still texture draws at its model's declared width/height: WE reads the layer size from the model
    // and swaps in the texture's only for fullscreen/autosize (WE-FUNCTIONS 0x140209360). 1339930969's BMO
    // is a 1024 texture on a 2048 model and came out half size; 3448877775's left curtain is a 960x1008 MP4
    // on a 1920x2018 layer. The only two in the library (survey 2026-12-09): every other mismatch is a
    // sprite sheet, whose model declares one frame, as the animated texture already reports. Not always:
    // 3096582889's red_leaves is 400x400 frames on an 800x800 model, and sized from the frame its effect
    // FBOs held a quarter of the layer (ground drawn half size in one corner). Sprite sheets follow the model too
    const auto& model = *this->getImage ().model;
    if (!model.fullscreen && !model.autosize && model.width.value_or (0) > 0
	&& model.height.value_or (0) > 0) {
	return { static_cast<float> (*model.width), static_cast<float> (*model.height) };
    }

    // a user's picture doesn't resize the layer it is put on
    if (this->m_replacedTextureSize.has_value ()) {
	return *this->m_replacedTextureSize;
    }

    return { this->m_texture->getRealWidth (), this->m_texture->getRealHeight () };
}

GLuint CImage::getSceneSpacePosition () const { return this->m_sceneSpacePosition; }

GLuint CImage::getCopySpacePosition () const { return this->m_copySpacePosition; }

GLuint CImage::getPassSpacePosition () const { return this->m_passSpacePosition; }

GLuint CImage::getTexCoordCopy () const { return this->m_texcoordCopy; }

GLuint CImage::getTexCoordPass () const { return this->m_texcoordPass; }
