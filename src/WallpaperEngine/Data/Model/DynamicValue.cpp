#include "DynamicValue.h"
#include "Property.h"
#include "UserSetting.h"

#include "WallpaperEngine/Data/Utils/ScopeGuard.h"
#include "WallpaperEngine/Logging/Log.h"
#include "WallpaperEngine/Scripting/ScriptEngine.h"

using namespace WallpaperEngine::Data::Model;

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>
#include <utility>

namespace {
// every value with a timeline animation; values live as long as the scene data that owns them
std::vector<DynamicValue*>& animatedValues () {
    static std::vector<DynamicValue*> values;
    return values;
}

// every value bound to a user property, in the order they were parsed
std::vector<DynamicValue*>& boundValues () {
    static std::vector<DynamicValue*> values;
    return values;
}

bool belongsTo (const DynamicValue* property, const Properties& properties) {
    return std::ranges::any_of (properties, [property] (const auto& entry) { return entry.second.get () == property; });
}

std::vector<AnimationListener*>& animationListeners () {
    static std::vector<AnimationListener*> listeners;
    return listeners;
}

/** the scene time of the last tickAnimations (): what a script's play () counts from */
double animationNow = 0.0;

float bezierAt (const TimelineKey& a, const TimelineKey& b, float frame) {
    const float span = b.frame - a.frame;
    if (span <= 0.0f) {
	return b.value;
    }
    // WE's rule (wallpaper64 timeline sampler, 2026-11-20): cubic bezier through the handles, solved
    // for x = frame; handle x is a fraction of HALF the gap between the two keys (unclamped, authors
    // store [-1, 1]: x = +-1 puts both handles on the midpoint), handle y a plain value offset; a
    // disabled handle is a zero offset (both disabled = straight line)
    const float half = 0.5f * span;
    const glm::vec2 p0 { a.frame, a.value };
    const glm::vec2 p3 { b.frame, b.value };
    const glm::vec2 p1 = a.frontEnabled ? glm::vec2 { p0.x + a.front.x * half, p0.y + a.front.y } : p0;
    const glm::vec2 p2 = b.backEnabled ? glm::vec2 { p3.x + b.back.x * half, p3.y + b.back.y } : p3;
    auto at = [&] (float t) {
	const float u = 1.0f - t;
	return u * u * u * p0 + 3.0f * u * u * t * p1 + 3.0f * u * t * t * p2 + t * t * t * p3;
    };
    float lo = 0.0f, hi = 1.0f;
    for (int i = 0; i < 30; i++) {
	const float mid = 0.5f * (lo + hi);
	if (at (mid).x < frame) lo = mid; else hi = mid;
    }
    return at (0.5f * (lo + hi)).y;
}
} // namespace

float TimelineAnimation::sample (size_t c, float frame) const {
    const auto& keys = this->channels[c];
    if (keys.empty ()) {
	return 0.0f;
    }
    if (keys.size () == 1) {
	return keys.front ().value;
    }
    if (frame <= keys.front ().frame) {
	// WE holds the first key's value before it (no backwards wrap)
	return keys.front ().value;
    }
    if (frame >= keys.back ().frame) {
	if (!this->wrapLoop || this->length <= 0.0f) {
	    return keys.back ().value;
	}
	// WE appends a key at frame = length with the first key's value, its back handle the mirror
	// of the first key's front handle
	TimelineKey first = keys.front ();
	first.frame = this->length;
	first.backEnabled = first.frontEnabled;
	first.back = -first.front;
	return bezierAt (keys.back (), first, frame);
    }
    const auto next = std::upper_bound (
	keys.begin (), keys.end (), frame, [] (float f, const TimelineKey& k) { return f < k.frame; }
    );
    return bezierAt (*(next - 1), *next, frame);
}

double TimelineAnimation::getPosition () const {
    return this->isPlaying () ? this->position + (animationNow - this->since) * this->rate : this->position;
}

