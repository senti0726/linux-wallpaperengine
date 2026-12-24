#include "ScriptEngine.h"

#include "WallpaperEngine/Data/Model/Property.h"

#include "Adapters/ScriptableObjectAdapter.h"
#include "Modules/ColorModule.h"
#include "Modules/MathModule.h"
#include "Modules/ScriptModule.h"
#include "ScriptPropertiesObject.h"
#include "ScriptableObject.h"
#include "WallpaperEngine/Application/WallpaperApplication.h"
#include "WallpaperEngine/Audio/AudioContext.h"
#include "WallpaperEngine/Audio/Drivers/Recorders/PlaybackRecorder.h"
#include "WallpaperEngine/Data/Utils/ScopeGuard.h"
#include "WallpaperEngine/Logging/Log.h"
#include "WallpaperEngine/Render/CObject.h"
#include "WallpaperEngine/Render/Objects/CSound.h"
#include "WallpaperEngine/Render/Wallpapers/CScene.h"
#include "WallpaperEngine/Scripting/Builtins.generated.h"
#include "quickjs.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <future>
#include <optional>
#include <poll.h>
#include <ranges>
#include <regex>
#include <signal.h>
#include <spawn.h>
#include <sstream>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace WallpaperEngine::Render::Objects {
class CSound;
}
using namespace WallpaperEngine::Scripting;
using namespace WallpaperEngine::Data::Model;

extern char** environ;
extern float g_Time;
extern float g_TimeLast;

void scriptengine_dump (JSContext* ctx, JSValueConst obj) {
    JSPropertyEnum* props;
    uint32_t len;

    if (JS_GetOwnPropertyNames (ctx, &props, &len, obj, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK) < 0) {
	return;
    }

    for (uint32_t i = 0; i < len; ++i) {
	const char* name = JS_AtomToCString (ctx, props[i].atom);

	JSValue val = JS_GetProperty (ctx, obj, props[i].atom);

	const char* value_str = JS_ToCString (ctx, val);

	printf ("%s = %s\n", name, value_str ? value_str : "<non-string>");

	JS_FreeCString (ctx, value_str);
	JS_FreeValue (ctx, val);
	JS_FreeCString (ctx, name);
    }

    js_free (ctx, props);
}

JSModuleDef* scriptengine_module_loader (JSContext* ctx, const char* module, void* opaque) {
    const auto* scriptEngine = static_cast<ScriptEngine*> (opaque);

    const auto& modules = scriptEngine->getModules ();
    const auto it = modules.find (module);

    if (it == modules.end ()) {
	return nullptr;
    }

    return it->second->getDefinition ();
}

JSValue ScriptEngine::dynamicToJs (DynamicValue& value) const {
    switch (value.getType ()) {
	case DynamicValue::Null:
	    return JS_NULL;
	case DynamicValue::String:
	    return JS_NewString (this->m_context, value.getString ().c_str ());
	case DynamicValue::Float:
	    return JS_NewFloat64 (this->m_context, value.getFloat ());
	case DynamicValue::Int:
	    return JS_NewInt32 (this->m_context, value.getInt ());
	case DynamicValue::Boolean:
	    return JS_NewBool (this->m_context, value.getBool ());
	case DynamicValue::Vec2:
	    return this->m_adapters.vec2->instantiate (value);
	case DynamicValue::Vec3:
	    return this->m_adapters.vec3->instantiate (value);
	case DynamicValue::Vec4:
	    return this->m_adapters.vec4->instantiate (value);
	default:
	    return JS_UNDEFINED;
    }
}

JSValue ScriptEngine::settingToJs (DynamicValue& value) const {
    if (value.getType () != DynamicValue::Float) {
	return this->dynamicToJs (value);
    }
    char text[32];
    const auto end = std::to_chars (text, text + sizeof (text), value.getFloat ()).ptr;
    double number = value.getFloat ();
    std::from_chars (text, end, number);
    return JS_NewFloat64 (this->m_context, number);
}

JSValue ScriptEngine::userPropertiesToJs () const {
    JSValue result = JS_NewObject (this->m_context);

    for (const auto& [name, property] : this->m_scene.getProperties ()) {
	if (property == nullptr) {
	    continue;
	}

	// WE's lib.sceneScript.d.ts: "Colors are Vec3 values". A copy, so a script can't change the setting itself
	const auto type = property->getType ();
	const bool color = type == DynamicValue::Vec3 || type == DynamicValue::Vec4;

	JS_SetPropertyStr (
	    this->m_context, result, name.c_str (),
	    color ? this->m_adapters.vec3->instantiate (*property, true) : this->settingToJs (*property)
	);
    }

    return result;
}

static void jsToDynamicValue (JSContext* ctx, JSValue val, DynamicValue& source) {
    if (JS_IsException (val)) {
	return;
    }

    // scalar types returned directly
    int tag = JS_VALUE_GET_TAG (val);

    if (tag == JS_TAG_UNDEFINED || tag == JS_TAG_UNINITIALIZED || tag == JS_TAG_NULL) {
	source.update (DynamicValue::UpdateSource::Script);
	return;
    }

    // a number returned for a vector property fills every component and the property stays a vector. Stored as a
    // float, the next update (value) got a number: 3521337568's clock scale script returns `value.x + …`, which
    // read undefined on the second frame, and the NaN scale hid the clock
    if (tag == JS_TAG_INT || JS_TAG_IS_FLOAT64 (tag)) {
	const float number = tag == JS_TAG_INT ? static_cast<float> (JS_VALUE_GET_INT (val))
					       : static_cast<float> (JS_VALUE_GET_FLOAT64 (val));
	switch (source.getType ()) {
	    case DynamicValue::Vec2: source.update (glm::vec2 (number), DynamicValue::UpdateSource::Script); return;
	    case DynamicValue::Vec3: source.update (glm::vec3 (number), DynamicValue::UpdateSource::Script); return;
	    case DynamicValue::Vec4: source.update (glm::vec4 (number), DynamicValue::UpdateSource::Script); return;
	    default: break;
	}
    }

    if (tag == JS_TAG_INT) {
	source.update (JS_VALUE_GET_INT (val), DynamicValue::UpdateSource::Script);
	return;
    }

    if (tag == JS_TAG_BOOL) {
	source.update (static_cast<bool> (JS_VALUE_GET_BOOL (val)), DynamicValue::UpdateSource::Script);
    }

    if (JS_TAG_IS_FLOAT64 (tag)) {
	source.update (static_cast<float> (JS_VALUE_GET_FLOAT64 (val)), DynamicValue::UpdateSource::Script);
	return;
    }

    if (tag == JS_TAG_STRING) {
	const char* str = JS_ToCString (ctx, val);
	// a string returned for a numeric property: a number string becomes the number, anything else
	// ("[object Object]1" from 3078285611's `scriptProperties + 1` speed scripts) leaves the value as it
	// was. Stored as a string, it zeroed the float and froze the effect
	if (source.getType () != DynamicValue::String && source.getType () != DynamicValue::Null) {
	    char* end = nullptr;
	    const double number = str == nullptr ? 0.0 : strtod (str, &end);
	    if (str != nullptr && end != str && *end == '\0') {
		source.update (static_cast<float> (number), DynamicValue::UpdateSource::Script);
	    }
	    JS_FreeCString (ctx, str);
	    return;
	}
	// as a std::string: a bare const char* picks update (bool), so every string a script returned or assigned
	// (`getLayer (name).text = …`) was stored as `true`
	source.update (std::string (str == nullptr ? "" : str), DynamicValue::UpdateSource::Script);
	JS_FreeCString (ctx, str);
	return;
    }

    // look into the object and extract x/y/z/w properties
    if (tag == JS_TAG_OBJECT) {
	JSValue x = JS_GetPropertyStr (ctx, val, "x");
	JSValue y = JS_GetPropertyStr (ctx, val, "y");
	JSValue z = JS_GetPropertyStr (ctx, val, "z");
	JSValue w = JS_GetPropertyStr (ctx, val, "w");
	ScopeGuard guard ([=] {
	    JS_FreeValue (ctx, x);
	    JS_FreeValue (ctx, y);
	    JS_FreeValue (ctx, z);
	    JS_FreeValue (ctx, w);
	});

	// was `|| JS_IsNumber (y)`, which refused every good vector, and fatally: a script's bad value is the
	// script's problem, so it is logged and the value kept
	if (!JS_IsNumber (x) || !JS_IsNumber (y)) {
	    sLog.error ("Vector's x and y components must be numbers");
	    return;
	}

	double xVal = 0.0f, yVal = 0.0f, zVal = 0.0f, wVal = 0.0f;

	JS_ToFloat64 (ctx, &xVal, x);
	JS_ToFloat64 (ctx, &yVal, y);
	JS_ToFloat64 (ctx, &zVal, z);
	JS_ToFloat64 (ctx, &wVal, w);

	if (!JS_IsNumber (z)) {
	    source.update (glm::vec2 (xVal, yVal), DynamicValue::UpdateSource::Script);
	    return;
	}

	if (!JS_IsNumber (w)) {
	    source.update (glm::vec3 (xVal, yVal, zVal), DynamicValue::UpdateSource::Script);
	    return;
	}

	source.update (glm::vec4 (xVal, yVal, zVal, wVal), DynamicValue::UpdateSource::Script);
    }
}

