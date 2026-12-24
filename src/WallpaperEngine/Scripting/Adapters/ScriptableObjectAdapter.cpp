#include "ScriptableObjectAdapter.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

#include "WallpaperEngine/Data/Utils/ScopeGuard.h"
#include "WallpaperEngine/Scripting/ScriptEngine.h"
#include "WallpaperEngine/Scripting/ScriptableObject.h"
#include "WallpaperEngine/Render/Objects/CImage.h"
#include "WallpaperEngine/Render/Objects/CModel.h"
#include "WallpaperEngine/Render/Objects/CParticle.h"
#include "WallpaperEngine/Render/Objects/CRenderable.h"
#include "WallpaperEngine/Render/Objects/CSound.h"

using namespace WallpaperEngine::Data::Model;
using namespace WallpaperEngine::Data::Utils;
using namespace WallpaperEngine::Scripting::Adapters;

#define SCRIPTABLE_OPAQUE_MAGIC 0xdeadbeef

struct OpaqueScriptableObjectAdapter {
    unsigned int magic;
    ScriptableObjectAdapter& adapter;
    WallpaperEngine::Scripting::ScriptableObject& object;
};

// thisLayer.getTextureAnimation (): WE's ITextureAnimation for the layer's sprite sheet. The layer rides in
// each method's data as a number (a user-space pointer fits a double exactly). It is the ScriptableObject, cast
// on each call: the first update () runs while the layer is still being constructed, when the cast fails
enum TextureAnimationMethod { TA_Play, TA_Stop, TA_Pause, TA_IsPlaying, TA_GetFrame, TA_SetFrame };

static WallpaperEngine::Render::Objects::CRenderable* textureAnimationLayer (JSContext* ctx, JSValueConst* data) {
    int64_t address = 0;
    JS_ToInt64 (ctx, &address, data[0]);
    return dynamic_cast<WallpaperEngine::Render::Objects::CRenderable*> (
	reinterpret_cast<WallpaperEngine::Scripting::ScriptableObject*> (address)
    );
}

static JSValue
textureanimation_call (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValueConst* data) {
    auto* layer = textureAnimationLayer (ctx, data);

    if (layer == nullptr) {
	return magic == TA_IsPlaying ? JS_FALSE : magic == TA_GetFrame ? JS_NewInt32 (ctx, 0) : JS_UNDEFINED;
    }

    switch (magic) {
	case TA_Play: layer->playTextureAnimation (); break;
	case TA_Stop: layer->stopTextureAnimation (); break;
	case TA_Pause: layer->pauseTextureAnimation (); break;
	case TA_IsPlaying: return JS_NewBool (ctx, layer->isTextureAnimationPlaying ());
	case TA_GetFrame: return JS_NewInt32 (ctx, static_cast<int32_t> (layer->getTextureAnimationFrame ()));
	case TA_SetFrame: {
	    int32_t frame = 0;
	    if (argc > 0) {
		JS_ToInt32 (ctx, &frame, argv[0]);
	    }
	    layer->setTextureAnimationFrame (static_cast<uint32_t> (std::max (frame, 0)));
	    break;
	}
	default: break;
    }

    return JS_UNDEFINED;
}

static JSValue
textureanimation_get (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValueConst* data) {
    auto* layer = textureAnimationLayer (ctx, data);
    JSValue result = JS_NewObject (ctx);

    static const std::pair<const char*, int> methods[] = {
	{ "play", TA_Play },           { "stop", TA_Stop },         { "pause", TA_Pause },
	{ "isPlaying", TA_IsPlaying }, { "getFrame", TA_GetFrame }, { "setFrame", TA_SetFrame },
    };

    for (const auto& [name, method] : methods) {
	JS_SetPropertyStr (ctx, result, name, JS_NewCFunctionData (ctx, textureanimation_call, 1, method, 1, data));
    }

    // still under construction: an animation with no frames, so the script waits for the next update
    const double duration = layer ? layer->getAnimationTime () : 0.0;
    const uint32_t frames = layer ? layer->getTextureAnimationFrameCount () : 0;
    JS_SetPropertyStr (ctx, result, "frameCount", JS_NewInt32 (ctx, static_cast<int32_t> (frames)));
    JS_SetPropertyStr (ctx, result, "duration", JS_NewFloat64 (ctx, duration));
    JS_SetPropertyStr (ctx, result, "rate", JS_NewFloat64 (ctx, 1.0));

    return result;
}

// a sound layer's play/stop/pause/isPlaying: data[0] = the layer, as for getTextureAnimation
enum SoundMethod { SM_Play, SM_Stop, SM_Pause, SM_IsPlaying };

static JSValue sound_call (JSContext* ctx, JSValueConst, int, JSValueConst*, int magic, JSValueConst* data) {
    int64_t address = 0;
    JS_ToInt64 (ctx, &address, data [0]);
    auto* sound = dynamic_cast<WallpaperEngine::Render::Objects::CSound*> (
	reinterpret_cast<WallpaperEngine::Scripting::ScriptableObject*> (address)
    );

    if (sound == nullptr) {
	return magic == SM_IsPlaying ? JS_FALSE : JS_UNDEFINED;
    }

    switch (magic) {
	case SM_Play: sound->setPlaying (true); break;
	case SM_Stop:
	case SM_Pause: sound->setPlaying (false); break;
	case SM_IsPlaying: return JS_NewBool (ctx, sound->isPlaying ());
	default: break;
    }

    return JS_UNDEFINED;
}

