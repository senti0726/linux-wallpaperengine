#include "ScriptPropertiesObject.h"
#include "WallpaperEngine/Logging/Log.h"

#include "Adapters/ScriptableObjectAdapter.h"
#include "EngineObject.h"
#include "ScriptEngine.h"
#include "WallpaperEngine/Data/Utils/ScopeGuard.h"
#include "WallpaperEngine/Render/Wallpapers/CScene.h"

using namespace WallpaperEngine::Scripting;

static uint32_t ScriptPropertiesObjectInstanceId = 0;
std::map<uint32_t, ScriptPropertiesObject&> scriptPropertiesObjectInstances;

struct OpaqueScriptPropertiesInstance {
    ScriptPropertiesObject& object;
    const ScriptEngine::LoadedModule& module;
    /** the values the script's own addSlider () ... calls gave, by name */
    JSValue defaults;
};

struct OpaqueScriptProperties {
    ScriptPropertiesObject& object;
    JSValue defaults;
};

JSValue scriptproperties_property_get (JSContext* ctx, JSValueConst obj_val, JSAtom atom, JSValueConst receiver) {
    JSClassID classId = 0;

    auto* container = static_cast<OpaqueScriptPropertiesInstance*> (JS_GetAnyOpaque (obj_val, &classId));

    const char* name = JS_AtomToCString (ctx, atom);

    if (name == nullptr) {
	return JS_ThrowTypeError (ctx, "%s: bad call (fork)", __func__);
    }

    ScopeGuard guard ([=] { JS_FreeCString (ctx, name); });

    try {
	auto& properties = container->module.value.getProperties ();
	const auto it = properties.find (name);

	// the script's top level reads the script's own defaults; the scene's values are there from init () on
	// (measured in 2.9.23, 2026-12-14). A property the scene has no value for keeps its default
	if (container->module.loading || it == properties.end ()) {
	    JSAtom own = JS_NewAtom (ctx, name);
	    const int found = JS_GetOwnProperty (ctx, nullptr, container->defaults, own);
	    JSValue result = found > 0 ? JS_GetProperty (ctx, container->defaults, own) : JS_UNDEFINED;
	    JS_FreeAtom (ctx, own);
	    if (found > 0) {
		return result;
	    }
	}

	if (it == properties.end ()) {
	    // not a script property: look it up on the prototype chain like an ordinary object, so
	    // toString/valueOf/Symbol.toPrimitive exist. `scriptProperties + 1` threw "toPrimitive" (3078285611);
	    // V8 gives "[object Object]1"
	    JSValue proto = JS_GetPrototype (ctx, obj_val);
	    if (!JS_IsObject (proto)) {
		JS_FreeValue (ctx, proto);
		return JS_UNDEFINED;
	    }
	    JSValue result = JS_GetProperty (ctx, proto, atom);
	    JS_FreeValue (ctx, proto);
	    return result;
	}

	return container->object.getEngine ().settingToJs (*it->second->value);
    } catch (const std::exception& e) {
	return JS_ThrowTypeError (ctx, "%s: bad call (fork)", __func__);
    }
}

int scriptproperties_property_set (
    JSContext* ctx, JSValueConst obj_val, JSAtom atom, JSValueConst val, JSValueConst receiver, int flags
) {
    // do not support setting properties
    return -1;
}

// nullptr with a pending TypeError when a method is called on something else than createScriptProperties ()'s object
static const OpaqueScriptProperties* get_creator (JSContext* ctx, JSValueConst this_val) {
    const auto* engine = static_cast<ScriptEngine*> (JS_GetContextOpaque (ctx));
    return static_cast<OpaqueScriptProperties*> (JS_GetOpaque2 (ctx, this_val, engine->getPropertiesCreatorClassId ()));
}

JSValue scriptpropertiescreator_add (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    // the scene's values are in the DynamicValue; only the default is kept, a combo without one starts on its
    // first option
    const auto* container = get_creator (ctx, this_val);
    if (container == nullptr) {
	return JS_EXCEPTION;
    }
    if (argc > 0 && JS_IsObject (argv[0])) {
	JSValue value = JS_GetPropertyStr (ctx, argv[0], "value");
	if (JSValue options = JS_GetPropertyStr (ctx, argv[0], "options"); JS_IsUndefined (value) && JS_IsObject (options)) {
	    JSValue first = JS_GetPropertyUint32 (ctx, options, 0);
	    value = JS_IsObject (first) ? JS_GetPropertyStr (ctx, first, "value") : JS_UNDEFINED;
	    JS_FreeValue (ctx, first);
	    JS_FreeValue (ctx, options);
	} else {
	    JS_FreeValue (ctx, options);
	}
	JSValue name = JS_GetPropertyStr (ctx, argv[0], "name");
	JSAtom atom = JS_ValueToAtom (ctx, name);
	JS_FreeValue (ctx, name);
	if (JS_IsUndefined (value)) {
	    JS_FreeValue (ctx, value);
	} else {
	    JS_SetProperty (ctx, container->defaults, atom, value);
	}
	JS_FreeAtom (ctx, atom);
    }
    // a returned value is owned by the caller: without the extra reference every chained call freed the
    // creator once more (a crash, once createScriptProperties actually returned one)
    return JS_DupValue (ctx, this_val);
}