static void logJSValue (JSContext* ctx, const char* context, JSValueConst exc);
static void logJSException (JSContext* ctx, const char* context);

ScriptEngine::ScriptEngine (Wallpapers::CScene& scene, Media::MediaSource& mediaSource) :
    m_scene (scene), m_mediaSource (mediaSource) {
    DynamicValue::addAnimationListener (*this);
    this->m_unregisterMediaUpdateCallback
	= mediaSource.addMetadataListener ([this] (const Media::MediaSource::MediaInfo& info) {
	      this->notifyMediaUpdate (info);
	  });

    this->m_unregisterAlbumArtUpdateCallback
	= mediaSource.addAlbumArtListener ([this] (const Media::MediaSource::MediaInfo& info) {
	      // TODO: SEPARATE THESE INTO THEIR OWN UPDATES SO JS ONLY RECEIVES THE MEANINGFUL UPDATES
	      this->notifyMediaUpdate (info);
	  });

    this->m_runtime = JS_NewRuntime ();

    if (!this->m_runtime) {
	sLog.exception ("ScriptEngine: Failed to create JS runtime");
    }

    // debug leaks on termination
    JS_SetDumpFlags (this->m_runtime, JS_DUMP_LEAKS);

    this->m_context = JS_NewContext (this->m_runtime);

    if (!this->m_context) {
	JS_FreeRuntime (this->m_runtime);
	sLog.exception ("ScriptEngine: Failed to create JS context");
    }

    JS_SetContextOpaque (this->m_context, this);
    // a guess at far more than a script needs, not measured. Past it a script gets an "out of memory" exception
    JS_SetMemoryLimit (this->m_runtime, 256 * 1024 * 1024);

    this->m_globalThis = JS_GetGlobalObject (this->m_context);

    this->m_adapters = {
	.vec4 = std::unique_ptr<Adapters::VectorAdapter<4>> (new Adapters::VectorAdapter<4> (*this)),
	.vec3 = std::unique_ptr<Adapters::VectorAdapter<3>> (new Adapters::VectorAdapter<3> (*this)),
	.vec2 = std::unique_ptr<Adapters::VectorAdapter<2>> (new Adapters::VectorAdapter<2> (*this)),
	.object
	= std::unique_ptr<Adapters::ScriptableObjectAdapter> (new Adapters::ScriptableObjectAdapter (*this, "ILayer")),
    };

    this->m_engineObject = std::make_unique<EngineObject> (*this, scene);
    this->m_inputObject = std::make_unique<InputObject> (*this, scene);
    this->m_sceneObject = std::make_unique<SceneObject> (*this, scene);
    this->m_consoleObject = std::make_unique<ConsoleObject> (*this, scene);
    this->m_scriptPropertiesObject = std::make_unique<ScriptPropertiesObject> (*this, scene);

    auto wemath = std::make_unique<Modules::MathModule> (*this);
    auto wecolor = std::make_unique<Modules::ColorModule> (*this);

    this->m_modules.emplace (wemath->getName (), std::move (wemath));
    this->m_modules.emplace (wecolor->getName (), std::move (wecolor));

    // WE's own assets/scripts/jsmodules/wevector.js. Without it a script that imports WEVector failed to load, with
    // no message ("[uninitialized]"): 3047596375's "3D Camera" script
    static const char wevector[] = "import * as WEMath from 'WEMath';\n"
				   "export function angleVector2 (angle) {\n"
				   "    angle = angle * WEMath.deg2rad;\n"
				   "    return new Vec2 (Math.cos (angle), Math.sin (angle));\n"
				   "}\n"
				   "export function vectorAngle2 (direction) {\n"
				   "    return Math.atan2 (direction.y, direction.x) * WEMath.rad2deg;\n"
				   "}\n";
    // compiling registers it under its name; it runs when a script first imports it
    JSValue wevectorModule = JS_Eval (
	this->m_context, wevector, strlen (wevector), "WEVector", JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY
    );
    if (JS_IsException (wevectorModule)) {
	sLog.error ("ScriptEngine: the WEVector module did not compile");
    }
    JS_FreeValue (this->m_context, wevectorModule);

    JS_SetModuleLoaderFunc (this->m_runtime, nullptr, scriptengine_module_loader, this);
    // setup scene objects and other things
    this->installBuiltins ();
    // add engine to the global
    JS_DefinePropertyValueStr (
	this->m_context, this->m_globalThis, "engine", this->m_engineObject->getInstance (), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_context, this->m_globalThis, "input", this->m_inputObject->getInstance (), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_context, this->m_globalThis, "thisScene", this->m_sceneObject->getInstance (), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_context, this->m_globalThis, "console", this->m_consoleObject->getInstance (),
	// writable + configurable as in V8: obfuscated scripts run `globalThis.console = globalThis.console || {}`
	// in strict mode, which threw "'console' is read-only" and killed the whole script at load (3078285611's
	// clock and media box never faded out)
	JS_PROP_ENUMERABLE | JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE
    );
    JS_DefinePropertyValueStr (
	this->m_context, this->m_globalThis, "shared", JS_NewObject (this->m_context),
	// writable as in WE: a script may replace the whole object (2974757317: `shared = { b: true, ... }` at load
	// threw "'shared' is read-only", so shared.b stayed undefined and the black dimming layer never faded in)
	JS_PROP_ENUMERABLE | JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE
    );

    // while recording, Date follows the scene clock: the wall clock when the engine started plus scene time.
    // A render runs slower than real time (Violet 3379048027 at 1080p: ~4x), so a script timing itself with
    // Date.now () (3379048027's clock hand steps once per Date second) ran 4x fast and at uneven video times,
    // and every recording came out different. Live, Date stays the real clock
    if (this->m_scene.getContext ().getApp ().getContext ().settings.recording.record) {
	double wallMs = static_cast<double> (std::chrono::duration_cast<std::chrono::milliseconds> (
	    std::chrono::system_clock::now ().time_since_epoch ()).count ());
	// WPE_EPOCH: see WallpaperApplication's g_Daytime
	if (const char* epoch = getenv ("WPE_EPOCH"); epoch != nullptr) {
	    wallMs = static_cast<double> (atoll (epoch)) * 1000.0;
	}
	JS_SetPropertyStr (
	    this->m_context, this->m_globalThis, "__sceneNow",
	    JS_NewCFunction (
		this->m_context,
		[] (JSContext* ctx, JSValueConst, int, JSValueConst*) -> JSValue {
		    return JS_NewFloat64 (ctx, static_cast<double> (g_Time) * 1000.0);
		},
		"__sceneNow", 0
	    )
	);
	const std::string shim = "(function(){ const R = Date; const base = " + std::to_string (wallMs)
	    + " - __sceneNow (); const now = () => Math.floor (base + __sceneNow ());\n"
	      "class SceneDate extends R { constructor (...a) { if (a.length === 0) super (now ()); else super (...a); }"
	      " static now () { return now (); } }\n"
	      "globalThis.Date = SceneDate; })();";
	JSValue r = JS_Eval (this->m_context, shim.c_str (), shim.size (), "<scene-date>", JS_EVAL_TYPE_GLOBAL);
	if (JS_IsException (r)) {
	    logJSException (this->m_context, "<scene-date>");
	}
	JS_FreeValue (this->m_context, r);
    }

    // engine.registerAudioBuffers (resolution): WE's live audio arrays (left, right, average), filled
    // in place every tick so a script can keep the object. 3326873240's clock, date and weekday scale
    // with the music through it; missing, every such scale script threw "not a function" at load
    static const char* audioApi = R"JS(
globalThis.__audioBuffers = [];
// engine.registerAsset (file): WE's IAssetHandle for a font/image in the package. Text scripts
// register fonts at load and assign one to thisLayer.font from a user property; missing, the whole
// layer script threw "not a function" (3351179520's five text layers)
engine.registerAsset = function (file) { return { file: String(file) }; };
globalThis.IScene = { BEFORE: 'before', AFTER: 'after' };
engine.registerAudioBuffers = function (resolution) {
    var n = resolution === 32 || resolution === 64 ? resolution : 16;
    var zeros = function () { var a = new Array(n); for (var i = 0; i < n; i++) a[i] = 0; return a; };
    var buffer = { resolution: n, left: zeros(), right: zeros(), average: zeros() };
    globalThis.__audioBuffers.push(buffer);
    return buffer;
};
globalThis.__feedAudio = function (a16, a32, a64) {
    var list = globalThis.__audioBuffers;
    for (var b = 0; b < list.length; b++) {
        var buffer = list[b], src = buffer.resolution === 64 ? a64 : buffer.resolution === 32 ? a32 : a16;
        for (var i = 0; i < buffer.resolution; i++) {
            buffer.left[i] = buffer.right[i] = buffer.average[i] = src[i];
        }
    }
};
)JS";
    JSValue result = JS_Eval (this->m_context, audioApi, strlen (audioApi), "<audio-buffers>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException (result)) {
	logJSException (this->m_context, "audio-buffers");
    }
    JS_FreeValue (this->m_context, result);

    this->startClock ();
    JS_SetInterruptHandler (
	this->m_runtime, [] (JSRuntime*, void* engine) { return static_cast<ScriptEngine*> (engine)->checkClock (); },
	this
    );
}