// a particle layer's play/pause/stop/isPlaying/emitParticles: data[0] = the layer
enum ParticleMethod { PM_Play, PM_Pause, PM_Stop, PM_IsPlaying, PM_EmitParticles };

static JSValue particle_call (JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic, JSValueConst* data) {
    int64_t address = 0;
    JS_ToInt64 (ctx, &address, data [0]);
    auto* particle = dynamic_cast<WallpaperEngine::Render::Objects::CParticle*> (
	reinterpret_cast<WallpaperEngine::Scripting::ScriptableObject*> (address)
    );

    if (particle == nullptr) {
	return magic == PM_IsPlaying ? JS_FALSE : JS_UNDEFINED;
    }

    switch (magic) {
	case PM_Play: particle->play (); break;
	case PM_Pause: particle->pause (); break;
	case PM_Stop: particle->stop (); break;
	case PM_IsPlaying: return JS_NewBool (ctx, particle->isPlaying ());
	case PM_EmitParticles: {
	    int32_t count = 1;
	    if (argc > 0 && !JS_IsUndefined (argv [0])) {
		JS_ToInt32 (ctx, &count, argv [0]);
	    }
	    particle->emitParticles (static_cast<uint32_t> (std::clamp (count, 0, 100000)));
	    break;
	}
	default: break;
    }

    return JS_UNDEFINED;
}

JSValue scriptableobject_property_get (JSContext* ctx, JSValueConst obj_val, JSAtom atom, JSValueConst receiver) {
    JSClassID classId = 0;

    auto* container = static_cast<OpaqueScriptableObjectAdapter*> (ObjectAdapter::opaqueOf (obj_val, &classId));

    if (!container || container->magic != SCRIPTABLE_OPAQUE_MAGIC) {
	return JS_ThrowTypeError (ctx, "%s: bad call (fork)", __func__);
    }

    const char* name = JS_AtomToCString (ctx, atom);

    if (name == nullptr) {
	return JS_ThrowTypeError (ctx, "%s: bad call (fork)", __func__);
    }

    ScopeGuard guard ([=] { JS_FreeCString (ctx, name); });

    try {
	// find the property inside, otherwise return undefined
	auto& property = container->object.getProperty (name);

	return container->adapter.getEngine ().dynamicToJs (property);
    } catch (const std::exception& e) {
	return JS_UNDEFINED;
    }
}

int scriptableobject_property_set (
    JSContext* ctx, JSValueConst obj_val, JSAtom atom, JSValueConst val, JSValueConst receiver, int flags
) {
    JSClassID classId = 0;

    auto* container = static_cast<OpaqueScriptableObjectAdapter*> (ObjectAdapter::opaqueOf (obj_val, &classId));

    if (!container || container->magic != SCRIPTABLE_OPAQUE_MAGIC) {
	return -1;
    }

    const char* name = JS_AtomToCString (ctx, atom);

    if (name == nullptr) {
	return -1;
    }

    return 0;
}

ScriptableObjectAdapter::ScriptableObjectAdapter (ScriptEngine& engine, std::string name) :
    ObjectAdapter (engine), m_exoticMethods (), m_name (std::move (name)) {
    this->registerType (
	{
	    .class_name = m_name.c_str (),
	    .exotic = &m_exoticMethods,
	}
    );
}

// layer property accessors: data[0] = the DynamicValue, data[1] = the adapter. Writing the property reaches the
// layer; a vector read from it is a copy, so `layer.origin.x = 5` doesn't (ScriptEngine::propertyToJs)
// magic 1 = `angles` (degrees on the script side, ScriptEngine::propertyToJs)
static JSValue layerproperty_get (JSContext* ctx, JSValueConst, int, JSValueConst*, int magic, JSValueConst* data) {
    int64_t value = 0, adapter = 0;
    JS_ToInt64 (ctx, &value, data [0]);
    JS_ToInt64 (ctx, &adapter, data [1]);
    return reinterpret_cast<ScriptableObjectAdapter*> (adapter)->getEngine ().propertyToJs (
	*reinterpret_cast<DynamicValue*> (value), magic == 1
    );
}

static JSValue layerproperty_set (JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic, JSValueConst* data) {
    int64_t value = 0, adapter = 0;
    JS_ToInt64 (ctx, &value, data [0]);
    JS_ToInt64 (ctx, &adapter, data [1]);
    if (argc > 0) {
	reinterpret_cast<ScriptableObjectAdapter*> (adapter)->getEngine ().jsToProperty (
	    argv [0], *reinterpret_cast<DynamicValue*> (value), magic == 1
	);
    }
    return JS_UNDEFINED;
}

