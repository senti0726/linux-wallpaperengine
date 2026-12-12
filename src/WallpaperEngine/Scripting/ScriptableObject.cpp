#include "ScriptableObject.h"

#include "ScriptEngine.h"
#include "WallpaperEngine/Data/Utils/ScopeGuard.h"

#include <ranges>

using namespace WallpaperEngine::Render;
using namespace WallpaperEngine::Scripting;

ScriptableObject::ScriptableObject (Wallpapers::CScene& scene, const Object& object) : CObject (scene, object) {
    // register common dynamic values
    this->registerProperty ("origin", *object.origin->value);
    // the depth resolveTransform spreads the layer by. Images and particles have a second copy (mouse parallax),
    // which follows this one: 3517697436's script sets the created audio bars to (0, 0), and they were all
    // drawn below the screen at the default depth 1
    if (object.baseParallaxDepth != nullptr) {
	DynamicValue& depth = *object.baseParallaxDepth->value;
	this->registerProperty ("parallaxDepth", depth);
	const UserSettingUniquePtr* copy = object.is<Image> () ? &object.as<Image> ()->parallaxDepth
	    : object.is<Particle> ()				? &object.as<Particle> ()->parallaxDepth
								: nullptr;
	if (copy != nullptr && *copy != nullptr) {
	    DynamicValue* target = &*(*copy)->value;
	    depth.listen ([target] (const DynamicValue& value, DynamicValue::UpdateSource source) {
		target->update (value, source);
	    });
	}
    }
    // images and particles keep their own scale/angles/visible (the copies the renderer reads) and register
    // them in their constructors. Registered here first, the group copies won and a property script drove a
    // value nothing draws: 3379048027's clock hand (280, angles script) never turned. Text and groups keep these
    if (!object.is<Image> () && !object.is<Particle> ()) {
	this->registerProperty ("scale", *object.groupScale->value);
	this->registerProperty ("angles", *object.groupAngles->value);
	this->registerProperty ("visible", *object.groupVisible->value);
    }
}

DynamicValue& ScriptableObject::getProperty (const std::string& name) {
    const auto it = this->m_properties.find (name);

    if (it == this->m_properties.end ()) {
	sLog.exception ("Property '" + name + "' not found on object '" + this->getObject ().name + "'");
    }

    return it->second.value;
}

const std::map<std::string, ScriptableObject::PropertyEntry>& ScriptableObject::getProperties () const {
    return this->m_properties;
}

void ScriptableObject::registerProperty (const std::string& name, DynamicValue& value) {
    auto inserted = this->m_properties.emplace (
	name, PropertyEntry { .key = name + "_" + std::to_string (this->getId ()), .value = value }
    );

    if (!inserted.second) {
	return;
    }

    this->getScene ().getScriptEngine ().queueScript (inserted.first->second.key, inserted.first->second.value, *this);
}