float TimelineAnimation::getFrame () const {
    const auto frame = static_cast<float> (this->getPosition () * this->fps);
    if (this->length <= 0.0f) {
	return frame;
    }
    // a negative rate runs backwards through the same loop
    const auto wrap = [] (float value, float by) {
	const float m = std::fmod (value, by);
	return m < 0.0f ? m + by : m;
    };
    switch (this->mode) {
	case Mirror: {
	    const float m = wrap (frame, 2.0f * this->length);
	    return m > this->length ? 2.0f * this->length - m : m;
	}
	case Single: return std::clamp (frame, 0.0f, this->length);
	default: return wrap (frame, this->length);
    }
}

void TimelineAnimation::play () {
    if (this->isPlaying ()) {
	return;
    }
    if (this->ended) {
	this->position = this->ticked = 0.0;
    }
    this->paused = this->ended = false;
    this->since = animationNow;
}

void TimelineAnimation::pause () {
    this->position = this->getPosition ();
    this->paused = true;
}

void TimelineAnimation::stop () {
    this->position = this->ticked = 0.0;
    this->paused = true;
    this->ended = false;
}

void TimelineAnimation::setFrame (float frame) {
    // an ended one shows the new frame and stays ended: play () then starts over, as WE's
    this->position = this->fps > 0.0f ? std::clamp (frame, 0.0f, this->length) / this->fps : 0.0;
    this->ticked = this->position;
    this->since = animationNow;
}

void TimelineAnimation::setRate (double newRate) {
    this->position = this->getPosition ();
    this->since = animationNow;
    this->rate = newRate;
}

std::vector<AnimationEvent> WallpaperEngine::Data::Model::crossedEvents (
    const std::vector<AnimationEvent>& events, const double from, const double to, const double length,
    const TimelineAnimation::Mode mode, const bool ended
) {
    if (events.empty () || length <= 0.0 || (from == to && !ended)) {
	return {};
    }

    const bool backwards = to < from;
    const auto passed = [&] (const double at) {
	// an ended one stands on its end only to within rounding
	const double reach = ended ? 1e-4 : 0.0;
	return backwards ? at <= from && (at > to || (ended && at >= to - reach))
			 : at >= from && (at < to || (ended && at <= to + reach));
    };

    // in unwrapped frames every pass of the loop holds each event once, a mirror's there-and-back twice
    const double period = mode == TimelineAnimation::Mirror ? length * 2.0 : length;
    double first = 0.0, last = 0.0;
    if (mode != TimelineAnimation::Single) {
	first = std::floor (std::min (from, to) / period) - 1.0;
	last = std::floor (std::max (from, to) / period);
	// a clock that jumped far doesn't call a script thousands of times
	first = std::max (first, last - 16.0);
	// one that starts at 0 hasn't come round from the end (measured in 2.9.23)
	if (from == 0.0 && !backwards) {
	    first = std::max (0.0, last - 16.0);
	}
    }
    // far out, a pass more or less is lost in rounding (a broken file's rate) and the loop below would not end
    if (!(std::abs (first) < 1e9 && std::abs (last) < 1e9)) {
	return {};
    }

    std::vector<std::pair<double, const AnimationEvent*>> found;
    for (double pass = first; pass <= last; pass++) {
	for (const auto& event : events) {
	    const double frame = event.frame;
	    if (frame < 0.0 || frame > length) {
		continue;
	    }
	    if (const double at = pass * period + frame; passed (at)) {
		found.emplace_back (at, &event);
	    }
	    // a turning point is met once
	    if (const double at = (pass + 1.0) * period - frame;
		mode == TimelineAnimation::Mirror && frame > 0.0 && frame < length && passed (at)) {
		found.emplace_back (at, &event);
	    }
	}
    }
    std::ranges::stable_sort (found, [backwards] (const auto& a, const auto& b) {
	return backwards ? a.first > b.first : a.first < b.first;
    });

    std::vector<AnimationEvent> result;
    for (const auto& [at, event] : found) {
	result.push_back (*event);
    }
    return result;
}