// the constants a script can reach on an effect's material: the material file's own, then the scene's overrides on
// top (the order CPass binds them in). Passes without a material (copies) take no override and don't count.
// A key that only the shader's default sets isn't here: no pass reads it from the scene data
static std::map<std::string, DynamicValue*> materialConstants (const ImageEffect& effect, size_t index) {
    std::map<std::string, DynamicValue*> result;
    size_t current = 0;
    for (const auto& pass : effect.effect->passes) {
	if (!pass->material.has_value () || current++ != index) {
	    continue;
	}
	for (const auto& materialPass : (*pass->material)->passes) {
	    for (const auto& [name, setting] : materialPass->constants) {
		result[name] = setting->value.get ();
	    }
	}
	if (index < effect.passOverrides.size ()) {
	    for (const auto& [name, setting] : effect.passOverrides[index]->constants) {
		result[name] = setting->value.get ();
	    }
	}
	break;
    }
    return result;
}

static size_t materialCount (const ImageEffect& effect) {
    return std::ranges::count_if (effect.effect->passes, [] (const auto& pass) { return pass->material.has_value (); });
}

// effect.getMaterial (index or path): WE's IMaterial, here its constants (`material.color = …`, 2922240701's tints).
// data[0] = the effect, data[1] = the adapter
static JSValue material_get (JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int, JSValueConst* data) {
    int64_t address = 0;
    JS_ToInt64 (ctx, &address, data [0]);
    const auto& effect = *reinterpret_cast<const ImageEffect*> (address);
    if (argc < 1) {
	return JS_NULL;
    }

    int32_t index = -1;
    if (JS_IsString (argv [0])) {
	const char* path = JS_ToCString (ctx, argv [0]);
	int32_t current = 0;
	for (const auto& pass : effect.effect->passes) {
	    if (!pass->material.has_value ()) {
		continue;
	    }
	    if (path != nullptr && (*pass->material)->filename == path) {
		index = current;
		break;
	    }
	    current++;
	}
	JS_FreeCString (ctx, path);
    } else {
	JS_ToInt32 (ctx, &index, argv [0]);
    }
    if (index < 0 || static_cast<size_t> (index) >= materialCount (effect)) {
	return JS_NULL;
    }

    JSValue result = JS_NewObject (ctx);
    for (const auto& [name, value] : materialConstants (effect, static_cast<size_t> (index))) {
	JSValue accessor[] = { JS_NewInt64 (ctx, reinterpret_cast<int64_t> (value)), data [1] };
	JSAtom atom = JS_NewAtom (ctx, name.c_str ());
	JS_DefinePropertyGetSet (
	    ctx, result, atom, JS_NewCFunctionData (ctx, layerproperty_get, 0, 0, 2, accessor),
	    JS_NewCFunctionData (ctx, layerproperty_set, 1, 0, 2, accessor), JS_PROP_ENUMERABLE | JS_PROP_CONFIGURABLE
	);
	JS_FreeAtom (ctx, atom);
    }
    return result;
}

static JSValue materialcount_get (JSContext* ctx, JSValueConst, int, JSValueConst*, int, JSValueConst* data) {
    int64_t address = 0;
    JS_ToInt64 (ctx, &address, data [0]);
    return JS_NewInt32 (ctx, static_cast<int32_t> (materialCount (*reinterpret_cast<const ImageEffect*> (address))));
}

// effect.setMaterialProperty (name, value): on every material of the effect that has the property
static JSValue materialproperty_set (JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int, JSValueConst* data) {
    int64_t address = 0, adapter = 0;
    JS_ToInt64 (ctx, &address, data [0]);
    JS_ToInt64 (ctx, &adapter, data [1]);
    const auto& effect = *reinterpret_cast<const ImageEffect*> (address);
    const char* name = argc < 2 ? nullptr : JS_ToCString (ctx, argv [0]);
    if (name == nullptr) {
	return JS_UNDEFINED;
    }
    for (size_t i = 0; i < materialCount (effect); i++) {
	const auto constants = materialConstants (effect, i);
	if (const auto it = constants.find (name); it != constants.end ()) {
	    reinterpret_cast<ScriptableObjectAdapter*> (adapter)->getEngine ().jsToProperty (argv [1], *it->second, false);
	}
    }
    JS_FreeCString (ctx, name);
    return JS_UNDEFINED;
}

