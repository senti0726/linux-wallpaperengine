#include "WallpaperEngine/Render/Objects/CImage.h"
#include "WallpaperEngine/Render/Objects/CLight.h"

#include <cstdlib>
#include "WallpaperEngine/Render/Objects/CParticle.h"
#include "WallpaperEngine/Render/Objects/CSound.h"
#include "WallpaperEngine/Render/Objects/CText.h"
#include "WallpaperEngine/Render/Objects/CModel.h"

#include "WallpaperEngine/Render/WallpaperState.h"

#include "CScene.h"
#include "WallpaperEngine/Render/ShadowMap.h"
#include "WallpaperEngine/Scripting/SceneObject.h"
#include "WallpaperEngine/Scripting/ScriptableObject.h"
#include "WallpaperEngine/Logging/Log.h"

#include "WallpaperEngine/Data/Model/Wallpaper.h"
#include "WallpaperEngine/Data/Parsers/ObjectParser.h"

#include <algorithm>
#include <limits>
#include <optional>
#include <random>
#include <ranges>

extern double g_SceneTime;
extern double g_SceneTimeLast;

using namespace WallpaperEngine;
using namespace WallpaperEngine::Render;
using namespace WallpaperEngine::Data::Model;
using namespace WallpaperEngine::Data::Parsers;
using namespace WallpaperEngine::Render::Wallpapers;

CScene::CScene (
    const Wallpaper& wallpaper, RenderContext& context, AudioContext& audioContext,
    const WallpaperState::TextureUVsScaling& scalingMode, const uint32_t& clampMode
) : CWallpaper (wallpaper, context, audioContext, scalingMode, clampMode) {
    // caller should check this, if not a std::bad_cast is good to throw
    auto scene = wallpaper.as<Scene> ();

    // setup scripting engine
    this->m_scriptEngine = std::make_unique<Scripting::ScriptEngine> (*this, context.getMediaSource ());
    // setup the scene camera
    this->m_camera = std::make_unique<Camera> (*this, scene->camera);

    float width = scene->camera.projection.width;
    float height = scene->camera.projection.height;

    // detect size if the orthogonal project is auto
    if (scene->camera.projection.isPerspective) {
	width = this->getContext ().getOutput ().getFullWidth ();
	height = this->getContext ().getOutput ().getFullHeight ();
    } else if (scene->camera.projection.isAuto) {
	glm::vec2 maxExtent = { 0.0f, 0.0f };

	for (const auto& object : scene->objects) {
	    if (!object->is<Image> ()) {
		continue;
	    }

	    const auto* image = object->as<Image> ();
	    if (!image->origin || !image->origin->value) {
		continue;
	    }

	    const glm::vec3 origin = image->origin->value->getVec3 ();
	    const glm::vec2 halfSize = image->size / 2.0f;

	    maxExtent.x = glm::max (maxExtent.x, glm::abs (origin.x) + halfSize.x);
	    maxExtent.y = glm::max (maxExtent.y, glm::abs (origin.y) + halfSize.y);
	}

	if (maxExtent.x > 0.0f && maxExtent.y > 0.0f) {
	    width = maxExtent.x * 2.0f;
	    height = maxExtent.y * 2.0f;
	} else {
	    width = this->getContext ().getOutput ().getFullWidth ();
	    height = this->getContext ().getOutput ().getFullHeight ();
	    sLog.debug ("Auto projection: falling back to screen resolution ", width, "x", height);
	}
    }

    this->m_parallaxDisplacement = { 0, 0 };

    // TODO: CONVERSION
    if (scene->camera.projection.isPerspective) {
	this->m_camera->setPerspectiveCanvas (width, height);
    } else {
	this->m_camera->setOrthogonalProjection (width, height);
    }

    // The projection is the scene's coordinate space, not its resolution: WE draws a 1200x680
    // scene (3263183365) at the screen's size. Rendering the framebuffer at the projection size
    // and scaling it up afterwards made such scenes 3x blurry (4800x2720 layer textures shown at
    // 1200x680). A scene bigger than the output goes down to it as well: the textures' own mips can
    // be thinner than the full image (3437487219's rim glow), so the drawn size changes the look.
    {
	const float outW = static_cast<float> (this->getContext ().getOutput ().getFullWidth ());
	const float outH = static_cast<float> (this->getContext ().getOutput ().getFullHeight ());

	if (width > 0.0f && height > 0.0f && outW > 0.0f && outH > 0.0f)
	    this->m_renderScale = std::max (outW / width, outH / height);

	if (this->m_renderScale != 1.0f)
	    sLog.out ("Scene projection ", width, "x", height, " renders at ", this->getPixelWidth (), "x",
		      this->getPixelHeight (), " (x", this->m_renderScale, ")");
    }

    // an "hdr" scene renders in half float, so what goes over 1.0 (emissive overbright, lights,
    // additive particles) survives to the bloom, as in WE
    this->m_floatFramebuffers = scene->hdr;
    // setup framebuffers here as they're required for the scene setup
    this->setupFramebuffers ();
    if (scene->camera.projection.isPerspective) {
	// a 32-bit float depth: near and far are 0.01 and 10000 in the scenes seen
	glGenRenderbuffers (1, &this->m_depthBuffer);
	glBindRenderbuffer (GL_RENDERBUFFER, this->m_depthBuffer);
	glRenderbufferStorage (
	    GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, this->m_sceneFBO->getRealWidth (), this->m_sceneFBO->getRealHeight ()
	);
	glBindFramebuffer (GL_FRAMEBUFFER, this->m_sceneFBO->getFramebuffer ());
	glFramebufferRenderbuffer (GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, this->m_depthBuffer);
    }

    const uint32_t sceneWidth = this->m_camera->getWidth ();
    const uint32_t sceneHeight = this->m_camera->getHeight ();
    // framebuffers are in pixels, quads in projection units
    const uint32_t pixelWidth = this->getPixelWidth ();
    const uint32_t pixelHeight = this->getPixelHeight ();

    this->_rt_shadowAtlas = this->create (
	"_rt_shadowAtlas", TextureFormat_ARGB8888, TextureFlags_ClampUVs, 1.0, { pixelWidth, pixelHeight },
	{ pixelWidth, pixelHeight }
    );
    this->alias ("_alias_lightCookie", "_rt_shadowAtlas");

    // set clear color
    const glm::vec3 clearColor = scene->colors.clear->value->getVec3 ();

    // a transparent overlay clears to nothing, so only what it draws covers the video under it
    if (this->getContext ().getApp ().getContext ().settings.render.transparent) {
	glClearColor (0.0f, 0.0f, 0.0f, 0.0f);
    } else {
	glClearColor (clearColor.r, clearColor.g, clearColor.b, 1.0f);
    }

    for (const auto& object : scene->objects) {
	for (const auto& dep : object->dependencies) {
	    if (dep != object->id) {
		this->m_dependencyIds.insert (dep);
	    }
	}
    }

    this->setupLightSlots ();

    // before the layers, whose scripts read what these set: 3737268876's fov script starts with shared.zooming = 0
    this->setupSceneSettings ();

    // create all objects based off their dependencies
    for (const auto& object : scene->objects) {
	this->createObject (*object);
    }

    // copy over objects by render order
    for (const auto& object : scene->objects) {
	this->addObjectToRenderOrder (*object);
    }

    // WE draws a compose (passthrough) layer's children into the layer's own buffer, in its local space, before
    // its effects run (FUN_140207b50 -> the child loop of FUN_1401ecb20, gated on +0x120 bit 4, which the model
    // loader sets for every passthrough layer). Image, particle and text children go to the nearest compose
    // ancestor (WE also draws a non-compose child's own children there)
    for (CObject* cur : this->m_objectsByRenderOrder) {
	this->attachToComposeLayer (cur);
    }

    // scripts start once every layer exists, so thisScene.getLayer () finds layers later in the file
    this->getScriptEngine ().loadPendingScripts ();

    // create extra framebuffers for the bloom effect
    this->_rt_4FrameBuffer = this->create (
	"_rt_4FrameBuffer", TextureFormat_ARGB8888, TextureFlags_ClampUVs, 1.0, { pixelWidth / 4, pixelHeight / 4 },
	{ pixelWidth / 4, pixelHeight / 4 }
    );
    this->_rt_8FrameBuffer = this->create (
	"_rt_8FrameBuffer", TextureFormat_ARGB8888, TextureFlags_ClampUVs, 1.0, { pixelWidth / 8, pixelHeight / 8 },
	{ pixelWidth / 8, pixelHeight / 8 }
    );
    this->_rt_Bloom = this->create (
	"_rt_Bloom", TextureFormat_ARGB8888, TextureFlags_ClampUVs, 1.0, { pixelWidth / 8, pixelHeight / 8 },
	{ pixelWidth / 8, pixelHeight / 8 }
    );

    //
    // Had to get a little creative with the effects to achieve the same bloom effect without any custom code
    // this custom image loads some effect files from the virtual container to achieve the same bloom effect
    // this approach requires of two extra draw calls due to the way the effect works in official WPE
    // (it renders directly to the screen, whereas here we never do that from a scene)
    //

    const auto bloomOrigin = glm::vec3 { sceneWidth / 2, sceneHeight / 2, 0.0f };
    // the bloom layer's FBOs are its size: give it the pixel size and scale it back down to the
    // projection, or a scene drawn above its projection size would go through a projection-sized FBO
    const auto bloomSize = glm::vec2 { pixelWidth, pixelHeight };
    const float bloomScale = 1.0f / this->m_renderScale;

    // bloomstrength can be a script: 2134765860 ties it to audio (0 with nothing playing, WE draws no glow).
    // Passed as {value, script}, each bloom pass runs it like any scripted effect constant (CImage registers
    // those); a plain number froze it at the editor value
    const auto& strengthValue = *this->getScene ().camera.bloom.strength->value;
    JSON strength = strengthValue.getFloat ();
    if (strengthValue.getScriptSource ().has_value ()) {
	strength = JSON { { "value", strengthValue.getFloat () }, { "script", *strengthValue.getScriptSource () } };
    }

    const glm::vec3 tint = this->getScene ().camera.bloom.tint;
    const JSON bloom
	= { { "image", "models/wpenginelinux.json" },
	    { "name", "bloomimagewpenginelinux" },
	    { "visible", true },
	    { "scale",
	      std::to_string (bloomScale) + " " + std::to_string (bloomScale) + " 1.0" },
	    { "angles", "0.0 0.0 0.0" },
	    { "origin",
	      std::to_string (bloomOrigin.x) + " " + std::to_string (bloomOrigin.y) + " "
		  + std::to_string (bloomOrigin.z) },
	    { "size", std::to_string (bloomSize.x) + " " + std::to_string (bloomSize.y) },
	    { "id", -1 },
	    { "effects",
	      JSON::array (
		  { { { "file", "effects/wpenginelinux/bloomeffect.json" },
		      { "id", 15242000 },
		      { "name", "" },
		      { "passes",
			JSON::array (
			    { { { "constantshadervalues",
				  { { "bloomstrength", strength },
				    // only the first pass reads it: 3659880761's glow is blue
				    { "bloomtint",
				      std::to_string (tint.r) + " " + std::to_string (tint.g) + " "
					  + std::to_string (tint.b) },
				    { "bloomthreshold",
				      this->getScene ().camera.bloom.threshold->value->getFloat () } } } },
			      { { "constantshadervalues",
				  { { "bloomstrength", strength },
				    { "bloomthreshold",
				      this->getScene ().camera.bloom.threshold->value->getFloat () } } } },
			      { { "constantshadervalues",
				  { { "bloomstrength", strength },
				    { "bloomthreshold",
				      this->getScene ().camera.bloom.threshold->value->getFloat () } } } } }
			) } } }
	      ) } };

    // create image for bloom passes
    // not in a transparent overlay: bloom composites the whole scene back opaque, and the video under the
    // overlay has its own bloom already
    if (scene->camera.bloom.enabled->value->getBool () && scene->hdr
	&& !this->getContext ().getApp ().getContext ().settings.render.transparent) {
	this->setupHdrBloom ();
    } else if (scene->camera.bloom.enabled->value->getBool ()
	&& !this->getContext ().getApp ().getContext ().settings.render.transparent) {
	this->m_bloomObjectData = ObjectParser::parse (bloom, scene->project);
	this->m_bloomObject = this->createObject (*this->m_bloomObjectData);

	this->m_objectsByRenderOrder.push_back (this->m_bloomObject);
    }
}

