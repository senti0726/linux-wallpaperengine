#pragma once

#include "WallpaperEngine/Audio/AudioStream.h"
#include "WallpaperEngine/Render/CObject.h"
#include "WallpaperEngine/Scripting/ScriptableObject.h"

using namespace WallpaperEngine;

namespace WallpaperEngine::Render::Wallpapers {
class CScene;
}

namespace WallpaperEngine::Render::Objects {
using namespace WallpaperEngine::Data::Model;

// scriptable: WE scripts get sound layers with thisScene.getLayer (name) and call play/stop/pause/isPlaying
// (3351179520's rain toggle). stop () pauses rather than rewinding
class CSound final : public Scripting::ScriptableObject {
public:
    CSound (Wallpapers::CScene& scene, const Sound& sound);
    ~CSound () override;

    void render () override;

    void setPlaying (bool playing);
    [[nodiscard]] bool isPlaying () const { return this->m_playing; }

protected:
    void load ();

private:
    std::map<int, Audio::AudioStream*> m_audioStreams = {};

    const Sound& m_sound;
    bool m_playing = true;
};
} // namespace WallpaperEngine::Render::Objects
