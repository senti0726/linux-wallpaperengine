#pragma once

#include "Adapters/VectorAdapter.h"
#include "ConsoleObject.h"
#include "EngineObject.h"
#include "InputObject.h"
#include "Modules/ScriptModule.h"
#include "SceneObject.h"

#include <chrono>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "WallpaperEngine/Data/Model/DynamicValue.h"
#include "WallpaperEngine/Data/Model/Types.h"
#include "WallpaperEngine/Media/MediaSource.h"

namespace WallpaperEngine::Media {
class MediaSource;
}
extern "C" {
#include "quickjs.h"
}

namespace WallpaperEngine::Render::Wallpapers {
class CScene;
}

namespace WallpaperEngine::Scripting {
class ScriptPropertiesObject;
namespace Adapters {
    class ScriptableObjectAdapter;
}
using namespace WallpaperEngine::Data::Model;

// Opaque handle returned by createLayerScript. 0 means invalid / not created.
using ScriptLayerHandle = int;
static constexpr ScriptLayerHandle kInvalidLayerHandle = 0;

/** one property script and what it runs with */
struct LoadedModule {
    DynamicValue& value;
    JSValue module;
    /** this script's `thisLayer`: the global is set to it before each update () */
    JSValue layer = JS_UNDEFINED;
    /** this script's `thisObject` when it isn't the layer: a puppet animation layer's visible script gets its
     * IAnimationLayer, an effect's its IEffect or IMaterial */
    JSValue object = JS_UNDEFINED;
    /** a timer callback threw once already */
    bool timerFailed = false;
    /** update () threw once already: later throws stay quiet (one log line per script, not per frame) */
    bool updateFailed = false;
    /** the same for animationEvent () */
    bool eventFailed = false;
    /** the property is `angles`: scripts see and return degrees, the scene keeps radians */
    bool degrees = false;
    /** its layer was destroyed: never called again */
    bool retired = false;
    /** its top level is running: scriptProperties still has the script's own defaults */
    bool loading = false;
    /** its start phases are over: only update () and events from here on */
    bool started = false;
    /** its layer's place in scene.json; layers the file doesn't list come after, by id */
    std::size_t place = 0;
};

class ScriptEngine : private AnimationListener {
public:
    using LoadedModule = Scripting::LoadedModule;
    struct JSObjectAdapters {
	std::unique_ptr<Adapters::VectorAdapter<4>> vec4;
	std::unique_ptr<Adapters::VectorAdapter<3>> vec3;
	std::unique_ptr<Adapters::VectorAdapter<2>> vec2;
	std::unique_ptr<Adapters::ScriptableObjectAdapter> object;
    };

    ~ScriptEngine () override;
    ScriptEngine (Render::Wallpapers::CScene& scene, Media::MediaSource& mediaSource);
    ScriptEngine (const ScriptEngine&) = delete;
    ScriptEngine& operator= (const ScriptEngine&) = delete;

    JSRuntime* getRuntime () const { return m_runtime; }
    JSContext* getContext () const { return m_context; }
    JSValue getGlobalThis () const { return m_globalThis; }
    LoadedModule* getRunningModule () const { return m_runningModule; }
    /** makes this script's layer the global thisLayer / thisObject, and the script the running one */
    void enterScript (LoadedModule& loaded);
    /** calls a script's function, then the promise jobs it left */
    JSValue invoke (JSValue function, JSValue self, int argc, JSValue* argv);
    /** the class of thisScene / input / createScriptProperties ()'s object, to check what a method is called on */
    JSClassID getSceneClassId () const;
    JSClassID getInputClassId () const;
    JSClassID getPropertiesCreatorClassId () const;
    /** logs the pending exception and clears it */
    void logException (const char* context) const;
    JSValue dynamicToJs (DynamicValue& value) const;
    /** dynamicToJs for a user or script property: 0.6 stays 0.6, as in WE, where a float gives 0.6000000238418579 */
    JSValue settingToJs (DynamicValue& value) const;
    /** every user property by name, for engine.userProperties and applyUserProperties */
    JSValue userPropertiesToJs () const;
    /** writes a script value into a property (a layer property assignment) */
    void jsToDynamic (JSValue value, DynamicValue& target) const;
    /**
     * dynamicToJs / jsToDynamic for a layer property. `angles` is radians in scene.json and in the fork,
     * but degrees on the script side (WE's SceneScript; 3444535389's scripts convert atan2 with 180/PI,
     * 3379048027's clock hand turns 3 per second): `degrees` converts both ways. The vector read is then
     * a copy, so a component write (`layer.angles.z = 5`) does not reach the layer
     */
    JSValue propertyToJs (DynamicValue& value, bool degrees) const;
    void jsToProperty (JSValue value, DynamicValue& target, bool degrees) const;

