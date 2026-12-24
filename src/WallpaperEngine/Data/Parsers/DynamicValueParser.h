#pragma once

#include "WallpaperEngine/Data/JSON.h"
#include "WallpaperEngine/Data/Model/DynamicValue.h"
#include "WallpaperEngine/Data/Model/Types.h"

namespace WallpaperEngine::Data::Parsers {
using json = WallpaperEngine::Data::JSON::JSON;
using namespace WallpaperEngine::Data::Model;

class DynamicValueParser {
public:
    static Model::DynamicValueUniquePtr
    parse (const json& data, const Properties& properties, bool expectColor, bool expectString = false);

    /** an "animation" block, or anything built like one: {"c0": [...keys], "c1": ..., "options": {...}} */
    static Model::TimelineAnimation parseTimeline (const json& a);
};
}