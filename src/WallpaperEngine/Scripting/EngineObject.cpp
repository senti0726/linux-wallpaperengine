#include "EngineObject.h"

#include <algorithm>
#include "ScriptEngine.h"
#include "WallpaperEngine/Data/Model/Property.h"
#include "WallpaperEngine/Logging/Log.h"
#include "WallpaperEngine/Render/Wallpapers/CScene.h"

#include <ranges>

using namespace WallpaperEngine::Scripting;

extern float g_Time;
extern float g_TimeLast;
extern float g_Daytime;

static uint32_t EngineInstanceId = 0;
std::map<uint32_t, EngineObject&> engineInstances;

JSValue engine_set_value (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return JS_ThrowTypeError (ctx, "%s: bad call #1 (fork)", __func__); }

JSValue engine_open_user_shortcut (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    return JS_UNDEFINED;
}

JSValue engine_get_frametime (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    // never exactly 0: the fork runs the first update () while loading, before any time has passed, and the "3D Camera"
    // script (3047596375) multiplies by frametime * (1 / frametime), NaN for good from then on
    return JS_NewFloat64 (ctx, std::max (g_Time - g_TimeLast, 1e-6f));
}

JSValue engine_get_runtime (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    return JS_NewFloat64 (ctx, g_Time);
}

JSValue engine_get_daytime (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    return JS_NewFloat64 (ctx, g_Daytime);
}

/**
 * engine.canvasSize: the scene's size in scene units (its orthogonal projection), what WE's layout scripts
 * multiply their 0-1 sliders by (3326873240's clock widget: x * engine.canvasSize.x). Missing, every such
 * script threw on its first line and its object stayed at the editor's position
 */
JSValue engine_get_canvas_size (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic) {
    const auto it = engineInstances.find (magic);

    if (it == engineInstances.end ()) {
	return JS_UNDEFINED;
    }

    // WE's lib.sceneScript.d.ts: "Returns (0, 0) in 3D scenes"
    auto& scene = it->second.getScene ();
    const bool is3D = scene.getScene ().camera.projection.isPerspective;

    JSValue result = JS_NewObject (ctx);
    JS_SetPropertyStr (ctx, result, "x", JS_NewFloat64 (ctx, is3D ? 0 : scene.getWidth ()));
    JS_SetPropertyStr (ctx, result, "y", JS_NewFloat64 (ctx, is3D ? 0 : scene.getHeight ()));
    return result;
}

/**
 * engine.screenResolution: the output's size in pixels, the range of input.cursorScreenPosition. Missing,
 * 3509243656's main script threw in every update and its suns never moved
 */
JSValue engine_get_screen_resolution (
    JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic
) {
    const auto it = engineInstances.find (magic);

    if (it == engineInstances.end ()) {
	return JS_UNDEFINED;
    }

    const auto& output = it->second.getScene ().getContext ().getOutput ();
    JSValue result = it->second.getScene ().getScriptEngine ().getAdapters ().vec2->instantiate ();
    JS_SetPropertyStr (ctx, result, "x", JS_NewFloat64 (ctx, output.getFullWidth ()));
    JS_SetPropertyStr (ctx, result, "y", JS_NewFloat64 (ctx, output.getFullHeight ()));
    return result;
}

/**
 * engine.userProperties exposes the wallpaper's user-configurable properties to scene scripts,
 * keyed by property name. Wallpaper Engine's own clock/date layer scripts read from it, and
 * reading a member off an undefined object throws, which kills the script before it can assign
 * its text - so the whole layer silently renders nothing.
 *
 * Rebuilt per access so scripts observe property changes instead of a snapshot taken at startup.
 */
JSValue engine_get_user_properties (
    JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic
) {
    const auto it = engineInstances.find (magic);

    if (it == engineInstances.end ()) {
	return JS_UNDEFINED;
    }

    JSValue result = JS_NewObject (ctx);

    for (const auto& [name, property] : it->second.getScene ().getProperties ()) {
	if (property == nullptr) {
	    continue;
	}

	JSValue value;

	switch (property->getType ()) {
	    case WallpaperEngine::Data::Model::DynamicValue::Boolean: value = JS_NewBool (ctx, property->getBool ()); break;
	    case WallpaperEngine::Data::Model::DynamicValue::Int: value = JS_NewInt32 (ctx, property->getInt ()); break;
	    case WallpaperEngine::Data::Model::DynamicValue::Float: value = JS_NewFloat64 (ctx, property->getFloat ()); break;
	    case WallpaperEngine::Data::Model::DynamicValue::String:
		value = JS_NewString (ctx, property->getString ().c_str ());
		break;
	    // vectors and colors come through as their "x y z" textual form, which is what the
	    // scripts that consume them expect to be able to split
	    default: value = JS_NewString (ctx, property->toString ().c_str ()); break;
	}

	JS_SetPropertyStr (ctx, result, name.c_str (), value);
    }

    return result;
}