TimelineAnimation* DynamicValue::findAnimation (const DynamicValue* value) {
    const auto& values = animatedValues ();
    const auto found = std::find (values.begin (), values.end (), value);
    return found == values.end () ? nullptr : &*(*found)->m_animation;
}

void DynamicValue::setAnimation (const TimelineAnimation& animation) {
    if (!this->m_animation.has_value ()) {
	animatedValues ().push_back (this);
    }
    this->m_animation = animation;
    this->m_animation->since = animationNow;
    switch (this->getType ()) {
	case Vec2: this->m_animation->base = glm::vec4 (this->getVec2 (), 0.0f, 0.0f); break;
	case Vec3: this->m_animation->base = glm::vec4 (this->getVec3 (), 0.0f); break;
	case Vec4: this->m_animation->base = this->getVec4 (); break;
	case Float: this->m_animation->base = glm::vec4 (this->getFloat (), 0.0f, 0.0f, 0.0f); break;
	default: break;
    }
}

const std::optional<TimelineAnimation>& DynamicValue::getAnimation () const { return this->m_animation; }

void DynamicValue::addAnimationListener (AnimationListener& listener) { animationListeners ().push_back (&listener); }

void DynamicValue::removeAnimationListener (AnimationListener& listener) { std::erase (animationListeners (), &listener); }

void DynamicValue::tickAnimations (double time) {
    const auto listeners = animationListeners ();
    for (auto* listener : listeners) {
	listener->animationsTicking ();
    }

    animationNow = time;
    // a copy: an event's handler can create and destroy layers, and their values with them
    const auto values = animatedValues ();
    bool handled = false;
    for (DynamicValue* value : values) {
	if (handled && findAnimation (value) == nullptr) {
	    continue;
	}
	auto& anim = *value->m_animation;
	if (anim.channels.empty ()) {
	    continue;
	}
	bool ended = false;
	if (anim.mode == TimelineAnimation::Single && anim.length > 0.0f && anim.fps > 0.0f && anim.isPlaying ()) {
	    const double end = anim.length / anim.fps;
	    const double position = anim.getPosition ();
	    if (anim.rate < 0.0 ? position <= 0.0 : position >= end) {
		anim.position = anim.rate < 0.0 ? 0.0 : end;
		anim.ended = ended = true;
	    }
	}
	const float frame = anim.getFrame ();

	auto vec = [&] (int n) {
	    glm::vec4 v = anim.base;
	    for (size_t ch = 0; ch < std::min<size_t> (n, anim.channels.size ()); ch++)
		if (!anim.channels[ch].empty ())
		    v[ch] = (anim.relative ? anim.base[ch] : 0.0f) + anim.sample (ch, frame);
	    return v;
	};

	switch (value->getType ()) {
	    case Float:
	    case Int:
	    case Boolean:
	    case Null:
		value->update ((anim.relative ? anim.base.x : 0.0f) + anim.sample (0, frame), UpdateSource::Script);
		break;
	    case Vec2: value->update (glm::vec2 (vec (2)), UpdateSource::Script); break;
	    case Vec3: value->update (glm::vec3 (vec (3)), UpdateSource::Script); break;
	    case Vec4: value->update (vec (4), UpdateSource::Script); break;
	    case String: break;
	}

	// before the handlers: a setFrame () in one of them says where the clock goes on
	const double position = anim.getPosition ();
	const double before = std::exchange (anim.ticked, position);
	if (anim.events.empty () || !anim.parent.empty ()) {
	    continue;
	}
	for (const auto& event :
	     crossedEvents (anim.events, before * anim.fps, position * anim.fps, anim.length, anim.mode, ended)) {
	    for (auto* listener : listeners) {
		if (findAnimation (value) != nullptr) {
		    listener->animationEvent (*value, event);
		    handled = true;
		}
	    }
	}
    }
}

