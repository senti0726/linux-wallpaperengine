#pragma once
#include "WallpaperEngine/Render/CObject.h"
#include "WallpaperEngine/Render/FBOProvider.h"
#include "WallpaperEngine/Render/Objects/Effects/CPass.h"
#include "WallpaperEngine/Render/Wallpapers/CScene.h"

#include "WallpaperEngine/Render/Shaders/Shader.h"

using namespace WallpaperEngine;
using namespace WallpaperEngine::Render;

namespace WallpaperEngine::Render::Objects {
class CRenderable : virtual public CObject, public FBOProvider {
    friend CObject;

public:
    CRenderable (Wallpapers::CScene& scene, const Object& object, const Material& material);

    [[nodiscard]] std::shared_ptr<const TextureProvider> getTexture () const;

    [[nodiscard]] double getAnimationTime () const;

    /**
     * The layer's own clock for its texture (sprite sheet) animation, in seconds. Runs with the scene
     * clock until a script stops or pauses it (thisLayer.getTextureAnimation (), 3363252053's fireworks
     * wait a random delay between bursts); untouched, it is exactly the scene clock
     */
    [[nodiscard]] double getTextureAnimationClock () const;
    /** index of the frame the clock is on, in the texture's frame list */
    [[nodiscard]] uint32_t getTextureAnimationFrame () const;
    [[nodiscard]] uint32_t getTextureAnimationFrameCount () const;
    [[nodiscard]] bool isTextureAnimationPlaying () const { return this->m_textureAnimationPlaying; }
    void playTextureAnimation ();
    /** stops and rewinds to the first frame */
    void stopTextureAnimation ();
    /** stops on the current frame */
    void pauseTextureAnimation ();
    void setTextureAnimationFrame (uint32_t frame);

    void setup () override;

    [[nodiscard]] virtual const float& getBrightness () const = 0;
    [[nodiscard]] virtual const float& getUserAlpha () const = 0;
    [[nodiscard]] virtual const float& getAlpha () const = 0;
    [[nodiscard]] virtual const glm::vec3& getColor () const = 0;
    [[nodiscard]] virtual const glm::vec4& getColor4 () const = 0;
    [[nodiscard]] virtual const glm::vec3& getCompositeColor () const = 0;

protected:
    void detectTexture ();

    double m_animationTime = 0.0;
    bool m_textureAnimationPlaying = true;
    /** while playing: clock = scene time - offset */
    double m_textureAnimationOffset = 0.0;
    /** while stopped: the clock's value */
    double m_textureAnimationHeld = 0.0;

    std::shared_ptr<const TextureProvider> m_texture = nullptr;
    const Material& m_material;
};
}