JSValue engine_stop_interval (
    JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValueConst* func_data
) {
    if (argc != 1) {
	return JS_ThrowTypeError (ctx, "%s: bad call #2 (fork)", __func__);
    }

    const auto it = engineInstances.find (magic);

    if (it == engineInstances.end ()) {
	return JS_ThrowTypeError (ctx, "%s: bad call #3 (fork)", __func__);
    }

    int id = 0;

    JS_ToInt32 (ctx, &id, argv[0]);

    it->second.clearInterval (id);

    return JS_UNDEFINED;
}

JSValue engine_stop_timeout (
    JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValueConst* func_data
) {
    if (argc != 1) {
	return JS_ThrowTypeError (ctx, "%s: bad call #4 (fork)", __func__);
    }

    const auto it = engineInstances.find (magic);

    if (it == engineInstances.end ()) {
	return JS_ThrowTypeError (ctx, "%s: bad call #5 (fork)", __func__);
    }

    int id = 0;

    JS_ToInt32 (ctx, &id, argv[0]);

    it->second.clearTimeout (id);

    return JS_UNDEFINED;
}

// WE's device/context queries. The fork is always a desktop wallpaper outside the editor
// (3363252053's animation library calls engine.isRunningInEditor () at load and stopped there)
static const std::pair<const char*, bool> ENGINE_FLAGS[] = {
    { "isRunningInEditor", false }, { "isWallpaper", true },	   { "isScreensaver", false },
    { "isDesktopDevice", true },    { "isMobileDevice", false }, { "isTabletDevice", false },
};

static JSValue engine_flag (JSContext* ctx, JSValueConst, int, JSValueConst*, int magic) {
    return JS_NewBool (ctx, ENGINE_FLAGS [magic].second);
}

JSValue engine_set_interval (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic) {
    if (argc < 1) {
	return JS_ThrowTypeError (ctx, "%s: bad call #6 (fork)", __func__);
    }

    int delay = 0;

    if (argc > 1) {
	JS_ToInt32 (ctx, &delay, argv[1]);
    }

    JSValue function = argv[0];

    if (!JS_IsFunction (ctx, function)) {
	return JS_ThrowTypeError (ctx, "%s: bad call #7 (fork)", __func__);
    }

    const auto it = engineInstances.find (magic);

    if (it == engineInstances.end ()) {
	return JS_ThrowTypeError (ctx, "%s: bad call #8 (fork)", __func__);
    }

    int id = it->second.reserveNextIntervalId (function, delay);

    JSValue args[] = { JS_NewInt32 (ctx, id) };

    return JS_NewCFunctionData (ctx, engine_stop_interval, 2, magic, 1, args);
}

JSValue engine_set_timeout (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic) {
    if (argc < 1) {
	return JS_ThrowTypeError (ctx, "%s: bad call #9 (fork)", __func__);
    }

    int delay = 0;

    if (argc > 1) {
	JS_ToInt32 (ctx, &delay, argv[1]);
    }

    JSValue function = argv[0];

    if (!JS_IsFunction (ctx, function)) {
	return JS_ThrowTypeError (ctx, "%s: bad call #10 (fork)", __func__);
    }

    const auto it = engineInstances.find (magic);

    if (it == engineInstances.end ()) {
	return JS_ThrowTypeError (ctx, "%s: bad call #11 (fork)", __func__);
    }

    int id = it->second.reserveNextTimeoutId (function, delay);

    JSValue args[] = { JS_NewInt32 (ctx, id) };

    return JS_NewCFunctionData (ctx, engine_stop_timeout, 2, magic, 1, args);
}