DynamicValue::DynamicValue (const DynamicValue& other) {
    this->DynamicValue::update (other, UpdateSource::Initialization);
}

DynamicValue::DynamicValue (const glm::vec4& value) {
    this->DynamicValue::update (value, UpdateSource::Initialization);
}

DynamicValue::DynamicValue (const glm::vec3& value) {
    this->DynamicValue::update (value, UpdateSource::Initialization);
}

DynamicValue::DynamicValue (const glm::vec2& value) {
    this->DynamicValue::update (value, UpdateSource::Initialization);
}

DynamicValue::DynamicValue (float value) { this->DynamicValue::update (value, UpdateSource::Initialization); }

DynamicValue::DynamicValue (int value) { this->DynamicValue::update (value, UpdateSource::Initialization); }

DynamicValue::DynamicValue (bool value) { this->DynamicValue::update (value, UpdateSource::Initialization); }

DynamicValue::DynamicValue (const std::string& value) {
    this->DynamicValue::update (value, UpdateSource::Initialization);
}

DynamicValue::DynamicValue (const Model::Color& value) {
    this->DynamicValue::update (value, UpdateSource::Initialization);
}

DynamicValue::~DynamicValue () {
    if (this->m_animation.has_value ()) {
	auto& values = animatedValues ();
	values.erase (std::remove (values.begin (), values.end (), this), values.end ());
    }
    if (this->m_property != nullptr) {
	std::erase (boundValues (), this);
    }
    // TODO: PROPERLY FIX THESE
    if (this->m_aliveFlag) {
	*this->m_aliveFlag = false;
    }
    this->disconnect ();
    this->m_listeners.clear ();
}

const glm::vec4& DynamicValue::getVec4 () const { return this->m_vec4; }

const glm::vec3& DynamicValue::getVec3 () const { return this->m_vec3; }

const glm::vec2& DynamicValue::getVec2 () const { return this->m_vec2; }

const float& DynamicValue::getFloat () const { return this->m_float; }

const int& DynamicValue::getInt () const { return this->m_int; }

const bool& DynamicValue::getBool () const { return this->m_bool; }

const std::string& DynamicValue::getString () const { return this->m_string; }

DynamicValue::UnderlyingType DynamicValue::getType () const { return this->m_type; }

std::string DynamicValue::toString () const {
    switch (this->m_type) {
	case UnderlyingType::Float:
	    return std::to_string (this->m_float);
	case UnderlyingType::Int:
	    return std::to_string (this->m_int);
	case UnderlyingType::Boolean:
	    return std::to_string (this->m_bool);
	case UnderlyingType::Vec2:
	    return std::to_string (this->m_vec2.x) + ", " + std::to_string (this->m_vec2.y);
	case UnderlyingType::Vec3:
	    return std::to_string (this->m_vec3.x) + ", " + std::to_string (this->m_vec3.y) + ", "
		+ std::to_string (this->m_vec3.z);
	case UnderlyingType::Vec4:
	    return std::to_string (this->m_vec4.x) + ", " + std::to_string (this->m_vec4.y) + ", "
		+ std::to_string (this->m_vec4.z) + ", " + std::to_string (this->m_vec4.w);
	case UnderlyingType::String:
	    return this->m_string;
	default:
	    return "Unknown conversion for dynamic value of type: " + std::to_string (static_cast<int> (this->m_type));
    }
}

void DynamicValue::update (const float newValue, UpdateSource source) {
    this->m_vec4 = glm::vec4 (newValue);
    this->m_vec3 = glm::vec3 (newValue);
    this->m_vec2 = glm::vec2 (newValue);
    this->m_float = newValue;
    this->m_int = static_cast<int> (newValue);
    this->m_bool = static_cast<int> (newValue) != 0;
    this->m_string = "";
    this->m_type = UnderlyingType::Float;

    this->propagate (source);
}