// thisLayer.getEffect (index or name): WE's IEffect, here its name, materials and a live `visible` (3122339805's album art
// switches its tint with `thisLayer.getEffect (0).visible = …`). data[0] = the layer, data[1] = the adapter
static JSValue effect_get (JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int, JSValueConst* data) {
    int64_t address = 0, adapter = 0;
    JS_ToInt64 (ctx, &address, data [0]);
    JS_ToInt64 (ctx, &adapter, data [1]);
    const auto& object = reinterpret_cast<WallpaperEngine::Scripting::ScriptableObject*> (address)->getObject ();
    const std::vector<ImageEffectUniquePtr>* effects = nullptr;
    if (const auto* image = dynamic_cast<const Image*> (&object)) {
	effects = &image->effects;
    } else if (const auto* text = dynamic_cast<const Text*> (&object)) {
	effects = text->effectLayer == nullptr ? nullptr : &text->effectLayer->effects;
    }
    if (effects == nullptr || argc < 1) {
	return JS_NULL;
    }

    const ImageEffect* effect = nullptr;
    if (JS_IsString (argv [0])) {
	const char* name = JS_ToCString (ctx, argv [0]);
	for (const auto& candidate : *effects) {
	    if (name != nullptr && candidate->name == name) {
		effect = candidate.get ();
		break;
	    }
	}
	JS_FreeCString (ctx, name);
    } else {
	int32_t index = -1;
	JS_ToInt32 (ctx, &index, argv [0]);
	if (index >= 0 && static_cast<size_t> (index) < effects->size ()) {
	    effect = (*effects) [index].get ();
	}
    }
    if (effect == nullptr) {
	return JS_NULL;
    }

    JSValue result = JS_NewObject (ctx);
    JSValue accessor[] = {
	JS_NewInt64 (ctx, reinterpret_cast<int64_t> (&*effect->visible->value)),
	JS_DupValue (ctx, data [1]),
    };
    JSAtom atom = JS_NewAtom (ctx, "visible");
    JS_DefinePropertyGetSet (
	ctx, result, atom, JS_NewCFunctionData (ctx, layerproperty_get, 0, 0, 2, accessor),
	JS_NewCFunctionData (ctx, layerproperty_set, 1, 0, 2, accessor), JS_PROP_ENUMERABLE | JS_PROP_CONFIGURABLE
    );
    JS_FreeAtom (ctx, atom);
    JS_FreeValue (ctx, accessor [1]);
    JS_SetPropertyStr (ctx, result, "name", JS_NewString (ctx, effect->name.c_str ()));
    JSValue bound[] = { JS_NewInt64 (ctx, reinterpret_cast<int64_t> (effect)), data [1] };
    JS_SetPropertyStr (ctx, result, "getMaterial", JS_NewCFunctionData (ctx, material_get, 1, 0, 2, bound));
    JS_SetPropertyStr (ctx, result, "getMaterialCount", JS_NewCFunctionData (ctx, materialcount_get, 0, 0, 2, bound));
    JS_SetPropertyStr (ctx, result, "setMaterialProperty", JS_NewCFunctionData (ctx, materialproperty_set, 2, 0, 2, bound));
    return result;
}

ScriptableObjectAdapter::~ScriptableObjectAdapter () {
    for (auto& [object, value] : this->m_instances) {
	JS_FreeValue (this->getEngine ().getContext (), value);
    }
}

WallpaperEngine::Scripting::ScriptableObject* ScriptableObjectAdapter::unwrap (JSValueConst value) {
    JSClassID classId = 0;
    auto* container = JS_IsObject (value) ? static_cast<OpaqueScriptableObjectAdapter*> (ObjectAdapter::opaqueOf (value, &classId))
					    : nullptr;
    return container && container->magic == SCRIPTABLE_OPAQUE_MAGIC ? &container->object : nullptr;
}

// thisLayer.getParent () / getChildren (): data[0] = the layer, data[1] = the adapter
static JSValue layer_graph (JSContext* ctx, JSValueConst, int, JSValueConst*, int magic, JSValueConst* data) {
    int64_t address = 0, adapterAddress = 0;
    JS_ToInt64 (ctx, &address, data [0]);
    JS_ToInt64 (ctx, &adapterAddress, data [1]);
    auto& object = *reinterpret_cast<WallpaperEngine::Scripting::ScriptableObject*> (address);
    auto& adapter = *reinterpret_cast<ScriptableObjectAdapter*> (adapterAddress);
    auto& scene = object.getScene ();

    if (magic == 0) {
	const auto& parent = object.getObject ().parent;
	const auto* found = parent.has_value () ? scene.getObject (*parent) : nullptr;
	if (found == nullptr || !found->is<WallpaperEngine::Scripting::ScriptableObject> ()) {
	    return JS_NULL;
	}
	return adapter.instantiate (const_cast<WallpaperEngine::Scripting::ScriptableObject&> (
	    *found->as<WallpaperEngine::Scripting::ScriptableObject> ()
	));
    }

    JSValue result = JS_NewArray (ctx);
    uint32_t index = 0;
    for (const auto& [id, child] : scene.getObjects ()) {
	const auto& parent = child->getObject ().parent;
	if (parent.has_value () && *parent == object.getId () && child->is<WallpaperEngine::Scripting::ScriptableObject> ()) {
	    JS_SetPropertyUint32 (
		ctx, result, index++,
		adapter.instantiate (const_cast<WallpaperEngine::Scripting::ScriptableObject&> (
		    *child->as<WallpaperEngine::Scripting::ScriptableObject> ()
		))
	    );
	}
    }
    return result;
}

// thisLayer.getVideoTexture (): a STUB. play/pause/stop/setCurrentTime/rate are accepted and ignored; the video keeps
// playing as the fork already plays it. Only 3448877775 (rate slider at 1) and 3494800319 (an intro that fades
// itself out by alpha) call it, so real control (mpv seek under the recorder's frame lock) waited
static JSValue videotexture_get (JSContext* ctx, JSValueConst, int, JSValueConst*) {
    static const char source[] =
	"({ play () {}, pause () {}, stop () {}, setCurrentTime (t) {}, getCurrentTime () { return 0; },"
	"   isPlaying () { return true; }, rate: 1, duration: 0 })";
    return JS_Eval (ctx, source, sizeof (source) - 1, "<video-texture>", JS_EVAL_TYPE_GLOBAL);
}