JSClassID ScriptEngine::getSceneClassId () const { return this->m_sceneObject->getClassId (); }

JSClassID ScriptEngine::getInputClassId () const { return this->m_inputObject->getClassId (); }

JSClassID ScriptEngine::getPropertiesCreatorClassId () const {
    return this->m_scriptPropertiesObject->getCreatorClassId ();
}

/** what this thread computed so far: a stopped process, a suspended laptop or a busy machine don't count */
static double threadSeconds () {
    timespec now {};
    clock_gettime (CLOCK_THREAD_CPUTIME_ID, &now);
    return static_cast<double> (now.tv_sec) + static_cast<double> (now.tv_nsec) / 1e9;
}

void ScriptEngine::startClock () { this->m_scriptStart = threadSeconds (); }

int ScriptEngine::checkClock () {
    // a script that never returns stops the whole renderer, and only a kill would end it. Loading may build many
    // layers, each with its textures and shaders
    const double limit = this->m_starting || (this->m_runningModule != nullptr && this->m_runningModule->loading) ? 60.0 : 10.0;
    if (threadSeconds () - this->m_scriptStart < limit) {
	return 0;
    }
    const auto running = std::ranges::find_if (this->m_scriptOrder, [this] (const ScriptEntry* script) {
	return &script->second == this->m_runningModule;
    });
    sLog.error (
	"ScriptEngine [", running == this->m_scriptOrder.end () ? "?" : (*running)->first, "]: still running after ",
	limit, " s, stopped for good"
    );
    if (running != this->m_scriptOrder.end ()) {
	(*running)->second.retired = true;
    }
    this->startClock ();
    return 1;
}

JSValue ScriptEngine::invoke (JSValue function, JSValue self, int argc, JSValue* argv) {
    this->m_callDepth++;
    JSValue result = JS_Call (this->m_context, function, self, argc, argv);
    this->m_callDepth--;
    this->runJobs ();
    return result;
}

void ScriptEngine::runJobs () {
    // `await` and Promise.then continue once the script's own call is over, as in a browser, not inside a nested one
    if (this->m_callDepth > 0 || !JS_IsJobPending (this->m_runtime)) {
	return;
    }
    // the caller still has to see its own exception
    const bool threw = JS_HasException (this->m_context);
    JSValue exception = threw ? JS_GetException (this->m_context) : JS_UNDEFINED;

    this->m_callDepth++;
    // a job can queue the next one for ever: the rest waits for the next call
    for (int i = 0; i < 10000 && JS_IsJobPending (this->m_runtime); i++) {
	JSContext* ctx = nullptr;
	if (JS_ExecutePendingJob (this->m_runtime, &ctx) < 0) {
	    logJSException (this->m_context, "promise");
	}
    }
    this->m_callDepth--;

    if (threw) {
	JS_Throw (this->m_context, exception);
    }
}

void ScriptEngine::feedAudio () {
    JSValue buffers = JS_GetPropertyStr (this->m_context, this->m_globalThis, "__audioBuffers");
    JSValue length = JS_GetPropertyStr (this->m_context, buffers, "length");
    int32_t count = 0;
    JS_ToInt32 (this->m_context, &count, length);
    JS_FreeValue (this->m_context, length);
    JS_FreeValue (this->m_context, buffers);

    if (count == 0) {
	return;
    }

    // the recorder is mono: left, right and average are the same spectrum, as for the shaders (CPass)
    const auto& recorder = this->m_scene.getAudioContext ().getRecorder ();
    const auto toArray = [this] (const float* values, int n) {
	JSValue array = JS_NewArray (this->m_context);
	for (int i = 0; i < n; i++) {
	    JS_SetPropertyUint32 (this->m_context, array, i, JS_NewFloat64 (this->m_context, values[i]));
	}
	return array;
    };
    JSValue args[] = { toArray (recorder.audio16, 16), toArray (recorder.audio32, 32), toArray (recorder.audio64, 64) };
    JSValue feed = JS_GetPropertyStr (this->m_context, this->m_globalThis, "__feedAudio");
    JSValue result = JS_Call (this->m_context, feed, JS_UNDEFINED, 3, args);
    if (JS_IsException (result)) {
	logJSException (this->m_context, "audio-buffers");
    }
    JS_FreeValue (this->m_context, result);
    JS_FreeValue (this->m_context, feed);
    for (auto& arg : args) {
	JS_FreeValue (this->m_context, arg);
    }
}

ScriptEngine::~ScriptEngine () {
    DynamicValue::removeAnimationListener (*this);
    this->m_unregisterMediaUpdateCallback ();
    this->m_unregisterAlbumArtUpdateCallback ();

    for (const auto& module : this->m_scriptModules | std::views::values) {
	JS_FreeValue (this->m_context, module.module);
	JS_FreeValue (this->m_context, module.layer);
	JS_FreeValue (this->m_context, module.object);
    }

    JS_FreeValue (this->m_context, this->m_globalThis);

    this->m_adapters.vec4.reset ();
    this->m_adapters.vec3.reset ();
    this->m_adapters.vec2.reset ();
    this->m_adapters.object.reset ();

    this->m_consoleObject.reset ();
    this->m_engineObject.reset ();
    this->m_inputObject.reset ();
    this->m_sceneObject.reset ();
    this->m_scriptPropertiesObject.reset ();
    this->m_modules.clear ();
    this->m_scriptModules.clear ();

    if (this->m_context) {
	JS_FreeContext (this->m_context);
    }
    if (this->m_runtime) {
	JS_FreeRuntime (this->m_runtime);
    }
}

/// Helper to check for and log JS exceptions
static void logJSValue (JSContext* ctx, const char* context, JSValueConst exc) {
    const char* str = JS_ToCString (ctx, exc);
    if (str) {
	// the stack names the line that threw; "not a function" alone doesn't say which call is missing
	JSValue stack = JS_IsObject (exc) ? JS_GetPropertyStr (ctx, exc, "stack") : JS_UNDEFINED;
	const char* where = JS_IsString (stack) ? JS_ToCString (ctx, stack) : nullptr;
	sLog.error ("ScriptEngine [", context, "]: ", str, where ? "\n" : "", where ? where : "");
	JS_FreeCString (ctx, where);
	JS_FreeValue (ctx, stack);
	JS_FreeCString (ctx, str);
    }
}

static void logJSException (JSContext* ctx, const char* context) {
    JSValue exc = JS_GetException (ctx);
    if (!JS_IsNull (exc) && !JS_IsUndefined (exc)) {
	logJSValue (ctx, context, exc);
    }
    JS_FreeValue (ctx, exc);
}

void ScriptEngine::logException (const char* context) const { logJSException (this->m_context, context); }

void ScriptEngine::installBuiltins () {
    if (this->m_builtinsInstalled || !this->m_context) {
	return;
    }

    JSValue result = JS_Eval (
	this->m_context, SCENE_SCRIPT_BUILTINS, strlen (SCENE_SCRIPT_BUILTINS), "<scene-script-builtins>",
	JS_EVAL_TYPE_GLOBAL
    );
    if (JS_IsException (result)) {
	logJSException (this->m_context, "installBuiltins");
    }
    JS_FreeValue (this->m_context, result);
    this->m_builtinsInstalled = true;
}

// ---------------------------------------------------------------------------
// Layer-script API (Phase 2)
// ---------------------------------------------------------------------------