JSValue scriptpropertiescreator_finish (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    const auto* container = get_creator (ctx, this_val);
    if (container == nullptr) {
	return JS_EXCEPTION;
    }

    // get all the properties and set the right values
    const auto* module = container->object.getEngine ().getRunningModule ();

    if (module == nullptr) {
	return JS_UNDEFINED;
    }

    // create a new object based off the properties in the dynamic value and call it a day
    JSValue result = JS_NewObjectClass (ctx, container->object.getPropertiesClassId ());
    JS_SetOpaque (
	result,
	new OpaqueScriptPropertiesInstance { .object = container->object,
					     .module = *module,
					     .defaults = JS_DupValue (ctx, container->defaults) }
    );

    return result;
}

void scriptpropertiescreator_finalizer (JSRuntime* rt, JSValueConst val) {
    JSClassID classId = 0;

    const auto* container = static_cast<OpaqueScriptProperties*> (JS_GetAnyOpaque (val, &classId));
    if (container != nullptr) {
	JS_FreeValueRT (rt, container->defaults);
    }
    delete container;
}

void scriptproperties_finalizer (JSRuntime* rt, JSValueConst val) {
    JSClassID classId = 0;

    const auto* container = static_cast<OpaqueScriptPropertiesInstance*> (JS_GetAnyOpaque (val, &classId));
    if (container != nullptr) {
	JS_FreeValueRT (rt, container->defaults);
    }
    delete container;
}

JSValue
scriptpropertiescreator_create (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic) {
    const auto instance = scriptPropertiesObjectInstances.find (magic);

    if (instance == scriptPropertiesObjectInstances.end ()) {
	return JS_UNDEFINED;
    }

    JSValue creator = JS_NewObjectClass (ctx, instance->second.getCreatorClassId ());

    // setup the current script properties creator
    JS_SetOpaque (creator, new OpaqueScriptProperties { .object = instance->second, .defaults = JS_NewObject (ctx) });

    return creator;
}

ScriptPropertiesObject::ScriptPropertiesObject (ScriptEngine& engine, Render::Wallpapers::CScene& scene) :
    m_scene (scene), m_engine (engine), m_instanceId (++ScriptPropertiesObjectInstanceId), m_creatorClassId (0),
    m_propertiesClassId (0) {
    scriptPropertiesObjectInstances.emplace (this->m_instanceId, *this);

    this->m_exoticMethods = {
	.get_property = scriptproperties_property_get,
	.set_property = scriptproperties_property_set,
    };
    this->m_creatorDefinition = {
	.class_name = "IScriptPropertiesCreator",
	.finalizer = scriptpropertiescreator_finalizer,
    };
    JS_NewClassID (this->m_engine.getRuntime (), &this->m_creatorClassId);
    JS_NewClass (this->m_engine.getRuntime (), this->m_creatorClassId, &this->m_creatorDefinition);
    this->m_creatorPrototype = JS_NewObject (this->m_engine.getContext ());

    this->m_propertiesDefinition = {
	.class_name = "IScriptProperties",
	.finalizer = scriptproperties_finalizer,
	.exotic = &this->m_exoticMethods,
    };
    JS_NewClassID (this->m_engine.getRuntime (), &this->m_propertiesClassId);
    JS_NewClass (this->m_engine.getRuntime (), this->m_propertiesClassId, &this->m_propertiesDefinition);
    this->m_propertiesPrototype = JS_NewObject (this->m_engine.getContext ());

    JS_DupValue (this->m_engine.getContext (), this->m_propertiesPrototype);
    JS_DupValue (this->m_engine.getContext (), this->m_creatorPrototype);

    // set properties
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_creatorPrototype, "addSlider",
	JS_NewCFunction (this->m_engine.getContext (), scriptpropertiescreator_add, "addSlider", 0), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_creatorPrototype, "addCheckbox",
	JS_NewCFunction (this->m_engine.getContext (), scriptpropertiescreator_add, "addCheckbox", 0),
	JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_creatorPrototype, "addText",
	JS_NewCFunction (this->m_engine.getContext (), scriptpropertiescreator_add, "addText", 0), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_creatorPrototype, "addCombo",
	JS_NewCFunction (this->m_engine.getContext (), scriptpropertiescreator_add, "addCombo", 0), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_creatorPrototype, "addColor",
	JS_NewCFunction (this->m_engine.getContext (), scriptpropertiescreator_add, "addColor", 0), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_creatorPrototype, "finish",
	JS_NewCFunction (this->m_engine.getContext (), scriptpropertiescreator_finish, "finish", 0), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_engine.getGlobalThis (), "createScriptProperties",
	JS_NewCFunctionMagic (
	    this->m_engine.getContext (), scriptpropertiescreator_create, "createScriptProperties", 0,
	    JS_CFUNC_generic_magic, m_instanceId
	),
	JS_PROP_ENUMERABLE
    );

    JS_SetClassProto (this->m_engine.getContext (), this->m_propertiesClassId, this->m_propertiesPrototype);
    JS_SetClassProto (this->m_engine.getContext (), this->m_creatorClassId, this->m_creatorPrototype);
}

ScriptPropertiesObject::~ScriptPropertiesObject () {
    JS_FreeValue (this->m_engine.getContext (), this->m_creatorPrototype);
    JS_FreeValue (this->m_engine.getContext (), this->m_propertiesPrototype);
}