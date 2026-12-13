#include "SceneObject.h"

#include <cmath>
#include <cstring>
#include <glm/trigonometric.hpp>
#include <sstream>

#include "Adapters/ScriptableObjectAdapter.h"
#include "ScriptEngine.h"
#include "ScriptableObject.h"
#include "WallpaperEngine/Assets/AssetLocator.h"
#include "WallpaperEngine/Data/JSON.h"
#include "WallpaperEngine/Data/Model/Project.h"
#include "WallpaperEngine/Data/Utils/ScopeGuard.h"
#include "WallpaperEngine/Render/Wallpapers/CScene.h"
#include "WallpaperEngine/Logging/Log.h"

using namespace WallpaperEngine::Scripting;

SceneObject* get_opaque (JSValueConst this_val) {
    JSClassID classId;
    return static_cast<SceneObject*> (JS_GetAnyOpaque (this_val, &classId));
}

JSValue get_bloom (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return JS_NewBool (ctx, container->getScene ().getScene ().camera.bloom.enabled->value->getBool ());
}

JSValue get_bloomstrength (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return JS_NewInt32 (ctx, container->getScene ().getScene ().camera.bloom.strength->value->getInt ());
}

JSValue get_bloomthreshold (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return JS_NewInt32 (ctx, container->getScene ().getScene ().camera.bloom.threshold->value->getInt ());
}

JSValue get_clearenabled (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return JS_NewBool (ctx, container->getScene ().getScene ().camera.bloom.enabled->value->getBool ());
}

JSValue get_clearcolor (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return container->getEngine ().getAdapters ().vec3->instantiate (
	*container->getScene ().getScene ().colors.clear->value
    );
}

JSValue get_ambientcolor (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return container->getEngine ().getAdapters ().vec3->instantiate (
	*container->getScene ().getScene ().colors.ambient->value
    );
}

JSValue get_skylightcolor (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return container->getEngine ().getAdapters ().vec3->instantiate (
	*container->getScene ().getScene ().colors.ambient->value
    );
}

JSValue get_fov (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return JS_NewFloat64 (ctx, container->getScene ().getScene ().camera.projection.fov->value->getFloat ());
}

JSValue get_nearz (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return JS_NewFloat64 (ctx, container->getScene ().getScene ().camera.projection.nearz->value->getFloat ());
}

JSValue get_farz (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return JS_NewFloat64 (ctx, container->getScene ().getScene ().camera.projection.farz->value->getFloat ());
}

JSValue get_camerafade (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return JS_NewBool (ctx, container->getScene ().getScene ().camera.fade->value->getBool ());
}

JSValue get_camerashake (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return JS_NewBool (ctx, container->getScene ().getScene ().camera.shake.enabled->value->getBool ());
}

JSValue get_camerashakespeed (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return JS_NewFloat64 (ctx, container->getScene ().getScene ().camera.shake.speed->value->getFloat ());
}

JSValue get_camerashakeamplitude (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return JS_NewFloat64 (ctx, container->getScene ().getScene ().camera.shake.amplitude->value->getFloat ());
}

JSValue get_camerashakeroughness (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return JS_NewFloat64 (ctx, container->getScene ().getScene ().camera.shake.roughness->value->getFloat ());
}

JSValue get_cameraparallax (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return JS_NewBool (ctx, container->getScene ().getScene ().camera.parallax.enabled->value->getBool ());
}

JSValue get_cameraparallaxamount (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return JS_NewFloat64 (ctx, container->getScene ().getScene ().camera.parallax.amount->value->getFloat ());
}

JSValue get_cameraparallaxdelay (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return JS_NewFloat64 (ctx, container->getScene ().getScene ().camera.parallax.delay->value->getFloat ());
}

JSValue get_cameraparallaxmouseinfluence (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);

    return JS_NewFloat64 (ctx, container->getScene ().getScene ().camera.parallax.mouseInfluence->value->getFloat ());
}

