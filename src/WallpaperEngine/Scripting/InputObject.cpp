#include "InputObject.h"

#include "EngineObject.h"
#include "ScriptEngine.h"
#include "WallpaperEngine/Render/Wallpapers/CScene.h"

using namespace WallpaperEngine::Scripting;

// nullptr with a pending TypeError when a getter is called on something else than `input`
static const InputObject* get_input (JSContext* ctx, JSValueConst this_val) {
    const auto* engine = static_cast<ScriptEngine*> (JS_GetContextOpaque (ctx));
    return static_cast<InputObject*> (JS_GetOpaque2 (ctx, this_val, engine->getInputClassId ()));
}

JSValue get_cursor_world_position (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    const auto* input = get_input (ctx, this_val);
    if (input == nullptr) {
	return JS_EXCEPTION;
    }

    // the cursor in scene units, y up (origins' space): it was always (0, 0, 0), the bottom-left corner, so
    // 3448290956's cursor-following head, eyeballs and mouth posed for a cursor in the corner, not at rest
    const auto* position = input->getScene ().getMousePositionNormalized ();
    JSValue result = input->getScene ().getScriptEngine ().getAdapters ().vec3->instantiate ();

    // a 3D scene: a point on the cursor's ray (WE's lib.sceneScript.d.ts), here where it leaves the far plane.
    // 3477054430's head steers by its distance to the cursor (100 units are neutral): the near plane leaves it
    // at rest and only a far point turns it as WE does. That it is exactly the far plane is not confirmed
    const auto& camera = input->getScene ().getCamera ();
    if (!camera.isOrthogonal ()) {
	// clip space is y down, the cursor y up
	const glm::vec4 point = glm::inverse (camera.getWorldViewProjection ())
	    * glm::vec4 (position->x * 2.0f - 1.0f, 1.0f - position->y * 2.0f, 1.0f, 1.0f);
	JS_SetPropertyStr (ctx, result, "x", JS_NewFloat64 (ctx, point.x / point.w));
	JS_SetPropertyStr (ctx, result, "y", JS_NewFloat64 (ctx, point.y / point.w));
	JS_SetPropertyStr (ctx, result, "z", JS_NewFloat64 (ctx, point.z / point.w));
	return result;
    }

    JS_SetPropertyStr (ctx, result, "x", JS_NewFloat64 (ctx, position->x * input->getScene ().getWidth ()));
    JS_SetPropertyStr (ctx, result, "y", JS_NewFloat64 (ctx, position->y * input->getScene ().getHeight ()));
    JS_SetPropertyStr (ctx, result, "z", JS_NewFloat64 (ctx, 0.0));

    return result;
}

JSValue get_cursor_screen_position (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    const auto* input = get_input (ctx, this_val);
    if (input == nullptr) {
	return JS_EXCEPTION;
    }
    auto position = input->getScene ().getMousePositionNormalized ();

    JSValue result = input->getScene ().getScriptEngine ().getAdapters ().vec2->instantiate ();

    // pixels from the output's top-left, y down, in engine.screenResolution's range (WE's lib.sceneScript.d.ts);
    // it was 0..1 with y up. The normalized position is in scene space: undo the output's crop of the scene
    const auto uvs = input->getScene ().getState ().getTextureUVs ();
    const auto& output = input->getScene ().getContext ().getOutput ();
    const double spanX = uvs.uend - uvs.ustart;
    const double spanY = uvs.vend - uvs.vstart;
    const double x = spanX != 0.0 ? (position->x - uvs.ustart) / spanX : position->x;
    const double y = spanY != 0.0 ? (position->y - uvs.vstart) / spanY : position->y;

    JS_SetPropertyStr (ctx, result, "x", JS_NewFloat64 (ctx, x * output.getFullWidth ()));
    JS_SetPropertyStr (ctx, result, "y", JS_NewFloat64 (ctx, (1.0 - y) * output.getFullHeight ()));

    return result;
}

JSValue get_cursor_left_down (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    // TODO: IMPLEMENT THIS
    return JS_NewBool (ctx, false);
}

JSValue input_set_value (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return JS_ThrowTypeError (ctx, "%s: bad call (fork)", __func__); }

InputObject::InputObject (ScriptEngine& engine, Render::Wallpapers::CScene& scene) :
    m_scene (scene), m_engine (engine), m_classId (0) {
    this->m_definition = { .class_name = "IInput" };
    JS_NewClassID (this->m_engine.getRuntime (), &this->m_classId);
    JS_NewClass (this->m_engine.getRuntime (), this->m_classId, &this->m_definition);
    this->m_instance = JS_NewObjectClass (this->m_engine.getContext (), this->m_classId);

    JS_DupValue (this->m_engine.getContext (), this->m_instance);

    // set properties
    JS_SetOpaque (this->m_instance, this);
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance,
	JS_NewAtom (this->m_engine.getContext (), "cursorWorldPosition"),
	JS_NewCFunction (this->m_engine.getContext (), get_cursor_world_position, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), input_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance,
	JS_NewAtom (this->m_engine.getContext (), "cursorScreenPosition"),
	JS_NewCFunction (this->m_engine.getContext (), get_cursor_screen_position, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), input_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
    JS_DefinePropertyGetSet (
	this->m_engine.getContext (), this->m_instance, JS_NewAtom (this->m_engine.getContext (), "cursorLeftDown"),
	JS_NewCFunction (this->m_engine.getContext (), get_cursor_left_down, "get", 0),
	JS_NewCFunction (this->m_engine.getContext (), input_set_value, "set", 1), JS_PROP_ENUMERABLE
    );
}
InputObject::~InputObject () { JS_FreeValue (this->m_engine.getContext (), this->m_instance); }