// thisLayer.getTransformMatrix (): the layer's world transform through its parents, as WE's column-major
// Mat4 ({ m: [16] }, translation in m[12..14]). Built from resolveTransform, the walk the renderer itself uses,
// so it lands where the layer draws. 6 scenes' clock widgets (3326873240's family) read m[12]/m[13] in init ()
// to pick a side; without it init threw before getParent () and the rest of the widget never set up
static JSValue transformmatrix_get (JSContext* ctx, JSValueConst, int, JSValueConst*, int, JSValueConst* data) {
    int64_t address = 0;
    JS_ToInt64 (ctx, &address, data [0]);
    auto& object = *reinterpret_cast<WallpaperEngine::Scripting::ScriptableObject*> (address);
    const auto t = object.resolveTransform (object.getObject ());
    const float c = std::cos (t.angle), s = std::sin (t.angle);
    const double m[16] = { c * t.scale.x, s * t.scale.x, 0, 0, -s * t.scale.y, c * t.scale.y, 0, 0,
			   0, 0, t.scale.z, 0, t.origin.x, t.origin.y, t.origin.z, 1 };
    JSValue array = JS_NewArray (ctx);
    for (uint32_t i = 0; i < 16; i++) {
	JS_SetPropertyUint32 (ctx, array, i, JS_NewFloat64 (ctx, m [i]));
    }
    JSValue result = JS_NewObject (ctx);
    JS_SetPropertyStr (ctx, result, "m", array);
    return result;
}

static JSValue animation_get (JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic, JSValueConst* data);

// thisLayer.getAnimationLayer (index or name): WE's IAnimationLayer for an animation layer of a puppet or a 3D model,
// and the `thisObject` of a script on that layer's `visible` (ScriptEngine::queueScript). Data: [layer, index]
enum AnimationLayerMethod { AL_Play, AL_Stop, AL_Pause, AL_IsPlaying, AL_GetFrame, AL_SetFrame, AL_EndedCallback };

/** calls `use` with the CImage or CModel behind data[0]; false when the layer is neither */
template <typename Use> static bool withAnimationLayers (JSContext* ctx, JSValueConst* data, const Use& use) {
    int64_t address = 0;
    JS_ToInt64 (ctx, &address, data[0]);
    auto* object = reinterpret_cast<WallpaperEngine::Scripting::ScriptableObject*> (address);
    if (auto* image = dynamic_cast<WallpaperEngine::Render::Objects::CImage*> (object); image != nullptr) {
	use (*image, image->getImage ().animationLayers);
	return true;
    }
    if (auto* model = dynamic_cast<WallpaperEngine::Render::Objects::CModel*> (object); model != nullptr) {
	use (*model, model->getMesh ().animationLayers);
	return true;
    }
    return false;
}

static JSValue
animationlayer_call (JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic, JSValueConst* data) {
    int32_t index = 0;
    JS_ToInt32 (ctx, &index, data[1]);
    JSValue result = magic == AL_IsPlaying ? JS_FALSE : magic == AL_GetFrame ? JS_NewFloat64 (ctx, 0.0) : JS_UNDEFINED;
    if (index < 0) {
	return result;
    }

    const auto at = static_cast<size_t> (index);
    withAnimationLayers (ctx, data, [&] (auto& object, const auto&) {
	switch (magic) {
	    case AL_Play: object.playPuppetLayer (at); break;
	    case AL_Stop: object.stopPuppetLayer (at); break;
	    case AL_Pause: object.pausePuppetLayer (at); break;
	    case AL_IsPlaying: result = JS_NewBool (ctx, object.isPuppetLayerPlaying (at)); break;
	    case AL_GetFrame: result = JS_NewFloat64 (ctx, object.getPuppetLayerFrame (at)); break;
	    case AL_SetFrame: {
		double frame = 0.0;
		if (argc > 0) {
		    JS_ToFloat64 (ctx, &frame, argv[0]);
		}
		object.setPuppetLayerFrame (at, static_cast<float> (frame));
		break;
	    }
	    // no "single" layer has been seen with a callback, so nothing is called back
	    default: break;
	}
    });

    return result;
}

