#include "DynamicValueParser.h"

#include "UserSettingParser.h"
#include "WallpaperEngine/Data/Model/DynamicValue.h"

#include <cstdlib>

using namespace WallpaperEngine::Data::Parsers;

namespace {
bool isNumericVector (const std::string& str) {
    const char* p = str.c_str ();
    int count = 0;

    while (*p != '\0') {
	while (*p == ' ') {
	    ++p;
	}
	if (*p == '\0') {
	    break;
	}
	char* end = nullptr;
	std::strtof (p, &end);
	if (end == p || (*end != '\0' && *end != ' ')) {
	    return false;
	}
	if (++count > 4) {
	    return false;
	}
	p = end;
    }

    return count >= 2;
}
} // namespace

DynamicValueUniquePtr
DynamicValueParser::parse (const json& data, const Properties& properties, bool expectColor, bool expectString) {
    auto value = std::make_unique<DynamicValue> ();
    auto valueIt = data;
    std::optional<std::string> scriptSource = std::nullopt;
    std::optional<json> scriptPropsJson = std::nullopt;
    std::optional<json> animationJson = std::nullopt;

    if (data.is_object ()) {
	const auto user = data.optional ("user");
	const auto script = data.optional ("script");
	valueIt = data.require ("value", "User setting must have a value");

	if (const auto anim = data.optional ("animation"); anim.has_value () && anim->is_object ()) {
	    animationJson = *anim;
	}

	if (script.has_value () && !script->is_null ()) {
	    scriptSource = script->get<std::string> ();
	    scriptPropsJson = data.optional ("scriptproperties");
	}
    }

    // actual value parsing
    if (valueIt.is_string ()) {
	if (expectString) {
	    value->update (valueIt.get<std::string> (), DynamicValue::UpdateSource::Initialization);
	} else if (expectColor) {
	    value->update (Builders::ColorBuilder::parse (valueIt), DynamicValue::UpdateSource::Initialization);
	} else {
	    std::string str = valueIt;
	    int size = Builders::VectorBuilder::preparseSize (str);

	    if (size == 1) {
		// scalar? text value?
		std::size_t parsed = 0;
		try {
		    float f = std::stof (str, &parsed);

		    if (parsed == str.size ()) {
			value->update (f, DynamicValue::UpdateSource::Initialization);
		    } else {
			value->update (str, DynamicValue::UpdateSource::Initialization);
		    }
		} catch (const std::exception&) {
		    value->update (str, DynamicValue::UpdateSource::Initialization);
		}
	    } else if (!isNumericVector (str)) {
		// multi-word strings ("Animation: Deku Scrub") are not vectors; VectorBuilder's strtof returns 0 silently
		value->update (str, DynamicValue::UpdateSource::Initialization);
	    } else if (size == 2) {
		value->update (static_cast<glm::vec2> (valueIt), DynamicValue::UpdateSource::Initialization);
	    } else if (size == 3) {
		value->update (static_cast<glm::vec3> (valueIt), DynamicValue::UpdateSource::Initialization);
	    } else {
		value->update (static_cast<glm::vec4> (valueIt), DynamicValue::UpdateSource::Initialization);
	    }
	}
    } else if (valueIt.is_number_integer ()) {
	value->update (valueIt.get<int> (), DynamicValue::UpdateSource::Initialization);
    } else if (valueIt.is_number_float ()) {
	value->update (valueIt.get<float> (), DynamicValue::UpdateSource::Initialization);
    } else if (valueIt.is_boolean ()) {
	value->update (valueIt.get<bool> (), DynamicValue::UpdateSource::Initialization);
    } else if (valueIt.is_null ()) {
	// null value with no connection to property
	value->update (DynamicValue::UpdateSource::Initialization);
    }

    if (scriptSource.has_value ()) {
	std::map<std::string, UserSettingUniquePtr> scriptProps;

	if (scriptPropsJson.has_value () && scriptPropsJson->is_object ()) {
	    for (const auto& [key, propData] : scriptPropsJson->items ()) {
		scriptProps[key] = UserSettingParser::parse (propData, properties, false, false, true);
	    }
	}

	value->setProperties (std::move (scriptProps));
	value->setScriptSource (scriptSource.value ());
    }

    // WE timeline animation: keys per component (c0, c1, ...), driven by DynamicValue::tickAnimations.
    // Unsupported before 2026-11-06: 3517697436's closed-eye layer has alpha 1.0 with a blink
    // animation (0 except frames 142-155 of 300), so the eyes stayed shut ("eyes missing").
    if (animationJson.has_value ()) {
	if (TimelineAnimation anim = parseTimeline (*animationJson); !anim.channels.empty ()) {
	    value->setAnimation (anim);
	}
    }

    return value;
}