    /**
     * Evaluate a WallpaperEngine script's update() function.
     *
     * @param key The full JS script text (ES6 module with export function update(value))
     * @param currentValue The current value to pass to update()
     * @return The modified value from update(), or a copy of currentValue on error
     */
    void queueScript (const std::string& key, DynamicValue& currentValue, ScriptableObject& object);
    /**
     * Runs the scripts queued while the scene was being built. Until this is called, queueScript only
     * records them: a script's first update () looked up layers that weren't constructed yet
     * (3448877775's cursor follower ran before `cursor` existed) and failed for good.
     */
    void loadPendingScripts ();
    /**
     * Drops everything that points at a layer about to be deleted before its scripts loaded: its queued
     * scripts and its cached JS object. A layer whose setup () threw is deleted by CScene, and its queued
     * scripts kept the dangling pointer: loadPendingScripts () segfaulted in instantiate (4 scenes, Stelle
     * 3264251271 among them, on every build since deferred loads)
     */
    void forgetObject (ScriptableObject& object);
    /**
     * Runs build (), which creates a layer while a script is running (thisScene.createLayer), then starts the new
     * layer's own scripts and gives the running script its thisLayer / thisObject back
     */
    void buildLayer (const std::function<void ()>& build);
    /** the scripts of this layer id are never called again (thisScene.destroyLayer) */
    void retireScripts (int id);

    /** the timeline on this value belongs to layer `id`, whose scripts hear its events */
    void ownTimeline (const DynamicValue& value, int id);
    /**
     * An event of an animation in layer `id`'s model file. They come up while the scene draws, when a handler must not
     * create or destroy layers, so they wait for the next frame's start: still before its timelines, WE's order
     */
    void queueAnimationEvent (int id, AnimationEvent event);

    /**
     * Runs a frame tick in the javascript engine. Dispatches any pending events,
     * timeouts, intervals AND calls any update() functions.
     */
    void tick ();

    // -------------------------------------------------------------------
    // Layer-script API (Phase 2 — dynamic text)
    // -------------------------------------------------------------------
    //
    // Wallpaper Engine text-object scripts follow a lifecycle pattern that
    // cannot be evaluated with the simple `update(value) -> value` contract
    // above. They typically look like:
    //
    //   'use strict';
    //   export var scriptProperties = createScriptProperties()…finish();
    //   export function init()   { /* subscribe to events, cache data    */ }
    //   export function update() { thisLayer.text = computeCurrentText(); }
    //
    // The script mutates a `thisLayer` object in place instead of returning
    // a value, and lifecycle functions are optional. The API below keeps
    // per-layer state alive across frames so `init()` runs once and
    // `update()` re-runs every tick.

    /**
     * Create a persistent "layer script" from a WE text-object script.
     *
     * @param scriptSource The full JS script text.
     * @param initialScriptProps Initial values for scriptProperties entries.
     *        Ownership stays with the caller; we only snapshot current values.
     * @param initialText Initial value of `thisLayer.text` (usually the
     *        static placeholder carried in the JSON).
     * @return A positive handle, or kInvalidLayerHandle if evaluation failed.
     */
    ScriptLayerHandle createLayerScript (
	const std::string& scriptSource, std::map<std::string, UserSettingUniquePtr>& initialScriptProps,
	const std::string& initialText
    );

    /**
     * Advance a layer by one frame.
     *
     * On the first call, invokes `init()` (if defined) before `update()`.
     * Updates a `thisScene` context visible to the script (time, fps).
     * Silently no-ops if the handle is invalid.
     */
    void tickLayer (ScriptLayerHandle handle, double time, double deltaTime, double fps);

    /**
     * Read the current value of `thisLayer.text` for the given layer.
     * Returns an empty string if the handle is invalid.
     */
    std::string layerText (ScriptLayerHandle handle);
    /** the path a layer script assigned to thisLayer.font, empty if none */
    std::string layerFont (ScriptLayerHandle handle);
    /** thisLayer.font a property script of this layer set (an engine.registerAsset handle or a path), or "" */
    std::string objectFont (ScriptableObject& object);
    /** the module exports a function by this name */
    bool hasFunction (JSValue module, const char* name);

    /**
     * Tear down a layer: invokes `destroy()` (if defined) and frees state.
     */
    void destroyLayer (ScriptLayerHandle handle);