CScene::~CScene () {
    // bloom object is in the objects list, so no need to explicitly delete it
    this->m_bloomObject = nullptr;

    if (this->m_depthBuffer != GL_NONE) {
	glDeleteRenderbuffers (1, &this->m_depthBuffer);
    }
    if (this->m_shadowMap != GL_NONE) {
	glDeleteTextures (1, &this->m_shadowMap);
	glDeleteFramebuffers (1, &this->m_shadowFramebuffer);
	glDeleteProgram (this->m_shadowProgram);
    }

    for (const GLuint program :
	 { this->m_hdrBloomProgram, this->m_hdrDownProgram, this->m_hdrUpProgram, this->m_hdrUpBicubicProgram,
	   this->m_hdrCombineProgram }) {
	if (program != GL_NONE) {
	    glDeleteProgram (program);
	}
    }

    for (const auto& val : this->m_objects | std::views::values) {
	delete val;
    }

    this->m_objectsByRenderOrder.clear ();
    this->m_objects.clear ();
}

void CScene::attachToComposeLayer (CObject* object) {
    if ((!object->is<Objects::CImage> () && !object->is<Objects::CParticle> () && !object->is<Objects::CText> ())
	|| object->getId () == -1) {
	return;
    }

    const Object* current = &object->getObject ();

    // bounded walk, a malformed scene could have a parent cycle
    for (int depth = 0; depth < 32 && current->parent.has_value (); depth++) {
	const CObject* parent = this->getObject (current->parent.value ());

	if (parent == nullptr) {
	    break;
	}

	if (parent->is<Objects::CImage> () && parent->as<Objects::CImage> ()->getImage ().model->passthrough) {
	    this->m_composeChildren [parent->getId ()].push_back (object);
	    this->m_composeOwner.emplace (object->getId (), parent->getId ());
	    break;
	}

	current = &parent->getObject ();
    }
}

CObject* CScene::createLayer (JSON config, std::optional<int> index) {
    // a script that creates layers every frame, or a created layer whose own script creates another
    constexpr size_t kMaxCreatedLayers = 2048;
    if (this->m_createdLayers.size () >= kMaxCreatedLayers) {
	if (this->m_createdLayers.size () == kMaxCreatedLayers) {
	    sLog.error ("thisScene.createLayer: ", kMaxCreatedLayers, " layers created, no more");
	    this->m_createdLayers.push_back (nullptr);
	}
	return nullptr;
    }

    if (this->m_nextLayerId == 0) {
	for (const auto& object : this->getScene ().objects) {
	    this->m_nextLayerId = std::max (this->m_nextLayerId, object->id);
	}
    }
    config["id"] = ++this->m_nextLayerId;
    if (const auto name = config.find ("name"); name == config.end () || !name->is_string ()) {
	config["name"] = "";
    }

    CObject* result = nullptr;
    this->getScriptEngine ().buildLayer ([&] {
	try {
	    // a layer made by a script keeps the config's values; the user's only reach it when an init () made it
	    // (measured in 2.9.23, 2026-12-14)
	    const auto bound = DynamicValue::boundCount ();
	    auto data = ObjectParser::parse (config, this->getScene ().project);
	    DynamicValue::useStored (this->getScene ().project.properties, bound);
	    data->initialConfig = config.dump (-1, ' ', false, JSON::error_handler_t::replace);
	    const Object& object = *data;
	    this->m_createdLayers.push_back (std::move (data));
	    for (const auto& dep : object.dependencies) {
		if (dep != object.id) {
		    this->m_dependencyIds.insert (dep);
		}
	    }
	    result = this->createObject (object);
	} catch (const std::exception& e) {
	    sLog.error ("thisScene.createLayer: ", e.what ());
	}
	if (result == nullptr) {
	    return;
	}
	this->m_objectsByRenderOrder.push_back (result);
	this->sortLayer (*result, index.value_or (std::numeric_limits<int>::max ()));
	this->attachToComposeLayer (result);
    });

    return result;
}

bool CScene::sortLayer (const CObject& object, int index) {
    auto& order = this->m_objectsByRenderOrder;
    const auto current = std::ranges::find (order, &object);
    if (current == order.end ()) {
	return false;
    }
    CObject* moved = *current;
    order.erase (current);

    // places are counted as getLayerIndex () does; the bloom pass always stays last
    auto position = order.begin ();
    for (int place = 0; position != order.end () && *position != this->m_bloomObject; ++position) {
	if ((*position)->is<Scripting::ScriptableObject> () && place++ >= index) {
	    break;
	}
    }
    order.insert (position, moved);
    return true;
}

void CScene::destroyLayer (const CObject& object) {
    if (&object == this->m_bloomObject || !this->m_destroyedLayers.insert (object.getId ()).second) {
	return;
    }

    const int id = object.getId ();
    std::erase_if (this->m_objectsByRenderOrder, [&object] (const CObject* o) { return o == &object; });
    if (const auto owner = this->m_composeOwner.find (id); owner != this->m_composeOwner.end ()) {
	std::erase_if (this->m_composeChildren[owner->second], [&object] (const CObject* o) { return o == &object; });
    }
    this->getScriptEngine ().retireScripts (id);

    for (const auto& child : this->m_objects | std::views::values) {
	if (const auto& parent = child->getObject ().parent; parent.has_value () && *parent == id) {
	    this->destroyLayer (*child);
	}
    }
}

Render::CObject* CScene::createObject (const Object& object) {
    Render::CObject* renderObject = nullptr;

    // ensure the item is not loaded already
    if (const auto current = this->m_objects.find (object.id); current != this->m_objects.end ()) {
	return current->second;
    }

    // a layer can depend on its own child (3554161528): the inner call leaves the one being created to the outer one
    if (!this->m_creating.insert (object.id).second) {
	return nullptr;
    }

    // check dependencies too!
    for (const auto& cur : object.dependencies) {
	// self-dependency is a possibility...
	if (cur == object.id) {
	    continue;
	}

	const auto dep
	    = std::ranges::find_if (this->getScene ().objects, [&cur] (const auto& o) { return o->id == cur; });

	if (dep != this->getScene ().objects.end ()) {
	    this->createObject (**dep);
	}
    }

    // check if the item has any parent and also create it first
    if (object.parent.has_value ()) {
	int parentId = object.parent.value ();

	const auto dep = std::ranges::find_if (this->getScene ().objects, [&parentId] (const auto& o) {
	    return o->id == parentId;
	});

	if (dep == this->getScene ().objects.end ()) {
	    sLog.exception ("Cannot find parent ", parentId, " for object ", object.id);
	}

	this->createObject (**dep);
    }

    renderObject = this->dispatchObjectType (object);
    this->m_creating.erase (object.id);

    if (renderObject != nullptr) {
	this->m_objects.emplace (renderObject->getId (), renderObject);
    }

    return renderObject;
}

namespace {
class CGroup final : public Scripting::ScriptableObject {
public:
    CGroup (CScene& scene, const Object& object) : CObject (scene, object), ScriptableObject (scene, object) { }
};

class CSceneCamera final : public Scripting::ScriptableObject {
public:
    CSceneCamera (CScene& scene, const SceneCamera& camera) :
	CObject (scene, camera), ScriptableObject (scene, camera), m_data (camera) {
	this->registerProperty ("zoom", *camera.zoom->value);

	// WPE_SEED=N makes the order repeatable, WPE_CAMERA_PATH=N starts with path N (from 0)
	const char* seed = getenv ("WPE_SEED");
	m_rng.seed (seed != nullptr && *seed != '\0' ? strtoul (seed, nullptr, 10) + camera.id : std::random_device () ());
	const char* first = getenv ("WPE_CAMERA_PATH");
	if (first != nullptr && *first != '\0' && !camera.paths.empty ()) {
	    this->start (strtoul (first, nullptr, 10) % camera.paths.size ());
	}
    }