static JSValue
animationlayer_get (JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int, JSValueConst* data) {
    const std::vector<ImageAnimationLayerUniquePtr>* found = nullptr;
    bool model = false;
    withAnimationLayers (ctx, data, [&] (auto& object, const auto& list) {
	found = &list;
	model = std::is_same_v<std::decay_t<decltype (object)>, WallpaperEngine::Render::Objects::CModel>;
    });
    if (found == nullptr || argc < 1) {
	return JS_NULL;
    }

    int32_t index = -1;
    const auto& layers = *found;
    if (JS_IsString (argv[0])) {
	const char* name = JS_ToCString (ctx, argv[0]);
	for (size_t i = 0; name != nullptr && i < layers.size (); i++) {
	    if (layers[i]->name == name) {
		index = static_cast<int32_t> (i);
		break;
	    }
	}
	JS_FreeCString (ctx, name);
    } else {
	JS_ToInt32 (ctx, &index, argv[0]);
    }

    if (index < 0 || static_cast<size_t> (index) >= layers.size ()) {
	return JS_NULL;
    }

    JSValue result = JS_NewObject (ctx);
    JSValue bound[] = { JS_DupValue (ctx, data[0]), JS_NewInt32 (ctx, index) };
    static const std::pair<const char*, int> methods[] = {
	{ "play", AL_Play },         { "stop", AL_Stop },         { "pause", AL_Pause },
	{ "isPlaying", AL_IsPlaying }, { "getFrame", AL_GetFrame }, { "setFrame", AL_SetFrame },
	{ "addEndedCallback", AL_EndedCallback },
    };
    for (const auto& [name, method] : methods) {
	JS_SetPropertyStr (ctx, result, name, JS_NewCFunctionData (ctx, animationlayer_call, 1, method, 2, bound));
    }
    JS_FreeValue (ctx, bound[0]);

    const auto at = static_cast<size_t> (index);
    withAnimationLayers (ctx, data, [&] (auto& object, const auto&) {
	JS_SetPropertyStr (
	    ctx, result, "frameCount", JS_NewInt32 (ctx, static_cast<int32_t> (object.getPuppetLayerFrameCount (at)))
	);
    });
    if (model) {
	const std::pair<const char*, DynamicValue*> settings[] = {
	    { "rate", &*layers[at]->rate->value },
	    { "blend", &*layers[at]->blend->value },
	    { "visible", &*layers[at]->visible->value },
	};
	for (const auto& [name, value] : settings) {
	    JSValue accessor[] = { JS_NewInt64 (ctx, reinterpret_cast<int64_t> (value)), data[1] };
	    const JSAtom atom = JS_NewAtom (ctx, name);
	    JS_DefinePropertyGetSet (
		ctx, result, atom, JS_NewCFunctionData (ctx, layerproperty_get, 0, 0, 2, accessor),
		JS_NewCFunctionData (ctx, layerproperty_set, 1, 0, 2, accessor), JS_PROP_ENUMERABLE | JS_PROP_CONFIGURABLE
	    );
	    JS_FreeAtom (ctx, atom);
	}
    } else {
	// a puppet's frame is time * rate: a new rate would make it jump, so its scripts only read these
	JS_SetPropertyStr (ctx, result, "rate", JS_NewFloat64 (ctx, layers[at]->rate->value->getFloat ()));
	JS_SetPropertyStr (ctx, result, "blend", JS_NewFloat64 (ctx, layers[at]->blend->value->getFloat ()));
    }
    // the timelines on this animation layer's own settings: magic is its index + 1
    JS_SetPropertyStr (ctx, result, "getAnimation", JS_NewCFunctionData (ctx, animation_get, 0, index + 1, 2, data));
    JS_SetPropertyStr (ctx, result, "name", JS_NewString (ctx, layers[at]->name.c_str ()));

    return result;
}

static JSValue animationlayercount_get (JSContext* ctx, JSValueConst, int, JSValueConst*, int, JSValueConst* data) {
    size_t count = 0;
    withAnimationLayers (ctx, data, [&count] (auto&, const auto& layers) { count = layers.size (); });
    return JS_NewInt32 (ctx, static_cast<int32_t> (count));
}

// getAnimation (): WE's IAnimation, a property's keyframe timeline. Data: [how many, value addresses...], the
// timeline itself first, then the ones linked to it
enum AnimationMethod { AM_Play, AM_Stop, AM_Pause, AM_IsPlaying, AM_GetFrame, AM_SetFrame, AM_GetRate, AM_SetRate };

static JSValue animation_call (JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic, JSValueConst* data) {
    int32_t count = 0;
    JS_ToInt32 (ctx, &count, data[0]);
    double number = 0.0;
    if (argc > 0) {
	JS_ToFloat64 (ctx, &number, argv[0]);
    }
    if (!std::isfinite (number)) {
	return JS_UNDEFINED;
    }

    for (int32_t i = 1; i <= count; i++) {
	int64_t address = 0;
	JS_ToInt64 (ctx, &address, data[i]);
	auto* animation = DynamicValue::findAnimation (reinterpret_cast<const DynamicValue*> (address));
	if (animation == nullptr) {
	    continue;
	}
	switch (magic) {
	    case AM_Play: animation->play (); break;
	    case AM_Stop: animation->stop (); break;
	    case AM_Pause: animation->pause (); break;
	    case AM_SetFrame: animation->setFrame (static_cast<float> (number)); break;
	    case AM_SetRate: animation->setRate (number); break;
	    case AM_IsPlaying: return JS_NewBool (ctx, animation->isPlaying ());
	    case AM_GetFrame: return JS_NewFloat64 (ctx, animation->getFrame ());
	    case AM_GetRate: return JS_NewFloat64 (ctx, animation->rate);
	    default: break;
	}
    }

    return JS_UNDEFINED;
}

