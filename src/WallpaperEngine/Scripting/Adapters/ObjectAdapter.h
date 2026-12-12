#pragma once

#include "WallpaperEngine/Data/Utils/TypeCaster.h"
#include "quickjs.h"

namespace WallpaperEngine::Data::Model {
class DynamicValue;
}
namespace WallpaperEngine::Scripting {
class ScriptEngine;
class ScriptableObject;
}

namespace WallpaperEngine::Scripting::Adapters {
class ObjectAdapter : public Data::Utils::TypeCaster {
public:
    explicit ObjectAdapter (ScriptEngine& engine);
    ~ObjectAdapter () override = default;

    virtual JSValue instantiate (ScriptableObject& object);
    virtual JSValue instantiate (Data::Model::DynamicValue& value);

    ScriptEngine& getEngine () const { return m_engine; }

    // JS_GetAnyOpaque, but nullptr for QuickJS's own classes: an array or a function keeps other data in that slot,
    // and reading our magic through it crashed createLayer (3047405322 and 3229286777 pass an array)
    static void* opaqueOf (JSValueConst value, JSClassID* classId);

protected:
    void registerType (const JSClassDef& definition);

    // QuickJS hands out class ids upwards from its own last one, so the lowest one registered here is the limit
    static inline JSClassID s_firstClassId = JS_INVALID_CLASS_ID;

    ScriptEngine& m_engine;
    JSClassID m_classId;
    JSClassDef m_definition;
};
}