JSValue get_layer (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc != 1) {
	return JS_ThrowTypeError (ctx, "%s: bad call (fork)", __func__);
    }

    auto* container = get_opaque (this_val);

    JSValue layer = argv[0];

    if (JS_IsNumber (layer)) {
	int id = 0;

	JS_ToInt32 (ctx, &id, layer);

	auto* object = container->getScene ().getObject (id);

	if (object == nullptr) {
	    return JS_UNDEFINED;
	}

	if (!object->is<ScriptableObject> ()) {
	    return JS_UNDEFINED;
	}

	// TODO: REMOVE THIS CONST_CAST?
	return container->getEngine ().getAdapters ().object->instantiate (
	    const_cast<ScriptableObject&> (*object->as<ScriptableObject> ())
	);
    } else if (JS_IsString (layer)) {
	// find by name, this is harder
	const char* result = JS_ToCString (ctx, layer);

	if (result == nullptr) {
	    return JS_UNDEFINED;
	}

	ScopeGuard guard ([=] { JS_FreeCString (ctx, result); });

	for (auto object : container->getScene ().getObjectsByRenderOrder ()) {
	    if (object->getObject ().name != result) {
		continue;
	    }

	    if (!object->is<ScriptableObject> ()) {
		continue;
	    }

	    return container->getEngine ().getAdapters ().object->instantiate (*object->as<ScriptableObject> ());
	}
	// layers that aren't drawn (sound layers: 3804906814's BGM switch) are only in the id map
	for (auto& [id, object] : container->getScene ().getObjects ()) {
	    if (object->getObject ().name == result && object->is<ScriptableObject> ()
		&& !container->getScene ().isDestroyed (id)) {
		return container->getEngine ().getAdapters ().object->instantiate (
		    const_cast<ScriptableObject&> (*object->as<ScriptableObject> ())
		);
	    }
	}
    }

    // WE returns null for a name it doesn't know; throwing stopped the whole script
    return JS_NULL;
}

// thisScene.getAnimation (name): the first layer's timeline with that name (3444535389's "ckk")
JSValue get_animation (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);
    const char* name = argc > 0 ? JS_ToCString (ctx, argv[0]) : nullptr;
    JSValue result = JS_NULL;

    for (auto object : container->getScene ().getObjectsByRenderOrder ()) {
	if (name == nullptr || !JS_IsNull (result)) {
	    break;
	}
	if (object->is<ScriptableObject> ()) {
	    result = container->getEngine ().getAdapters ().object->animation (*object->as<ScriptableObject> (), nullptr, name);
	}
    }

    JS_FreeCString (ctx, name);
    return result;
}

// thisScene.enumerateLayers (): every layer in draw order. getLayerIndex (layer): its place in that list
JSValue enumerate_layers (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* container = get_opaque (this_val);
    JSValue result = JS_NewArray (ctx);
    uint32_t index = 0;

    for (auto object : container->getScene ().getObjectsByRenderOrder ()) {
	if (object->is<ScriptableObject> ()) {
	    JS_SetPropertyUint32 (
		ctx, result, index++,
		container->getEngine ().getAdapters ().object->instantiate (*object->as<ScriptableObject> ())
	    );
	}
    }

    return result;
}

// the layer a script names by layer object, name or id; nullptr when there is none
static WallpaperEngine::Scripting::ScriptableObject* resolve_layer (JSContext* ctx, JSValueConst this_val, JSValueConst value) {
    if (auto* layer = WallpaperEngine::Scripting::Adapters::ScriptableObjectAdapter::unwrap (value); layer != nullptr) {
	return layer;
    }
    if (!JS_IsNumber (value) && !JS_IsString (value)) {
	return nullptr;
    }
    JSValue found = get_layer (ctx, this_val, 1, &value);
    auto* layer = WallpaperEngine::Scripting::Adapters::ScriptableObjectAdapter::unwrap (found);
    JS_FreeValue (ctx, found);
    return layer;
}

static int layer_index (SceneObject* container, const WallpaperEngine::Scripting::ScriptableObject* layer) {
    int32_t index = 0;

    for (auto object : container->getScene ().getObjectsByRenderOrder ()) {
	if (!object->is<ScriptableObject> ()) {
	    continue;
	}
	if (layer != nullptr && object->as<ScriptableObject> () == layer) {
	    return index;
	}
	index++;
    }

    return -1;
}