    const JSObjectAdapters& getAdapters () const { return m_adapters; }
    const Render::Wallpapers::CScene& getScene () const { return m_scene; }
    const std::map<std::string, std::unique_ptr<Modules::ScriptModule>>& getModules () const { return m_modules; }

private:
    struct PendingScript {
	std::string key;
	DynamicValue* value;
	ScriptableObject* object;
    };
    bool m_deferLoads = true;
    std::vector<PendingScript> m_pendingScripts;
    /** loadPendingScripts () runs every module's top level first, then their init (): these wait for the second pass */
    bool m_splitInit = false;
    std::vector<std::string> m_initQueue;

    using ScriptEntry = std::pair<const std::string, LoadedModule>;
    /**
     * init (), applyUserProperties, applyGeneralSettings, mediaStatusChanged and the first update () of loaded
     * scripts: each phase runs over all of them before the next one starts, as in WE
     */
    void startScripts (const std::vector<std::string>& keys);
    void initScripts (const std::vector<std::string>& keys);
    /** runs the top level of every queued script; returns their keys in run order */
    std::vector<std::string> loadPendingModules ();
    /** calls a handler of the script and logs its throw; frees the argument */
    void notifyScript (ScriptEntry& script, const char* name, JSValue argument);
    void notifyMediaStatus (ScriptEntry& script);
    void animationsTicking () override;
    void animationEvent (const DynamicValue& value, const AnimationEvent& event) override;
    /** animationEvent (event, value) of every script of layer `id`: WE doesn't look at which property it is on */
    void notifyAnimationEvent (int id, const AnimationEvent& event);
    std::map<const DynamicValue*, int> m_timelineOwners;
    std::vector<std::pair<int, AnimationEvent>> m_modelEvents;
    /** startScripts () is running */
    bool m_starting = false;
    /** the settings bound to a user property hold the scene's stored value until every init () has run */
    bool m_storedValues = false;
    void initScript (const std::string& key, LoadedModule& loaded);
    void updateScript (const std::string& key, LoadedModule& loaded);
    /** WE's script order: the layers as scene.json lists them, the properties of one layer by name */
    static bool runsBefore (std::size_t placeA, std::string_view x, std::size_t placeB, std::string_view y);
    static bool entryRunsBefore (const ScriptEntry* a, const ScriptEntry* b);
    [[nodiscard]] std::size_t scriptPlace (const ScriptableObject& object) const;

    JSValue call (JSValue module, int argc, JSValueConst argv[], const char* name);

    void installBuiltins ();

    /** copies the live audio spectrum into every engine.registerAudioBuffers () object */
    void feedAudio ();

    void notifyMediaUpdate (const Media::MediaSource::MediaInfo& media);

    // Installs globalThis.__layers and related helpers. Called lazily.
    void ensureLayerRegistry ();

    JSRuntime* m_runtime = nullptr;
    JSContext* m_context = nullptr;
    JSValue m_globalThis;
    Render::Wallpapers::CScene& m_scene;
    std::unique_ptr<EngineObject> m_engineObject;
    std::unique_ptr<InputObject> m_inputObject;
    std::unique_ptr<SceneObject> m_sceneObject;
    std::unique_ptr<ConsoleObject> m_consoleObject;
    std::unique_ptr<ScriptPropertiesObject> m_scriptPropertiesObject;

    std::map<std::string, std::unique_ptr<Modules::ScriptModule>> m_modules = {};
    std::map<std::string, LoadedModule> m_scriptModules = {};
    /** every entry of m_scriptModules in the order its scripts run (runsBefore) */
    std::vector<ScriptEntry*> m_scriptOrder;

    LoadedModule* m_runningModule = nullptr;
    /** gives the script that runs next its full time */
    void startClock ();
    /** QuickJS asks this now and then while a script runs: 1 stops the script */
    int checkClock ();
    /** the thread's CPU time when the running script was entered */
    double m_scriptStart = 0.0;
    /** runs what `await` and Promise.then left to do, unless a script is still running */
    void runJobs ();
    /** script calls inside each other: a script that creates a layer runs that layer's scripts */
    int m_callDepth = 0;

    ScriptLayerHandle m_nextLayerId = 1;
    bool m_layerRegistryReady = false;
    std::map<ScriptLayerHandle, bool> m_layerInitialized;
    bool m_builtinsInstalled = false;
    Media::MediaSource& m_mediaSource;
    std::function<void ()> m_unregisterMediaUpdateCallback;
    std::function<void ()> m_unregisterAlbumArtUpdateCallback;

    JSObjectAdapters m_adapters;
};
} // namespace WallpaperEngine::Scripting