static JSValue animationToJs (JSContext* ctx, const std::vector<const DynamicValue*>& values) {
    std::vector<JSValue> data = { JS_NewInt32 (ctx, static_cast<int32_t> (values.size ())) };
    for (const auto* value : values) {
	data.push_back (JS_NewInt64 (ctx, reinterpret_cast<int64_t> (value)));
    }
    const auto method = [&] (int length, int magic) {
	return JS_NewCFunctionData (ctx, animation_call, length, magic, static_cast<int> (data.size ()), data.data ());
    };

    JSValue result = JS_NewObject (ctx);
    JS_SetPropertyStr (ctx, result, "play", method (0, AM_Play));
    JS_SetPropertyStr (ctx, result, "stop", method (0, AM_Stop));
    JS_SetPropertyStr (ctx, result, "pause", method (0, AM_Pause));
    JS_SetPropertyStr (ctx, result, "isPlaying", method (0, AM_IsPlaying));
    JS_SetPropertyStr (ctx, result, "getFrame", method (0, AM_GetFrame));
    JS_SetPropertyStr (ctx, result, "setFrame", method (1, AM_SetFrame));
    const JSAtom rate = JS_NewAtom (ctx, "rate");
    JS_DefinePropertyGetSet (ctx, result, rate, method (0, AM_GetRate), method (1, AM_SetRate), JS_PROP_ENUMERABLE);
    JS_FreeAtom (ctx, rate);

    const auto& animation = *values.front ()->getAnimation ();
    JS_SetPropertyStr (ctx, result, "name", JS_NewString (ctx, animation.name.c_str ()));
    JS_SetPropertyStr (ctx, result, "fps", JS_NewFloat64 (ctx, animation.fps));
    JS_SetPropertyStr (ctx, result, "frameCount", JS_NewFloat64 (ctx, animation.length));
    JS_SetPropertyStr (
	ctx, result, "duration", JS_NewFloat64 (ctx, animation.fps > 0.0f ? animation.length / animation.fps : 0.0)
    );
    return result;
}

JSValue ScriptableObjectAdapter::animation (
    const ScriptableObject& object, const DynamicValue* bound, const char* name, const std::string& prefix
) {
    const auto& properties = object.getProperties ();
    auto found = properties.end ();
    for (auto it = properties.begin (); it != properties.end (); ++it) {
	const auto& animation = it->second.value.getAnimation ();
	if (!animation.has_value () || !it->first.starts_with (prefix)) {
	    continue;
	}
	if (name == nullptr ? &it->second.value == bound : animation->name == name) {
	    found = it;
	    break;
	}
	// a property's name counts too, an animation's own name first
	if (name != nullptr && it->first == prefix + name) {
	    found = it;
	}
    }
    if (found == properties.end ()) {
	return JS_NULL;
    }

    const auto* owner = &*found;
    if (const auto& parent = owner->second.value.getAnimation ()->parent; !parent.empty ()) {
	if (const auto* linked = object.getPropertyBeside (owner->first, parent);
	    linked != nullptr && linked->second.value.getAnimation ().has_value ()) {
	    owner = linked;
	}
    }
    std::vector<const DynamicValue*> values = { &owner->second.value };
    for (const auto& child : owner->second.value.getAnimation ()->children) {
	if (const auto* linked = object.getPropertyBeside (owner->first, child); linked != nullptr && linked != owner) {
	    values.push_back (&linked->second.value);
	}
    }
    return animationToJs (this->getEngine ().getContext (), values);
}

// thisLayer.getAnimation (name), data: [layer, adapter]. Without a name it is the running script's own property.
// magic: 0, or an animation layer's index + 1 to look only at its settings
static JSValue animation_get (JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic, JSValueConst* data) {
    int64_t address = 0, adapterAddress = 0;
    JS_ToInt64 (ctx, &address, data[0]);
    JS_ToInt64 (ctx, &adapterAddress, data[1]);
    const auto& object = *reinterpret_cast<WallpaperEngine::Scripting::ScriptableObject*> (address);
    auto& adapter = *reinterpret_cast<ScriptableObjectAdapter*> (adapterAddress);

    if (argc < 1 || JS_IsUndefined (argv[0])) {
	const auto* running = adapter.getEngine ().getRunningModule ();
	return running == nullptr ? JS_NULL : adapter.animation (object, &running->value, nullptr);
    }
    const char* name = JS_ToCString (ctx, argv[0]);
    if (name == nullptr) {
	return JS_EXCEPTION;
    }
    JSValue result = adapter.animation (
	object, nullptr, name, magic == 0 ? "" : "animationlayers[" + std::to_string (magic - 1) + "]."
    );
    JS_FreeCString (ctx, name);
    return result;
}

void ScriptableObjectAdapter::forget (ScriptableObject& object) {
    if (const auto it = this->m_instances.find (&object); it != this->m_instances.end ()) {
	JS_FreeValue (this->getEngine ().getContext (), it->second);
	this->m_instances.erase (it);
    }
}

