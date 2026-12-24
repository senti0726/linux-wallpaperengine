#pragma once

#include "ObjectAdapter.h"

#include <map>

namespace WallpaperEngine::Scripting::Adapters {
class ScriptableObjectAdapter : public ObjectAdapter {
public:
    explicit ScriptableObjectAdapter (ScriptEngine& engine, std::string name);
    ~ScriptableObjectAdapter () override;

    /** the layer behind a JS layer object, or nullptr when the value isn't one */
    static ScriptableObject* unwrap (JSValueConst value);

    JSValue instantiate (ScriptableObject& object) override;
    /** frees the cached JS object of a layer being deleted (ScriptEngine::forgetObject) */
    void forget (ScriptableObject& object);
    JSValue instantiate (Data::Model::DynamicValue& value) override;
    /** WE's IAnimation for a layer's timeline: the one named `name` (or on that property), or without a name the one
     * on `bound`. null when the layer has none. `prefix` limits it to the properties that start with it */
    JSValue animation (
	const ScriptableObject& object, const Data::Model::DynamicValue* bound, const char* name, const std::string& prefix = ""
    );

private:
    JSClassExoticMethods m_exoticMethods;
    std::string m_name;
    /** one JS object per layer: `getLayer (n) === getLayer (n)`, and update () calling getLayer every frame
     * no longer builds (and leaks) a new object each time */
    std::map<ScriptableObject*, JSValue> m_instances;
};
}