    /**
     * Plays the paths, as WE 2.9.23 does (FUN_140250cf0, FUN_140251b50): the next one is drawn from a bag without
     * the last one played, and the object itself moves to the eye, so its children come along
     */
    void playPaths (const float delta) {
	if (m_data.paths.empty () || m_finished) {
	    return;
	}
	if (!m_current.has_value ()) {
	    this->start (this->next ());
	} else {
	    m_time += delta;
	    const auto& eye = m_data.paths[*m_current].eye;
	    if (eye.mode == TimelineAnimation::Single && m_time * eye.fps >= eye.length) {
		if (!m_data.repeatSequence && m_played >= m_data.paths.size ()) {
		    m_finished = true;
		    if (m_data.disableAfterCompletion) {
			m_data.groupVisible->value->update (false, DynamicValue::UpdateSource::Script);
		    }
		} else {
		    this->start (this->next ());
		}
	    }
	}
	this->apply ();
    }

    [[nodiscard]] float getFov () const {
	return this->sampled (&CameraPath::fov, m_data.fov->value->getFloat ());
    }
    [[nodiscard]] float getZoom () const {
	return this->sampled (&CameraPath::zoom, m_data.zoom->value->getFloat ());
    }

private:
    void start (const size_t path) {
	m_current = path;
	m_time = 0.0f;
	m_played++;
    }

    size_t next () {
	const size_t count = m_data.paths.size ();
	if (m_data.sequential) {
	    return m_current.has_value () ? (*m_current + 1) % count : 0;
	}
	if (m_bag.empty ()) {
	    for (size_t i = 0; i < count; i++) {
		m_bag.push_back (i);
	    }
	}
	size_t pick = std::uniform_int_distribution<size_t> (0, m_bag.size () - 1) (m_rng);
	if (m_bag.size () > 1 && m_current.has_value () && m_bag[pick] == *m_current) {
	    pick = (pick + 1) % m_bag.size ();
	}
	const size_t path = m_bag[pick];
	m_bag.erase (m_bag.begin () + static_cast<std::ptrdiff_t> (pick));
	return path;
    }

    [[nodiscard]] float frame () const {
	TimelineAnimation clock;
	const auto& eye = m_data.paths[*m_current].eye;
	clock.fps = eye.fps;
	clock.length = eye.length;
	clock.mode = eye.mode;
	clock.paused = true;
	clock.position = m_time;
	return clock.getFrame ();
    }

    [[nodiscard]] float sampled (TimelineAnimation CameraPath::* curve, const float fallback) const {
	if (!m_current.has_value ()) {
	    return fallback;
	}
	const auto& track = m_data.paths[*m_current].*curve;
	return track.channels.empty () || track.channels[0].empty () ? fallback : track.sample (0, this->frame ());
    }

    [[nodiscard]] glm::vec3 sampled (const TimelineAnimation& track, glm::vec3 value) const {
	const float at = this->frame ();
	for (size_t i = 0; i < 3 && i < track.channels.size (); i++) {
	    if (!track.channels[i].empty ()) {
		value[static_cast<int> (i)] = track.sample (i, at);
	    }
	}
	return value;
    }

    void apply () {
	const auto& path = m_data.paths[*m_current];
	const glm::vec3 eye = this->sampled (path.eye, m_data.origin->value->getVec3 ());
	const glm::vec3 center = this->sampled (path.center, eye + glm::vec3 (0.0f, 0.0f, -1.0f));
	const glm::vec3 up = this->sampled (path.up, glm::vec3 (0.0f, 1.0f, 0.0f));
	if (glm::length (glm::cross (center - eye, up)) < 1e-6f) {
	    return;
	}
	// the angles whose Rz * Ry * Rx is the view's turn, the order every object uses
	const glm::mat3 turn = glm::transpose (glm::mat3 (glm::lookAt (eye, center, up)));
	const glm::vec3 angles { std::atan2 (turn[1][2], turn[2][2]),
				 std::atan2 (-turn[0][2], glm::length (glm::vec2 (turn[1][2], turn[2][2]))),
				 std::atan2 (turn[0][1], turn[0][0]) };
	m_data.origin->value->update (eye, DynamicValue::UpdateSource::Script);
	m_data.groupAngles->value->update (angles, DynamicValue::UpdateSource::Script);
    }

    const SceneCamera& m_data;
    std::mt19937 m_rng;
    std::vector<size_t> m_bag;
    std::optional<size_t> m_current;
    size_t m_played = 0;
    float m_time = 0.0f;
    bool m_finished = false;
};

/** carries the scripts of an HDR scene's bloom settings; draws nothing */
class CSceneBloom final : public Scripting::ScriptableObject {
public:
    CSceneBloom (CScene& scene, const Object& object) : CObject (scene, object), ScriptableObject (scene, object) {
	const auto& bloom = scene.getScene ().camera.bloom;
	this->registerProperty ("bloomhdrstrength", *bloom.strength->value);
	this->registerProperty ("bloomhdrthreshold", *bloom.threshold->value);
    }
};

/** carries the scripts of the other scene settings; draws nothing */
class CSceneSettings final : public Scripting::ScriptableObject {
public:
    CSceneSettings (CScene& scene, const Object& object) : CObject (scene, object), ScriptableObject (scene, object) {
	for (const auto& [name, value] : Scripting::scriptedSceneSettings (scene)) {
	    this->registerProperty (name, *value);
	}
    }
};
} // namespace

Render::CObject* CScene::dispatchObjectType (const Object& object) {
    Render::CObject* renderObject = nullptr;

    if (object.is<Image> ()) {
	renderObject = new Objects::CImage (*this, *object.as<Image> ());
    } else if (object.is<Sound> ()) {
	renderObject = new Objects::CSound (*this, *object.as<Sound> ());
    } else if (object.is<Text> ()) {
	renderObject = new Objects::CText (*this, *object.as<Text> ());
    } else if (object.is<Light> ()) {
	auto* light = new Objects::CLight (*this, *object.as<Light> ());
	if (this->m_lightSlots.contains (object.id)) {
	    this->m_lights.push_back (light);
	}
	renderObject = light;
    } else if (object.is<SceneCamera> ()) {
	renderObject = new CSceneCamera (*this, *object.as<SceneCamera> ());
    } else if (object.is<MeshObject> ()) {
	renderObject = new Objects::CModel (*this, *object.as<MeshObject> ());
    } else if (object.is<Particle> ()) {
	const auto& particleData = *object.as<Particle> ();

	if (this->getContext ().getApp ().getContext ().settings.general.disableParticles == true) {
	    sLog.debug ("Ignoring particle system (disabled in settings): ", particleData.name);
	    return nullptr;
	}

	renderObject = new Objects::CParticle (*this, particleData);
    } else {
	// a group (or a type with nothing to draw): scriptable all the same, since its origin, scale and
	// visibility can be scripts its children follow (3326873240's clock widget is placed by its group's)
	renderObject = new CGroup (*this, object);
    }

    try {
	renderObject->setup ();
    } catch (const std::exception& e) {
	sLog.error ("Failed to setup object ", object.id, ": ", e.what ());
	// its scripts were queued in the constructor; left there they load against the deleted object
	if (auto* scriptable = dynamic_cast<Scripting::ScriptableObject*> (renderObject)) {
	    this->getScriptEngine ().forgetObject (*scriptable);
	}
	delete renderObject;
	renderObject = nullptr;
    }

    return renderObject;
}

void CScene::setupSceneSettings () {
    constexpr int id = -2; // -1 is the bloom's
    this->m_settingsObjectData = ObjectParser::parse (
	JSON { { "id", id }, { "name", "scenesettingswpenginelinux" }, { "origin", "0 0 0" } }, this->getScene ().project
    );
    this->m_objects.emplace (id, new CSceneSettings (*this, *this->m_settingsObjectData));
}

void CScene::setupLightSlots () {
    int counts[4] = { 0, 0, 0, 0 };
    for (const auto& object : this->getScene ().objects) {
	if (!object->is<Light> ()) {
	    continue;
	}
	const auto kind = Objects::CLight::kindOf (object->as<Light> ()->light);
	if (kind == Objects::CLight::Directional && this->m_shadowedDirectional < 0 && object->as<Light> ()->castshadow
	    && this->getScene ().camera.projection.isPerspective) {
	    this->m_shadowedDirectional = counts[kind];
	}
	this->m_lightSlots.emplace (object->id, counts[kind]++);
    }
    auto& a = this->m_lightArrays;
    a.pointColor.assign (counts[Objects::CLight::Point], glm::vec4 (0.0f));
    a.pointOrigin.assign (counts[Objects::CLight::Point], glm::vec4 (0.0f, 0.0f, 0.0f, 1.0f));
    for (auto* v : { &a.spotColor, &a.spotOrigin, &a.spotDirection, &a.spotExponent }) {
	v->assign (counts[Objects::CLight::Spot], glm::vec4 (0.0f));
    }
    for (auto* v : { &a.tubeColor, &a.tubeOriginA, &a.tubeOriginB }) {
	v->assign (counts[Objects::CLight::Tube], glm::vec4 (0.0f));
    }
    for (auto* v : { &a.directionalColor, &a.directionalDirection }) {
	v->assign (counts[Objects::CLight::Directional], glm::vec4 (0.0f));
    }
    if (counts[Objects::CLight::Point] > 0) {
	// unused slots: black and far away (a zero distance would make the shader's L / length(L) a NaN)
	a.legacyPosition.assign (4, glm::vec3 (0.0f, 0.0f, 1.0e6f));
	a.legacyColor.assign (3, glm::vec4 (0.0f));
    }
    if (!this->m_lightSlots.empty ()) {
	sLog.out (
	    "Scene lights: ", counts[0], " point, ", counts[1], " spot, ", counts[2], " tube, ", counts[3],
	    " directional"
	);
    }
}

