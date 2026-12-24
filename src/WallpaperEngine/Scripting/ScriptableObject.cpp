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

const std::pair<const std::string, ScriptableObject::PropertyEntry>*
ScriptableObject::getPropertyBeside (const std::string& property, const std::string& name) const {
    const auto dot = property.rfind ("].");
    const auto it
	= this->m_properties.find ((dot == std::string::npos ? "" : property.substr (0, dot + 2)) + name);
    return it == this->m_properties.end () ? nullptr : &*it;
}

void ScriptableObject::registerProperty (const std::string& name, DynamicValue& value) {
    auto inserted = this->m_properties.emplace (
	name, PropertyEntry { .key = name + "_" + std::to_string (this->getId ()), .value = value }
    );

    if (!inserted.second) {
	return;
    }

    // a timeline linked to another has no clock of its own in WE: it waits while its owner's "startpaused" does.
    // Only the owner carries the flag (3163060610's clock pill: a paused Radius, and a Size that grew without it)
    if (const auto& animation = value.getAnimation (); animation.has_value ()) {
	if (!animation->events.empty ()) {
	    this->getScene ().getScriptEngine ().ownTimeline (value, this->getId ());
	}
	const auto follow = [] (DynamicValue& child, const DynamicValue& owner) {
	    if (owner.getAnimation ().has_value () && owner.getAnimation ()->paused && child.getAnimation ().has_value ()) {
		DynamicValue::findAnimation (&child)->paused = true;
	    }
	};
	if (!animation->parent.empty ()) {
	    if (const auto* owner = this->getPropertyBeside (name, animation->parent); owner != nullptr) {
		follow (value, owner->second.value);
	    }
	}
	for (const auto& child : animation->children) {
	    if (const auto* linked = this->getPropertyBeside (name, child); linked != nullptr) {
		follow (linked->second.value, value);
	    }
	}
    }

    this->getScene ().getScriptEngine ().queueScript (inserted.first->second.key, inserted.first->second.value, *this);
}