JSValue get_layer_index (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    const auto* layer = argc > 0 ? resolve_layer (ctx, this_val, argv[0]) : nullptr;
    return JS_NewInt32 (ctx, layer_index (get_opaque (this_val), layer));
}

// a createLayer () configuration as scene.json data: vectors become "x y z" strings, asset handles their path.
// Angles in a vector are a layer's own (degrees), the scene's are radians
static WallpaperEngine::Data::JSON::JSON layer_config (JSContext* ctx, JSValueConst value, const std::string& key, int depth) {
    using WallpaperEngine::Data::JSON::JSON;

    if (JS_IsBool (value)) {
	return JS_ToBool (ctx, value) != 0;
    }
    if (JS_IsNumber (value)) {
	double number = 0.0;
	JS_ToFloat64 (ctx, &number, value);
	if (!std::isfinite (number)) {
	    return nullptr;
	}
	if (number == std::floor (number) && std::abs (number) < 1e9) {
	    return static_cast<std::int64_t> (number);
	}
	return number;
    }
    if (JS_IsString (value)) {
	const char* text = JS_ToCString (ctx, value);
	JSON result = std::string (text == nullptr ? "" : text);
	JS_FreeCString (ctx, text);
	return result;
    }
    if (!JS_IsObject (value) || JS_IsFunction (ctx, value) || depth > 16
	|| WallpaperEngine::Scripting::Adapters::ScriptableObjectAdapter::unwrap (value) != nullptr) {
	return nullptr;
    }
    if (JS_IsArray (value)) {
	JSON result = JSON::array ();
	JSValue length = JS_GetPropertyStr (ctx, value, "length");
	int32_t count = 0;
	JS_ToInt32 (ctx, &count, length);
	JS_FreeValue (ctx, length);
	for (int32_t i = 0; i < count; i++) {
	    JSValue entry = JS_GetPropertyUint32 (ctx, value, static_cast<uint32_t> (i));
	    result.push_back (layer_config (ctx, entry, "", depth + 1));
	    JS_FreeValue (ctx, entry);
	}
	return result;
    }

    std::ostringstream vector;
    int components = 0;
    for (const char* name : { "x", "y", "z", "w" }) {
	JSValue component = JS_GetPropertyStr (ctx, value, name);
	double number = 0.0;
	const bool present = JS_IsNumber (component) && JS_ToFloat64 (ctx, &number, component) == 0;
	JS_FreeValue (ctx, component);
	if (!present) {
	    break;
	}
	if (key == "angles") {
	    number = glm::radians (number);
	}
	vector << (components++ > 0 ? " " : "") << number;
    }
    if (components >= 2) {
	return vector.str ();
    }

    JSValue path = JS_GetPropertyStr (ctx, value, "file");
    const bool asset = JS_IsString (path) && key != "effects" && depth <= 1;
    JSON result = asset ? layer_config (ctx, path, "", depth + 1) : JSON::object ();
    JS_FreeValue (ctx, path);
    if (asset) {
	return result;
    }

    JSPropertyEnum* properties = nullptr;
    uint32_t count = 0;
    if (JS_GetOwnPropertyNames (ctx, &properties, &count, value, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
	for (uint32_t i = 0; i < count; i++) {
	    const char* name = JS_AtomToCString (ctx, properties[i].atom);
	    JSValue entry = JS_GetProperty (ctx, value, properties[i].atom);
	    if (name != nullptr) {
		if (JSON converted = layer_config (ctx, entry, name, depth + 1); !converted.is_null ()) {
		    result[name] = std::move (converted);
		}
	    }
	    JS_FreeValue (ctx, entry);
	    JS_FreeCString (ctx, name);
	}
	JS_FreePropertyEnum (ctx, properties, count);
    }
    return result;
}

// a Workshop script names its files as in its own package; a wallpaper that uses it keeps them under workshop/ID:
// 3118949804's visualizer asks for models/full-pixel.json, packed as models/workshop/3007895627/full-pixel.json
static std::string script_asset (SceneObject* container, const std::string& path) {
    const auto& assets = *container->getScene ().getScene ().project.assetLocator;
    const auto exists = [&assets] (const std::string& file) {
	try {
	    return assets.read (file) != nullptr;
	} catch (const std::exception&) {
	    return false;
	}
    };
    const auto folder = path.find ('/');
    const auto* module = container->getEngine ().getRunningModule ();
    if (path.empty () || folder == std::string::npos || module == nullptr || !JS_IsObject (module->module)
	|| exists (path)) {
	return path;
    }
    JSContext* ctx = container->getEngine ().getContext ();
    JSValue property = JS_GetPropertyStr (ctx, module->module, "__workshopId");
    const char* id = JS_IsString (property) ? JS_ToCString (ctx, property) : nullptr;
    const std::string own
	= id == nullptr ? path : path.substr (0, folder) + "/workshop/" + id + path.substr (folder);
    JS_FreeCString (ctx, id);
    JS_FreeValue (ctx, property);
    return exists (own) ? own : path;
}

// thisScene.createLayer (path, asset or configuration, index): 3118949804's and ten other scenes' audio bars are 63
// copies of one small image; 2983846453's clock draws its shadow as a second text
JSValue create_layer (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    using WallpaperEngine::Data::JSON::JSON;

    auto* container = get_opaque (this_val);
    JSON config = argc > 0 ? layer_config (ctx, argv[0], "", 0) : JSON ();

    if (config.is_null ()) {
	config = "models/util/solidlayer.json";
    }
    if (config.is_string ()) {
	const auto path = config.get<std::string> ();
	config = JSON::object ();
	config[path.starts_with ("particles/") ? "particle" : path.ends_with (".mdl") ? "model" : "image"] = path;
    }
    if (!config.is_object ()) {
	return JS_NULL;
    }
    for (const char* key : { "image", "particle", "model", "font" }) {
	if (const auto path = config.find (key); path != config.end () && path->is_string ()) {
	    *path = script_asset (container, path->get<std::string> ());
	}
    }

    std::optional<int> index;
    if (argc > 1 && JS_IsNumber (argv[1])) {
	int32_t place = 0;
	JS_ToInt32 (ctx, &place, argv[1]);
	index = place;
    } else if (argc > 1 && JS_IsString (argv[1])) {
	// IScene.BEFORE / IScene.AFTER: next to thisLayer
	const char* side = JS_ToCString (ctx, argv[1]);
	const bool after = side != nullptr && strcmp (side, "after") == 0;
	JS_FreeCString (ctx, side);
	JSValue layer = JS_GetPropertyStr (ctx, container->getEngine ().getGlobalThis (), "thisLayer");
	const int own
	    = layer_index (container, WallpaperEngine::Scripting::Adapters::ScriptableObjectAdapter::unwrap (layer));
	JS_FreeValue (ctx, layer);
	if (own < 0) {
	    return JS_NULL;
	}
	index = own + (after ? 1 : 0);
    }

    auto* created = container->getScene ().createLayer (std::move (config), index);
    if (created == nullptr || !created->is<ScriptableObject> ()) {
	return JS_NULL;
    }
    return container->getEngine ().getAdapters ().object->instantiate (*created->as<ScriptableObject> ());
}

JSValue sort_layer (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    int32_t index = 0;
    const auto* layer = argc > 1 ? resolve_layer (ctx, this_val, argv[0]) : nullptr;
    if (layer == nullptr || JS_ToInt32 (ctx, &index, argv[1]) != 0) {
	return JS_FALSE;
    }
    return JS_NewBool (ctx, get_opaque (this_val)->getScene ().sortLayer (*layer, index));
}

JSValue destroy_layer (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    const auto* layer = argc > 0 ? resolve_layer (ctx, this_val, argv[0]) : nullptr;
    if (layer == nullptr) {
	return JS_FALSE;
    }
    get_opaque (this_val)->getScene ().destroyLayer (*layer);
    return JS_TRUE;
}

// thisScene.getInitialLayerConfig (layer): its scene.json entry, which scripts hand back to createLayer (3047405322's
// player bars)
JSValue get_initial_layer_config (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    const auto* layer = argc > 0 ? resolve_layer (ctx, this_val, argv[0]) : nullptr;
    if (layer == nullptr || layer->getObject ().initialConfig.empty ()) {
	return JS_NULL;
    }
    const auto& config = layer->getObject ().initialConfig;
    JSValue result = JS_ParseJSON (ctx, config.c_str (), config.size (), "<layer-config>");
    if (JS_IsException (result)) {
	JS_FreeValue (ctx, JS_GetException (ctx));
	return JS_NULL;
    }
    return result;
}

// thisScene.getCameraTransforms / setCameraTransforms: the static camera {eye, center, up, zoom} as a plain object. The
// Workshop's "3D Camera" script (3047596375) moves it every frame. A flat scene only uses the zoom: its eye is ignored
JSValue get_camera_transforms (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto& scene = get_opaque (this_val)->getScene ();
    const auto& camera = scene.getCamera ();
    const auto vector = [&] (const glm::vec3& v) {
	JSValue result = scene.getScriptEngine ().getAdapters ().vec3->instantiate ();
	JS_SetPropertyStr (ctx, result, "x", JS_NewFloat64 (ctx, v.x));
	JS_SetPropertyStr (ctx, result, "y", JS_NewFloat64 (ctx, v.y));
	JS_SetPropertyStr (ctx, result, "z", JS_NewFloat64 (ctx, v.z));
	return result;
    };
    JSValue result = JS_NewObject (ctx);
    JS_SetPropertyStr (ctx, result, "eye", vector (camera.getStaticView ().eye));
    JS_SetPropertyStr (ctx, result, "center", vector (camera.getStaticView ().center));
    JS_SetPropertyStr (ctx, result, "up", vector (camera.getStaticView ().up));
    JS_SetPropertyStr (
	ctx, result, "zoom", JS_NewFloat64 (ctx, scene.getScene ().camera.projection.zoom->value->getFloat ())
    );
    return result;
}

JSValue set_camera_transforms (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1 || !JS_IsObject (argv[0])) {
	return JS_FALSE;
    }

    auto& scene = get_opaque (this_val)->getScene ();
    auto view = scene.getCamera ().getStaticView ();
    // a part that is missing or not a finite number keeps its value
    const auto number = [&] (JSValueConst object, const char* name, float& out) {
	JSValue property = JS_GetPropertyStr (ctx, object, name);
	double value = 0.0;
	if (JS_IsNumber (property) && JS_ToFloat64 (ctx, &value, property) == 0 && std::isfinite (value)) {
	    out = static_cast<float> (value);
	}
	JS_FreeValue (ctx, property);
    };
    const auto vector = [&] (const char* name, glm::vec3& out) {
	JSValue property = JS_GetPropertyStr (ctx, argv[0], name);
	if (JS_IsObject (property)) {
	    number (property, "x", out.x);
	    number (property, "y", out.y);
	    number (property, "z", out.z);
	}
	JS_FreeValue (ctx, property);
    };
    vector ("eye", view.eye);
    vector ("center", view.center);
    vector ("up", view.up);
    scene.getCamera ().setStaticView (view);

    const auto& zoom = scene.getScene ().camera.projection.zoom->value;
    float value = zoom->getFloat ();
    const float before = value;
    number (argv[0], "zoom", value);
    if (value != before) {
	zoom->update (value, WallpaperEngine::Data::Model::DynamicValue::UpdateSource::Script);
    }
    return JS_TRUE;
}