void ScriptEngine::ensureLayerRegistry () {
    if (this->m_layerRegistryReady || !this->m_context) {
	return;
    }
    JSContext* ctx = this->m_context;
    JSValue globalObj = JS_GetGlobalObject (ctx);
    JS_SetPropertyStr (ctx, globalObj, "__textLayers", JS_NewObject (ctx));
    JS_FreeValue (ctx, globalObj);

    // text-layer scripts run inside a function, where `import` is a syntax error (sweep 2026-11-11: every text
    // script with `import * as WEMath` failed to load). Their imports are rewritten to read this table
    static const char modules[] = "import * as WEMath from 'WEMath'; import * as WEColor from 'WEColor';\n"
				  "import * as WEVector from 'WEVector';\n"
				  "globalThis.__weModules = { WEMath, WEColor, WEVector };\n";
    JSValue compiled = JS_Eval (ctx, modules, strlen (modules), "<we-modules>", JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException (compiled)) {
	logJSException (ctx, "we-modules");
    } else {
	JSValue evaluated = JS_EvalFunction (ctx, compiled);
	if (JS_IsException (evaluated)) {
	    logJSException (ctx, "we-modules");
	}
	JS_FreeValue (ctx, evaluated);
    }

    this->m_layerRegistryReady = true;
}