JSValue ScriptableObjectAdapter::instantiate (ScriptableObject& object) {
    if (auto cached = this->m_instances.find (&object); cached != this->m_instances.end ()) {
	return JS_DupValue (this->getEngine ().getContext (), cached->second);
    }

    JSValue result = this->ObjectAdapter::instantiate (object);
    JS_SetOpaque (
	result,
	new OpaqueScriptableObjectAdapter { .magic = SCRIPTABLE_OPAQUE_MAGIC, .adapter = *this, .object = object }
    );

    // m_exoticMethods has no hooks set, so the property getter above never runs and thisLayer only has
    // what is defined on it here. Hooking it would change every script's reads, so only add what's needed
    {
	JSContext* ctx = this->getEngine ().getContext ();
	JSValue data[] = { JS_NewInt64 (ctx, reinterpret_cast<int64_t> (&object)) };
	JS_SetPropertyStr (ctx, result, "getTextureAnimation", JS_NewCFunctionData (ctx, textureanimation_get, 0, 0, 1, data));
	JSValue graph[] = { data [0], JS_NewInt64 (ctx, reinterpret_cast<int64_t> (this)) };
	JS_SetPropertyStr (ctx, result, "getParent", JS_NewCFunctionData (ctx, layer_graph, 0, 0, 2, graph));
	JS_SetPropertyStr (ctx, result, "getChildren", JS_NewCFunctionData (ctx, layer_graph, 0, 1, 2, graph));
	JS_SetPropertyStr (ctx, result, "getVideoTexture", JS_NewCFunction (ctx, videotexture_get, "getVideoTexture", 0));
	JS_SetPropertyStr (ctx, result, "getEffect", JS_NewCFunctionData (ctx, effect_get, 1, 0, 2, graph));
	JS_SetPropertyStr (ctx, result, "getAnimation", JS_NewCFunctionData (ctx, animation_get, 0, 0, 2, graph));
	JS_SetPropertyStr (ctx, result, "getAnimationLayer", JS_NewCFunctionData (ctx, animationlayer_get, 1, 0, 2, graph));
	JS_SetPropertyStr (
	    ctx, result, "getAnimationLayerCount", JS_NewCFunctionData (ctx, animationlayercount_get, 0, 0, 1, data)
	);
	JS_SetPropertyStr (ctx, result, "getTransformMatrix", JS_NewCFunctionData (ctx, transformmatrix_get, 0, 0, 1, data));
	if (dynamic_cast<WallpaperEngine::Render::Objects::CSound*> (&object) != nullptr) {
	    static const std::pair<const char*, int> methods[] = {
		{ "play", SM_Play }, { "stop", SM_Stop }, { "pause", SM_Pause }, { "isPlaying", SM_IsPlaying },
	    };
	    for (const auto& [name, method] : methods) {
		JS_SetPropertyStr (ctx, result, name, JS_NewCFunctionData (ctx, sound_call, 0, method, 1, data));
	    }
	}
	if (dynamic_cast<WallpaperEngine::Render::Objects::CParticle*> (&object) != nullptr) {
	    static const std::pair<const char*, int> methods[] = {
		{ "play", PM_Play },           { "pause", PM_Pause }, { "stop", PM_Stop },
		{ "isPlaying", PM_IsPlaying }, { "emitParticles", PM_EmitParticles },
	    };
	    for (const auto& [name, method] : methods) {
		JS_SetPropertyStr (
		    ctx, result, name, JS_NewCFunctionData (ctx, particle_call, method == PM_EmitParticles, method, 1, data)
		);
	    }
	}
    }

    // the layer's own properties (origin, scale, angles, visible, alpha, color...) as accessors: without them
    // every `thisLayer.origin` / `thisScene.getLayer (n).scale` read undefined (sweep 2026-11-10: dozens of
    // scripts). name and id are plain values
    {
	JSContext* ctx = this->getEngine ().getContext ();
	for (const auto& [name, entry] : object.getProperties ()) {
	    JSValue data[] = {
		JS_NewInt64 (ctx, reinterpret_cast<int64_t> (&entry.value)),
		JS_NewInt64 (ctx, reinterpret_cast<int64_t> (this)),
	    };
	    JSAtom atom = JS_NewAtom (ctx, name.c_str ());
	    const int degrees = name == "angles" ? 1 : 0;
	    JS_DefinePropertyGetSet (
		ctx, result, atom, JS_NewCFunctionData (ctx, layerproperty_get, 0, degrees, 2, data),
		JS_NewCFunctionData (ctx, layerproperty_set, 1, degrees, 2, data), JS_PROP_ENUMERABLE | JS_PROP_CONFIGURABLE
	    );
	    JS_FreeAtom (ctx, atom);
	}
	if (object.getObject ().is<WallpaperEngine::Data::Model::Text> ()) {
	    // a text's own font: 2983846453's clock hands it to the shadow it creates
	    const auto& text = *object.getObject ().as<WallpaperEngine::Data::Model::Text> ();
	    if (!text.font.empty ()) {
		JS_SetPropertyStr (ctx, result, "font", JS_NewString (ctx, text.font.c_str ()));
	    }
	}
	JS_SetPropertyStr (ctx, result, "name", JS_NewString (ctx, object.getObject ().name.c_str ()));
	JS_SetPropertyStr (ctx, result, "id", JS_NewInt32 (ctx, object.getObject ().id));
    }

    this->m_instances.emplace (&object, JS_DupValue (this->getEngine ().getContext (), result));
    return result;
}

JSValue ScriptableObjectAdapter::instantiate (DynamicValue& value) {
    throw std::runtime_error ("Cannot create a ScriptableObject instance from a DynamicValue");
}