void DynamicValue::update (const int newValue, UpdateSource source) {
    this->m_vec4 = glm::vec4 (static_cast<float> (newValue));
    this->m_vec3 = glm::vec3 (static_cast<float> (newValue));
    this->m_vec2 = glm::vec2 (static_cast<float> (newValue));
    this->m_float = static_cast<float> (newValue);
    this->m_int = newValue;
    this->m_bool = newValue != 0;
    this->m_string = "";
    this->m_type = UnderlyingType::Int;

    this->propagate (source);
}

void DynamicValue::update (const bool newValue, UpdateSource source) {
    this->m_vec4 = glm::vec4 (newValue);
    this->m_vec3 = glm::vec3 (newValue);
    this->m_vec2 = glm::vec2 (newValue);
    this->m_float = newValue;
    this->m_int = newValue;
    this->m_bool = newValue;
    this->m_string = "";
    this->m_type = UnderlyingType::Boolean;

    this->propagate (source);
}

void DynamicValue::update (const glm::vec2& newValue, UpdateSource source) {
    this->m_vec2 = newValue;
    this->m_vec3 = glm::vec3 (newValue, 0.0f);
    this->m_vec4 = glm::vec4 (newValue, 0.0f, 0.0f);
    this->m_float = newValue.x;
    this->m_int = static_cast<int> (newValue.x);
    this->m_bool = newValue.x != 0.0f;
    this->m_string = "";
    this->m_type = UnderlyingType::Vec2;

    this->propagate (source);
}

void DynamicValue::update (const glm::vec3& newValue, UpdateSource source) {
    this->m_vec2 = glm::vec2 (newValue);
    this->m_vec3 = newValue;
    this->m_vec4 = glm::vec4 (newValue, 0.0f);
    this->m_float = newValue.x;
    this->m_int = static_cast<int> (newValue.x);
    this->m_bool = newValue.x != 0.0f;
    this->m_string = "";
    this->m_type = UnderlyingType::Vec3;

    this->propagate (source);
}

void DynamicValue::update (const glm::vec4& newValue, UpdateSource source) {
    this->m_vec2 = glm::vec2 (newValue);
    this->m_vec3 = glm::vec3 (newValue);
    this->m_vec4 = newValue;
    this->m_float = newValue.x;
    this->m_int = static_cast<int> (newValue.x);
    this->m_bool = newValue.x != 0.0f;
    this->m_string = "";
    this->m_type = UnderlyingType::Vec4;

    this->propagate (source);
}

void DynamicValue::update (const std::string& newValue, UpdateSource source) {
    this->m_vec2 = glm::vec2 (0.0f);
    this->m_vec3 = glm::vec3 (0.0f);
    this->m_vec4 = glm::vec4 (0.0f);
    this->m_float = 0.0f;
    this->m_int = 0;
    this->m_bool = false;
    this->m_string = newValue;
    this->m_type = UnderlyingType::String;

    if (this->m_condition.has_value ()) {
	const bool boolValue = this->m_condition.value ().condition == newValue;
	this->m_vec2 = glm::vec2 (boolValue ? 1.0f : 0.0f);
	this->m_vec3 = glm::vec3 (boolValue ? 1.0f : 0.0f);
	this->m_vec4 = glm::vec4 (boolValue ? 1.0f : 0.0f);
	this->m_float = boolValue ? 1.0f : 0.0f;
	this->m_int = boolValue ? 1 : 0;
	this->m_bool = boolValue;
	this->m_type = UnderlyingType::Boolean;
    }

    this->propagate (source);
}

void DynamicValue::update (const Model::Color& newValue, UpdateSource source) {
    this->m_vec2 = glm::vec2 (newValue.r, newValue.g);
    this->m_vec3 = glm::vec3 (newValue.r, newValue.g, newValue.b);
    this->m_vec4 = glm::vec4 (newValue.r, newValue.g, newValue.b, newValue.a);
    this->m_float = newValue.r;
    this->m_int = 255 * newValue.r;
    this->m_bool = newValue.a != 0.0f;
    this->m_string = "";
    this->m_type = UnderlyingType::Vec4;

    this->propagate (source);
}