// WE FUN_14018aac0: first everything opaque in file order, then the see-through layers sorted by their own origin
// (not the parents') along the view, farthest first, fullscreen layers last. A glow sprite before the sky sphere
// in the file would otherwise be painted over by it (3509243656's star glows)
std::vector<CObject*> CScene::getFrameDrawOrder () const {
    const auto& projection = this->getScene ().camera.projection;
    if (!projection.isPerspective || !projection.transparentSorting->value->getBool ()) {
	return this->m_objectsByRenderOrder;
    }

    std::vector<CObject*> order;
    std::vector<std::pair<float, CObject*>> transparent;

    for (CObject* cur : this->m_objectsByRenderOrder) {
	bool isTransparent = cur->is<Objects::CText> () || cur->is<Objects::CParticle> ();
	bool coversScreen = false;

	if (cur->is<Objects::CImage> ()) {
	    const auto& image = cur->as<Objects::CImage> ()->getImage ();
	    const auto& passes = image.model->material->passes;
	    const BlendingMode blending = passes.empty () ? BlendingMode_Normal : passes.front ()->blending;

	    // the bloom pass works on the finished picture
	    coversScreen = cur->getId () == -1 || image.model->fullscreen;
	    isTransparent = coversScreen || image.model->passthrough
		|| (blending != BlendingMode_Normal && blending != BlendingMode_AlphaToCoverage);
	    // only drawn offscreen, for the layers that sample it: has to come before them
	    if (this->isDependency (cur->getId ())
		&& (!image.visible->value->getBool () || this->isHiddenByParent (*cur))) {
		isTransparent = false;
	    }
	} else if (cur->is<Objects::CModel> ()) {
	    isTransparent = cur->as<Objects::CModel> ()->isTransparent ();
	}

	if (!isTransparent) {
	    order.push_back (cur);
	    continue;
	}
	transparent.emplace_back (
	    coversScreen ? -std::numeric_limits<float>::infinity ()
			 : glm::dot (cur->getObject ().origin->value->getVec3 (), this->m_cameraForward),
	    cur
	);
    }

    std::ranges::stable_sort (transparent, std::ranges::greater {}, &std::pair<float, CObject*>::first);
    for (const auto& [distance, object] : transparent) {
	order.push_back (object);
    }
    return order;
}

void CScene::updateCamera () {
    const auto& scene = this->getScene ();

    if (scene.camera.projection.isPerspective) {
	// without a visible camera object: scene.json's camera, which scripts can move
	const auto& view = this->m_camera->getStaticView ();
	const glm::vec3 forward = view.center - view.eye;
	if (glm::dot (forward, forward) > 0.0f) {
	    this->m_cameraForward = glm::normalize (forward);
	    this->m_camera->setPerspectiveView (
		glm::lookAt (view.eye, view.center, view.up), this->m_camera->getFov (), 1.0f
	    );
	}
	for (const auto& object : scene.objects | std::views::reverse) {
	    if (!object->is<SceneCamera> () || !object->groupVisible->value->getBool ()) {
		continue;
	    }
	    const CObject* camera = this->getObject (object->id);
	    if (camera == nullptr || this->isHiddenByParent (*camera)) {
		continue;
	    }
	    auto* moving = dynamic_cast<CSceneCamera*> (this->m_objects.at (object->id));
	    moving->playPaths (this->getDeltaTime ());
	    // the camera looks down its own -z; its scale (0.5 in 3589454154) is the editor icon's
	    glm::mat4 world = camera->worldMatrix (*object);
	    for (int i = 0; i < 3; i++) {
		world[i] = glm::normalize (world[i]);
	    }
	    this->m_cameraForward = -glm::vec3 (world[2]);
	    // a path has its own fov, and its zoom is for flat scenes
	    const auto* data = object->as<SceneCamera> ();
	    this->m_camera->setPerspectiveView (
		glm::inverse (world), moving->getFov (), data->paths.empty () ? data->zoom->value->getFloat () : 1.0f
	    );
	    break;
	}
	return;
    }
    if (!scene.camera.projection.isOrthogonal) {
	return;
    }

    glm::vec2 position { 0.0f, 0.0f };
    float angle = 0.0f;
    float zoom = scene.camera.projection.zoom->value->getFloat ();

    for (const auto& object : scene.objects | std::views::reverse) {
	if (!object->is<SceneCamera> () || !object->groupVisible->value->getBool ()) {
	    continue;
	}
	const CObject* camera = this->getObject (object->id);
	if (camera == nullptr || this->isHiddenByParent (*camera)) {
	    continue;
	}
	auto* moving = dynamic_cast<CSceneCamera*> (this->m_objects.at (object->id));
	moving->playPaths (this->getDeltaTime ());
	const auto transform = camera->resolveTransform (*object);
	position = glm::vec2 (transform.origin);
	angle = transform.angle;
	zoom *= moving->getZoom ();
	break;
    }

    // camera shake (WE FUN_140199580): eye and centre both move by v * size on the scene clock, t = speed^2 * time,
    // v = (cos t, sin 1.333t, sin t) with z = 0 in a flat scene, then |v| bent to |v|^(roughness^3) unless that power
    // is 1 or tiny; size = amplitude * 0.1, times projection height * 0.1 in a flat scene.
    // 3660962877 against WE: picture wobble fits this within 1.4 px RMS at 4K (amplitude 21.5 px, 0.81 rad/s).
    const auto& shake = scene.camera.shake;
    if (shake.enabled->value->getBool ()) {
	const float speed = shake.speed->value->getFloat ();
	const double t = static_cast<double> (speed * speed) * g_SceneTime;
	glm::vec2 v { std::cos (t), std::sin (t * 1.333) };
	const float power = std::pow (shake.roughness->value->getFloat (), 3.0f);
	if (power > 0.001f && power != 1.0f) {
	    const float length = glm::length (v);
	    if (length > 0.0f) {
		v *= std::pow (length, power) / length;
	    }
	}
	const float size =
	    shake.amplitude->value->getFloat () * 0.1f * static_cast<float> (scene.camera.projection.height) * 0.1f;
	position += v * size;
    }

    this->m_camera->setView (position, angle, zoom);
}

void CScene::updateLights () {
    // Point lights are fitted against Windows WE (3444010160), tube lights (3708206626). Spot and directional follow WE's V1 template
    // but are UNFITTED: no spot scene renders comparably yet. Experiment knob: WPE_LIGHT_CONE=full reads
    // innercone/outercone as full angles (halved) instead of half angles
    static const bool fullCone = [] {
	const char* v = std::getenv ("WPE_LIGHT_CONE");
	return v != nullptr && std::string (v) == "full";
    }();
    auto& a = this->m_lightArrays;
    for (const auto* light : this->m_lights) {
	const int slot = this->m_lightSlots.at (light->getId ());
	// a hidden light is a black one (the arrays keep their size: the shaders were compiled against it)
	const glm::vec3 radiance = light->isVisible () ? light->getRadiance () : glm::vec3 (0.0f);
	const glm::vec3 origin = light->getWorldOrigin ();
	const float radius = light->getRadius ();
	const float exponent = light->getExponent ();

	switch (light->getKind ()) {
	    case Objects::CLight::Point:
		// WE's V1 template: Color = (rgb, radius), Origin = (xyz, exponent)
		a.pointColor[slot] = glm::vec4 (radiance, radius);
		a.pointOrigin[slot] = glm::vec4 (origin, exponent);
		break;
	    case Objects::CLight::Spot: {
		// smoothstep(Direction.w, Origin.w, -dot(L, dir)): w = cos of the outer / inner cone
		const float k = fullCone ? 0.5f : 1.0f;
		const float inner = glm::cos (glm::radians (light->getInnerCone () * k));
		const float outer = glm::cos (glm::radians (light->getOuterCone () * k));
		a.spotColor[slot] = glm::vec4 (radiance, radius);
		a.spotOrigin[slot] = glm::vec4 (origin, inner);
		a.spotDirection[slot] = glm::vec4 (light->getWorldDirection (), outer);
		a.spotExponent[slot] = glm::vec4 (exponent, 0.0f, 0.0f, 0.0f);
	    } break;
	    case Objects::CLight::Tube:
		a.tubeColor[slot] = glm::vec4 (radiance, radius);
		a.tubeOriginA[slot] = glm::vec4 (origin, exponent);
		a.tubeOriginB[slot] = glm::vec4 (light->getWorldTubeEnd (), 0.0f);
		break;
	    case Objects::CLight::Directional:
		// ComputePBRLightShadowInfinite takes L = towards the light
		a.directionalColor[slot] = glm::vec4 (radiance, radius);
		a.directionalDirection[slot] = glm::vec4 (-light->getWorldDirection (), 0.0f);
		break;
	}

	// genericimage2's 4-light model: the first four point lights. Its shader divides by d^2 and has no
	// radius, so radius^2 is premultiplied here (generic*3's colour * radius^2 / d^2). Fitted on 2537500835
	// against a Windows WE still: x1 beat x0.7 and x1.5 at every matched time (dotfiles docs/wallpaper/DECISIONS.md)
	if (light->getKind () == Objects::CLight::Point && slot < 4) {
	    const glm::vec3 c = radiance * radius * radius;
	    a.legacyPosition[slot] = origin;
	    if (slot < 3) {
		a.legacyColor[slot] = glm::vec4 (c, a.legacyColor[slot].w);
	    } else {
		a.legacyColor[0].w = c.r;
		a.legacyColor[1].w = c.g;
		a.legacyColor[2].w = c.b;
	    }
	}
    }
}