ScriptLayerHandle ScriptEngine::createLayerScript (
    const std::string& scriptSource, std::map<std::string, UserSettingUniquePtr>& initialScriptProps,
    const std::string& initialText
) {
    if (!this->m_context) {
	sLog.error ("ScriptEngine: No JS context available");
	return kInvalidLayerHandle;
    }

    this->ensureLayerRegistry ();

    JSContext* ctx = this->m_context;
    JSValue globalObj = JS_GetGlobalObject (ctx);

    // Seed initial scriptProperties and text as temporary globals the IIFE reads.
    JSValue seedProps = JS_NewObject (ctx);

    for (auto& [name, dynVal] : initialScriptProps) {
	JS_SetPropertyStr (ctx, seedProps, name.c_str (), this->dynamicToJs (*dynVal->value));
    }

    JS_SetPropertyStr (ctx, globalObj, "__layerSeedProps", seedProps);
    JS_SetPropertyStr (ctx, globalObj, "__layerSeedText", JS_NewString (ctx, initialText.c_str ()));

    const ScriptLayerHandle id = this->m_nextLayerId++;

    // Same stripping logic as evaluate(): WE scripts come as ES6 modules but
    // QuickJS is easier to drive as plain script evaluation.
    std::string body = scriptSource;
    size_t pos;
    while ((pos = body.find ("'use strict';")) != std::string::npos) {
	body.erase (pos, 13);
    }
    while ((pos = body.find ("\"use strict\";")) != std::string::npos) {
	body.erase (pos, 13);
    }
    while ((pos = body.find ("export ")) != std::string::npos) {
	body.erase (pos, 7);
    }
    // `import * as M from 'X'` -> `var M = __weModules['X']`, `import { a, b as c } from 'X'` -> destructuring.
    // One line in, one line out, so error line numbers still match the source
    {
	static const std::regex star (R"(import\s*\*\s*as\s+(\w+)\s+from\s*['"]([^'"]+)['"])");
	static const std::regex named (R"(import\s*\{([^}]*)\}\s*from\s*['"]([^'"]+)['"])");
	static const std::regex alias (R"((\w+)\s+as\s+(\w+))");
	body = std::regex_replace (body, star, "var $1 = (globalThis.__weModules || {})['$2']");
	std::string out;
	auto it = std::sregex_iterator (body.begin (), body.end (), named);
	size_t last = 0;
	for (; it != std::sregex_iterator (); ++it) {
	    out += body.substr (last, it->position () - last);
	    out += "var {" + std::regex_replace ((*it) [1].str (), alias, "$1: $2") + "} = (globalThis.__weModules || {})['"
		   + (*it) [2].str () + "'] || {}";
	    last = it->position () + it->length ();
	}
	body = out + body.substr (last);
    }

    // The IIFE gives every layer its own closure for top-level vars and
    // functions, so two layers that both define `function update()` or a
    // top-level `var scriptProperties` don't clobber each other. Lifecycle
    // hooks are captured into globalThis.__textLayers[id] so tick/destroy can
    // reach them later. `typeof init === 'function'` is safe even when
    // `init` was never declared — bare-identifier `typeof` never throws.
    std::ostringstream wrapper;
    wrapper
	<< "(function() {\n"
	<< "  var __id = " << id << ";\n"
	<< "  var __props = Object.assign({}, globalThis.__layerSeedProps || {});\n"
	<< "  var thisLayer = { text: String(globalThis.__layerSeedText || '') };\n"
	<< "  var thisScene = {\n"
	<< "    get time()        { var c = globalThis.__sceneCtx; return c ? c.time : 0; },\n"
	<< "    get currentTime() { var c = globalThis.__sceneCtx; return c ? c.time : 0; },\n"
	<< "    get dt()          { var c = globalThis.__sceneCtx; return c ? c.dt   : 0; },\n"
	<< "    get fps()         { var c = globalThis.__sceneCtx; return c ? c.fps  : 60; },\n"
	<< "  };\n"
	// WE `engine` shim. It inherits from the real global engine object so the
	// whole native API (userProperties, timeOfDay, setInterval, …) stays
	// reachable - declaring a plain local object here instead would shadow the
	// global and make every one of those read as undefined, which throws and
	// kills the layer script before it can assign its text.
	// `frametime`/`time` are overridden with the per-frame scene values
	// (what InsertFPS and the clock scripts read).
	<< "  var engine = Object.create(globalThis.engine || null);\n"
	<< "  Object.defineProperties(engine, {\n"
	<< "    frametime: { get: function() { var c = globalThis.__sceneCtx; return c ? c.dt   : 0; } },\n"
	<< "    time:      { get: function() { var c = globalThis.__sceneCtx; return c ? c.time : 0; } },\n"
	<< "  });\n"
	<< "  function createScriptProperties() {\n"
	<< "    var builder = {\n"
	<< "      addSlider:   function(o){ if (!(o.name in __props)) __props[o.name] = o.value; return builder; },\n"
	<< "      addCheckbox: function(o){ if (!(o.name in __props)) __props[o.name] = o.value; return builder; },\n"
	<< "      addCombo:    function(o){ if (!(o.name in __props)) __props[o.name] = o.value; return builder; },\n"
	<< "      addColor:    function(o){ if (!(o.name in __props)) __props[o.name] = o.value; return builder; },\n"
	<< "      addText:     function(o){ if (!(o.name in __props)) __props[o.name] = o.value; return builder; },\n"
	<< "      finish:      function(){ return __props; }\n"
	<< "    };\n"
	<< "    return builder;\n"
	<< "  }\n"
	<< body
	<< "\n"
	// `_tick` wraps the user's `update()` so both WE text conventions work:
	//   A) `export function update() { thisLayer.text = …; }` (mutates in place)
	//   B) `export function update(value) { …; return value; }` (returns new text)
	// We pass the current text in, and if the return value is a string we
	// adopt it as the new `thisLayer.text`. Non-string / undefined return
	// leaves `thisLayer.text` as whatever the function assigned itself.
	<< "  globalThis.__textLayers[__id] = {\n"
	<< "    thisLayer: thisLayer,\n"
	<< "    thisScene: thisScene,\n"
	<< "    _init:    (typeof init    === 'function') ? init    : null,\n"
	<< "    _destroy: (typeof destroy === 'function') ? destroy : null,\n"
	<< "    _apply:   (typeof applyUserProperties === 'function') ? applyUserProperties : null,\n"
	<< "    _tick:    (typeof update  === 'function')\n"
	<< "              ? function() {\n"
	<< "                  var r = update(thisLayer.text);\n"
	<< "                  if (typeof r === 'string') thisLayer.text = r;\n"
	<< "                }\n"
	<< "              : null,\n"
	<< "    _scriptProperties: (typeof scriptProperties !== 'undefined') ? scriptProperties : __props\n"
	<< "  };\n"
	<< "})();\n";

    const std::string evalScript = wrapper.str ();
    JSValue result = JS_Eval (ctx, evalScript.c_str (), evalScript.size (), "<layer-script>", JS_EVAL_TYPE_GLOBAL);

    // Unset seeds so they don't leak into the next createLayerScript call.
    JS_SetPropertyStr (ctx, globalObj, "__layerSeedProps", JS_UNDEFINED);
    JS_SetPropertyStr (ctx, globalObj, "__layerSeedText", JS_UNDEFINED);
    JS_FreeValue (ctx, globalObj);

    if (JS_IsException (result)) {
	logJSException (ctx, "createLayerScript");
	JS_FreeValue (ctx, result);
	return kInvalidLayerHandle;
    }
    JS_FreeValue (ctx, result);

    this->m_layerInitialized[id] = false;
    return id;
}

void ScriptEngine::tickLayer (ScriptLayerHandle handle, double time, double deltaTime, double fps) {
    if (!this->m_context || handle == kInvalidLayerHandle) {
	return;
    }
    JSContext* ctx = this->m_context;
    JSValue globalObj = JS_GetGlobalObject (ctx);

    JSValue sceneCtx = JS_NewObject (ctx);
    JS_SetPropertyStr (ctx, sceneCtx, "time", JS_NewFloat64 (ctx, time));
    JS_SetPropertyStr (ctx, sceneCtx, "dt", JS_NewFloat64 (ctx, deltaTime));
    JS_SetPropertyStr (ctx, sceneCtx, "fps", JS_NewFloat64 (ctx, fps));
    JS_SetPropertyStr (ctx, globalObj, "__sceneCtx", sceneCtx);

    JSValue layers = JS_GetPropertyStr (ctx, globalObj, "__textLayers");
    JSValue layerObj = JS_GetPropertyUint32 (ctx, layers, static_cast<uint32_t> (handle));
    JS_FreeValue (ctx, layers);

    if (JS_IsUndefined (layerObj) || JS_IsNull (layerObj)) {
	JS_FreeValue (ctx, layerObj);
	JS_FreeValue (ctx, globalObj);
	return;
    }

    auto callHook = [&] (const char* prop, const char* tag) {
	JSValue fn = JS_GetPropertyStr (ctx, layerObj, prop);
	if (JS_IsFunction (ctx, fn)) {
	    JSValue ret = JS_Call (ctx, fn, layerObj, 0, nullptr);
	    if (JS_IsException (ret)) {
		logJSException (ctx, tag);
	    }
	    JS_FreeValue (ctx, ret);
	}
	JS_FreeValue (ctx, fn);
    };

    auto it = this->m_layerInitialized.find (handle);
    if (it != this->m_layerInitialized.end () && !it->second) {
	callHook ("_init", "layer.init");
	// then applyUserProperties with every user property, as for object scripts (font pickers)
	JSValue apply = JS_GetPropertyStr (ctx, layerObj, "_apply");
	if (JS_IsFunction (ctx, apply)) {
	    JSValue userProps = this->userPropertiesToJs ();
	    JSValue ret = JS_Call (ctx, apply, layerObj, 1, &userProps);
	    if (JS_IsException (ret)) {
		logJSException (ctx, "layer.applyUserProperties");
	    }
	    JS_FreeValue (ctx, ret);
	    JS_FreeValue (ctx, userProps);
	}
	JS_FreeValue (ctx, apply);
	it->second = true;
    }
    callHook ("_tick", "layer.update");

    JS_FreeValue (ctx, layerObj);
    JS_FreeValue (ctx, globalObj);
}

std::string ScriptEngine::layerFont (ScriptLayerHandle handle) {
    if (!this->m_context || handle == kInvalidLayerHandle) {
	return {};
    }
    JSContext* ctx = this->m_context;
    JSValue globalObj = JS_GetGlobalObject (ctx);
    JSValue layers = JS_GetPropertyStr (ctx, globalObj, "__textLayers");
    JSValue layerObj = JS_GetPropertyUint32 (ctx, layers, static_cast<uint32_t> (handle));

    // thisLayer.font: an engine.registerAsset handle ({file}) or a plain path string
    std::string result;
    if (!JS_IsUndefined (layerObj) && !JS_IsNull (layerObj)) {
	JSValue thisLayer = JS_GetPropertyStr (ctx, layerObj, "thisLayer");
	JSValue font = JS_GetPropertyStr (ctx, thisLayer, "font");
	JSValue path = JS_IsObject (font) ? JS_GetPropertyStr (ctx, font, "file") : JS_DupValue (ctx, font);
	if (JS_IsString (path)) {
	    if (const char* cstr = JS_ToCString (ctx, path)) {
		result.assign (cstr);
		JS_FreeCString (ctx, cstr);
	    }
	}
	JS_FreeValue (ctx, path);
	JS_FreeValue (ctx, font);
	JS_FreeValue (ctx, thisLayer);
    }

    JS_FreeValue (ctx, layerObj);
    JS_FreeValue (ctx, layers);
    JS_FreeValue (ctx, globalObj);
    return result;
}

std::string ScriptEngine::objectFont (ScriptableObject& object) {
    if (!this->m_context) {
	return {};
    }
    JSContext* ctx = this->m_context;
    JSValue layer = this->m_adapters.object->instantiate (object);
    JSValue font = JS_GetPropertyStr (ctx, layer, "font");
    JSValue path = JS_IsObject (font) ? JS_GetPropertyStr (ctx, font, "file") : JS_DupValue (ctx, font);
    std::string result;
    if (JS_IsString (path)) {
	if (const char* cstr = JS_ToCString (ctx, path)) {
	    result.assign (cstr);
	    JS_FreeCString (ctx, cstr);
	}
    }
    JS_FreeValue (ctx, path);
    JS_FreeValue (ctx, font);
    JS_FreeValue (ctx, layer);
    return result;
}

std::string ScriptEngine::layerText (ScriptLayerHandle handle) {
    if (!this->m_context || handle == kInvalidLayerHandle) {
	return {};
    }
    JSContext* ctx = this->m_context;
    JSValue globalObj = JS_GetGlobalObject (ctx);
    JSValue layers = JS_GetPropertyStr (ctx, globalObj, "__textLayers");
    JSValue layerObj = JS_GetPropertyUint32 (ctx, layers, static_cast<uint32_t> (handle));

    std::string result;
    if (!JS_IsUndefined (layerObj) && !JS_IsNull (layerObj)) {
	JSValue thisLayer = JS_GetPropertyStr (ctx, layerObj, "thisLayer");
	JSValue textVal = JS_GetPropertyStr (ctx, thisLayer, "text");
	if (!JS_IsUndefined (textVal) && !JS_IsNull (textVal)) {
	    const char* cstr = JS_ToCString (ctx, textVal);
	    if (cstr) {
		result.assign (cstr);
		JS_FreeCString (ctx, cstr);
	    }
	}
	JS_FreeValue (ctx, textVal);
	JS_FreeValue (ctx, thisLayer);
    }

    JS_FreeValue (ctx, layerObj);
    JS_FreeValue (ctx, layers);
    JS_FreeValue (ctx, globalObj);
    return result;
}

void ScriptEngine::destroyLayer (ScriptLayerHandle handle) {
    if (!this->m_context || handle == kInvalidLayerHandle) {
	return;
    }
    JSContext* ctx = this->m_context;
    JSValue globalObj = JS_GetGlobalObject (ctx);
    JSValue layers = JS_GetPropertyStr (ctx, globalObj, "__textLayers");
    JSValue layerObj = JS_GetPropertyUint32 (ctx, layers, static_cast<uint32_t> (handle));

    if (!JS_IsUndefined (layerObj) && !JS_IsNull (layerObj)) {
	JSValue fn = JS_GetPropertyStr (ctx, layerObj, "_destroy");
	if (JS_IsFunction (ctx, fn)) {
	    JSValue ret = JS_Call (ctx, fn, layerObj, 0, nullptr);
	    if (JS_IsException (ret)) {
		logJSException (ctx, "layer.destroy");
	    }
	    JS_FreeValue (ctx, ret);
	}
	JS_FreeValue (ctx, fn);
    }
    JS_FreeValue (ctx, layerObj);
    JS_FreeValue (ctx, layers);
    JS_FreeValue (ctx, globalObj);

    // Remove the entry from globalThis.__textLayers so GC can reclaim its closures.
    const std::string delScript = "delete globalThis.__textLayers[" + std::to_string (handle) + "];";
    JSValue delResult = JS_Eval (ctx, delScript.c_str (), delScript.size (), "<layer-destroy>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException (delResult)) {
	logJSException (ctx, "layer.destroy.delete");
    }
    JS_FreeValue (ctx, delResult);

    this->m_layerInitialized.erase (handle);
}

JSValue ScriptEngine::call (JSValue module, int argc, JSValue argv[], const char* name) {
    // a script that failed to load has no namespace
    if (!JS_IsObject (module)) {
	return JS_UNDEFINED;
    }

    // check if there's an update method and run it
    JSValue function = JS_GetPropertyStr (this->m_context, module, name);
    ScopeGuard guard ([&] () { JS_FreeValue (this->m_context, function); });

    if (!JS_IsFunction (this->m_context, function)) {
	return JS_UNDEFINED;
    }

    return this->invoke (function, module, argc, argv);
}

void ScriptEngine::queueScript (const std::string& key, DynamicValue& currentValue, ScriptableObject& object) {
    const auto source = currentValue.getScriptSource ();

    if (!source.has_value ()) {
	return;
    }

    if (this->m_deferLoads) {
	this->m_pendingScripts.push_back ({ key, &currentValue, &object });
	return;
    }

    auto it = this->m_scriptModules.find (key);

    if (it != this->m_scriptModules.end ()) {
	return;
    }

    this->startClock ();

    // store it first and mark it running while it loads: its top level runs createScriptProperties ()...finish (),
    // which binds to the running module's values. Marked after the load, every script's properties were the
    // previous script's (3326873240's x/y layout sliders read undefined, and every origin became 0)
    auto inserted = this->m_scriptModules.emplace (
	key,
	LoadedModule {
	    .value = currentValue,
	    .module = JS_UNDEFINED,
	    .degrees = key.starts_with ("angles_"),
	}
    );

    if (!inserted.second) {
	return;
    }

    inserted.first->second.place = this->scriptPlace (object);
    this->m_scriptOrder.insert (
	std::ranges::upper_bound (this->m_scriptOrder, &*inserted.first, entryRunsBefore), &*inserted.first
    );

    // one global `thisLayer`, set per script: set once at load, every script's update () saw the layer
    // loaded last (3363252053's fireworks called getTextureAnimation on a layer without one)
    inserted.first->second.layer = this->m_adapters.object->instantiate (object);
    JS_SetPropertyStr (
	this->m_context, this->m_globalThis, "thisLayer", JS_DupValue (this->m_context, inserted.first->second.layer)
    );
    // `thisObject` is what the property sits on: the same layer for the layer's own (3219903147, 3494800319)
    JS_SetPropertyStr (
	this->m_context, this->m_globalThis, "thisObject", JS_DupValue (this->m_context, inserted.first->second.layer)
    );

    // a script on a puppet animation layer's `visible` gets that layer's IAnimationLayer as `thisObject`
    // (3363252053: `shared.offsetedStartAni (thisObject, 0.93)` plays it from 93%)
    if (key.starts_with ("animationlayers[")) {
	const int index = std::atoi (key.c_str () + strlen ("animationlayers["));
	JSValue getter = JS_GetPropertyStr (this->m_context, inserted.first->second.layer, "getAnimationLayer");
	JSValue argument = JS_NewInt32 (this->m_context, index);
	JSValue animationLayer = JS_Call (this->m_context, getter, inserted.first->second.layer, 1, &argument);
	JS_FreeValue (this->m_context, getter);
	if (JS_IsObject (animationLayer)) {
	    inserted.first->second.object = JS_DupValue (this->m_context, animationLayer);
	    JS_SetPropertyStr (this->m_context, this->m_globalThis, "thisObject", animationLayer);
	} else {
	    JS_FreeValue (this->m_context, animationLayer);
	}
    }

    // a script on an effect's `visible` gets that effect, one on a constant of it that constant's material: WE's
    // "object this property is bound to" (3163060610: `thisObject.scale = 0.22` sets its ripple, not the cloud's size)
    if (key.starts_with ("effects[")) {
	JSContext* ctx = this->m_context;
	JSValue layer = inserted.first->second.layer;
	const auto child = [ctx] (JSValue owner, const char* method, int index) {
	    JSValue getter = JS_GetPropertyStr (ctx, owner, method);
	    JSValue argument = JS_NewInt32 (ctx, index);
	    JSValue result = JS_Call (ctx, getter, owner, 1, &argument);
	    JS_FreeValue (ctx, getter);
	    return result;
	};
	JSValue bound = child (layer, "getEffect", std::atoi (key.c_str () + strlen ("effects[")));
	if (const auto pass = key.find ("].passes["); pass != std::string::npos && JS_IsObject (bound)) {
	    JSValue material = child (bound, "getMaterial", std::atoi (key.c_str () + pass + strlen ("].passes[")));
	    JS_FreeValue (ctx, bound);
	    bound = material;
	}
	if (JS_IsObject (bound)) {
	    JS_SetPropertyStr (ctx, bound, "getAnimation", JS_GetPropertyStr (ctx, layer, "getAnimation"));
	    inserted.first->second.object = JS_DupValue (ctx, bound);
	    JS_SetPropertyStr (ctx, this->m_globalThis, "thisObject", bound);
	} else {
	    JS_FreeValue (ctx, bound);
	}
    }

    // script properties do not need update as they're connected directly to the source data
    this->m_runningModule = &inserted.first->second;
    inserted.first->second.loading = true;

    // load the script. Evaluating a module returns its evaluation's promise, not its exports, so `update` was
    // never found: every property script was skipped and its value set from `undefined`. Compile it, run it,
    // and keep its namespace, which holds `update`
    JSValue module = JS_UNDEFINED;
    JSValue compiled = JS_Eval (
	this->m_context, source->c_str (), source->size (), key.c_str (),
	JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY
    );

    if (JS_IsException (compiled)) {
	logJSException (this->m_context, key.c_str ());
    } else {
	auto* definition = static_cast<JSModuleDef*> (JS_VALUE_GET_PTR (compiled));
	this->m_callDepth++;
	JSValue evaluated = JS_EvalFunction (this->m_context, compiled);
	this->m_callDepth--;
	this->runJobs ();

	if (JS_IsException (evaluated)) {
	    logJSException (this->m_context, key.c_str ());
	} else if (JS_PromiseState (this->m_context, evaluated) == JS_PROMISE_REJECTED) {
	    // a throw at the module's top level rejects the promise instead of raising
	    JSValue reason = JS_PromiseResult (this->m_context, evaluated);
	    logJSValue (this->m_context, key.c_str (), reason);
	    JS_FreeValue (this->m_context, reason);
	} else {
	    module = JS_GetModuleNamespace (this->m_context, definition);
	}

	JS_FreeValue (this->m_context, evaluated);
    }

    inserted.first->second.loading = false;
    inserted.first->second.module = module;

    // WE runs every script's top level before any init (): a script library's module body (3521337568's NSL, an
    // untyped object late in the list) fills `shared` for layers listed before it, whose init () calls
    // shared.offsetedStartAni. Run one by one, Lucy's three puppet layers threw "not a function" and stayed at frame 0
    if (this->m_splitInit) {
	this->m_initQueue.push_back (key);
	return;
    }
    this->startScripts ({ key });
}

std::size_t ScriptEngine::scriptPlace (const ScriptableObject& object) const {
    const auto& objects = this->m_scene.getScene ().objects;
    const int id = object.getId ();
    const auto listed = std::ranges::find_if (objects, [id] (const auto& o) { return o->id == id; });
    const auto place = static_cast<std::size_t> (listed - objects.begin ());
    return listed == objects.end () ? place + static_cast<std::size_t> (std::max (id, 0)) : place;
}

bool ScriptEngine::entryRunsBefore (const ScriptEntry* a, const ScriptEntry* b) {
    return runsBefore (a->second.place, a->first, b->second.place, b->first);
}

bool ScriptEngine::runsBefore (std::size_t placeA, std::string_view x, std::size_t placeB, std::string_view y) {
    if (placeA != placeB) {
	return placeA < placeB;
    }
    // the layer's own properties come before its effects' and animation layers' (measured in 2.9.23)
    if (const bool nested = x.find ('[') != x.npos; nested != (y.find ('[') != y.npos)) {
	return !nested;
    }
    // "effects[10]" comes after "effects[2]"
    std::size_t i = 0, j = 0;
    const auto digit = [] (char c) { return c >= '0' && c <= '9'; };
    while (i < x.size () && j < y.size ()) {
	if (digit (x[i]) && digit (y[j])) {
	    unsigned long n = 0, m = 0;
	    for (; i < x.size () && digit (x[i]); i++) {
		n = n * 10 + (x[i] - '0');
	    }
	    for (; j < y.size () && digit (y[j]); j++) {
		m = m * 10 + (y[j] - '0');
	    }
	    if (n != m) {
		return n < m;
	    }
	    continue;
	}
	if (x[i] != y[j]) {
	    // an effect's own "visible" comes before its passes' constants (measured in 2.9.23)
	    if (const bool nested = x.find ('[', i) != x.npos; nested != (y.find ('[', j) != y.npos)) {
		return !nested;
	    }
	    return x[i] < y[j];
	}
	i++;
	j++;
    }
    return x.size () - i < y.size () - j;
}

void ScriptEngine::enterScript (LoadedModule& loaded) {
    this->m_runningModule = &loaded;
    this->startClock ();
    JS_SetPropertyStr (this->m_context, this->m_globalThis, "thisLayer", JS_DupValue (this->m_context, loaded.layer));
    JS_SetPropertyStr (
	this->m_context, this->m_globalThis, "thisObject",
	JS_DupValue (this->m_context, JS_IsUndefined (loaded.object) ? loaded.layer : loaded.object)
    );
}

void ScriptEngine::startScripts (const std::vector<std::string>& keys) {
    const bool starting = this->m_starting;
    this->m_starting = true;

    // WE runs each phase over every script before the next phase (measured in 2.9.23, 2026-12-14). One script at a
    // time, an update () ran before the init () of a later script that fills the `shared` it reads
    this->initScripts (keys);

    // the user's values go in here, also over what an init () returned or assigned (measured in 2.9.23, 2026-12-14)
    if (std::exchange (this->m_storedValues, false)) {
	DynamicValue::useProperties (this->m_scene.getScene ().project.properties);
    }

    // the scripts of a layer an init () here created ran theirs in createLayer () and join the phases below, last
    const auto forEachNew = [this] (const auto& run) {
	// by index: a script can create layers, which are added at the end
	for (std::size_t i = 0; i < this->m_scriptOrder.size (); i++) {
	    auto* script = this->m_scriptOrder[i];
	    if (!script->second.started && !script->second.retired) {
		this->enterScript (script->second);
		run (*script);
	    }
	}
    };

    // WE calls applyUserProperties once at load, after init, with every user property (WE's own
    // lib.sceneScript.d.ts: "called once initially when the wallpaper is loaded"), and likewise
    // applyGeneralSettings. Scripts that set up state only there (3302695207's hover scale: `speed`
    // and `newScale`) fed undefined into WEMath.mix every frame
    forEachNew ([this] (ScriptEntry& script) {
	this->notifyScript (script, "applyUserProperties", this->userPropertiesToJs ());
    });
    forEachNew ([this] (ScriptEntry& script) {
	JSValue settings = JS_NewObject (this->m_context);
	JS_SetPropertyStr (this->m_context, settings, "language", JS_NewString (this->m_context, "en-us"));
	this->notifyScript (script, "applyGeneralSettings", settings);
    });
    forEachNew ([this] (ScriptEntry& script) { this->notifyMediaStatus (script); });

    this->m_runningModule = nullptr;
    this->startClock ();
    this->feedAudio ();
    forEachNew ([this] (ScriptEntry& script) { this->updateScript (script.first, script.second); });

    for (auto* script : this->m_scriptOrder) {
	script->second.started = true;
    }
    this->m_starting = starting;
}

void ScriptEngine::initScripts (const std::vector<std::string>& keys) {
    for (const auto& key : keys) {
	const auto found = this->m_scriptModules.find (key);
	if (found != this->m_scriptModules.end () && !found->second.retired) {
	    this->enterScript (found->second);
	    this->initScript (key, found->second);
	}
    }
}

void ScriptEngine::notifyScript (ScriptEntry& script, const char* name, JSValue argument) {
    JSValue result = this->call (script.second.module, 1, &argument, name);
    if (JS_IsException (result)) {
	logJSException (this->m_context, (script.first + "." + name).c_str ());
    }
    JS_FreeValue (this->m_context, result);
    JS_FreeValue (this->m_context, argument);
}

void ScriptEngine::notifyMediaStatus (ScriptEntry& script) {
    JSValue event = JS_NewObject (this->m_context);
    JS_SetPropertyStr (this->m_context, event, "enabled", JS_NewBool (this->m_context, true));
    this->notifyScript (script, "mediaStatusChanged", event);
}

void ScriptEngine::initScript (const std::string& key, LoadedModule& loaded) {
    // WE calls init (value) with the property's own value before the first update; the audio scale
    // scripts keep it as the size to scale (initialValue), which stayed undefined and made the scale NaN
    JSValue initArgs[] = { this->propertyToJs (loaded.value, loaded.degrees) };
    JSValue initResult = this->call (loaded.module, 1, initArgs, "init");
    if (JS_IsException (initResult)) {
	logJSException (this->m_context, key.c_str ());
    } else if (!JS_IsUndefined (initResult)) {
	// and a value init () returns becomes the property's starting value (WE's template ends in `return value`).
	// 3351179520's audio-fade opacity returns 0 when there is no audio: dropped, it stayed at its editor 1 and
	// a circular-text layer painted an opaque quad over the ground
	this->jsToProperty (initResult, loaded.value, loaded.degrees);
    }
    JS_FreeValue (this->m_context, initResult);
    JS_FreeValue (this->m_context, initArgs[0]);
}

void ScriptEngine::updateScript (const std::string& key, LoadedModule& loaded) {
    JSValue args[] = { this->propertyToJs (loaded.value, loaded.degrees) };
    JSValue result = this->call (loaded.module, 1, args, "update");

    if (JS_IsException (result)) {
	// update () throws were dropped without clearing the exception, so no render log showed them
	// (3363252053's whale controller failed every frame unseen). Log the first one per script
	if (!loaded.updateFailed) {
	    loaded.updateFailed = true;
	    logJSException (this->m_context, (key + ".update").c_str ());
	} else {
	    JS_FreeValue (this->m_context, JS_GetException (this->m_context));
	}
    } else if (!JS_IsUndefined (result)) {
	// no update (), or one that returns nothing, changes nothing, for texts too (measured in real WE, 2026-12-13)
	this->jsToProperty (result, loaded.value, loaded.degrees);
    }

    JS_FreeValue (this->m_context, result);
    JS_FreeValue (this->m_context, args[0]);
}

void ScriptEngine::jsToDynamic (JSValue value, DynamicValue& target) const {
    jsToDynamicValue (this->m_context, value, target);
}

JSValue ScriptEngine::propertyToJs (DynamicValue& value, bool degrees) const {
    // a vector is handed out as a copy: scripts keep the one they get as their base (`baseOrigin = thisLayer.origin`,
    // `initValue = value` in init ()) and then write the property. Live, the base moved along every frame and
    // 2241938645's audio bars drifted off
    switch (value.getType ()) {
	case DynamicValue::Vec2:
	    return this->m_adapters.vec2->instantiate (value, true);
	case DynamicValue::Vec4:
	    return this->m_adapters.vec4->instantiate (value, true);
	case DynamicValue::Vec3:
	    break;
	default:
	    return this->dynamicToJs (value);
    }
    if (!degrees) {
	return this->m_adapters.vec3->instantiate (value, true);
    }
    DynamicValue inDegrees (glm::degrees (value.getVec3 ()));
    return this->m_adapters.vec3->instantiate (inDegrees, true);
}

void ScriptEngine::jsToProperty (JSValue value, DynamicValue& target, bool degrees) const {
    if (!degrees) {
	jsToDynamicValue (this->m_context, value, target);
	return;
    }
    DynamicValue inDegrees (glm::degrees (target.getVec3 ()));
    jsToDynamicValue (this->m_context, value, inDegrees);
    if (inDegrees.getType () == DynamicValue::Vec3) {
	target.update (glm::radians (inDegrees.getVec3 ()), DynamicValue::UpdateSource::Script);
    }
}

void ScriptEngine::forgetObject (ScriptableObject& object) {
    std::erase_if (this->m_pendingScripts, [&object] (const PendingScript& p) { return p.object == &object; });

    if (this->m_adapters.object) {
	this->m_adapters.object->forget (object);
    }
}

void ScriptEngine::buildLayer (const std::function<void ()>& build) {
    const bool deferLoads = this->m_deferLoads, splitInit = this->m_splitInit;
    auto pending = std::move (this->m_pendingScripts);
    auto initQueue = std::move (this->m_initQueue);
    auto* running = this->m_runningModule;
    const double scriptStart = this->m_scriptStart;
    JSValue layer = JS_GetPropertyStr (this->m_context, this->m_globalThis, "thisLayer");
    JSValue object = JS_GetPropertyStr (this->m_context, this->m_globalThis, "thisObject");

    this->m_pendingScripts.clear ();
    this->m_initQueue.clear ();
    this->m_deferLoads = true;
    build ();
    // WE runs the top level and init () inside createLayer (). The first update () comes at the end of this frame's
    // updates, and applyUserProperties / applyGeneralSettings only come when the wallpaper itself is still starting
    // (measured in 2.9.23, 2026-12-14)
    const auto keys = this->loadPendingModules ();
    this->initScripts (keys);
    if (!this->m_starting) {
	for (const auto& key : keys) {
	    const auto found = this->m_scriptModules.find (key);
	    if (found == this->m_scriptModules.end ()) {
		continue;
	    }
	    found->second.started = true;
	    this->enterScript (found->second);
	    this->notifyMediaStatus (*found);
	}
    }

    this->m_deferLoads = deferLoads;
    this->m_splitInit = splitInit;
    this->m_pendingScripts = std::move (pending);
    this->m_initQueue = std::move (initQueue);
    this->m_runningModule = running;
    // the time in here counts for the script that made the layer: else one creating layers for ever never runs out
    this->m_scriptStart = scriptStart;
    JS_SetPropertyStr (this->m_context, this->m_globalThis, "thisLayer", layer);
    JS_SetPropertyStr (this->m_context, this->m_globalThis, "thisObject", object);
}

void ScriptEngine::retireScripts (int id) {
    const std::string suffix = "_" + std::to_string (id);
    for (auto& [key, module] : this->m_scriptModules) {
	if (key.ends_with (suffix)) {
	    module.retired = true;
	}
    }
    std::erase_if (this->m_timelineOwners, [id] (const auto& entry) { return entry.second == id; });
    std::erase_if (this->m_modelEvents, [id] (const auto& entry) { return entry.first == id; });
}

void ScriptEngine::ownTimeline (const DynamicValue& value, const int id) {
    this->m_timelineOwners.insert_or_assign (&value, id);
}

void ScriptEngine::queueAnimationEvent (const int id, AnimationEvent event) {
    this->m_modelEvents.emplace_back (id, std::move (event));
}

void ScriptEngine::animationsTicking () {
    const auto events = std::exchange (this->m_modelEvents, {});
    for (const auto& [id, event] : events) {
	this->notifyAnimationEvent (id, event);
    }
}

void ScriptEngine::animationEvent (const DynamicValue& value, const AnimationEvent& event) {
    if (const auto owner = this->m_timelineOwners.find (&value); owner != this->m_timelineOwners.end ()) {
	this->notifyAnimationEvent (owner->second, event);
    }
}

void ScriptEngine::notifyAnimationEvent (const int id, const AnimationEvent& event) {
    const std::string suffix = "_" + std::to_string (id);
    // a copy: a handler can create layers, whose scripts join the list
    const auto scripts = this->m_scriptOrder;
    for (auto* script : scripts) {
	auto& [key, loaded] = *script;
	if (!loaded.started || loaded.retired || !key.ends_with (suffix)) {
	    continue;
	}
	this->enterScript (loaded);
	JSValue object = JS_NewObject (this->m_context);
	JS_SetPropertyStr (this->m_context, object, "frame", JS_NewFloat64 (this->m_context, event.frame));
	JS_SetPropertyStr (this->m_context, object, "name", JS_NewString (this->m_context, event.name.c_str ()));
	JSValue args[] = { object, this->propertyToJs (loaded.value, loaded.degrees) };
	JSValue result = this->call (loaded.module, 2, args, "animationEvent");
	if (JS_IsException (result)) {
	    if (!std::exchange (loaded.eventFailed, true)) {
		logJSException (this->m_context, (key + ".animationEvent").c_str ());
	    } else {
		JS_FreeValue (this->m_context, JS_GetException (this->m_context));
	    }
	} else if (!JS_IsUndefined (result)) {
	    this->jsToProperty (result, loaded.value, loaded.degrees);
	}
	JS_FreeValue (this->m_context, result);
	JS_FreeValue (this->m_context, args[0]);
	JS_FreeValue (this->m_context, args[1]);
    }
}

void ScriptEngine::loadPendingScripts () {
    // every init () sees the value scene.json stores, not the user's (measured in 2.9.23): 3038138638's glow keeps
    // init's 0.15 as its strength while the user's slider says 0.1
    if (!this->m_pendingScripts.empty ()) {
	this->m_storedValues = true;
	DynamicValue::useStored (this->m_scene.getScene ().project.properties);
    }
    this->startScripts (this->loadPendingModules ());
}

std::vector<std::string> ScriptEngine::loadPendingModules () {
    this->m_deferLoads = false;
    auto pending = std::move (this->m_pendingScripts);
    this->m_pendingScripts.clear ();
    this->m_splitInit = true;
    // the top levels run in WE's order too; queued, the scripts stand in the order their layers were built
    std::ranges::stable_sort (pending, [this] (const PendingScript& a, const PendingScript& b) {
	return runsBefore (this->scriptPlace (*a.object), a.key, this->scriptPlace (*b.object), b.key);
    });
    for (const auto& script : pending) {
	this->queueScript (script.key, *script.value, *script.object);
    }
    this->m_splitInit = false;
    auto starts = std::move (this->m_initQueue);
    this->m_initQueue.clear ();
    return starts;
}

void ScriptEngine::tick () {
    // no script yet: the last frame's must not pay for what runs before the first one
    this->m_runningModule = nullptr;
    this->startClock ();

    // run intervals
    this->m_engineObject->tick ();

    // run any pending notifications

    this->feedAudio ();

    // run all update methods. By index: an update () can create layers, whose scripts are added at the end and get
    // their first update () in this same pass, as in WE
    for (std::size_t i = 0; i < this->m_scriptOrder.size (); i++) {
	auto* script = this->m_scriptOrder[i];
	if (script->second.retired) {
	    continue;
	}
	this->enterScript (script->second);
	this->updateScript (script->first, script->second);
    }
}

bool ScriptEngine::hasFunction (JSValue module, const char* name) {
    if (!JS_IsObject (module)) {
	return false;
    }
    JSValue function = JS_GetPropertyStr (this->m_context, module, name);
    const bool result = JS_IsFunction (this->m_context, function);
    JS_FreeValue (this->m_context, function);
    return result;
}

void ScriptEngine::notifyMediaUpdate (const Media::MediaSource::MediaInfo& media) {
    JSContext* ctx = this->m_context;

    DynamicValue primaryColorValue (glm::vec3 (0.12f, 0.12f, 0.12f));
    DynamicValue secondaryColorValue (glm::vec3 (0.0f, 0.0f, 0.0f));
    DynamicValue tertiaryColorValue (glm::vec3 (0.25f, 0.25f, 0.25f));
    DynamicValue highContrastColorValue (glm::vec3 (1.0f, 1.0f, 1.0f));
    // WE's MediaThumbnailEvent also has textColor (lib.sceneScript.d.ts); without it 3302695207's Audio Bars
    // colour script threw on `event.textColor.subtract`. Its no-thumbnail value is not checked in real WE:
    // the high-contrast white is used
    DynamicValue textColorValue (glm::vec3 (1.0f, 1.0f, 1.0f));

    // TODO: PROCESS THESE COLORS INSTEAD OF HARDCODING THEM
    JSValue primaryColor = this->m_adapters.vec3->instantiate (primaryColorValue, true);
    JSValue secondaryColor = this->m_adapters.vec3->instantiate (secondaryColorValue, true);
    JSValue tertiaryColor = this->m_adapters.vec3->instantiate (tertiaryColorValue, true);
    JSValue highContrastColor = this->m_adapters.vec3->instantiate (highContrastColorValue, true);
    JSValue textColor = this->m_adapters.vec3->instantiate (textColorValue, true);

    JSValue propertiesEvent = JS_NewObject (ctx);

    // set properties
    JS_SetPropertyStr (ctx, propertiesEvent, "title", JS_NewString (ctx, media.title.c_str ()));
    JS_SetPropertyStr (ctx, propertiesEvent, "artist", JS_NewString (ctx, media.artist.c_str ()));
    JS_SetPropertyStr (ctx, propertiesEvent, "albumTitle", JS_NewString (ctx, media.album.c_str ()));

    JSValue playbackEvent = JS_NewObject (ctx);

    JS_SetPropertyStr (ctx, playbackEvent, "state", JS_NewInt32 (ctx, media.playbackState));

    JSValue mediaTimelineEvent = JS_NewObject (ctx);

    JS_SetPropertyStr (ctx, mediaTimelineEvent, "position", JS_NewFloat64 (ctx, media.position));
    JS_SetPropertyStr (ctx, mediaTimelineEvent, "duration", JS_NewFloat64 (ctx, media.duration));

    JSValue mediaThumbnailEvent = JS_NewObject (ctx);

    JS_SetPropertyStr (ctx, mediaThumbnailEvent, "hasThumbnail", JS_NewBool (ctx, media.url.has_value ()));
    JS_SetPropertyStr (ctx, mediaThumbnailEvent, "primaryColor", primaryColor);
    JS_SetPropertyStr (ctx, mediaThumbnailEvent, "secondaryColor", secondaryColor);
    JS_SetPropertyStr (ctx, mediaThumbnailEvent, "tertiaryColor", tertiaryColor);
    JS_SetPropertyStr (ctx, mediaThumbnailEvent, "highContrastColor", highContrastColor);
    JS_SetPropertyStr (ctx, mediaThumbnailEvent, "textColor", textColor);

    // each event goes to every script before the next event does, with the script's own thisLayer
    const auto scripts = this->m_scriptOrder;
    const auto notify = [&] (const char* name, JSValue event) {
	for (auto* script : scripts) {
	    if (script->second.retired) {
		continue;
	    }
	    this->enterScript (script->second);
	    this->notifyScript (*script, name, JS_DupValue (ctx, event));
	}
    };
    notify ("mediaPropertiesChanged", propertiesEvent);
    notify ("mediaPlaybackChanged", playbackEvent);
    notify ("mediaTimelineChanged", mediaTimelineEvent);
    notify ("mediaThumbnailChanged", mediaThumbnailEvent);

    // free all created objects as we don't keep a ref to them anymore
    JS_FreeValue (ctx, propertiesEvent);
    JS_FreeValue (ctx, playbackEvent);
    JS_FreeValue (ctx, mediaTimelineEvent);
    JS_FreeValue (ctx, mediaThumbnailEvent);
}