JSValue scene_set_value (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return JS_ThrowTypeError (ctx, "%s: bad call (fork)", __func__); }

SceneObject::SceneObject (ScriptEngine& engine, Render::Wallpapers::CScene& scene) :
    m_scene (scene), m_engine (engine), m_classId (0) {
    this->m_definition = { .class_name = "IScene" };
    JS_NewClassID (this->m_engine.getRuntime (), &this->m_classId);
    JS_NewClass (this->m_engine.getRuntime (), this->m_classId, &this->m_definition);
    this->m_instance = JS_NewObjectClass (this->m_engine.getContext (), this->m_classId);

    JS_DupValue (this->m_engine.getContext (), this->m_instance);

    // set properties
    JS_SetOpaque (this->m_instance, this);
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "bloom"),
	JS_NewCFunction (this->m_engine.getContext (), get_bloom, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "bloomstrength"),
	JS_NewCFunction (this->m_engine.getContext (), get_bloomstrength, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "bloomthreshold"),
	JS_NewCFunction (this->m_engine.getContext (), get_bloomthreshold, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "clearenabled"),
	JS_NewCFunction (this->m_engine.getContext (), get_clearenabled, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "clearcolor"),
	JS_NewCFunction (this->m_engine.getContext (), get_clearcolor, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "ambientcolor"),
	JS_NewCFunction (this->m_engine.getContext (), get_ambientcolor, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "skylightcolor"),
	JS_NewCFunction (this->m_engine.getContext (), get_skylightcolor, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "fov"),
	JS_NewCFunction (this->m_engine.getContext (), get_fov, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "nearz"),
	JS_NewCFunction (this->m_engine.getContext (), get_nearz, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "farz"),
	JS_NewCFunction (this->m_engine.getContext (), get_farz, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "camerafade"),
	JS_NewCFunction (this->m_engine.getContext (), get_camerafade, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "camerashake"),
	JS_NewCFunction (this->m_engine.getContext (), get_camerashake, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "camerashakespeed"),
	JS_NewCFunction (this->m_engine.getContext (), get_camerashakespeed, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance,
	JS_NewAtom (this->m_engine.getContext (), "camerashakeamplitude"),
	JS_NewCFunction (this->m_engine.getContext (), get_camerashakeamplitude, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance,
	JS_NewAtom (this->m_engine.getContext (), "camerashakeroughness"),
	JS_NewCFunction (this->m_engine.getContext (), get_camerashakeroughness, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "cameraparallax"),
	JS_NewCFunction (this->m_engine.getContext (), get_cameraparallax, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance,
	JS_NewAtom (this->m_engine.getContext (), "cameraparallaxamount"),
	JS_NewCFunction (this->m_engine.getContext (), get_cameraparallaxamount, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance,
	JS_NewAtom (this->m_engine.getContext (), "cameraparallaxdelay"),
	JS_NewCFunction (this->m_engine.getContext (), get_cameraparallaxdelay, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance,
	JS_NewAtom (this->m_engine.getContext (), "cameraparallaxmouseinfluence"),
	JS_NewCFunction (this->m_engine.getContext (), get_cameraparallaxmouseinfluence, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), scene_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_instance, "getLayer",
	JS_NewCFunction (this->m_engine.getContext (), get_layer, "getLayer", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_instance, "getAnimation",
	JS_NewCFunction (this->m_engine.getContext (), get_animation, "getAnimation", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_instance, "enumerateLayers",
	JS_NewCFunction (this->m_engine.getContext (), enumerate_layers, "enumerateLayers", 0), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_instance, "getLayerIndex",
	JS_NewCFunction (this->m_engine.getContext (), get_layer_index, "getLayerIndex", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_instance, "createLayer",
	JS_NewCFunction (this->m_engine.getContext (), create_layer, "createLayer", 2), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_instance, "sortLayer",
	JS_NewCFunction (this->m_engine.getContext (), sort_layer, "sortLayer", 2), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_instance, "destroyLayer",
	JS_NewCFunction (this->m_engine.getContext (), destroy_layer, "destroyLayer", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_instance, "getInitialLayerConfig",
	JS_NewCFunction (this->m_engine.getContext (), get_initial_layer_config, "getInitialLayerConfig", 1),
	JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_instance, "getCameraTransforms",
	JS_NewCFunction (this->m_engine.getContext (), get_camera_transforms, "getCameraTransforms", 0),
	JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyValueStr (
	this->m_engine.getContext (), this->m_instance, "setCameraTransforms",
	JS_NewCFunction (this->m_engine.getContext (), set_camera_transforms, "setCameraTransforms", 1),
	JS_PROP_ENUMERABLE
    );
    // TODO: ADD REST OF THE METHODS
}

SceneObject::~SceneObject () { JS_FreeValue (this->m_engine.getContext (), this->m_instance); }