EngineObject::EngineObject (ScriptEngine& engine, Render::Wallpapers::CScene& scene) :
    m_scene (scene), m_engine (engine), m_instanceId (++EngineInstanceId), m_classId (0) {
    this->m_definition = { .class_name = "IEngine" };
    JS_NewClassID (this->m_engine.getRuntime (), &this->m_classId);
    JS_NewClass (this->m_engine.getRuntime (), this->m_classId, &this->m_definition);
    this->m_instance = JS_NewObjectClass (this->m_engine.getContext (), this->m_classId);

    JS_DupValue (this->m_engine.getContext (), this->m_instance);

    // Every magic-dispatched callback below resolves itself through this map, and the destructor
    // erases from it, but nothing ever inserted - leaving setInterval/setTimeout unable to find
    // their own instance and failing with an exception.
    engineInstances.emplace (this->m_instanceId, *this);

    // set properties
    JS_SetOpaque (this->m_instance, this);
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "frametime"),
	JS_NewCFunction (this->m_engine.getContext (), engine_get_frametime, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), engine_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "runtime"),
	JS_NewCFunction (this->m_engine.getContext (), engine_get_runtime, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), engine_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "timeOfDay"),
	JS_NewCFunction (this->m_engine.getContext (), engine_get_daytime, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), engine_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "canvasSize"),
	JS_NewCFunctionMagic (
	    this->m_engine.getContext (), engine_get_canvas_size, "get", 0, JS_CFUNC_generic_magic,
	    this->m_instanceId
	),
	JS_NewCFunction (this->m_engine.getContext (), engine_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "screenResolution"),
	JS_NewCFunctionMagic (
	    this->m_engine.getContext (), engine_get_screen_resolution, "get", 0, JS_CFUNC_generic_magic,
	    this->m_instanceId
	),
	JS_NewCFunction (this->m_engine.getContext (), engine_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "userProperties"),
	JS_NewCFunctionMagic (
	    this->m_engine.getContext (), engine_get_user_properties, "get", 0, JS_CFUNC_generic_magic,
	    this->m_instanceId
	),
	JS_NewCFunction (this->m_engine.getContext (), engine_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_instance, "AUDIO_RESOLUTION_16",
	JS_NewInt32 (this->m_engine.getContext (), 16), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_instance, "AUDIO_RESOLUTION_32",
	JS_NewInt32 (this->m_engine.getContext (), 32), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_instance, "AUDIO_RESOLUTION_64",
	JS_NewInt32 (this->m_engine.getContext (), 64), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_instance, "setInterval",
	JS_NewCFunctionMagic (
	    this->m_engine.getContext (), engine_set_interval, "setInterval", 2, JS_CFUNC_generic_magic, this->m_instanceId
	),
	JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_instance, "setTimeout",
	JS_NewCFunctionMagic (
	    this->m_engine.getContext (), engine_set_timeout, "setTimeout", 2, JS_CFUNC_generic_magic, this->m_instanceId
	),
	JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_instance, "openUserShortcut",
	JS_NewCFunction (this->m_engine.getContext (), engine_open_user_shortcut, "openUserShortcut", 0),
	JS_PROP_ENUMERABLE
    );
    for (int i = 0; i < static_cast<int> (std::size (ENGINE_FLAGS)); i++) {
	JS_DefinePropertyValueStr (
	    this->m_engine.getContext (), this->m_instance, ENGINE_FLAGS [i].first,
	    JS_NewCFunctionMagic (
		this->m_engine.getContext (), engine_flag, ENGINE_FLAGS [i].first, 0, JS_CFUNC_generic_magic, i
	    ),
	    JS_PROP_ENUMERABLE
	);
    }
    // TODO: ADD THE REST OF THE DEFINITION!
}

EngineObject::~EngineObject () {
    // clear all the timeouts and intervals
    for (const auto& [id, timeout] : this->m_timeouts) {
	JS_FreeValue (this->m_engine.getContext (), timeout.callback);
    }
    for (const auto& [id, interval] : this->m_intervals) {
	JS_FreeValue (this->m_engine.getContext (), interval.callback);
    }

    engineInstances.erase (this->m_instanceId);
    this->m_intervals.clear ();
    this->m_timeouts.clear ();

    JS_FreeValue (this->m_engine.getContext (), this->m_instance);
}

uint32_t EngineObject::reserveNextTimeoutId (JSValue function, uint64_t duration) {
    const auto id = ++this->m_nextTimeoutId;
    // the callback is borrowed from the caller's arguments: keep a reference, or a callback made inline
    // (`engine.setTimeout(() => …)`, 3363252053's fireworks) is freed before it fires. tick/clear free it
    function = JS_DupValue (this->m_engine.getContext (), function);

    this->m_timeouts[id] = Timeout { .callback = function,
				     .duration = duration / 1000.0,
				     .next = g_Time + duration / 1000.0 };

    return id;
}

uint32_t EngineObject::reserveNextIntervalId (JSValue function, uint64_t duration) {
    const auto id = ++this->m_nextIntervalId;
    function = JS_DupValue (this->m_engine.getContext (), function);

    this->m_intervals[id]
	= Timeout { .callback = function,
		    .duration = duration / 1000.0,
		    .next = g_Time + duration / 1000.0 };

    return id;
}

void EngineObject::clearInterval (uint32_t id) {
    const auto it = this->m_intervals.find (id);

    if (it == this->m_intervals.end ()) {
	return;
    }

    JS_FreeValue (this->getEngine ().getContext (), it->second.callback);

    this->m_intervals.erase (id);
}

void EngineObject::clearTimeout (uint32_t id) {
    const auto it = this->m_timeouts.find (id);

    if (it == this->m_timeouts.end ()) {
	return;
    }

    JS_FreeValue (this->getEngine ().getContext (), it->second.callback);

    this->m_timeouts.erase (id);
}

void EngineObject::tick () {
    const double now = g_Time;

    // check any interval and run them if needed
    for (auto& timeout : this->m_intervals | std::views::values) {
	if (timeout.next > now) {
	    continue;
	}

	timeout.next = now + timeout.duration;

	JS_Call (this->m_engine.getContext (), timeout.callback, JS_NULL, 0, nullptr);
    }

    std::vector<uint32_t> removeTimeouts;

    // check any timeout and run them if needed
    for (auto& [id, timeout] : this->m_timeouts) {
	if (timeout.next > now) {
	    continue;
	}

	JS_Call (this->m_engine.getContext (), timeout.callback, JS_NULL, 0, nullptr);

	JS_FreeValue (this->m_engine.getContext (), timeout.callback);

	removeTimeouts.push_back (id);
    }

    for (auto id : removeTimeouts) {
	this->m_timeouts.erase (id);
    }
}