#include "ScriptableObjectAdapter.h"

#include <algorithm>
#include <utility>

#include "WallpaperEngine/Data/Utils/ScopeGuard.h"
#include "WallpaperEngine/Scripting/ScriptEngine.h"
#include "WallpaperEngine/Scripting/ScriptableObject.h"
#include "WallpaperEngine/Render/Objects/CRenderable.h"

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

JSValue scriptableobject_property_get (JSContext* ctx, JSValueConst obj_val, JSAtom atom, JSValueConst receiver) {
    JSClassID classId = 0;

    auto* container = static_cast<OpaqueScriptableObjectAdapter*> (JS_GetAnyOpaque (obj_val, &classId));

    if (!container || container->magic != SCRIPTABLE_OPAQUE_MAGIC) {
	return JS_EXCEPTION;
    }

    const char* name = JS_AtomToCString (ctx, atom);

    if (name == nullptr) {
	return JS_EXCEPTION;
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

    auto* container = static_cast<OpaqueScriptableObjectAdapter*> (JS_GetAnyOpaque (obj_val, &classId));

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

JSValue ScriptableObjectAdapter::instantiate (ScriptableObject& object) {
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
    }

    return result;
}

JSValue ScriptableObjectAdapter::instantiate (DynamicValue& value) {
    throw std::runtime_error ("Cannot create a ScriptableObject instance from a DynamicValue");
}