TimelineAnimation DynamicValueParser::parseTimeline (const json& a) {
    // authors' files carry nulls ("wraploop": null): take a field only when it has the right type
    auto num = [] (const auto& o, const char* k, float def) {
	const auto it = o.find (k);
	return it != o.end () && it->is_number () ? it->template get<float> () : def;
    };
    auto flag = [] (const auto& o, const char* k, bool def) {
	const auto it = o.find (k);
	return it != o.end () && it->is_boolean () ? it->template get<bool> () : def;
    };
    TimelineAnimation anim;
    anim.relative = flag (a, "relative", false);
    if (const auto opts = a.find ("options"); opts != a.end () && opts->is_object ()) {
	anim.fps = num (*opts, "fps", 30.0f);
	anim.length = num (*opts, "length", 0.0f);
	anim.wrapLoop = flag (*opts, "wraploop", false);
	anim.paused = flag (*opts, "startpaused", false);
	const auto text = [] (const auto& o, const char* k) {
	    const auto it = o.find (k);
	    return it != o.end () && it->is_string () ? it->template get<std::string> () : std::string ();
	};
	anim.name = text (*opts, "name");
	if (const auto parent = opts->find ("parent"); parent != opts->end () && parent->is_object ()) {
	    anim.parent = text (*parent, "key");
	}
	if (const auto children = opts->find ("children"); children != opts->end () && children->is_array ()) {
	    for (const auto& child : *children) {
		if (child.is_object ()) {
		    anim.children.push_back (text (child, "key"));
		}
	    }
	}
	if (const auto events = opts->find ("events"); events != opts->end () && events->is_array ()) {
	    for (const auto& event : *events) {
		if (event.is_object ()) {
		    anim.events.push_back ({ .frame = num (event, "frame", 0.0f), .name = text (event, "name") });
		}
	    }
	    std::ranges::stable_sort (anim.events, {}, &AnimationEvent::frame);
	}
	const auto modeIt = opts->find ("mode");
	const std::string mode = modeIt != opts->end () && modeIt->is_string () ? modeIt->get<std::string> () : "loop";
	anim.mode = mode == "mirror" ? TimelineAnimation::Mirror
	    : mode == "single"	     ? TimelineAnimation::Single
					 : TimelineAnimation::Loop;
    }
    for (int c = 0; c < 4; c++) {
	const auto ch = a.find ("c" + std::to_string (c));
	if (ch == a.end ()) {
	    break;
	}
	std::vector<TimelineKey> keys;
	if (ch->is_array ()) {
	    for (const auto& k : *ch) {
		TimelineKey key;
		key.frame = num (k, "frame", 0.0f);
		key.value = num (k, "value", 0.0f);
		if (const auto b = k.find ("back"); b != k.end () && b->is_object ()) {
		    key.backEnabled = flag (*b, "enabled", false);
		    key.back = { num (*b, "x", -1.0f), num (*b, "y", 0.0f) };
		}
		if (const auto f = k.find ("front"); f != k.end () && f->is_object ()) {
		    key.frontEnabled = flag (*f, "enabled", false);
		    key.front = { num (*f, "x", 1.0f), num (*f, "y", 0.0f) };
		}
		keys.push_back (key);
	    }
	}
	std::sort (keys.begin (), keys.end (), [] (const TimelineKey& x, const TimelineKey& y) {
	    return x.frame < y.frame;
	});
	anim.channels.push_back (std::move (keys));
    }
    return anim;
}