// Cascaded shadow map of one directional light, as WE's (three boxes, "cascadedistance0..2" from the camera).
// How WE fits its boxes wasn't read: here each is the sphere round its slice of the view, so it doesn't change size
// when the camera turns, moved in whole texels, so edges don't crawl
void CScene::renderShadows () {
    const Objects::CLight* light = nullptr;
    for (const auto* cur : this->m_lights) {
	if (cur->getKind () == Objects::CLight::Directional
	    && this->m_lightSlots.at (cur->getId ()) == this->m_shadowedDirectional) {
	    light = cur;
	}
    }
    if (light == nullptr) {
	return;
    }

    if (this->m_shadowMap == GL_NONE) {
	const auto compile = [] (GLenum type, const char* source) {
	    const GLuint shader = glCreateShader (type);
	    glShaderSource (shader, 1, &source, nullptr);
	    glCompileShader (shader);
	    return shader;
	};
	const GLuint vertex = compile (
	    GL_VERTEX_SHADER,
	    "#version 330\nlayout (location = 0) in vec3 position;\nlayout (location = 1) in vec2 uv;\n"
	    "layout (location = 2) in uvec4 bone;\nlayout (location = 3) in vec4 weight;\n"
	    "uniform mat4 matrix;\nuniform int skinned;\nuniform vec4 bones[768];\nout vec2 v_uv;\n"
	    "vec3 posed (uint b) { int i = int (b) * 3; vec4 p = vec4 (position, 1.0);\n"
	    "    return vec3 (dot (bones[i], p), dot (bones[i + 1], p), dot (bones[i + 2], p)); }\n"
	    "void main () { v_uv = uv; vec3 p = position;\n"
	    "    if (skinned != 0) p = posed (bone.x) * weight.x + posed (bone.y) * weight.y + posed (bone.z) * weight.z\n"
	    "	+ posed (bone.w) * weight.w;\n"
	    "    gl_Position = matrix * vec4 (p, 1.0); }\n"
	);
	const GLuint fragment = compile (
	    GL_FRAGMENT_SHADER,
	    "#version 330\nin vec2 v_uv;\nuniform sampler2D albedo;\nuniform int alphaTest;\n"
	    "void main () { if (alphaTest != 0 && texture (albedo, v_uv).a < 0.5) discard; }\n"
	);
	this->m_shadowProgram = glCreateProgram ();
	glAttachShader (this->m_shadowProgram, vertex);
	glAttachShader (this->m_shadowProgram, fragment);
	glLinkProgram (this->m_shadowProgram);
	glDeleteShader (vertex);
	glDeleteShader (fragment);
	GLint linked = GL_FALSE;
	glGetProgramiv (this->m_shadowProgram, GL_LINK_STATUS, &linked);
	if (linked != GL_TRUE) {
	    sLog.error ("Shadow map program failed to link");
	}

	glGenTextures (1, &this->m_shadowMap);
	glActiveTexture (GL_TEXTURE0 + SHADOW_MAP_UNIT);
	glBindTexture (GL_TEXTURE_2D_ARRAY, this->m_shadowMap);
	glTexImage3D (
	    GL_TEXTURE_2D_ARRAY, 0, GL_DEPTH_COMPONENT32F, SHADOW_MAP_SIZE, SHADOW_MAP_SIZE, 3, 0, GL_DEPTH_COMPONENT,
	    GL_FLOAT, nullptr
	);
	glTexParameteri (GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri (GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri (GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri (GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexParameteri (GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
	glTexParameteri (GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
	glGenFramebuffers (1, &this->m_shadowFramebuffer);
    }

    // the four corner rays of the view, scaled to reach 1 along the view direction
    const glm::dvec3 eye (this->getCamera ().getWorldEye ());
    const glm::dmat4 inverse = glm::inverse (glm::dmat4 (this->getCamera ().getWorldViewProjection ()));
    const auto unproject = [&] (double x, double y) {
	const glm::dvec4 p = inverse * glm::dvec4 (x, y, 0.0, 1.0);
	return glm::dvec3 (p) / p.w - eye;
    };
    const glm::dvec3 forward = glm::normalize (unproject (0.0, 0.0));
    glm::dvec3 rays[4] = { unproject (-1, -1), unproject (1, -1), unproject (-1, 1), unproject (1, 1) };
    for (auto& ray : rays) {
	ray /= glm::dot (ray, forward);
    }

    const glm::dvec3 direction (light->getWorldDirection ());
    const glm::dvec3 up = std::abs (direction.y) > 0.99 ? glm::dvec3 (1, 0, 0) : glm::dvec3 (0, 1, 0);
    const glm::dmat4 rotation = glm::lookAt (glm::dvec3 (0.0), direction, up);

    glBindFramebuffer (GL_FRAMEBUFFER, this->m_shadowFramebuffer);
    glDrawBuffer (GL_NONE);
    glReadBuffer (GL_NONE);
    glViewport (0, 0, SHADOW_MAP_SIZE, SHADOW_MAP_SIZE);
    glUseProgram (this->m_shadowProgram);
    glUniform1i (glGetUniformLocation (this->m_shadowProgram, "albedo"), 0);
    const GLint uMatrix = glGetUniformLocation (this->m_shadowProgram, "matrix");
    const GLint uAlphaTest = glGetUniformLocation (this->m_shadowProgram, "alphaTest");
    const GLint uSkinned = glGetUniformLocation (this->m_shadowProgram, "skinned");
    const GLint uBones = glGetUniformLocation (this->m_shadowProgram, "bones");
    glDisable (GL_BLEND);
    glDisable (GL_CULL_FACE);
    glEnable (GL_DEPTH_TEST);
    glDepthMask (true);
    glDepthFunc (GL_LESS);
    // what stands between the light and the box lands on its near side
    glEnable (GL_DEPTH_CLAMP);
    glEnable (GL_POLYGON_OFFSET_FILL);
    // the nine taps reach 1.5 texels out, so a slope needs more than that or it shades itself in rings
    glPolygonOffset (4.0f, 4.0f);

    double from = 0.0;
    for (int cascade = 0; cascade < 3; cascade++) {
	const double to = std::max (static_cast<double> (light->getLight ().cascades[cascade]), from + 0.001);
	glm::dvec3 centre (0.0);
	for (const auto& ray : rays) {
	    centre += (ray * from + ray * to) / 8.0;
	}
	double radius = 0.0;
	for (const auto& ray : rays) {
	    radius = std::max ({ radius, glm::length (ray * from - centre), glm::length (ray * to - centre) });
	}
	from = to;

	glm::dvec3 middle (rotation * glm::dvec4 (eye + centre, 1.0));
	const double texel = 2.0 * radius / SHADOW_MAP_SIZE;
	middle.x = std::floor (middle.x / texel) * texel;
	middle.y = std::floor (middle.y / texel) * texel;
	const glm::dmat4 projection = glm::ortho (
	    middle.x - radius, middle.x + radius, middle.y - radius, middle.y + radius, -middle.z - radius,
	    -middle.z + radius
	);
	this->m_shadowMatrices[cascade] = glm::mat4 (projection * rotation);

	glFramebufferTextureLayer (GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, this->m_shadowMap, 0, cascade);
	glClear (GL_DEPTH_BUFFER_BIT);
	for (const auto* object : this->m_objectsByRenderOrder) {
	    if (object->is<Objects::CModel> () && !this->isHiddenByParent (*object)
		&& !this->isFilteredOut (object->getObject ())) {
		object->as<Objects::CModel> ()->renderShadow (
		    this->m_shadowMatrices[cascade], uMatrix, uAlphaTest, uSkinned, uBones
		);
	    }
	}
    }

    glDisable (GL_POLYGON_OFFSET_FILL);
    glDisable (GL_DEPTH_CLAMP);
    glDisable (GL_DEPTH_TEST);
    glBindVertexArray (0);
    glActiveTexture (GL_TEXTURE0 + SHADOW_MAP_UNIT);
    glBindTexture (GL_TEXTURE_2D_ARRAY, this->m_shadowMap);
    glActiveTexture (GL_TEXTURE0);
}

void CScene::addObjectToRenderOrder (const Object& object) {
    const auto obj = this->m_objects.find (object.id);

    // ignores not created objects like particle systems
    if (obj == this->m_objects.end ()) {
	return;
    }

    // take into account any dependency first
    for (const auto& dep : object.dependencies) {
	// self-dependency is possible
	if (dep == object.id) {
	    continue;
	}

	// add the dependency to the list if it's created
	auto depIt = std::ranges::find_if (this->getScene ().objects, [&dep] (const auto& o) { return o->id == dep; });

	if (depIt != this->getScene ().objects.end ()) {
	    // a text layer has no offscreen composite for the dependent to read, so pulling it forward only
	    // changes the stacking: WE keeps file order (3151551777 draws "THU" 114 over triangle 118)
	    if ((*depIt)->is<Text> ()) {
		continue;
	    }
	    this->addObjectToRenderOrder (**depIt);
	} else {
	    sLog.error ("Cannot find dependency ", dep, " for object ", object.id);
	}
    }

    // ensure we're added only once to the render list
    const auto renderIt = std::ranges::find_if (this->m_objectsByRenderOrder, [&object] (const auto& o) {
	return o->getId () == object.id;
    });

    if (renderIt == this->m_objectsByRenderOrder.end ()) {
	this->m_objectsByRenderOrder.emplace_back (obj->second);
    }
}

ScriptEngine& CScene::getScriptEngine () const { return *this->m_scriptEngine; }
Camera& CScene::getCamera () const { return *this->m_camera; }

void CScene::renderFrame (const glm::ivec4& viewport) {
    // ensure the virtual mouse position is up to date
    this->updateMouse (viewport);

    // update the parallax position if required
    if (this->getScene ().camera.parallax.enabled->value->getBool ()
	&& !this->getContext ().getApp ().getContext ().settings.mouse.disableparallax) {
	const float influence = this->getScene ().camera.parallax.mouseInfluence->value->getFloat ();
	const float amount = this->getScene ().camera.parallax.amount->value->getFloat ();
	const float delay = glm::clamp (
	    this->getScene ().camera.parallax.delay->value->getFloat () * this->getDeltaTime (), 0.0f, 1.0f
	);

	const glm::vec2 centeredMouse = this->m_mousePosition - glm::vec2 (0.5f, 0.5f);
	this->m_parallaxDisplacement
	    = glm::mix (this->m_parallaxDisplacement, (centeredMouse * amount) * influence, delay);
    }
    // g_ParallaxPosition (depthparallax effect): the shader maps it with *2-1, so 0.5 is the rest
    // pose. Left at its old default of 0 it pushed 3448877775's railing ~260 px left / 160 px down
    // against WE at rest. Only the rest value is checked against WE; the off-centre scale is a guess.
    this->m_parallaxPosition = this->getContext ().getApp ().getContext ().settings.mouse.parallaxRest
	? glm::vec2 (0.5f, 0.5f)
	: glm::vec2 (0.5f, 0.5f) + this->m_parallaxDisplacement;

    // timeline animations (keyframed properties) first, so scripts read this frame's values
    WallpaperEngine::Data::Model::DynamicValue::tickAnimations (g_SceneTime);

    // run a tick in the javascript logic
    this->getScriptEngine ().tick ();

    // the view too can be a script, a timeline or a user property
    this->updateCamera ();

    // lights after scripts and timelines: colour, intensity and origin can be either
    this->updateLights ();

    // update main textures for images
    for (const auto& cur : this->m_objectsByRenderOrder) {
	if (!cur->is<Objects::CImage> ()) {
	    continue;
	}

	const Objects::CImage* image = cur->as<Objects::CImage> ();

	if (this->isFilteredOut (cur->getObject ())) {
	    continue;
	}

#if !NDEBUG
	const std::string message = "Updating texture " + image->getImage ().model->filename;

	glPushDebugGroup (GL_DEBUG_SOURCE_APPLICATION, 0, -1, message.c_str ());
#endif

	image->getTexture ()->update ();

#if !NDEBUG
	glPopDebugGroup ();
#endif
    }

    if (this->m_shadowedDirectional >= 0) {
	this->renderShadows ();
    }

    // bind the vertex array
    glBindVertexArray (this->m_vaoBuffer);
    // use the scene's framebuffer by default
    glBindFramebuffer (GL_FRAMEBUFFER, this->getWallpaperFramebuffer ());
    // ensure we render over the whole framebuffer
    glViewport (0, 0, this->m_sceneFBO->getRealWidth (), this->m_sceneFBO->getRealHeight ());

    // the last pass of the frame before may have left depth writes off, and the clear obeys the mask
    if (this->m_depthBuffer != GL_NONE) {
	glDepthMask (true);
    }
    glClear (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    for (const auto& cur : this->getFrameDrawOrder ()) {
	const auto& debug = this->getContext ().getApp ().getContext ().settings.render.debug;
	if (debug.objectFilter.has_value () && cur->getId () != debug.objectFilter.value ()) {
	    continue;
	}
	if (std::ranges::find (debug.skipObjects, cur->getId ()) != debug.skipObjects.end ()) {
	    continue;
	}
	// a hidden text or image still feeds the layers that sample it (3761619125's skirt and shoulders)
	if (this->isHiddenByParent (*cur)
	    && !((cur->is<Objects::CText> () || cur->is<Objects::CImage> ()) && this->isDependency (cur->getId ()))) {
	    continue;
	}
	if (this->isFilteredOut (cur->getObject ())) {
	    continue;
	}
	// drawn by its compose layer, unless that layer draws nothing this frame (then it draws itself)
	if (const auto owner = this->m_composeOwner.find (cur->getId ()); owner != this->m_composeOwner.end ()) {
	    const CObject* compose = this->getObject (owner->second);
	    if (compose != nullptr && compose->as<Objects::CImage> ()->drawsChildren ()) {
		continue;
	    }
	}

	// texts and particles draw into what is bound, and a hidden layer that feeds another one leaves its own buffer
	// there: 2280730809's four progress texts went into it
	glBindFramebuffer (GL_FRAMEBUFFER, this->getWallpaperFramebuffer ());
	glViewport (0, 0, this->m_sceneFBO->getRealWidth (), this->m_sceneFBO->getRealHeight ());
	cur->render ();
    }

    // WE 2.9.23 (FUN_14016fab0): copy the rendered scene into _rt_MipMappedFrameBuffer and build its mips
    // after the object loop and before bloom, so reflective materials read the previous finished frame
    this->updateMipMappedFrameBuffer ();

    if (!this->m_hdrLevels.empty ()) {
	this->renderHdrBloom ();
    }
}

//
// WE's float bloom for "hdr" scenes, from its assets (shaders/hdr_downsample.frag, combine_hdr.frag;
// materials/util/hdr_downsample_bloom, hdr_downsample, hdr_upsample, combine_hdr_upsample). The scene
// renders into a half-float _rt_FullFrameBuffer, so emissive overbright, lights and additive particles
// keep what goes over 1.0; that is what blooms (threshold ~1.0). The chain: a thresholded downsample to
// half size, `iterations` levels each half the last, then back up, each level adding `scatter` times
// the one below it (additive blending), and the top level is added to the scene. Level sizes and count,
// strength, knee and offsets are WE 2.9.23's own (FUN_14016ef90, FUN_140174c40, FUN_1401747b0).
//
namespace {
const char* HDR_VERTEX = "#version 330\n"
			 "out vec2 v_TexCoord;\n"
			 "void main () {\n"
			 "    vec2 p = vec2 ((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
			 "    v_TexCoord = p;\n"
			 "    gl_Position = vec4 (p * 2.0 - 1.0, 0.0, 1.0);\n"
			 "}\n";

// hdr_downsample.frag with its BLOOM, UPSAMPLE and BICUBIC combos
const char* HDR_DOWNSAMPLE = "in vec2 v_TexCoord;\n"
			     "out vec4 out_FragColor;\n"
			     "uniform sampler2D g_Texture0;\n"
			     "uniform vec4 g_RenderVar0;\n"
			     "uniform float g_BloomStrength;\n"
			     "uniform vec4 g_BloomBlendParams;\n"
			     "uniform vec3 g_BloomTint;\n"
			     "uniform float g_BloomScatter;\n"
			     "#if BICUBIC\n"
			     "vec4 cubic (float v) {\n"
			     "    vec4 n = vec4 (1.0, 2.0, 3.0, 4.0) - v;\n"
			     "    vec4 s = n * n * n;\n"
			     "    float x = s.x;\n"
			     "    float y = s.y - 4.0 * s.x;\n"
			     "    float z = s.z - 4.0 * s.y + 6.0 * s.x;\n"
			     "    return vec4 (x, y, z, 6.0 - x - y - z) * (1.0 / 6.0);\n"
			     "}\n"
			     "vec4 fetch (vec2 uv) {\n"
			     "    vec2 texSize = 0.5 / g_RenderVar0.xy;\n"
			     "    uv = uv * texSize - 0.5;\n"
			     "    vec2 fxy = fract (uv);\n"
			     "    uv -= fxy;\n"
			     "    vec4 xcubic = cubic (fxy.x);\n"
			     "    vec4 ycubic = cubic (fxy.y);\n"
			     "    vec4 s = vec4 (xcubic.xz + xcubic.yw, ycubic.xz + ycubic.yw);\n"
			     "    vec4 offset = uv.xxyy + vec2 (-0.5, 1.5).xyxy + vec4 (xcubic.yw, ycubic.yw) / s;\n"
			     "    offset /= texSize.xxyy;\n"
			     "    float sx = s.x / (s.x + s.y);\n"
			     "    float sy = s.z / (s.z + s.w);\n"
			     "    return mix (mix (texture (g_Texture0, offset.yw), texture (g_Texture0, offset.xw), sx),\n"
			     "                mix (texture (g_Texture0, offset.yz), texture (g_Texture0, offset.xz), sx), sy);\n"
			     "}\n"
			     "#else\n"
			     "#define fetch(uv) texture (g_Texture0, uv)\n"
			     "#endif\n"
			     "void main () {\n"
			     "    vec3 albedo = fetch (v_TexCoord + g_RenderVar0.xy).rgb +\n"
			     "                  fetch (v_TexCoord + g_RenderVar0.zy).rgb +\n"
			     "                  fetch (v_TexCoord + g_RenderVar0.xw).rgb +\n"
			     "                  fetch (v_TexCoord + g_RenderVar0.zw).rgb;\n"
			     "#if UPSAMPLE\n"
			     "    albedo *= 0.25 * g_BloomScatter;\n"
			     "#else\n"
			     "    albedo *= 0.25;\n"
			     "#endif\n"
			     "#if BLOOM\n"
			     "    albedo = max (vec3 (0.0), albedo);\n"
			     "    float brightness = max (albedo.r, max (albedo.g, albedo.b));\n"
			     "    float soft = brightness - g_BloomBlendParams.y;\n"
			     "    soft = clamp (soft, 0.0, g_BloomBlendParams.z);\n"
			     "    soft = soft * soft * g_BloomBlendParams.w;\n"
			     "    float contribution = max (soft, brightness - g_BloomBlendParams.x);\n"
			     "    contribution /= max (brightness, 0.00001);\n"
			     "    albedo *= contribution * g_BloomStrength * g_BloomTint;\n"
			     "#endif\n"
			     "    out_FragColor = vec4 (albedo, 1.0);\n"
			     "}\n";

// combine_hdr.frag, SDR output (no DISPLAYHDR, no LINEAR): WE writes saturate(lin(albedo)) to an sRGB
// backbuffer, which encodes it back, so the visible result is saturate(albedo + bloom)
const char* HDR_COMBINE = "#version 330\n"
			  "in vec2 v_TexCoord;\n"
			  "out vec4 out_FragColor;\n"
			  "uniform sampler2D g_Texture0;\n"
			  "uniform sampler2D g_Texture1;\n"
			  "uniform vec2 g_TexelSize;\n"
			  "void main () {\n"
			  "    vec3 albedo = texture (g_Texture0, v_TexCoord).rgb;\n"
			  "    vec3 bloom1 = texture (g_Texture1, v_TexCoord + g_TexelSize).rgb +\n"
			  "                  texture (g_Texture1, v_TexCoord - g_TexelSize).rgb +\n"
			  "                  texture (g_Texture1, v_TexCoord + vec2 (g_TexelSize.x, -g_TexelSize.y)).rgb +\n"
			  "                  texture (g_Texture1, v_TexCoord + vec2 (-g_TexelSize.x, g_TexelSize.y)).rgb;\n"
			  "    bloom1 *= 0.25;\n"
			  "    out_FragColor = vec4 (clamp (albedo + bloom1, 0.0, 1.0), 1.0);\n"
			  "}\n";

GLuint compileHdrStage (GLenum type, const std::string& source) {
    const GLuint id = glCreateShader (type);
    const char* src = source.c_str ();
    glShaderSource (id, 1, &src, nullptr);
    glCompileShader (id);
    GLint ok = GL_FALSE;
    glGetShaderiv (id, GL_COMPILE_STATUS, &ok);
    if (ok != GL_TRUE) {
	char log[2048] = {};
	glGetShaderInfoLog (id, sizeof (log) - 1, nullptr, log);
	sLog.exception ("HDR bloom shader failed to compile: ", log);
    }
    return id;
}

GLuint linkHdrProgram (const std::string& fragment) {
    const GLuint vs = compileHdrStage (GL_VERTEX_SHADER, HDR_VERTEX);
    const GLuint fs = compileHdrStage (GL_FRAGMENT_SHADER, fragment);
    const GLuint program = glCreateProgram ();
    glAttachShader (program, vs);
    glAttachShader (program, fs);
    glLinkProgram (program);
    GLint ok = GL_FALSE;
    glGetProgramiv (program, GL_LINK_STATUS, &ok);
    if (ok != GL_TRUE) {
	sLog.exception ("HDR bloom program failed to link");
    }
    glDetachShader (program, vs);
    glDetachShader (program, fs);
    glDeleteShader (vs);
    glDeleteShader (fs);
    return program;
}

std::string hdrDownsample (const bool bloom, const bool upsample, const bool bicubic = false) {
    return std::string ("#version 330\n#define BLOOM ") + (bloom ? "1" : "0") + "\n#define UPSAMPLE "
	+ (upsample ? "1" : "0") + "\n#define BICUBIC " + (bicubic ? "1" : "0") + "\n" + HDR_DOWNSAMPLE;
}

void hdrDraw (const GLuint program, const CFBO& target, const GLuint source, const glm::vec4& renderVar) {
    glBindFramebuffer (GL_FRAMEBUFFER, target.getFramebuffer ());
    glViewport (0, 0, target.getRealWidth (), target.getRealHeight ());
    glUseProgram (program);
    glActiveTexture (GL_TEXTURE0);
    glBindTexture (GL_TEXTURE_2D, source);
    glUniform1i (glGetUniformLocation (program, "g_Texture0"), 0);
    glUniform4f (glGetUniformLocation (program, "g_RenderVar0"), renderVar.x, renderVar.y, renderVar.z, renderVar.w);
    glDrawArrays (GL_TRIANGLES, 0, 3);
}
} // namespace

void CScene::setupHdrBloom () {
    const uint32_t width = this->m_sceneFBO->getRealWidth ();
    const uint32_t height = this->m_sceneFBO->getRealHeight ();
    const auto& bloom = this->getScene ().camera.bloom;

    // WE sizes the chain from the screen, not from the projection: 3437487219 is 7680x4320, and levels cut from a
    // buffer that large made its glow 4x too narrow on a 1080p output
    const float outW = static_cast<float> (this->getContext ().getOutput ().getFullWidth ());
    const float outH = static_cast<float> (this->getContext ().getOutput ().getFullHeight ());
    const float shrink = std::max (1.0f, std::min (width / std::max (outW, 1.0f), height / std::max (outH, 1.0f)));
    const auto baseW = std::max (2u, static_cast<uint32_t> (std::lround (width / shrink)));
    const auto baseH = std::max (2u, static_cast<uint32_t> (std::lround (height / shrink)));

    // the most levels the size allows, 8 at best (FUN_14016ef90)
    int cap = 0;
    for (uint32_t half = std::min (baseW, baseH) / 2; half != 0 && cap < 8; half >>= 1) {
	cap++;
    }
    const int iterations = std::max (1, std::min (bloom.hdrIterations, cap));

    // the HDR bloom has no layer whose passes run these scripts (the LDR one does): 2530355779 ties its strength to
    // audio, a tenth of the editor value with nothing playing, and its jellyfish burned out white
    if (bloom.strength->value->getScriptSource ().has_value ()
	|| bloom.threshold->value->getScriptSource ().has_value ()) {
	this->m_bloomObjectData = ObjectParser::parse (
	    JSON { { "id", -1 }, { "name", "bloomimagewpenginelinux" }, { "origin", "0 0 0" } }, this->getScene ().project
	);
	this->m_bloomObject = new CSceneBloom (*this, *this->m_bloomObjectData);
	this->m_objects.emplace (-1, this->m_bloomObject);
    }

    // halved until the last step is under 2x, so the linear blits skip no pixel
    for (uint32_t w = width, h = height; w > baseW;) {
	w = std::max (baseW, (w + 1) / 2);
	h = std::max (baseH, (h + 1) / 2);
	this->m_hdrInputs.push_back (this->create (
	    "_rt_hdrBloomInput" + std::to_string (this->m_hdrInputs.size ()), TextureFormat_RGBA16161616f,
	    TextureFlags_ClampUVs, 1.0, { w, h }, { w, h }
	));
    }

    for (int i = 0; i < iterations; i++) {
	const uint32_t w = std::max (1u, baseW >> (i + 1));
	const uint32_t h = std::max (1u, baseH >> (i + 1));

	this->m_hdrLevels.push_back (this->create (
	    "_rt_hdrBloom" + std::to_string (i), TextureFormat_RGBA16161616f, TextureFlags_ClampUVs, 1.0, { w, h },
	    { w, h }
	));
    }

    this->m_hdrResolve = this->create (
	"_rt_hdrBloomResolve", TextureFormat_RGBA16161616f, TextureFlags_ClampUVs, 1.0, { width, height },
	{ width, height }
    );

    this->m_hdrBloomProgram = linkHdrProgram (hdrDownsample (true, false));
    this->m_hdrDownProgram = linkHdrProgram (hdrDownsample (false, false));
    this->m_hdrUpProgram = linkHdrProgram (hdrDownsample (false, true));
    this->m_hdrUpBicubicProgram = linkHdrProgram (hdrDownsample (false, true, true));
    this->m_hdrCombineProgram = linkHdrProgram (HDR_COMBINE);
}

void CScene::renderHdrBloom () {
    const auto& bloom = this->getScene ().camera.bloom;
    const float threshold = bloom.threshold->value->getFloat ();
    // the soft knee under the threshold: "threshold smoothing" (bloomhdrfeather) as a fraction of it
    const float knee = threshold * bloom.hdrFeather;

    // the fullscreen triangles take gl_VertexID only, but a core context still needs a VAO bound: CText unbinds
    // to 0 after drawing, and a scene with text (2537500835) then raised GL_INVALID_OPERATION on every bloom
    // draw, which the recorder's readback check took as its own error, so the record never finished
    glBindVertexArray (this->m_vaoBuffer);
    glDisable (GL_BLEND);
    glDisable (GL_DEPTH_TEST);
    glDisable (GL_CULL_FACE);

    const CFBO* input = this->m_sceneFBO.get ();
    for (const auto& smaller : this->m_hdrInputs) {
	glBindFramebuffer (GL_READ_FRAMEBUFFER, input->getFramebuffer ());
	glBindFramebuffer (GL_DRAW_FRAMEBUFFER, smaller->getFramebuffer ());
	glBlitFramebuffer (
	    0, 0, input->getRealWidth (), input->getRealHeight (), 0, 0, smaller->getRealWidth (),
	    smaller->getRealHeight (), GL_COLOR_BUFFER_BIT, GL_LINEAR
	);
	input = smaller.get ();
    }

    // the scene (output size) into level 0 (half size), thresholded and scaled by strength and tint
    const auto& first = *this->m_hdrLevels.front ();
    // the chain sums scatter^k over its levels; WE holds that down with one term of it (FUN_140174c40)
    const float strength = bloom.strength->value->getFloat ()
	/ (std::pow (bloom.hdrScatter, static_cast<float> (std::max<size_t> (this->m_hdrLevels.size (), 2) - 2))
	   + 1.0f);
    glUseProgram (this->m_hdrBloomProgram);
    glUniform1f (
	glGetUniformLocation (this->m_hdrBloomProgram, "g_BloomStrength"),
	strength
    );
    glUniform4f (
	glGetUniformLocation (this->m_hdrBloomProgram, "g_BloomBlendParams"), threshold, threshold - knee, 2.0f * knee,
	0.25f / (knee + 0.00001f)
    );
    glUniform3f (glGetUniformLocation (this->m_hdrBloomProgram, "g_BloomTint"), bloom.tint.r, bloom.tint.g, bloom.tint.b);
    {
	const float tx = 1.0f / input->getRealWidth ();
	const float ty = 1.0f / input->getRealHeight ();
	hdrDraw (this->m_hdrBloomProgram, first, input->getTextureID (0), { -tx, -ty, tx, ty });
    }

    // down the chain: each level a 4-tap box of the one above it
    for (size_t i = 1; i < this->m_hdrLevels.size (); i++) {
	const auto& source = *this->m_hdrLevels[i - 1];
	const float tx = 1.0f / source.getRealWidth ();
	const float ty = 1.0f / source.getRealHeight ();
	hdrDraw (this->m_hdrDownProgram, *this->m_hdrLevels[i], source.getTextureID (0), { -tx, -ty, tx, ty });
    }

    // back up: each level adds scatter x the (already accumulated) level below it, the two widest steps bicubic
    glEnable (GL_BLEND);
    glBlendEquation (GL_FUNC_ADD);
    glBlendFunc (GL_ONE, GL_ONE);
    for (const GLuint program : { this->m_hdrUpProgram, this->m_hdrUpBicubicProgram }) {
	glUseProgram (program);
	glUniform1f (glGetUniformLocation (program, "g_BloomScatter"), bloom.hdrScatter);
    }

    for (size_t i = this->m_hdrLevels.size () - 1; i > 0; i--) {
	const auto& source = *this->m_hdrLevels[i];
	const auto& target = *this->m_hdrLevels[i - 1];
	const float tx = 0.5f / source.getRealWidth ();
	const float ty = 0.5f / source.getRealHeight ();
	const GLuint program = i + 2 < this->m_hdrLevels.size () ? this->m_hdrUpProgram : this->m_hdrUpBicubicProgram;
	// positive first: the bicubic fetch takes the texture's size from xy
	hdrDraw (program, target, source.getTextureID (0), { tx, ty, -tx, -ty });
    }

    glDisable (GL_BLEND);

    // scene + bloom into the resolve buffer, then copied back over the scene
    glBindFramebuffer (GL_FRAMEBUFFER, this->m_hdrResolve->getFramebuffer ());
    glViewport (0, 0, this->m_hdrResolve->getRealWidth (), this->m_hdrResolve->getRealHeight ());
    glUseProgram (this->m_hdrCombineProgram);
    glActiveTexture (GL_TEXTURE0);
    glBindTexture (GL_TEXTURE_2D, this->m_sceneFBO->getTextureID (0));
    glActiveTexture (GL_TEXTURE1);
    glBindTexture (GL_TEXTURE_2D, first.getTextureID (0));
    glUniform1i (glGetUniformLocation (this->m_hdrCombineProgram, "g_Texture0"), 0);
    glUniform1i (glGetUniformLocation (this->m_hdrCombineProgram, "g_Texture1"), 1);
    glUniform2f (
	glGetUniformLocation (this->m_hdrCombineProgram, "g_TexelSize"), 1.0f / first.getRealWidth (),
	1.0f / first.getRealHeight ()
    );
    glDrawArrays (GL_TRIANGLES, 0, 3);
    glActiveTexture (GL_TEXTURE0);

    glBindFramebuffer (GL_READ_FRAMEBUFFER, this->m_hdrResolve->getFramebuffer ());
    glBindFramebuffer (GL_DRAW_FRAMEBUFFER, this->m_sceneFBO->getFramebuffer ());
    const GLint w = this->m_sceneFBO->getRealWidth ();
    const GLint h = this->m_sceneFBO->getRealHeight ();
    glBlitFramebuffer (0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);

    glBindFramebuffer (GL_FRAMEBUFFER, this->m_sceneFBO->getFramebuffer ());
    glViewport (0, 0, w, h);
    glUseProgram (GL_NONE);
}

bool CScene::isHiddenByParent (const CObject& object) const {
    // bounded walk, a malformed scene could have a parent cycle
    const Object* current = &object.getObject ();

    for (int depth = 0; depth < 32 && current->parent.has_value (); depth++) {
	const CObject* parent = this->getObject (current->parent.value ());

	if (parent == nullptr) {
	    return false;
	}

	current = &parent->getObject ();

	// the parent's "visible" as its scripts see it: for an image or particle that is its own visible, not
	// groupVisible (ScriptableObject). 3122339805's windows bind visible to "hide…window" (false) and a script
	// inverts it; the frame showed and every child stayed hidden behind the unscripted copy
	if (parent->is<Scripting::ScriptableObject> ()) {
	    const auto& properties = parent->as<Scripting::ScriptableObject> ()->getProperties ();
	    if (const auto it = properties.find ("visible"); it != properties.end ()) {
		if (!it->second.value.getBool ()) {
		    return true;
		}
		continue;
	    }
	}

	// groupVisible is the parent's own "visible", user property bindings included, whatever its type
	if (current->groupVisible != nullptr && !current->groupVisible->value->getBool ()) {
	    return true;
	}
    }

    return false;
}

bool CScene::isDependency (const int id) const { return this->m_dependencyIds.contains (id); }

const std::vector<CObject*>* CScene::getComposeChildren (const int id) const {
    const auto it = this->m_composeChildren.find (id);
    return it == this->m_composeChildren.end () ? nullptr : &it->second;
}

bool CScene::shouldDraw (const CObject& object) const {
    const auto& debug = this->getContext ().getApp ().getContext ().settings.render.debug;
    if (debug.objectFilter.has_value () && object.getId () != debug.objectFilter.value ()) {
	return false;
    }
    if (std::ranges::find (debug.skipObjects, object.getId ()) != debug.skipObjects.end ()) {
	return false;
    }
    return !this->isHiddenByParent (object) && !this->isFilteredOut (object.getObject ());
}

bool CScene::isFilteredOut (const Object& object) const {
    const auto& only = this->getContext ().getApp ().getContext ().settings.render.onlyObjects;

    if (only.empty ()) {
	return false;
    }

    if (const auto cached = this->m_filteredOut.find (object.id); cached != this->m_filteredOut.end ()) {
	return cached->second;
    }

    bool out = true;
    const Object* current = &object;

    // bounded walk, a malformed scene could have a parent cycle
    for (int depth = 0; depth < 32 && current != nullptr; depth++) {
	if (std::ranges::find (only, current->id) != only.end ()) {
	    out = false;
	    break;
	}

	if (!current->parent.has_value ()) {
	    break;
	}

	const int parentId = current->parent.value ();
	const auto& objects = this->getScene ().objects;
	const auto parent = std::ranges::find_if (objects, [parentId] (const auto& o) { return o->id == parentId; });

	current = parent == objects.end () ? nullptr : parent->get ();
    }

    this->m_filteredOut.emplace (object.id, out);
    return out;
}

void CScene::updateMouse (const glm::ivec4& viewport) {
    // update virtual mouse position first
    glm::dvec2 position = this->getContext ().getInputContext ().getMouseInput ().position ();
    // With the mouse off (--disable-mouse) the pointer rests at the viewport centre, where WE's own cursor
    // rests in the weclock rig, not at the input driver's (0,0) corner. 2745810856's tattoo glow is an xray
    // reveal around g_PointerPosition: from the corner it never lit up (sweep 1.81 -> 1.32 with the centre).
    if (!this->getContext ().getApp ().getContext ().settings.mouse.enabled) {
	position = glm::dvec2 (viewport.x + viewport.z * 0.5, viewport.y + viewport.w * 0.5);
	// WPE_POINTER=x0,y0[,x1,y1,seconds]: rest there instead, or go back and forth (fractions, from the top left)
	if (const char* at = getenv ("WPE_POINTER"); at != nullptr) {
	    double x0 = 0.5, y0 = 0.5, x1 = 0.0, y1 = 0.0, period = 0.0;
	    if (sscanf (at, "%lf,%lf,%lf,%lf,%lf", &x0, &y0, &x1, &y1, &period) == 5 && period > 0.0) {
		const double t = 0.5 - 0.5 * cos (g_SceneTime * 2.0 * M_PI / period);
		x0 += (x1 - x0) * t;
		y0 += (y1 - y0) * t;
	    }
	    position = glm::dvec2 (viewport.x + viewport.z * x0, viewport.y + viewport.w * (1.0 - y0));
	}
    }

    // rollover the position to the last
    this->m_mousePositionLast = this->m_mousePosition;

    // calculate the current position of the mouse in viewport space [0, 1]
    double mouseX = glm::clamp ((position.x - viewport.x) / viewport.z, 0.0, 1.0);
    // Normalize Y coordinate (OpenGL convention: 0=bottom, 1=top)
    // Particle code expects this convention: 0=bottom results in negative Y (down), 1=top results in positive Y (up)
    double normalizedMouseY = glm::clamp ((position.y - viewport.y) / viewport.w, 0.0, 1.0);

    // Account for UV cropping when using fill/fit scaling modes
    // The scene may be rendered larger than viewport and cropped via UVs
    const auto uvs = this->getState ().getTextureUVs ();

    // Map mouse position from viewport space to scene UV space
    // UVs define what portion of the scene texture is visible
    this->m_mousePositionNormalized.x = uvs.ustart + mouseX * (uvs.uend - uvs.ustart);
    this->m_mousePositionNormalized.y = uvs.vstart + normalizedMouseY * (uvs.vend - uvs.vstart);

    // Invert previous normalization of Y to match what the shader expects
    double mouseY = 1.0 - normalizedMouseY;

    this->m_mousePosition.x = this->m_mousePositionNormalized.x;
    this->m_mousePosition.y = uvs.vstart + mouseY * (uvs.vend - uvs.vstart);

    // no movement until there is a real position: the UVs are still empty on the first frame, which put the pointer
    // at (0,0), and the jump from there made fluidsimulation draw a stroke across the screen (2997239055)
    if (!this->m_mousePositionKnown) {
	this->m_mousePositionLast = this->m_mousePosition;
	this->m_mousePositionKnown = uvs.uend != uvs.ustart;
    }

    const bool down = this->getContext ().getApp ().getContext ().settings.mouse.enabled
	&& this->getContext ().getInputContext ().getMouseInput ().leftClick () == Input::MouseClickStatus::Clicked;
    const bool pressed = down && this->m_pointerState.x == 0.0f;
    this->m_pointerState = { down ? 1.0f : 0.0f, down ? 1.0f : 0.0f, pressed ? 1.0f : 0.0f, 0.0f };
}

const Scene& CScene::getScene () const { return *this->getWallpaperData ().as<Scene> (); }

const Properties& CScene::getProperties () const { return this->getWallpaperData ().project.properties; }

int CScene::getWidth () const { return this->m_camera->getWidth (); }

int CScene::getHeight () const { return this->m_camera->getHeight (); }

int CScene::getPixelWidth () const { return static_cast<int> (std::lround (this->m_camera->getWidth () * this->m_renderScale)); }

int CScene::getPixelHeight () const {
    return static_cast<int> (std::lround (this->m_camera->getHeight () * this->m_renderScale));
}

double CScene::getTime () const { return g_SceneTime; }

float CScene::getDeltaTime () const { return static_cast<float> (g_SceneTime - g_SceneTimeLast); }

float CScene::getFps () const {
    const float dt = this->getDeltaTime ();
    // Guard against the first frame (where g_SceneTimeLast is 0 so dt == g_SceneTime)
    // and division by zero on the very first call.
    if (dt <= 1e-6f) {
	return 60.0f;
    }
    return 1.0f / dt;
}

const glm::vec2* CScene::getMousePosition () const { return &this->m_mousePosition; }

const glm::vec2* CScene::getMousePositionLast () const { return &this->m_mousePositionLast; }

const glm::vec2* CScene::getMousePositionNormalized () const { return &this->m_mousePositionNormalized; }

const glm::vec4* CScene::getPointerState () const { return &this->m_pointerState; }

const glm::vec2* CScene::getParallaxDisplacement () const { return &this->m_parallaxDisplacement; }
const glm::vec2* CScene::getParallaxPosition () const { return &this->m_parallaxPosition; }

const std::vector<CObject*>& CScene::getObjectsByRenderOrder () const { return this->m_objectsByRenderOrder; }

const CObject* CScene::getObject (int id) const {
    const auto object = this->m_objects.find (id);
    return object == this->m_objects.end () ? nullptr : object->second;
}