bool DynamicValue::updateFromProperty (const DynamicValue& property, UpdateSource source) {
    // WE 2.9.23's setters look at the type of the property's value (measured with every pairing, and
    // FUN_14019e760, FUN_14019e670, FUN_14019e320): a bool setting only takes a bool, a number only a number, a
    // vector a number or text. Anything else leaves the setting as the scene stores it: 3388330010's hand and
    // phone are stored visible and bound to a combo holding "0"
    const auto isNumber = [] (const UnderlyingType type) { return type == Float || type == Int; };
    const auto isVector = [] (const UnderlyingType type) { return type == Vec2 || type == Vec3 || type == Vec4; };
    const UnderlyingType setting = this->m_stored->m_type;
    const UnderlyingType given = property.getType ();

    if (setting == Boolean) {
	return given == Boolean;
    }
    if (isNumber (setting)) {
	return isNumber (given);
    }
    if (isVector (setting) && given == String) {
	glm::vec4 parsed (0.0f, 0.0f, 0.0f, 1.0f);
	std::sscanf (property.getString ().c_str (), "%f %f %f %f", &parsed.x, &parsed.y, &parsed.z, &parsed.w);
	if (setting == Vec2) {
	    this->update (glm::vec2 (parsed), source);
	} else if (setting == Vec3) {
	    this->update (glm::vec3 (parsed), source);
	} else {
	    this->update (parsed, source);
	}
	return false;
    }
    return !isVector (setting) || given != Boolean;
}

void DynamicValue::update (const DynamicValue& other, UpdateSource source) {
    // an empty condition is none
    const bool conditional = this->m_condition.has_value () && !this->m_condition->condition.empty ();
    if (&other == this->m_property && !conditional && !this->m_takesAnyType
	&& !this->updateFromProperty (other, source)) {
	return;
    }
    const auto previousType = this->m_type;
    this->m_vec2 = other.getVec2 ();
    this->m_vec3 = other.getVec3 ();
    this->m_vec4 = other.getVec4 ();
    this->m_float = other.getFloat ();
    this->m_int = other.getInt ();
    this->m_bool = other.getBool ();
    this->m_string = other.getString ();
    this->m_type = other.getType ();
    // a vector property bound to a number (a slider) stays a vector with every component set: 3096582889's
    // "userProperties" scale is "1 1 1" bound to the slider "scale"; typed Float, a script reading its
    // scale.x got a bare number, so every layer scaled by it went NaN and the scene drew black
    if ((previousType == Vec2 || previousType == Vec3 || previousType == Vec4)
	&& (this->m_type == Float || this->m_type == Int)) {
	this->m_type = previousType;
    }

    // A combo's value can arrive as a number: 3460798524's "blink" is 0 in project.json, so the
    // blink effect's {"condition": "0"} never matched and the eye never blinked. Compare its text.
    std::optional<std::string> conditionText = std::nullopt;
    if (conditional) {
	switch (other.getType ()) {
	    case UnderlyingType::String: conditionText = other.getString (); break;
	    case UnderlyingType::Int: conditionText = std::to_string (other.getInt ()); break;
	    case UnderlyingType::Float: conditionText = std::format ("{}", other.getFloat ()); break;
	    // "true", not "1"
	    case UnderlyingType::Boolean: conditionText = other.getBool () ? "true" : "false"; break;
	    default: break;
	}
    }

    if (conditionText.has_value ()) {
	const bool boolValue = this->m_condition.value ().condition == *conditionText;
	this->m_vec2 = glm::vec2 (boolValue ? 1.0f : 0.0f);
	this->m_vec3 = glm::vec3 (boolValue ? 1.0f : 0.0f);
	this->m_vec4 = glm::vec4 (boolValue ? 1.0f : 0.0f);
	this->m_float = boolValue ? 1.0f : 0.0f;
	this->m_int = boolValue ? 1 : 0;
	this->m_bool = boolValue;
	this->m_type = UnderlyingType::Boolean;
    }

    this->propagate (source);
}

