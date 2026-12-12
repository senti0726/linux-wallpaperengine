#pragma once

#include <cstring>
#include <glm/detail/qualifier.hpp>
#include <glm/detail/type_vec1.hpp>
#include <string>

#include "WallpaperEngine/Data/Utils/SFINAE.h"
#include "WallpaperEngine/Logging/Log.h"

namespace WallpaperEngine::Data::Builders {
using namespace WallpaperEngine::Data::Utils::SFINAE;

class VectorBuilder {
    /**
     * Convert template that calls the proper std::strto* function
     * based on the incoming type
     *
     * @tparam type
     * @param str
     * @return
     */
    template <typename type> static type convert (const char* str);

public:
    /**
     * Takes the string and returns the vector size (2, 3 or 4)
     *
     * TODO: THIS SHOULD BE MOVED, RENAMED OR PLACED SOMEWHERE WHERE IT MAKES MORE SENSE
     *
     * @param str
     * @return
     */
    static int preparseSize (const std::string& str) {
	const char* p = str.c_str ();
	const char* first = strchr (p, ' ');
	const char* second = first ? strchr (first + 1, ' ') : nullptr;
	const char* third = second ? strchr (second + 1, ' ') : nullptr;

	if (first == nullptr) {
	    return 1;
	}

	if (second == nullptr) {
	    return 2;
	}

	if (third == nullptr) {
	    return 3;
	}

	return 4;
    }

    /**
     * Takes a string value and parses it into a glm::vec.
     * This particular parsing uses spaces as separators and basic std::strto* functions
     * for the actual parsing of the values.
     *
     * @tparam length Vector length
     * @tparam type Vector storage type
     * @tparam qualifier Precision qualifier
     *
     * @param str The string to parse the vector from
     *
     * @return
     */
    template <int length, typename type, glm::qualifier qualifier>
    [[nodiscard]] static glm::vec<length, type, qualifier> parse (const std::string& str) {
	// ensure a valid type is used, only 1 to 4 vectors are supported
	static_assert (length >= 1 && length <= 4, "Invalid vector length");

	// WE (FUN_1401a4230) starts from zeros, reads one number per space-separated token and never fails:
	// missing values stay 0, extra ones are ignored, so "0,0,0" is 0 0 0
	glm::vec<length, type, qualifier> result (static_cast<type> (0));
	const char* p = str.c_str ();

	for (int i = 0; i < length; i++) {
	    while (*p == ' ') {
		p++;
	    }

	    if (*p == '\0') {
		break;
	    }

	    result[i] = convert<type> (p);

	    while (*p != '\0' && *p != ' ') {
		p++;
	    }
	}

	return result;
    }
    template <typename T, typename std::enable_if_t<is_glm_vec<T>::value, int> = 0>
    [[nodiscard]] static T parse (const std::string& str) {
	constexpr int length = GlmVecTraits<T>::length;
	constexpr glm::qualifier qualifier = GlmVecTraits<T>::qualifier;

	// call the specialized version of the function
	return parse<length, typename GlmVecTraits<T>::type, qualifier> (str);
    }
};

template <> inline float VectorBuilder::convert<float> (const char* str) { return std::strtof (str, nullptr); }

template <> inline int VectorBuilder::convert<int> (const char* str) { return std::stoi (str); }

template <> inline unsigned int VectorBuilder::convert<unsigned int> (const char* str) {
    return std::strtoul (str, nullptr, 10);
}

template <> inline double VectorBuilder::convert<double> (const char* str) { return std::strtod (str, nullptr); }

template <> inline uint8_t VectorBuilder::convert<uint8_t> (const char* str) { return std::strtoul (str, nullptr, 10); }

template <> inline uint16_t VectorBuilder::convert<uint16_t> (const char* str) {
    return std::strtoul (str, nullptr, 10);
}

template <> inline uint64_t VectorBuilder::convert<uint64_t> (const char* str) {
    return std::strtoull (str, nullptr, 10);
}

template <> inline int8_t VectorBuilder::convert<int8_t> (const char* str) { return std::strtol (str, nullptr, 10); }

template <> inline int16_t VectorBuilder::convert<int16_t> (const char* str) { return std::strtol (str, nullptr, 10); }

template <> inline int64_t VectorBuilder::convert<int64_t> (const char* str) { return std::strtoll (str, nullptr, 10); }

template <> inline bool VectorBuilder::convert<bool> (const char* str) { return std::strtoul (str, nullptr, 10) > 0; }

} // namespace WallpaperEngine::Data::Parsers
