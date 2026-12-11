#include "JSON.h"

#include "WallpaperEngine/Data/Parsers/UserSettingParser.h"

using namespace WallpaperEngine::Data::JSON;
using namespace WallpaperEngine::Data::Model;
using namespace WallpaperEngine::Data::Parsers;

namespace {
std::string withoutTrailingCommas (const std::string& content) {
    std::string result;
    result.reserve (content.size ());
    bool inString = false;

    for (size_t i = 0; i < content.size (); ++i) {
	const char c = content[i];

	if (inString) {
	    result += c;
	    if (c == '\\' && i + 1 < content.size ()) {
		result += content[++i];
	    } else if (c == '"') {
		inString = false;
	    }
	    continue;
	}

	if (c == ',') {
	    const size_t next = content.find_first_not_of (" \t\r\n", i + 1);
	    if (next != std::string::npos && (content[next] == ']' || content[next] == '}')) {
		continue;
	    }
	}

	inString = c == '"';
	result += c;
    }

    return result;
}
} // namespace

JSON WallpaperEngine::Data::JSON::parseFile (const std::string& content) {
    try {
	return JSON::parse (content, nullptr, true, true);
    } catch (const JSON::parse_error&) {
	return JSON::parse (withoutTrailingCommas (content), nullptr, true, true);
    }
}

UserSettingUniquePtr JsonExtensions::user (const std::string& key, const Properties& properties) const {
    const auto value = this->require (key, "User setting without default value must be present");

    return UserSettingParser::parse (value, properties);
}

UserSettingUniquePtr JsonExtensions::color (const std::string& key, const Properties& properties) const {
    const auto value = this->require (key, "User setting without default value must be present");

    return UserSettingParser::parse (value, properties, true);
}

UserSettingUniquePtr JsonExtensions::text (const std::string& key, const Properties& properties) const {
    const auto value = this->require (key, "User setting without default value must be present");

    return UserSettingParser::parse (value, properties, false, true);
}