void DynamicValue::update (UpdateSource source) {
    this->m_vec2 = glm::vec2 (0.0f);
    this->m_vec3 = glm::vec3 (0.0f);
    this->m_vec4 = glm::vec4 (0.0f);
    this->m_float = 0.0f;
    this->m_int = 0;
    this->m_bool = false;
    this->m_type = UnderlyingType::Null;

    this->propagate (source);
}

std::function<void ()> DynamicValue::listen (const std::function<void (const DynamicValue&, UpdateSource)>& callback) {
    const auto it = this->m_listeners.insert (this->m_listeners.end (), callback);
    auto alive = this->m_aliveFlag;

    return [this, it, alive] {
	if (!alive || !*alive) {
	    return;
	}
	this->m_listeners.erase (it);
    };
}

void DynamicValue::connect (DynamicValue* other) {
    const auto lambda = [this] (const DynamicValue& other, UpdateSource source) {
	// null is a special case, copying everything to 0 is different,
	// so calling the update without parameters is required
	if (other.getType () == UnderlyingType::Null) {
	    this->update (source);
	} else {
	    this->update (other, source);
	}
    };

    const auto deregisterFunction = other->listen (lambda);

    // same update cycle has to happen as in the lambda, so trigger it
    lambda (*other, UpdateSource::Initialization);

    this->m_connections.push_back (deregisterFunction);
}

void DynamicValue::bindProperty (DynamicValue& property, const bool anyType) {
    this->m_takesAnyType = anyType;
    this->m_stored = std::make_unique<DynamicValue> (*this);
    this->m_property = &property;
    boundValues ().push_back (this);
    this->connect (&property);
}

std::size_t DynamicValue::boundCount () { return boundValues ().size (); }

void DynamicValue::useStored (const Properties& properties, std::size_t from) {
    const auto& values = boundValues ();
    for (std::size_t i = from; i < values.size (); i++) {
	auto& value = *values[i];
	if (!belongsTo (value.m_property, properties)) {
	    continue;
	}
	// the stored value is the setting itself, not what its condition is compared with
	const auto condition = std::exchange (value.m_condition, std::nullopt);
	value.m_type = value.m_stored->m_type;
	value.update (*value.m_stored, UpdateSource::Initialization);
	value.m_condition = condition;
    }
}

void DynamicValue::useProperties (const Properties& properties) {
    for (auto* value : boundValues ()) {
	if (!belongsTo (value->m_property, properties)) {
	    continue;
	}
	if (value->m_property->getType () == UnderlyingType::Null) {
	    value->update (UpdateSource::User);
	} else {
	    value->update (*value->m_property, UpdateSource::User);
	}
    }
}

void DynamicValue::disconnect () {
    for (const auto& deregister : this->m_connections) {
	if (!deregister) {
	    continue;
	}
	try {
	    deregister ();
	} catch (...) {
	    sLog.error ("Exception during listener deregistration");
	}
    }

    this->m_connections.clear ();
}

void DynamicValue::attachCondition (const ConditionInfo& condition) { this->m_condition = condition; }

void DynamicValue::setScriptSource (const std::string& source) { this->m_scriptSource = source; }

void DynamicValue::clearScriptSource () { this->m_scriptSource = std::nullopt; }

const std::optional<std::string>& DynamicValue::getScriptSource () const { return this->m_scriptSource; }

std::map<std::string, UserSettingUniquePtr>& DynamicValue::getProperties () { return this->m_properties; }

void DynamicValue::setProperties (std::map<std::string, UserSettingUniquePtr> properties) {
    this->m_properties = std::move (properties);
}

void DynamicValue::propagate (UpdateSource source) const {
    for (const auto& callback : this->m_listeners) {
	callback (*this, source);
    }
}
