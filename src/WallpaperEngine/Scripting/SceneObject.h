#pragma once
#include "quickjs.h"

#include <string>
#include <utility>
#include <vector>

#include "WallpaperEngine/Data/Model/DynamicValue.h"

namespace WallpaperEngine::Render::Wallpapers {
class CScene;
}
namespace WallpaperEngine::Scripting {
class ScriptEngine;

/** the scene settings that carry a script or a timeline, by name; not bloom's, which the bloom layer runs */
std::vector<std::pair<std::string, Data::Model::DynamicValue*>>
scriptedSceneSettings (const Render::Wallpapers::CScene& scene);

class SceneObject {
public:
    SceneObject (ScriptEngine& engine, Render::Wallpapers::CScene& scene);
    ~SceneObject ();

    Render::Wallpapers::CScene& getScene () const { return m_scene; }
    JSValue getInstance () const { return m_instance; }
    JSClassID getClassId () const { return m_classId; }
    ScriptEngine& getEngine () const { return m_engine; }

private:
    Render::Wallpapers::CScene& m_scene;
    ScriptEngine& m_engine;

    JSClassID m_classId;
    JSClassDef m_definition;
    JSValue m_instance;
};
}